// benchmark.cpp — self-contained UDP gap detection benchmark
//
// Runs sender in a thread, receiver in main thread.
// Tests 5 scenarios with increasing stress:
//
//   Scenario 0: Baseline — no loss, moderate rate
//   Scenario 1: High rate — sender floods at max speed
//   Scenario 2: 0.1% injected loss — light loss
//   Scenario 3: 1% injected loss — moderate loss
//   Scenario 4: Small recv buffer — causes kernel-side drops

#include "common.hpp"
#include "gap_detector.hpp"
#include <thread>
#include <atomic>
#include <random>
#include <vector>
#include <string>
#include <chrono>
#include <iomanip>

struct ScenarioResult {
    std::string name;
    uint64_t    sent;
    uint64_t    received;
    uint64_t    dropped;
    double      loss_pct;
    size_t      gap_count;
    uint64_t    max_gap;
    double      mpps;
};

// ─────────────────────────────────────────────────────────────────────────────
// Sender thread function
// ─────────────────────────────────────────────────────────────────────────────
static void sender_thread(int port, int count, int rate_pps, double loss_pct,
                           std::atomic<bool>& rx_ready,
                           std::atomic<bool>& stop,
                           std::atomic<uint64_t>& actually_sent) {
    int fd = make_udp_socket();
    set_send_buf(fd, 16 * 1024 * 1024);

    struct sockaddr_in dst = make_addr("127.0.0.1", port);

    std::mt19937 rng(12345);
    std::uniform_real_distribution<double> dist(0.0, 100.0);

    int64_t interval_ns = (rate_pps > 0)
        ? 1'000'000'000LL / rate_pps
        : 0;

    uint32_t session_id = static_cast<uint32_t>(now_ns() & 0xFFFFFFFF);

    Packet pkt{};
    memset(pkt.payload, 0xAB, sizeof(pkt.payload));
    pkt.session_id    = session_id;
    pkt.total_packets = count;

    while (!rx_ready.load() && !stop.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

    int64_t next_ts = now_ns();
    uint64_t sent   = 0;

    for (int i = 0; i < count && !stop.load(); ++i) {
        if (interval_ns > 0) {
            while (now_ns() < next_ts) {}
            next_ts += interval_ns;
        }

        pkt.seq_num = i;
        pkt.send_ts = now_ns();
        pkt.flags   = (i == count - 1) ? FLAG_LAST : 0;

        if (loss_pct > 0.0 && dist(rng) < loss_pct) continue;

        if (sendto(fd, &pkt, sizeof(pkt), 0,
                   (struct sockaddr*)&dst, sizeof(dst)) > 0)
            sent++;
    }

    actually_sent.store(sent);
    close(fd);
}

// ─────────────────────────────────────────────────────────────────────────────
// Run one scenario: sender thread + receiver in main thread
// ─────────────────────────────────────────────────────────────────────────────
static ScenarioResult run_scenario(
    const std::string& name,
    const std::string& desc,
    int port, int count,
    int rate_pps, double loss_pct,
    int recv_buf_bytes)
{
    std::cout << "\n" << BOLD
        << "  ┌─ " << name << " ─\n" << RST
        << "  " << DIM << "  " << desc << "\n" << RST;

    std::atomic<bool>     rx_ready{false}, stop{false};
    std::atomic<uint64_t> sent_count{0};

    // Set up receiver socket BEFORE starting sender so no initial packets drop before bind()
    int fd = make_udp_socket();
    set_reuse(fd);
    set_recv_buf(fd, recv_buf_bytes);
    bind_socket(fd, port);
    int actual_rcvbuf = get_recv_buf(fd);

    struct timeval tv;
    tv.tv_sec  = 3;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // Start sender thread after receiver socket is bound
    std::thread snd([&]() {
        sender_thread(port, count, rate_pps, loss_pct, rx_ready, stop, sent_count);
    });
    rx_ready.store(true);

    GapDetector detector;
    Packet pkt;
    struct sockaddr_in src{};
    socklen_t slen = sizeof(src);

    int64_t t_start        = 0;
    int64_t t_last         = 0;
    int64_t drain_deadline = 0;
    bool    first          = true;
    bool    draining       = false;
    uint64_t received      = 0;

    std::cout << "  " << DIM << "  Running (SO_RCVBUF actual=" << actual_rcvbuf << "B)..." << RST << std::flush;

    while (true) {
        if (draining && now_ns() >= drain_deadline) break;
        ssize_t n = recvfrom(fd, &pkt, sizeof(pkt), 0,
                             (struct sockaddr*)&src, &slen);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }
        if (n != sizeof(Packet)) continue;

        int64_t ts = now_ns();
        if (first) { t_start = ts; first = false; }
        t_last = ts;

        detector.on_packet(pkt.seq_num, ts);
        received++;

        if ((pkt.flags & FLAG_LAST) && !draining) {
            // Drain stragglers for up to 50 ms
            draining       = true;
            drain_deadline = now_ns() + 50'000'000LL;
            tv.tv_sec  = 0;
            tv.tv_usec = 50'000;
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        }
    }

    stop.store(true);
    close(fd);
    snd.join();

    int64_t duration_ns   = (t_last > t_start) ? (t_last - t_start) : 1;
    uint64_t total_sent   = static_cast<uint64_t>(count);
    uint64_t wire_sent    = sent_count.load();
    uint64_t dropped      = total_sent > received ? total_sent - received : 0;
    uint64_t kernel_drops = wire_sent > received ? wire_sent - received : 0;
    double   loss         = total_sent > 0 ? 100.0 * dropped / total_sent : 0.0;
    double   mpps         = static_cast<double>(received) /
                          (static_cast<double>(duration_ns) / 1e9) / 1e6;

    const char* lc = loss == 0.0 ? GRN : (loss < 1.0 ? YLW : RED);
    std::cout << " " << lc << BOLD
              << "loss=" << std::fixed << std::setprecision(3) << loss << "%"
              << RST << "  received=" << received
              << "  wire_sent=" << wire_sent
              << "  kernel_drops=" << kernel_drops
              << "  gaps=" << detector.gaps().size()
              << "  " << std::fixed << std::setprecision(2) << mpps << " Mpps\n";

    return {name, total_sent, received, dropped, loss,
            detector.gaps().size(),
            detector.max_gap_size(), mpps};
}

