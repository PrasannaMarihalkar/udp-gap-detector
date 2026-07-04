// sender.cpp — UDP packet sender
//
// Sends N sequentially numbered packets to a receiver.
// Supports rate limiting, burst mode, and artificial loss injection.
//
// Usage:
//   ./sender [--host H] [--port N] [--count N] [--rate N] [--loss N] [--burst]

#include "common.hpp"
#include <getopt.h>
#include <thread>
#include <chrono>
#include <random>
#include <atomic>
#include <csignal>

struct SenderConfig {
    std::string host   = "127.0.0.1";
    int    port        = 9900;
    int    count       = 1'000'000;
    int    rate_pps    = 100'000;  // packets per second, 0 = unlimited
    double loss_pct    = 0.0;      // artificial loss % to inject
    bool   burst       = false;    // send all at max speed (ignore rate)
    int    send_buf    = 16 * 1024 * 1024;  // 16MB send buffer
    bool   verbose     = false;
};

static std::atomic<bool> g_stop{false};
static void on_sig(int) { g_stop.store(true); }

static void print_banner(const SenderConfig& c) {
    std::cout << BOLD << CYN
        << "\n  ╔══════════════════════════════════════╗\n"
        << "  ║        UDP Sender                    ║\n"
        << "  ╚══════════════════════════════════════╝\n" << RST;
    std::cout << "  " << DIM << "Target       " << RST << c.host << ":" << c.port << "\n"
              << "  " << DIM << "Packets      " << RST << c.count << "\n"
              << "  " << DIM << "Rate         " << RST
              << (c.burst ? "unlimited (burst)" :
                  std::to_string(c.rate_pps) + " pps") << "\n"
              << "  " << DIM << "Injected loss" << RST << " " << c.loss_pct << "%\n\n";
}

int main(int argc, char* argv[]) {
    SenderConfig cfg;

    static struct option opts[] = {
        {"host",    required_argument, 0, 'h'},
        {"port",    required_argument, 0, 'p'},
        {"count",   required_argument, 0, 'c'},
        {"rate",    required_argument, 0, 'r'},
        {"loss",    required_argument, 0, 'l'},
        {"burst",   no_argument,       0, 'b'},
        {"verbose", no_argument,       0, 'v'},
        {0,0,0,0}
    };

    int opt, idx;
    while ((opt = getopt_long(argc, argv, "h:p:c:r:l:bv", opts, &idx)) != -1) {
        switch(opt) {
            case 'h': cfg.host     = optarg;              break;
            case 'p': cfg.port     = std::stoi(optarg);   break;
            case 'c': cfg.count    = std::stoi(optarg);   break;
            case 'r': cfg.rate_pps = std::stoi(optarg);   break;
            case 'l': cfg.loss_pct = std::stod(optarg);   break;
            case 'b': cfg.burst    = true;                 break;
            case 'v': cfg.verbose  = true;                 break;
        }
    }

    signal(SIGINT, on_sig);
    print_banner(cfg);

    int fd = make_udp_socket();
    set_send_buf(fd, cfg.send_buf);

    struct sockaddr_in dst = make_addr(cfg.host, cfg.port);

    // Random number generator for artificial loss injection
    std::mt19937 rng(42);
    std::uniform_real_distribution<double> dist(0.0, 100.0);

    // Rate limiter setup
    // We compute how many nanoseconds to wait between packets.
    // Using busy-wait (not sleep) for precision — sleep has ms-level jitter.
    int64_t interval_ns = cfg.burst || cfg.rate_pps <= 0
        ? 0
        : 1'000'000'000LL / cfg.rate_pps;

    uint32_t session_id = static_cast<uint32_t>(now_ns() & 0xFFFFFFFF);

    Packet pkt{};
    memset(pkt.payload, 0xCD, sizeof(pkt.payload));
    pkt.session_id    = session_id;
    pkt.total_packets = cfg.count;

    uint64_t actually_sent = 0;
    uint64_t dropped_local = 0;
    int64_t  t_start       = now_ns();
    int64_t  next_send_ts  = t_start;

    int progress_every = cfg.count / 20;

    for (int i = 0; i < cfg.count && !g_stop.load(); ++i) {
        // Rate limiting — busy-wait until it's time to send
        if (interval_ns > 0) {
            while (now_ns() < next_send_ts) { /* busy wait */ }
            next_send_ts += interval_ns;
        }

        pkt.seq_num = i;
        pkt.send_ts = now_ns();
        pkt.flags   = (i == cfg.count - 1) ? FLAG_LAST : 0;

        // Artificial loss injection — simulate network dropping packets
        if (cfg.loss_pct > 0.0 && dist(rng) < cfg.loss_pct) {
            dropped_local++;
            continue;  // skip this packet — receiver will see a gap
        }

        ssize_t sent = sendto(fd, &pkt, sizeof(pkt), 0,
                              (struct sockaddr*)&dst, sizeof(dst));
        if (sent > 0) actually_sent++;

        if (progress_every > 0 && (i + 1) % progress_every == 0) {
            double pct = 100.0 * (i + 1) / cfg.count;
            std::cout << "\r  " << GRN << "[";
            int filled = static_cast<int>(pct / 5);
            for (int b = 0; b < 20; ++b)
                std::cout << (b < filled ? "█" : "░");
            std::cout << "] " << static_cast<int>(pct) << "%  "
                      << "sent=" << actually_sent
                      << " dropped=" << dropped_local
                      << RST << std::flush;
        }
    }

    int64_t duration_ns = now_ns() - t_start;
    double  duration_s  = duration_ns / 1e9;
    double  actual_pps  = actually_sent / duration_s;

    std::cout << "\n\n  " << BOLD << GRN << "Send complete\n" << RST
              << "  " << DIM << "Sent         " << RST << actually_sent << "\n"
              << "  " << DIM << "Injected drop" << RST << " " << dropped_local << "\n"
              << "  " << DIM << "Duration     " << RST << fmt_ns(duration_ns) << "\n"
              << "  " << DIM << "Actual rate  " << RST
              << static_cast<int>(actual_pps) << " pps\n\n";

    close(fd);
    return 0;
}
