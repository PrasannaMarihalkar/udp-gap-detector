#pragma once

#include <cstdint>
#include <vector>
#include <unordered_set>
#include <algorithm>
#include <numeric>
#include <iostream>
#include <iomanip>
#include <string>
#include "common.hpp"

// ─────────────────────────────────────────────────────────────────────────────
// GapDetector — the core of a real feed handler's sequence tracking
//
// A feed handler processing UDP market data does exactly this:
//   1. Receive packet with sequence number N
//   2. Check: is N == expected_next?
//      - Yes: process normally
//      - No (N > expected): packets in between were dropped — record gaps
//      - No (N < expected): out-of-order or duplicate arrival
//   3. Track all gaps for retransmission requests
//   4. Report stats at the end
//
// This class implements exactly that logic.
// ─────────────────────────────────────────────────────────────────────────────
class GapDetector {
public:
    struct Gap {
        uint64_t start;  // first missing sequence number
        uint64_t end;    // last missing sequence number (inclusive)
        int64_t  detected_at_ns; // when we noticed the gap

        uint64_t size() const { return end - start + 1; }
    };

    GapDetector() = default;

    // ── Called for every received packet ─────────────────────────────────────
    void on_packet(uint64_t seq, int64_t recv_ts) {
        total_received_++;

        // ── Duplicate detection ───────────────────────────────────────────────
        if (seen_.count(seq)) {
            duplicates_++;
            return;
        }
        seen_.insert(seq);

        // ── First packet ever ─────────────────────────────────────────────────
        if (!initialized_) {
            expected_next_ = seq + 1;
            max_seq_       = seq;
            initialized_   = true;
            recv_times_.push_back(recv_ts);
            if (last_recv_ts_ > 0)
                inter_arrival_ns_.push_back(recv_ts - last_recv_ts_);
            last_recv_ts_ = recv_ts;
            return;
        }

        // ── Out-of-order arrival ──────────────────────────────────────────────
        // Packet arrived with seq < expected — it's a late arrival.
        // Could be a fill for a previously recorded gap.
        if (seq < expected_next_) {
            out_of_order_++;
            // Check if it fills a known gap
            for (auto it = gaps_.begin(); it != gaps_.end(); ) {
                if (seq >= it->start && seq <= it->end) {
                    // Filled part of a gap
                    late_fills_++;
                    if (total_dropped_ > 0) total_dropped_--;
                    if (it->start == it->end) {
                        it = gaps_.erase(it);  // gap fully filled
                    } else if (seq == it->start) {
                        it->start++;
                        ++it;
                    } else if (seq == it->end) {
                        it->end--;
                        ++it;
                    } else {
                        // Split the gap
                        Gap right{seq + 1, it->end, it->detected_at_ns};
                        it->end = seq - 1;
                        gaps_.insert(it + 1, right);
                        ++it;
                    }
                    break;
                } else {
                    ++it;
                }
            }
            return;
        }

        // ── Gap detected ──────────────────────────────────────────────────────
        // seq > expected_next_ means packets [expected_next_, seq-1] are missing
        if (seq > expected_next_) {
            Gap g;
            g.start           = expected_next_;
            g.end             = seq - 1;
            g.detected_at_ns  = recv_ts;
            gaps_.push_back(g);
            total_dropped_    += g.size();
            max_gap_size_      = std::max(max_gap_size_, g.size());
        }

        // ── Update state ──────────────────────────────────────────────────────
        expected_next_ = seq + 1;
        max_seq_       = std::max(max_seq_, seq);

        // ── Inter-arrival timing ──────────────────────────────────────────────
        if (last_recv_ts_ > 0 && recv_ts > last_recv_ts_)
            inter_arrival_ns_.push_back(recv_ts - last_recv_ts_);
        last_recv_ts_ = recv_ts;
        recv_times_.push_back(recv_ts);
    }

    // ── Accessors ─────────────────────────────────────────────────────────────
    uint64_t total_received()  const { return total_received_; }
    uint64_t total_dropped()   const { return total_dropped_;  }
    uint64_t duplicates()      const { return duplicates_;     }
    uint64_t out_of_order()    const { return out_of_order_;   }
    uint64_t late_fills()      const { return late_fills_;     }
    uint64_t max_gap_size()    const { return max_gap_size_;   }
    const std::vector<Gap>& gaps() const { return gaps_;       }

    double loss_rate(uint64_t total_sent) const {
        if (total_sent == 0) return 0.0;
        return 100.0 * total_dropped_ / total_sent;
    }

    // ── Inter-arrival percentiles ─────────────────────────────────────────────
    int64_t inter_arrival_percentile(double p) {
        if (inter_arrival_ns_.empty()) return 0;
        std::sort(inter_arrival_ns_.begin(), inter_arrival_ns_.end());
        size_t idx = static_cast<size_t>(p / 100.0 * inter_arrival_ns_.size());
        idx = std::min(idx, inter_arrival_ns_.size() - 1);
        return inter_arrival_ns_[idx];
    }

    double throughput_mpps(int64_t duration_ns) const {
        if (duration_ns <= 0) return 0;
        return static_cast<double>(total_received_) /
               (static_cast<double>(duration_ns) / 1e9) / 1e6;
    }

