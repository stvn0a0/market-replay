CXX ?= c++
BUILD ?= build
CXXFLAGS ?= -O3 -DNDEBUG
COMMON = -std=c++20 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Isrc -pthread
HEADERS = $(wildcard src/*.hpp tests/*.hpp)
SOURCES = src/book_text.cpp src/capture.cpp src/feed.cpp src/fills.cpp src/itch.cpp src/itch_generate.cpp
OBJECTS = $(SOURCES:src/%.cpp=$(BUILD)/%.o)
PROGRAM = $(BUILD)/replay
TESTS = $(BUILD)/unit $(BUILD)/book $(BUILD)/fills

.PHONY: all test demo benchmark benchmark-book sanitize run-unit run-book run-fills run-cli
all: $(PROGRAM)

$(BUILD):
	mkdir -p "$@"

# Each source is compiled once, and the program and the tests link the same objects.
$(BUILD)/%.o: src/%.cpp $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) -c $< -o "$@"

$(BUILD)/test-%.o: tests/%.cpp $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) -c $< -o "$@"

$(PROGRAM): $(BUILD)/main.o $(OBJECTS)
	$(CXX) $(COMMON) $(CXXFLAGS) $^ $(LDFLAGS) -o "$@"

$(TESTS): $(BUILD)/%: $(BUILD)/test-%.o $(OBJECTS)
	$(CXX) $(COMMON) $(CXXFLAGS) $^ $(LDFLAGS) -o "$@"

# One target per test, so that make -j runs them side by side. The slowest goes first.
test: run-book run-unit run-fills run-cli

run-unit run-book run-fills: run-%: $(BUILD)/%
	$<

run-cli: $(PROGRAM)
	sh tests/cli.sh $(PROGRAM)

demo: $(PROGRAM)
	$(PROGRAM) run --input examples/quotes.csv --mode paced --speed 1 --sample-every 1

benchmark: $(PROGRAM)
	python3 bench/run.py $(PROGRAM)

benchmark-book: $(PROGRAM)
	python3 bench/book.py $(PROGRAM)

sanitize:
	$(MAKE) BUILD=build-san CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test
