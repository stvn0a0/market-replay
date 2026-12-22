CXX ?= c++
BUILD ?= build
CXXFLAGS ?= -O3 -DNDEBUG
COMMON = -std=c++20 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Isrc -pthread
HEADERS = src/capture.hpp src/feed.hpp src/replay.hpp
SOURCES = src/capture.cpp src/feed.cpp
PROGRAM = $(BUILD)/replay
TESTS = $(BUILD)/unit

.PHONY: all test demo benchmark sanitize
all: $(PROGRAM)

$(BUILD):
	mkdir -p "$@"

$(PROGRAM): src/main.cpp $(SOURCES) $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) src/main.cpp $(SOURCES) $(LDFLAGS) -o "$@"

$(TESTS): tests/unit.cpp $(SOURCES) $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) tests/unit.cpp $(SOURCES) $(LDFLAGS) -o "$@"

test: $(PROGRAM) $(TESTS)
	$(TESTS)
	sh tests/cli.sh $(PROGRAM)

demo: $(PROGRAM)
	$(PROGRAM) run --input examples/quotes.csv --mode paced --speed 1 --sample-every 1

benchmark: $(PROGRAM)
	python3 bench/run.py $(PROGRAM)

sanitize:
	$(MAKE) BUILD=build-san CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test
