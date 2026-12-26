#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#else
#include <sys/socket.h>
#endif

#include <chrono>
#include <memory>

struct AVFrame;

class FrameSocketSender {
private:
#ifdef _WIN32
    using socket_t = SOCKET;
#else
    // POSIX sockets are plain file descriptors; -1 marks "no socket".
    using socket_t = int;
#endif

    // The connected client. The listening socket only lives inside initialize().
    socket_t sockfd;
    bool connected;

    // After a failed initialize(), further calls return false without trying until nextAttempt,
    // so a port that cannot be bound is retried (and logged) with a growing delay, not per frame.
    std::chrono::steady_clock::time_point nextAttempt;
    std::chrono::milliseconds retryDelay;

    void closeConnection();

public:
    FrameSocketSender();

    // Listens on 127.0.0.1:port and blocks until one client connects. Returns false if that
    // failed (logged) or if it is still backing off after an earlier failure (not logged).
    bool initialize(int port);
    bool isConnected() const { return connected; }

    bool sendFrame(const std::shared_ptr<AVFrame>& frame);

    ~FrameSocketSender();
};