    // ─────────────────────────────────────────────────────────────────────────
    // Print full loss report
    // ─────────────────────────────────────────────────────────────────────────
    void print_report(uint64_t total_sent, int64_t duration_ns) const {
        double loss_pct = total_sent > 0
            ? 100.0 * total_dropped_ / total_sent : 0.0;

        const char* loss_color = GRN;
        if (loss_pct > 0.01) loss_color = YLW;
        if (loss_pct > 1.0)  loss_color = RED;

        std::cout << "\n" << BOLD << CYN
            << "  ╔══════════════════════════════════════════════════╗\n"
            << "  ║           UDP Gap Detection Report               ║\n"
            << "  ╚══════════════════════════════════════════════════╝\n"
            << RST;

        auto row = [](const std::string& label, const std::string& val,
                      const char* color = WHT) {
            std::cout << "  " << DIM << std::left << std::setw(26) << label
                      << RST << " │ " << color << BOLD
                      << std::right << std::setw(16) << val
                      << RST << "\n";
        };

        std::cout << "\n";
        row("Packets sent",     std::to_string(total_sent));
        row("Packets received", std::to_string(total_received_));
        row("Packets dropped",  std::to_string(total_dropped_),  loss_color);
        row("Loss rate",
            [&]{ std::ostringstream s;
                 s << std::fixed << std::setprecision(4) << loss_pct << "%";
                 return s.str(); }(),
            loss_color);
        row("Duplicates",       std::to_string(duplicates_));
        row("Out-of-order",     std::to_string(out_of_order_));
        row("Late fills",       std::to_string(late_fills_));
        row("Unique gaps",      std::to_string(gaps_.size()));
        row("Largest gap",      std::to_string(max_gap_size_) + " packets");

        // Throughput
        if (duration_ns > 0) {
            double mpps = static_cast<double>(total_received_) /
                          (static_cast<double>(duration_ns) / 1e9) / 1e6;
            std::ostringstream s;
            s << std::fixed << std::setprecision(3) << mpps << " Mpps";
            row("Throughput", s.str(), GRN);
        }

        std::cout << "\n";

        // ── Gap list (show first 10) ──────────────────────────────────────────
        if (!gaps_.empty()) {
            std::cout << "  " << BOLD << YLW << "  Gaps (first 10):\n" << RST;
            size_t show = std::min(gaps_.size(), size_t(10));
            for (size_t i = 0; i < show; ++i) {
                const auto& g = gaps_[i];
                std::cout << DIM << "    [" << i+1 << "] "
                          << "seq " << g.start << " – " << g.end
                          << " (" << g.size() << " missing)\n" << RST;
            }
            if (gaps_.size() > 10)
                std::cout << DIM << "    ... and " << gaps_.size() - 10
                          << " more gaps\n" << RST;
        } else {
            std::cout << "  " << GRN << BOLD
                      << "  No gaps detected — perfect delivery!\n" << RST;
        }

        // ── Loss verdict ──────────────────────────────────────────────────────
        std::cout << "\n  ";
        if (loss_pct == 0.0) {
            std::cout << GRN << BOLD << "✓ PERFECT — zero packet loss\n" << RST;
        } else if (loss_pct < 0.01) {
            std::cout << GRN << "✓ EXCELLENT — loss < 0.01%\n" << RST;
        } else if (loss_pct < 0.1) {
            std::cout << YLW << "~ ACCEPTABLE — loss < 0.1%\n" << RST;
        } else if (loss_pct < 1.0) {
            std::cout << YLW << "! WARNING — loss > 0.1%, check buffers\n" << RST;
        } else {
            std::cout << RED << BOLD
                      << "✗ CRITICAL — loss > 1%, increase SO_RCVBUF or "
                      << "slow sender rate\n" << RST;
        }
        std::cout << "\n";
    }

    // ── Gap histogram — shows distribution of gap sizes ───────────────────────
    void print_gap_histogram() const {
        if (gaps_.empty()) return;

        struct Bin { uint64_t lo; uint64_t hi; std::string label; };
        std::vector<Bin> bins = {
            {1,   1,    "1 pkt      "},
            {2,   5,    "2-5 pkts   "},
            {6,   10,   "6-10 pkts  "},
            {11,  50,   "11-50 pkts "},
            {51,  100,  "51-100 pkts"},
            {101, UINT64_MAX, "> 100 pkts "},
        };

        std::vector<size_t> counts(bins.size(), 0);
        for (const auto& g : gaps_) {
            for (size_t i = 0; i < bins.size(); ++i) {
                if (g.size() >= bins[i].lo && g.size() <= bins[i].hi) {
                    counts[i]++;
                    break;
                }
            }
        }

        size_t max_c = *std::max_element(counts.begin(), counts.end());
        size_t W = 35;

        std::cout << "\n  " << BOLD << CYN << "  Gap Size Distribution\n" << RST;
        for (size_t i = 0; i < bins.size(); ++i) {
            size_t bar = max_c > 0 ? counts[i] * W / max_c : 0;
            std::cout << "  " << DIM << bins[i].label << RST << " │"
                      << YLW;
            for (size_t b = 0; b < bar; ++b) std::cout << "█";
            for (size_t b = bar; b < W; ++b) std::cout << " ";
            std::cout << RST << "│ " << DIM << counts[i] << "\n" << RST;
        }
    }

private:
    uint64_t total_received_ = 0;
    uint64_t total_dropped_  = 0;
    uint64_t duplicates_     = 0;
    uint64_t out_of_order_   = 0;
    uint64_t late_fills_     = 0;
    uint64_t max_gap_size_   = 0;
    uint64_t expected_next_  = 0;
    uint64_t max_seq_        = 0;
    bool     initialized_    = false;
    int64_t  last_recv_ts_   = 0;

    std::vector<Gap>        gaps_;
    std::unordered_set<uint64_t> seen_;       // for duplicate detection
    std::vector<int64_t>    inter_arrival_ns_;
    std::vector<int64_t>    recv_times_;
};
