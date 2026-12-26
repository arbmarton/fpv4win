// Standalone harness for FrameSocketSender (POSIX only). Checks that the sender:
//   - listens on 127.0.0.1 only, so other machines cannot reach the video or take the client slot;
//   - does not leak a socket per reconnect (open descriptor count stays flat);
//   - logs a failed bind once, backs off, and connects again once the port is free.
// Exits 0 when every check passes. Not part of the CMake build; from the fpv4win directory on macOS:
//
//   clang++ -std=c++20 -Isrc/player $(pkg-config --cflags --libs libavutil libswscale) \
//       tests/test_frame_socket_sender.cpp src/player/FrameSocketSender.cpp -o test_frame_socket_sender
#include "FrameSocketSender.h"
#include "ffmpegInclude.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

static int failures = 0;

static void check(bool ok, const std::string &what) {
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (!ok) failures++;
}

static int openDescriptorCount() {
    int n = 0;
    if (DIR *dir = opendir("/dev/fd")) {
        while (readdir(dir)) n++;
        closedir(dir);
    }
    return n;
}

static in_addr loopback() {
    in_addr a{};
    a.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}

static int freeLoopbackPort() {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr = loopback();
    bind(s, (sockaddr *)&a, sizeof a);
    socklen_t len = sizeof a;
    getsockname(s, (sockaddr *)&a, &len);
    close(s);
    return ntohs(a.sin_port);
}

static int connectTo(in_addr ip, int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr = ip;
    a.sin_port = htons(port);
    if (connect(s, (sockaddr *)&a, sizeof a) == 0) return s;
    close(s);
    return -1;
}

// Retries until the sender is listening (initialize() runs on another thread).
static int connectLoopback(int port) {
    for (int i = 0; i < 300; i++) {
        int s = connectTo(loopback(), port);
        if (s >= 0) return s;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return -1;
}

static bool nonLoopbackAddress(in_addr &out) {
    ifaddrs *list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    bool found = false;
    for (ifaddrs *i = list; i && !found; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK)) {
            out = ((sockaddr_in *)i->ifa_addr)->sin_addr;
            found = true;
        }
    }
    freeifaddrs(list);
    return found;
}

static bool readExact(int s, void *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(s, (char *)buf + got, n - got, 0);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

static std::shared_ptr<AVFrame> makeFrame() {
    AVFrame *f = av_frame_alloc();
    f->width = 4;
    f->height = 2;
    f->format = AV_PIX_FMT_RGB24;
    av_frame_get_buffer(f, 0);
    return std::shared_ptr<AVFrame>(f, [](AVFrame *p) { av_frame_free(&p); });
}

// Runs initialize() on a thread, as the decode loop would, and connects a client to it.
static int connectClient(FrameSocketSender &sender, int port, bool &initialized) {
    std::thread t([&] { initialized = sender.initialize(port); });
    int client = connectLoopback(port);
    t.join();
    return client;
}

// One frame reaches the client; after the client hangs up, sendFrame fails and the sender disconnects.
static bool frameThenDrop(FrameSocketSender &sender, int client, const std::shared_ptr<AVFrame> &frame) {
    int header[3] = {};
    char data[24];
    bool delivered = sender.sendFrame(frame) && readExact(client, header, sizeof header)
        && header[0] == 4 && header[1] == 2 && header[2] == 24 && readExact(client, data, sizeof data);
    close(client);
    for (int i = 0; i < 200 && sender.sendFrame(frame); i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return delivered && !sender.isConnected();
}

static void testListensOnLoopbackOnly() {
    std::cout << "## listens on 127.0.0.1 only" << std::endl;
    const int port = freeLoopbackPort();
    FrameSocketSender sender;
    bool initialized = false;
    std::thread t([&] { initialized = sender.initialize(port); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    in_addr external{};
    if (nonLoopbackAddress(external)) {
        int s = connectTo(external, port);
        check(s < 0, std::string("refuses a connection to ") + inet_ntoa(external));
        if (s >= 0) close(s);
    } else {
        std::cout << "  skip no non-loopback IPv4 address to try" << std::endl;
    }

    int client = connectLoopback(port);
    t.join();
    check(client >= 0 && initialized && sender.isConnected(), "accepts a connection to 127.0.0.1");
    if (client >= 0) close(client);
}

static void testReconnectsDoNotLeak() {
    std::cout << "## reconnects do not leak sockets" << std::endl;
    const int port = freeLoopbackPort();
    const int cycles = 20;
    const auto frame = makeFrame();
    FrameSocketSender sender;
    int baseline = -1;
    bool allCycles = true;
    for (int i = 0; i < cycles; i++) {
        bool initialized = false;
        int client = connectClient(sender, port, initialized);
        if (client < 0 || !initialized || !frameThenDrop(sender, client, frame)) {
            allCycles = false;
            break;
        }
        if (i == 0) baseline = openDescriptorCount();
    }
    const int after = openDescriptorCount();
    check(allCycles, "each of " + std::to_string(cycles) + " clients gets a frame, then the drop is detected");
    check(after == baseline, "open descriptors after the first reconnect: " + std::to_string(baseline)
                                 + ", after the last: " + std::to_string(after));
}

static void testBindFailureBacksOff() {
    std::cout << "## a failed bind is logged once and retried with backoff" << std::endl;
    const int port = freeLoopbackPort();
    int blocker = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr = loopback();
    a.sin_port = htons(port);
    bind(blocker, (sockaddr *)&a, sizeof a);
    listen(blocker, 1);

    std::ostringstream log;
    std::streambuf *original = std::cerr.rdbuf(log.rdbuf());
    auto lines = [&] {
        const std::string text = log.str();
        return (int)std::count(text.begin(), text.end(), '\n');
    };

    FrameSocketSender sender;
    const bool first = sender.initialize(port);
    const int afterFirst = lines();
    const bool second = sender.initialize(port);
    const int afterSecond = lines();
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    const bool third = sender.initialize(port);
    const int afterThird = lines();
    std::cerr.rdbuf(original);

    const std::string text = log.str();
    check(!first && afterFirst == 1 && text.find("bind") != std::string::npos
              && text.find("retrying in 1 s") != std::string::npos,
          "first failure is logged with its cause");
    check(!second && afterSecond == 1, "an immediate retry is skipped without logging");
    check(!third && afterThird == 2 && text.find("retrying in 2 s") != std::string::npos,
          "the next attempt waits 1 s, fails again and doubles the delay");

    close(blocker);
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    bool initialized = false;
    int client = connectClient(sender, port, initialized);
    check(client >= 0 && initialized && sender.isConnected(), "connects once the port is free again");
    if (client >= 0) close(client);
}

int main() {
    // Without this, a send to a closed client kills the process with SIGPIPE (FPV-05, not fixed yet).
    signal(SIGPIPE, SIG_IGN);
    alarm(60);  // a hang in accept() fails the run instead of blocking it

    testListensOnLoopbackOnly();
    testReconnectsDoNotLeak();
    testBindFailureBacksOff();

    std::cout << (failures == 0 ? "ALL CHECKS PASSED" : "SOME CHECKS FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
