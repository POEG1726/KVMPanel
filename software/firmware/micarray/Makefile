# SPDX-License-Identifier: GPL-2.0-only
# Host build and tests. The HiFi4 firmware compiles the same sources.
O ?= ../../../build/micarray
CC ?= gcc
CFLAGS ?= -O2 -g
WARN = -std=c11 -Wall -Wextra -Werror -Wshadow -Wno-unused-function
DEFS = -DMICARRAY_FLOAT=1 -DMICARRAY_TEST -D_DEFAULT_SOURCE
INC = -Iinclude -Isrc -Itest

SRC = $(wildcard src/*.c)
TESTS = $(patsubst test/test_%.c,$(O)/test_%,$(wildcard test/test_*.c))
TOOLS = $(filter-out test/test_%.c test/render.c,$(wildcard test/*.c))

.PHONY: test render clean
test: $(TESTS)
	@set -e; for t in $(TESTS); do echo "== $$t"; $$t; done

$(O)/test_%: test/test_%.c $(SRC) $(TOOLS) $(wildcard include/*.h src/*.h test/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) $< $(SRC) $(TOOLS) -o $@ -lm

# Listening files: build/micarray/out_{raw,s0,s40,auto}.wav
render: $(O)/render
	$(O)/render

$(O)/render: test/render.c $(SRC) $(TOOLS) $(wildcard include/*.h src/*.h test/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) $< $(SRC) $(TOOLS) -o $@ -lm

$(O):
	mkdir -p $@

clean:
	rm -rf $(O)
