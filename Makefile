CXX ?= c++
BUILD ?= build
CXXFLAGS ?= -O3 -DNDEBUG
COMMON = -std=c++20 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Isrc -pthread
HEADERS = $(wildcard src/*.hpp tests/*.hpp)
SOURCES = src/book_text.cpp src/capture.cpp src/feed.cpp src/fills.cpp src/itch.cpp src/itch_generate.cpp
PROGRAM = $(BUILD)/replay
TESTS = $(BUILD)/unit $(BUILD)/book $(BUILD)/fills

.PHONY: all test demo benchmark benchmark-book sanitize
all: $(PROGRAM)

$(BUILD):
	mkdir -p "$@"

$(PROGRAM): src/main.cpp $(SOURCES) $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) src/main.cpp $(SOURCES) $(LDFLAGS) -o "$@"

$(TESTS): $(BUILD)/%: tests/%.cpp $(SOURCES) $(HEADERS) Makefile | $(BUILD)
	$(CXX) $(CPPFLAGS) $(COMMON) $(CXXFLAGS) $< $(SOURCES) $(LDFLAGS) -o "$@"

test: $(PROGRAM) $(TESTS)
	$(BUILD)/unit
	$(BUILD)/book
	$(BUILD)/fills
	sh tests/cli.sh $(PROGRAM)

demo: $(PROGRAM)
	$(PROGRAM) run --input examples/quotes.csv --mode paced --speed 1 --sample-every 1

benchmark: $(PROGRAM)
	python3 bench/run.py $(PROGRAM)

benchmark-book: $(PROGRAM)
	python3 bench/book.py $(PROGRAM)

sanitize:
	$(MAKE) BUILD=build-san CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" test
