CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude
DEPFLAGS := -MMD -MP
TARGET := os_project2
SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

build:
	mkdir -p build

test: all
	$(CXX) $(CXXFLAGS) tests/test_protocol.cpp build/protocol.o -o build/test_protocol
	timeout 10s ./build/test_protocol
	timeout 60s python3 tests/run_tests.py

clean:
	rm -rf build $(TARGET)

# Automatically rebuild files when their included headers change.
-include $(OBJECTS:.o=.d)
