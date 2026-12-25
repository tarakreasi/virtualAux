CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Isrc -DVIRTUAL_AUX_HOST_TEST=1
LDFLAGS ?= $(shell pkg-config --libs opus) -lpthread

SRCS = src/config.cpp src/control_http.cpp src/jitter_opus_rx.cpp src/net_w5500.cpp tests/test_receiver_protocol.cpp
BIN = build/test_receiver_protocol

.PHONY: all test clean

all: test

$(BIN): $(SRCS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS) $(LDFLAGS)

test: $(BIN)
	./$(BIN)

clean:
	rm -rf build
