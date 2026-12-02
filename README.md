# UDP Gap Detector

A UDP packet sender and receiver that detects sequence gaps, out-of-order delivery, and duplicates — with a full statistical report.

Built to understand exactly what happens when packets are dropped at the network layer versus the kernel buffer layer, and why those two failure modes look identical from the receiver's perspective.

---

## Real Benchmark Results (WSL2 Ubuntu, Linux 6.x, loopback)

| Scenario | Sent | Received | Loss | Gaps | Throughput |
| :--- | :--- | :--- | :--- | :--- | :--- |
| Clean delivery | 100000 | 100000 | 0.000% | 0 | 0.05 Mpps |
| Unlimited burst | 100000 | 94116 | 5.884% | 14 | 0.35 Mpps |
| 0.1% injected loss | 100000 | 99905 | 0.095% | 95 | 0.05 Mpps |
| 1% injected loss | 100000 | 99036 | 0.964% | 948 | 0.05 Mpps |
| Tiny recv buffer | 100000 | 99765 | 0.235% | 1 | 0.34 Mpps |

> **Scenario 1 & 4 demonstrate kernel-side drops (`SO_RCVBUF`).** On Linux, `setsockopt(SO_RCVBUF)` is clamped to `2 * net.core.rmem_max` (425,984 bytes in this WSL2 kernel), so unlimited burst or undersized receive buffers cause silent kernel packet drops that look identical to network drops from user space. Raw run output: [`benchmark_output.txt`](./benchmark_output.txt).

---

## What This Implements

**Gap detection** — tracks every sequence number, records gaps when packets arrive out of order, detects duplicates, and tracks late-arriving fills.

**Two types of loss** — injected loss (sender skips a packet, simulating network drop) versus kernel-side loss (recv buffer too small, OS drops before your code sees it). Both look identical to the receiver — both show up as sequence gaps.

**Inter-arrival timing** — measures jitter between consecutive packets, reported at P50/P99/P99.9.

**Rate limiting** — sender uses busy-wait for precise packet pacing, not `sleep()`. Sleep has millisecond-level jitter. Busy-wait is nanosecond-accurate.

---

## The SO_RCVBUF Lesson

```cpp
// This silently drops packets under burst load
// The kernel fills the 4KB default buffer and starts discarding
int fd = socket(AF_INET, SOCK_DGRAM, 0);
bind(fd, ...);
recvfrom(fd, ...);  // missing packets, no error

// This handles burst correctly
int buf = 32 * 1024 * 1024;  // 32MB
setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
// set this BEFORE bind, BEFORE any data arrives
```

At 100K pps of 64-byte packets the incoming rate is 6.4 MB/s. A 32MB buffer gives 5 seconds of headroom if your processing thread stalls. Size it for your worst-case burst, not your average rate.

---

## The Gap Detection Logic

```
Receive packet with seq=N

Is N == expected_next?
  YES → normal, increment expected_next
  NO, N > expected_next → gap detected
      record gap [expected_next, N-1]
      update expected_next = N+1
  NO, N < expected_next → late arrival or duplicate
      check if it fills a recorded gap
      if yes → mark as late fill
      if no  → duplicate, discard
```

This is exactly the sequence tracking logic inside a market data feed handler. Real feed handlers run this loop at millions of packets per second and trigger retransmission requests on any gap.

---

## Project Structure

```
udp-gap-detector/
├── src/
│   ├── common.hpp        ← Packet struct, socket helpers, timestamps
│   ├── gap_detector.hpp  ← Core sequence tracking and gap detection engine
│   ├── sender.cpp        ← UDP sender with rate control and loss injection
│   ├── receiver.cpp      ← UDP receiver with full gap report
│   └── benchmark.cpp     ← Self-contained: 5 scenarios, comparison table
└── Makefile
```

---

## Build

```bash
git clone https://github.com/PrasannaMarihalkar/udp-gap-detector
cd udp-gap-detector
make
```

---

## Run

### Self-contained benchmark

```bash
./benchmark 100000
```

Runs all 5 scenarios automatically. Prints comparison table at the end.

### Two terminals

```bash
# Terminal 1 — start receiver first
./receiver --port 9900

# Terminal 2 — send packets
./sender --host 127.0.0.1 --port 9900 --count 500000 --rate 100000

# With injected loss
./sender --host 127.0.0.1 --port 9900 --count 500000 --rate 100000 --loss 1.0
```

### Simulate network loss with tc netem

```bash
# Add 1% random packet loss to loopback
sudo tc qdisc add dev lo root netem loss 1%

./sender --host 127.0.0.1 --port 9900 --count 200000 --rate 50000

# Remove
sudo tc qdisc del dev lo root
```

---

## Sender Options

```
--host H       Destination IP (default: 127.0.0.1)
--port N       Destination port (default: 9900)
--count N      Number of packets to send (default: 1000000)
--rate N       Packets per second, 0 = unlimited (default: 100000)
--loss N       Percent of packets to drop artificially (default: 0.0)
--burst        Send at maximum speed, ignore rate limit
--verbose      Print per-packet debug info
```

## Receiver Options

```
--port N       Port to listen on (default: 9900)
--timeout N    Stop after N seconds of silence (default: 5)
--verbose      Print per-packet debug info
```

---

## How Sequence Tracking Works

Every packet has a `seq_num` starting at 0. The receiver maintains `expected_next`. On each packet:

- `seq == expected_next` → clean delivery, advance expected
- `seq > expected_next` → gap: packets `[expected_next, seq-1]` are missing
- `seq < expected_next` → late arrival, check if it fills a known gap

Gaps are stored as `{start, end, detected_at}` structs. The gap histogram shows how many gaps were size 1 packet, 2–5 packets, and so on — useful for distinguishing random single-packet drops from burst drops caused by buffer overflow.

---

*Part of a series on networking concepts implemented from scratch.*

Previous: [tcp-latency-lab](https://github.com/PrasannaMarihalkar/tcp-latency-lab) — TCP echo server and socket benchmarking
