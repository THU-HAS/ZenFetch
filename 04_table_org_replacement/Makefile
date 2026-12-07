CC           ?= gcc
CFLAGS       ?= -O0 -Wall -Wextra -I../include
EXTRA_CFLAGS ?=
PYTHON       ?= python3
CORE         ?= 8
EXTRA_ARGS   ?=

BUILD_DIR    := build
TARGET       := $(BUILD_DIR)/table_org_test

.PHONY: all run clean distclean

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): table_org_test.c ../include/zenfetch.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) $< -o $@

run: all
	$(PYTHON) run.py -c $(CORE) $(EXTRA_ARGS)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf results
