// receiver.cpp — UDP packet receiver with gap detection
//
// Receives UDP packets, tracks sequence numbers,
// detects gaps (drops), out-of-order delivery, and duplicates.
// Prints a full delivery report at the end.
//
// Usage:
//   ./receiver [--port N] [--timeout N]

#include "common.hpp"
#include "gap_detector.hpp"
#include <getopt.h>
#include <atomic>
#include <csignal>

struct ReceiverConfig {
    int port       = 9900;
    int timeout_s  = 5;     // stop if no packet for this many seconds
    int recv_buf   = 32 * 1024 * 1024;  // 32MB receive buffer
    // Why 32MB? At 100K pps of 64-byte packets = 6.4 MB/s.
    // A 32MB buffer gives us ~5 seconds of headroom if processing stalls.
    bool verbose   = false;
};

static std::atomic<bool> g_stop{false};
static void on_sig(int) { g_stop.store(true); }

int main(int argc, char* argv[]) {
    ReceiverConfig cfg;

    static struct option opts[] = {
        {"port",    required_argument, 0, 'p'},
        {"timeout", required_argument, 0, 't'},
        {"verbose", no_argument,       0, 'v'},
        {0,0,0,0}
    };

    int opt, idx;
    while ((opt = getopt_long(argc, argv, "p:t:v", opts, &idx)) != -1) {
        switch(opt) {
            case 'p': cfg.port      = std::stoi(optarg); break;
            case 't': cfg.timeout_s = std::stoi(optarg); break;
            case 'v': cfg.verbose   = true;               break;
        }
    }

    signal(SIGINT, on_sig);

    int fd = make_udp_socket();
    set_reuse(fd);
    set_recv_buf(fd, cfg.recv_buf);
    bind_socket(fd, cfg.port);

    // Set receive timeout so we can detect when sender is done
    struct timeval tv;
    tv.tv_sec  = cfg.timeout_s;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::cout << BOLD << CYN
        << "\n  ╔══════════════════════════════════════╗\n"
        << "  ║        UDP Receiver                  ║\n"
        << "  ╚══════════════════════════════════════╝\n" << RST
        << "  " << DIM << "Listening on port " << RST << cfg.port << "\n"
        << "  " << DIM << "Recv buffer      " << RST
        << cfg.recv_buf / 1024 / 1024 << " MB\n"
        << "  " << DIM << "Timeout          " << RST << cfg.timeout_s << "s\n\n"
        << "  " << GRN << "Waiting for packets...\n" << RST;

    GapDetector detector;
    Packet pkt;
    struct sockaddr_in src_addr{};
    socklen_t src_len = sizeof(src_addr);

    int64_t t_start      = 0;
    int64_t t_last_pkt   = 0;
    uint32_t session_id  = 0;
    uint32_t total_expected = 0;
    bool     first       = true;

    uint64_t print_every = 100'000;
    uint64_t recv_count  = 0;

    while (!g_stop.load()) {
        ssize_t n = recvfrom(fd, &pkt, sizeof(pkt), 0,
                             (struct sockaddr*)&src_addr, &src_len);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // Timeout — check if we received anything
                if (recv_count > 0) {
                    std::cout << "\n  " << YLW
                              << "No packets for " << cfg.timeout_s
                              << "s — assuming sender done.\n" << RST;
                    break;
                }
                continue;
            }
            break;
        }

        if (n != sizeof(Packet)) continue;  // malformed packet

        int64_t recv_ts = now_ns();

        if (first) {
            t_start       = recv_ts;
            session_id    = pkt.session_id;
            total_expected = pkt.total_packets;
            first         = false;
            std::cout << "  " << GRN << "First packet received! session="
                      << session_id << "\n" << RST;
        }

        // Ignore packets from different sessions (stale from previous run)
        if (pkt.session_id != session_id) continue;

        detector.on_packet(pkt.seq_num, recv_ts);
        t_last_pkt = recv_ts;
        recv_count++;

        // Progress update
        if (recv_count % print_every == 0) {
            std::cout << "\r  " << DIM << "Received: " << RST
                      << recv_count << "   "
                      << DIM << "Gaps so far: " << RST
                      << detector.gaps().size() << "   "
                      << std::flush;
        }

        // Last packet flag set by sender
        if (pkt.flags & FLAG_LAST) {
            std::cout << "\n  " << GRN << "Last packet received.\n" << RST;
            // Give stragglers 100ms to arrive (out-of-order)
            struct timeval short_tv;
            short_tv.tv_sec  = 0;
            short_tv.tv_usec = 100'000;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &short_tv, sizeof(short_tv));
        }
    }

    close(fd);

    int64_t duration_ns = t_last_pkt > t_start ? t_last_pkt - t_start : 1;

    // Print the full report
    detector.print_report(total_expected > 0 ? total_expected : recv_count, duration_ns);
    detector.print_gap_histogram();

    // Inter-arrival timing (jitter measurement)
    std::cout << "  " << BOLD << CYN << "  Inter-Arrival Timing\n" << RST
              << "  " << DIM << "P50  " << RST
              << fmt_ns(detector.inter_arrival_percentile(50)) << "\n"
              << "  " << DIM << "P99  " << RST
              << fmt_ns(detector.inter_arrival_percentile(99)) << "\n"
              << "  " << DIM << "P99.9" << RST
              << fmt_ns(detector.inter_arrival_percentile(99.9)) << "\n\n";

    return 0;
}
