# Network System Monitor
#
# Builds the three programs:
#   build/lw-collectd  - samples CPU/memory/disk/TCP and writes health.txt atomically
#   build/lw-client    - TCP server that answers PROBE frames with REPLY + health.txt
#   build/lw-center    - TCP client that probes lw-client on a timer and prints RTTs
# using standard -std gnu11 to make it compile like gcc 2011 compiler to avoid issues with different gcc compiler versions

CC        := gcc
CFLAGS    ?= -g
CFLAGS    += -std=gnu11

BUILD_DIR ?= build
PYTHON    ?= python3

CENTER    := $(BUILD_DIR)/lw-center
CLIENT    := $(BUILD_DIR)/lw-client
COLLECTD  := $(BUILD_DIR)/lw-collectd
BINARIES  := $(CENTER) $(CLIENT) $(COLLECTD)

.PHONY: all test check clean distclean help

all: $(BINARIES)

$(BUILD_DIR):
	@mkdir -p $@

$(CENTER): lw-center.c protocol.c protocol.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ lw-center.c protocol.c

$(CLIENT): lw-client.c protocol.c protocol.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ lw-client.c protocol.c

$(COLLECTD): lw-collectd.c health.c health.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ lw-collectd.c health.c

test: all
	$(PYTHON) test.py

check: test

clean:
	rm -rf $(BUILD_DIR)
	rm -rf __pycache__ tests/__pycache__

distclean: clean

help:
	@echo "Targets:"
	@echo "  all       build lw-center, lw-client and lw-collectd into $(BUILD_DIR)/ (default)"
	@echo "  test      build then run the Python test suite"
	@echo "  check     alias for test"
	@echo "  clean     remove $(BUILD_DIR)/ and Python caches"
	@echo
	@echo "Overridable variables: CC, CFLAGS, BUILD_DIR, PYTHON"
