CXX := g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -pthread -I/usr/include/postgresql
LDFLAGS := -lpq -pthread

SERVER_BIN := lsm-compaction-lab
TEST_BIN := lsm-tests

.PHONY: all build test run clean

all: build

build:
	$(CXX) $(CXXFLAGS) src/main.cpp src/lsm_engine.cpp src/store.cpp -o $(SERVER_BIN) $(LDFLAGS)

test:
	$(CXX) $(CXXFLAGS) tests/test_lsm.cpp src/lsm_engine.cpp -o $(TEST_BIN) -pthread
	./$(TEST_BIN)

run: build
	./$(SERVER_BIN)

clean:
	rm -f $(SERVER_BIN) $(TEST_BIN)
