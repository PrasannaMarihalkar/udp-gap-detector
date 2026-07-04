CXX      := g++
CXXFLAGS := -std=c++17 -Wall -Wextra -Wpedantic -Isrc
RFLAGS   := -O3 -march=native -mtune=native -flto
LDFLAGS  := -lpthread

.PHONY: all clean

all: sender receiver benchmark

sender: src/sender.cpp src/common.hpp
	@echo "  [CXX] sender"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o sender $(LDFLAGS)

receiver: src/receiver.cpp src/common.hpp src/gap_detector.hpp
	@echo "  [CXX] receiver"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o receiver $(LDFLAGS)

benchmark: src/benchmark.cpp src/common.hpp src/gap_detector.hpp
	@echo "  [CXX] benchmark"
	$(CXX) $(CXXFLAGS) $(RFLAGS) $< -o benchmark $(LDFLAGS)

clean:
	rm -f sender receiver benchmark
