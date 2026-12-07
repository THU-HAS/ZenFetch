CC           ?= gcc
CFLAGS       ?= -O2 -Wall -Wextra -pthread -I../include
EXTRA_CFLAGS ?=
PYTHON       ?= python3
CORE         ?=
EXTRA_ARGS   ?=

CORE_FLAG    := $(if $(CORE),-c $(CORE),)
BUILD_DIR    := build
TARGET       := $(BUILD_DIR)/cache_smt_test

.PHONY: all run clean distclean

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): cache_smt_test.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@ -lpthread

run: all
	$(PYTHON) run.py $(CORE_FLAG) $(EXTRA_ARGS)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf results
