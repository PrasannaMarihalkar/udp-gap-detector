CXX      := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wpedantic -Werror -Isrc
RFLAGS   := -O3 -march=native -mtune=native -flto
LDFLAGS  := -lpthread

.PHONY: all test clean

all: sender receiver benchmark test_gap_detector

sender: src/sender.cpp src/common.hpp
	@echo "  [CXX] sender"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o sender $(LDFLAGS)

receiver: src/receiver.cpp src/common.hpp src/gap_detector.hpp
	@echo "  [CXX] receiver"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o receiver $(LDFLAGS)

benchmark: src/benchmark.cpp src/common.hpp src/gap_detector.hpp
	@echo "  [CXX] benchmark"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o benchmark $(LDFLAGS)

test_gap_detector: tests/test_gap_detector.cpp src/common.hpp src/gap_detector.hpp
	@echo "  [CXX] test_gap_detector"
	$(CXX) $(CXXFLAGS) -O1 -g -fsanitize=address,undefined $< -o test_gap_detector $(LDFLAGS)

test: test_gap_detector
	./test_gap_detector

clean:
	rm -f sender receiver benchmark test_gap_detector
