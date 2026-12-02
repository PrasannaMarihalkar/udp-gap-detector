#pragma once

#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>

// ─────────────────────────────────────────────────────────────────────────────
// Timestamp — nanosecond resolution, monotonic
// ─────────────────────────────────────────────────────────────────────────────
inline int64_t now_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

inline std::string fmt_ns(int64_t ns) {
    if (ns < 0)           return "N/A";
    if (ns < 1'000)       return std::to_string(ns) + " ns";
    if (ns < 1'000'000)   return std::to_string(ns / 1'000) + "." +
                                 std::to_string((ns % 1'000) / 100) + " µs";
    if (ns < 1'000'000'000) return std::to_string(ns / 1'000'000) + "." +
                                   std::to_string((ns % 1'000'000) / 100'000) + " ms";
    return std::to_string(ns / 1'000'000'000) + "." +
           std::to_string((ns % 1'000'000'000) / 100'000'000) + " s";
}

// ─────────────────────────────────────────────────────────────────────────────
// UDP Packet — the wire format
//
// seq_num:   monotonically increasing. Receiver uses this to detect gaps.
//            If you receive 1,2,3,5 — packet 4 was dropped.
//
// send_ts:   sender's timestamp at dispatch. Receiver can compute one-way
//            latency if clocks are synced (they won't be exactly on WSL,
//            but we measure it anyway for the structure).
//
// session_id: identifies this benchmark run. Lets receiver ignore stale
//             packets from a previous crashed sender.
//
// payload:   padding so packet is a realistic size (64 bytes total).
//            Real market data packets are 64–256 bytes.
// ─────────────────────────────────────────────────────────────────────────────
#pragma pack(push, 1)
struct Packet {
    uint64_t seq_num;       // 8 bytes — sequence number, starts at 0
    int64_t  send_ts;       // 8 bytes — sender timestamp (CLOCK_MONOTONIC ns)
    uint32_t session_id;    // 4 bytes — identifies this run
    uint32_t total_packets; // 4 bytes — how many packets sender will send
    uint8_t  flags;         // 1 byte  — 0x01 = last packet of session
    uint8_t  payload[39];   // 39 bytes — padding to 64 bytes total
};
#pragma pack(pop)

static_assert(sizeof(Packet) == 64, "Packet must be exactly 64 bytes");

// Flags
static constexpr uint8_t FLAG_LAST = 0x01;

// ─────────────────────────────────────────────────────────────────────────────
// Socket helpers
// ─────────────────────────────────────────────────────────────────────────────
inline int make_udp_socket() {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        throw std::system_error(errno, std::generic_category(), "socket");
    return fd;
}

inline void set_recv_buf(int fd, int size) {
    // Large receive buffer is CRITICAL for UDP.
    // If the kernel's receive buffer fills up, it silently drops packets.
    // This is packet loss you caused yourself — not network loss.
    // Always set this before receiving any UDP data.
    if (setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) < 0)
        throw std::system_error(errno, std::generic_category(), "SO_RCVBUF");
}

inline int get_recv_buf(int fd) {
    int actual = 0;
    socklen_t len = sizeof(actual);
    if (getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &actual, &len) < 0)
        return -1;
    return actual;
}

inline void set_send_buf(int fd, int size) {
    if (setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) < 0)
        throw std::system_error(errno, std::generic_category(), "SO_SNDBUF");
}

inline void set_reuse(int fd) {
    int v = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &v, sizeof(v));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &v, sizeof(v));
}

inline void bind_socket(int fd, int port) {
    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
        throw std::system_error(errno, std::generic_category(), "bind");
}

inline struct sockaddr_in make_addr(const std::string& ip, int port) {
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0)
        throw std::runtime_error("Invalid IP: " + ip);
    return addr;
}

// ─────────────────────────────────────────────────────────────────────────────
// ANSI colors
// ─────────────────────────────────────────────────────────────────────────────
#define RST  "\033[0m"
#define BOLD "\033[1m"
#define DIM  "\033[2m"
#define GRN  "\033[32m"
#define YLW  "\033[33m"
#define RED  "\033[31m"
#define CYN  "\033[36m"
#define WHT  "\033[37m"
