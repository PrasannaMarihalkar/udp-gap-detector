#include "gap_detector.hpp"
#include <cstdio>
#include <cstdlib>

#define CHECK(cond) do {                                                     \
    if (!(cond)) {                                                           \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1);                                                        \
    }                                                                        \
} while (0)

static void test_in_order_and_gap() {
    GapDetector d;
    d.on_packet(0, 100);
    d.on_packet(1, 200);
    d.on_packet(5, 500); // gap [2, 4] -> 3 packets

    CHECK(d.total_received() == 3);
    CHECK(d.total_dropped() == 3);
    CHECK(d.gaps().size() == 1);
    CHECK(d.gaps()[0].start == 2 && d.gaps()[0].end == 4);
    CHECK(d.max_gap_size() == 3);
    std::printf("[PASS] test_in_order_and_gap\n");
}

static void test_late_fill_decrements_dropped() {
    GapDetector d;
    d.on_packet(0, 100);
    d.on_packet(4, 400); // gap [1, 3] -> 3 dropped
    CHECK(d.total_dropped() == 3);

    // Late arrival for seq 2 splits gap into [1,1] and [3,3]
    d.on_packet(2, 450);
    CHECK(d.late_fills() == 1);
    CHECK(d.total_dropped() == 2);
    CHECK(d.gaps().size() == 2);

    // Fill remaining gaps
    d.on_packet(1, 460);
    d.on_packet(3, 470);
    CHECK(d.late_fills() == 3);
    CHECK(d.total_dropped() == 0);
    CHECK(d.gaps().empty());
    std::printf("[PASS] test_late_fill_decrements_dropped\n");
}

int main() {
    test_in_order_and_gap();
    test_late_fill_decrements_dropped();
    std::printf("All udp-gap-detector unit tests passed.\n");
    return 0;
}
