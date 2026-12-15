# Network System Monitor — Phase 2
#
# Builds the three programs:
#   build/lw-collectd  - samples CPU/memory/disk/TCP and writes health.txt atomically
#   build/lw-client    - TCP server that answers PROBE/ECHO/BULK with sealed replies
#   build/lw-center    - threaded multi-client prober, table renderer, speed test
#
# Requires libsodium-dev (crypto_box_seal) and pthreads.
# using standard -std gnu11 to make it compile like gcc 2011 compiler to avoid issues with different gcc compiler versions

CC        := gcc
CFLAGS    ?= -g
CFLAGS    += -std=gnu11 -Wall -Wextra

LDLIBS    ?= -lsodium -lpthread

BUILD_DIR ?= build
PYTHON    ?= python3

CENTER    := $(BUILD_DIR)/lw-center
CLIENT    := $(BUILD_DIR)/lw-client
COLLECTD  := $(BUILD_DIR)/lw-collectd
BINARIES  := $(CENTER) $(CLIENT) $(COLLECTD)

CENTER_SRC := lw-center.c protocol.c crypto.c table.c
CLIENT_SRC := lw-client.c protocol.c crypto.c
CENTER_HDR := protocol.h crypto.h table.h keys.h
CLIENT_HDR := protocol.h crypto.h keys.h

.PHONY: all test check clean distclean pdf help keys

all: $(BINARIES)

$(BUILD_DIR):
	@mkdir -p $@

# Demo-only keys are committed, but this regenerates them if they are missing.
keys: keys.h

keys.h: keygen.sh
	./keygen.sh

$(CENTER): $(CENTER_SRC) $(CENTER_HDR) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(CENTER_SRC) $(LDLIBS)

$(CLIENT): $(CLIENT_SRC) $(CLIENT_HDR) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(CLIENT_SRC) $(LDLIBS)

$(COLLECTD): lw-collectd.c health.c health.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ lw-collectd.c health.c

test: all
	$(PYTHON) test.py

check: test

clean:
	rm -rf $(BUILD_DIR)
	rm -rf __pycache__ tests/__pycache__
	rm -f *.o center_pk.bin center_sk.bin

distclean: clean

# PDF versions of the guides. Needs python-docx, python-markdown,
# beautifulsoup4 and LibreOffice (soffice). The intermediate DOCX files are
# temporary; only the PDFs are kept.
PDF_OUT := pdf
PDF_TOOL := tools/md_to_pdf.py

pdf: $(PDF_OUT)/STUDY-GUIDE.pdf $(PDF_OUT)/UNIVERSITY-SETUP.pdf $(PDF_OUT)/Network-System-Monitor-Complete-Guide.pdf

$(PDF_OUT)/STUDY-GUIDE.pdf: STUDY-GUIDE.md $(PDF_TOOL)
	@mkdir -p $(PDF_OUT)
	$(PYTHON) $(PDF_TOOL) STUDY-GUIDE.md -o $@ \
		--title "Network System Monitor — Study Guide" --short-title "Study Guide"

$(PDF_OUT)/UNIVERSITY-SETUP.pdf: UNIVERSITY-SETUP.md $(PDF_TOOL)
	@mkdir -p $(PDF_OUT)
	$(PYTHON) $(PDF_TOOL) UNIVERSITY-SETUP.md -o $@ \
		--title "Network System Monitor — University Setup" --short-title "University Setup"

$(PDF_OUT)/Network-System-Monitor-Complete-Guide.pdf: STUDY-GUIDE.md UNIVERSITY-SETUP.md $(PDF_TOOL)
	@mkdir -p $(PDF_OUT)
	$(PYTHON) $(PDF_TOOL) STUDY-GUIDE.md UNIVERSITY-SETUP.md -o $@ \
		--title "Network System Monitor" \
		--subtitle "Complete Guide — Study Notes and University-Network Playbook" \
		--short-title "Complete Guide" --cover

help:
	@echo "Targets:"
	@echo "  all       build lw-center, lw-client and lw-collectd into $(BUILD_DIR)/ (default)"
	@echo "  keys      (re)generate keys.h and the demo key files with ./keygen.sh"
	@echo "  test      build then run the Python test suite"
	@echo "  check     alias for test"
	@echo "  clean     remove $(BUILD_DIR)/, key intermediates and Python caches"
	@echo "  pdf       regenerate the guides in $(PDF_OUT)/ (needs LibreOffice)"
	@echo
	@echo "Overridable variables: CC, CFLAGS, LDLIBS, BUILD_DIR, PYTHON"
