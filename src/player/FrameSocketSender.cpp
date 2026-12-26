#include "FrameSocketSender.h"

#include "ffmpegDecode.h"

#include <algorithm>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <unistd.h>

// Winsock spellings mapped onto POSIX so the body below stays platform-neutral.
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
static int closesocket(int fd) { return ::close(fd); }
#endif

namespace {
constexpr std::chrono::milliseconds kFirstRetryDelay{1000};
constexpr std::chrono::milliseconds kMaxRetryDelay{30000};

// Winsock is started once for the whole process and never cleaned up: process exit releases it,
// and the detached decode thread in main.cpp may still be using sockets at that point.
bool startupSockets() {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA wsaData;
        return WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
    }();
    return started;
#else
    return true;
#endif
}

std::string lastSocketError() {
#ifdef _WIN32
    return "WSA error " + std::to_string(WSAGetLastError());
#else
    return std::strerror(errno);
#endif
}
} // namespace

FrameSocketSender::FrameSocketSender()
    : sockfd(INVALID_SOCKET),
    connected(false),
    retryDelay(kFirstRetryDelay)
{
}

FrameSocketSender::~FrameSocketSender() {
    closeConnection();
}

void FrameSocketSender::closeConnection() {
    if (sockfd != INVALID_SOCKET) {
        closesocket(sockfd);
        sockfd = INVALID_SOCKET;
    }
    connected = false;
}

bool FrameSocketSender::initialize(int port) {
    if (std::chrono::steady_clock::now() < nextAttempt) {
        return false;
    }
    closeConnection();

    socket_t listener = INVALID_SOCKET;
    auto fail = [&](const char* step) {
        const std::string reason = lastSocketError();  // before closesocket() can overwrite it
        if (listener != INVALID_SOCKET) {
            closesocket(listener);
        }
        std::cerr << "Frame sender: " << step << " on 127.0.0.1:" << port << " failed: " << reason
                  << "; retrying in " << retryDelay.count() / 1000.0 << " s" << std::endl;
        nextAttempt = std::chrono::steady_clock::now() + retryDelay;
        retryDelay = (std::min)(retryDelay * 2, kMaxRetryDelay);  // parenthesised: windows.h defines a min macro
        return false;
    };

    if (!startupSockets()) {
        return fail("WSAStartup");
    }

    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == INVALID_SOCKET) {
        return fail("socket");
    }

    // Allow socket reuse
    int opt = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (char*)&opt, sizeof(opt));

    // Loopback only: Python always connects from this machine, and the raw video must not be
    // reachable from the network, where any other connection would also take the single client slot.
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::bind(listener, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        return fail("bind");
    }

    if (listen(listener, 1) == SOCKET_ERROR) {
        return fail("listen");
    }

    std::cout << "Waiting for Python client to connect on 127.0.0.1:" << port << "..." << std::endl;

    socket_t client = accept(listener, NULL, NULL);
    if (client == INVALID_SOCKET) {
        return fail("accept");
    }

    closesocket(listener);
    sockfd = client;
    connected = true;
    retryDelay = kFirstRetryDelay;

    std::cout << "Python client connected!" << std::endl;
    return true;
}

bool FrameSocketSender::sendFrame(const std::shared_ptr<AVFrame>& frame) {
    if (!connected || sockfd == INVALID_SOCKET || !frame) {
        return false;
    }

    // Convert frame to RGB24 (reuse your existing conversion code)
    SwsContext* swsCtx = sws_getContext(
        frame->width, frame->height, static_cast<AVPixelFormat>(frame->format),
        frame->width, frame->height, AV_PIX_FMT_RGB24,
        SWS_BILINEAR, nullptr, nullptr, nullptr
    );

    if (!swsCtx) {
        return false;
    }

    int rgbLinesize = frame->width * 3;
    int dataSize = rgbLinesize * frame->height;
    uint8_t* rgbBuffer = new uint8_t[dataSize];
    uint8_t* rgbData[1] = { rgbBuffer };
    int rgbLineSize[1] = { rgbLinesize };

    sws_scale(swsCtx, frame->data, frame->linesize, 0, frame->height,
        rgbData, rgbLineSize);

    // Prepare frame header
    struct FrameHeader {
        int width;
        int height;
        int dataSize;
    } header = { frame->width, frame->height, dataSize };

    bool success = true;

    // Send header first
    size_t headerSent = 0;
    while (headerSent < sizeof(header)) {
        auto result = ::send(sockfd, (char*)&header + headerSent,
            sizeof(header) - headerSent, 0);
        if (result == SOCKET_ERROR) {
            success = false;
            break;
        }
        headerSent += result;
    }

    // Send frame data
    if (success) {
        int dataSent = 0;
        while (dataSent < dataSize) {
            auto result = ::send(sockfd, (char*)rgbBuffer + dataSent,
                dataSize - dataSent, 0);
            if (result == SOCKET_ERROR) {
                success = false;
                break;
            }
            dataSent += result;
        }
    }

    // Cleanup
    delete[] rgbBuffer;
    sws_freeContext(swsCtx);

    if (!success) {
        std::cout << "Connection lost to Python client: " << lastSocketError() << std::endl;
        closeConnection();
    }

    return success;
}
