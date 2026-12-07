CC           ?= gcc
CFLAGS       ?= -O0 -Wall -Wextra -pthread -I../include
EXTRA_CFLAGS ?=
PYTHON       ?= python3
CORE         ?= 8
EXTRA_ARGS   ?=

BUILD_DIR    := build
TARGETS      := $(BUILD_DIR)/va_vs_pa $(BUILD_DIR)/hash_recovery

.PHONY: all run run-sudo run-nosudo clean distclean

all: $(TARGETS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/va_vs_pa: va_vs_pa.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@ -lpthread

$(BUILD_DIR)/hash_recovery: hash_recovery.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@

run: all
	$(PYTHON) run.py -c $(CORE) $(EXTRA_ARGS)

run-sudo: all
	sudo -E $(PYTHON) run.py -c $(CORE) $(EXTRA_ARGS)

run-nosudo: all
	$(PYTHON) run.py -c $(CORE) --no-sudo $(EXTRA_ARGS)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf results
