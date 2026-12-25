CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Isrc -DVIRTUAL_AUX_HOST_TEST=1
LDFLAGS ?= $(shell pkg-config --libs opus) -lpthread

SRCS = src/config.cpp src/net_w5500.cpp src/opus_rtp_tx.cpp src/web_setup.cpp tests/test_sender_protocol.cpp
BIN = build/test_sender_protocol

.PHONY: all test clean

all: test

$(BIN): $(SRCS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS) $(LDFLAGS)

test: $(BIN)
	./$(BIN)

clean:
	rm -rf build
