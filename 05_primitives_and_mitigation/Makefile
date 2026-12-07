CC           ?= gcc
CFLAGS       ?= -O0 -Wall -Wextra -I../include
EXTRA_CFLAGS ?=
PYTHON       ?= python3
CORE         ?= 8
EXTRA_ARGS   ?=

BUILD_DIR    := build
TARGETS      := $(BUILD_DIR)/pagesweep $(BUILD_DIR)/state_probe_sanitizer

.PHONY: all run clean distclean

all: $(TARGETS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/pagesweep: pagesweep.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@

$(BUILD_DIR)/state_probe_sanitizer: state_probe_sanitizer.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@

run: all
	$(PYTHON) run.py -c $(CORE) $(EXTRA_ARGS)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf results