// ─────────────────────────────────────────────────────────────────────────────
// Comparison table
// ─────────────────────────────────────────────────────────────────────────────
static void print_comparison(const std::vector<ScenarioResult>& results) {
    std::cout << "\n\n" << BOLD << CYN
        << "  ╔══════════════════════════════════════════════════════════════════╗\n"
        << "  ║                    SCENARIO COMPARISON                         ║\n"
        << "  ╚══════════════════════════════════════════════════════════════════╝\n"
        << RST;

    std::cout << BOLD
        << "  " << std::left  << std::setw(28) << "Scenario"
        << "│" << std::right << std::setw(10) << "Sent"
        << "│" << std::right << std::setw(10) << "Received"
        << "│" << std::right << std::setw(10) << "Loss"
        << "│" << std::right << std::setw(8)  << "Gaps"
        << "│" << std::right << std::setw(10) << "Mpps"
        << "\n" << RST;

    std::cout << "  " << std::string(76, '-') << "\n";

    for (const auto& r : results) {
        const char* lc = r.loss_pct == 0.0 ? GRN : (r.loss_pct < 1.0 ? YLW : RED);
        std::ostringstream loss_s;
        loss_s << std::fixed << std::setprecision(3) << r.loss_pct << "%";
        std::ostringstream mpps_s;
        mpps_s << std::fixed << std::setprecision(2) << r.mpps;

        std::cout
            << "  " << std::left  << std::setw(28) << r.name
            << "│" << std::right << std::setw(10) << r.sent
            << "│" << std::right << std::setw(10) << r.received
            << "│" << lc << std::right << std::setw(10) << loss_s.str() << RST
            << "│" << std::right << std::setw(8)  << r.gap_count
            << "│" << std::right << std::setw(10) << mpps_s.str()
            << "\n";
    }
    std::cout << "\n";
}

// ─────────────────────────────────────────────────────────────────────────────
// main
// ─────────────────────────────────────────────────────────────────────────────
int main(int argc, char* argv[]) {
    int count = 200'000;
    if (argc > 1) count = std::stoi(argv[1]);

    std::cout << BOLD << CYN
        << "\n  ╔══════════════════════════════════════════════════════════╗\n"
        << "  ║       UDP Gap Detection Lab — Benchmark Suite           ║\n"
        << "  ╚══════════════════════════════════════════════════════════╝\n"
        << RST
        << "\n  " << DIM << count << " packets per scenario\n\n" << RST;

    std::vector<ScenarioResult> results;
    int base_port = 9910;

    // Scenario 0: clean delivery
    results.push_back(run_scenario(
        "0  Clean delivery",
        "No loss injected. 50K pps. Should be perfect.",
        base_port + 0, count, 50'000, 0.0, 32*1024*1024));

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Scenario 1: unlimited burst
    results.push_back(run_scenario(
        "1  Unlimited burst",
        "Sender floods at max speed. Watch for kernel drops.",
        base_port + 1, count, 0, 0.0, 32*1024*1024));

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Scenario 2: 0.1% injected loss
    results.push_back(run_scenario(
        "2  0.1% loss",
        "Light loss. See gap detector at work.",
        base_port + 2, count, 50'000, 0.1, 32*1024*1024));

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Scenario 3: 1% injected loss
    results.push_back(run_scenario(
        "3  1% loss",
        "Moderate loss. Multiple gaps, varying sizes.",
        base_port + 3, count, 50'000, 1.0, 32*1024*1024));

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Scenario 4: tiny recv buffer — causes kernel drops
    results.push_back(run_scenario(
        "4  Tiny recv buffer",
        "256KB recv buffer at high rate. Kernel drops packets silently.",
        base_port + 4, count, 0, 0.0, 256*1024));

    print_comparison(results);

    std::cout << "  " << DIM
        << "Key insight: kernel drops (Scenario 4) look identical to network\n"
        << "  drops from the receiver's perspective — both show up as gaps.\n"
        << "  Always set SO_RCVBUF large enough for your expected burst rate.\n"
        << RST << "\n";

    return 0;
}
