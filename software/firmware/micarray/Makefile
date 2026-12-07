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
TOOLS = $(filter-out test/test_%.c test/render.c test/vectors.c test/replay.c,$(wildcard test/*.c))

.PHONY: test render vectors replay clean
test: $(TESTS)
	@set -e; for t in $(TESTS); do echo "== $$t"; $$t; done

$(O)/test_%: test/test_%.c $(SRC) $(TOOLS) $(wildcard include/*.h src/*.h test/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) $< $(SRC) $(TOOLS) -o $@ -lm

# Listening files: build/micarray/out_{raw,s0,s40,auto}.wav
render: $(O)/render
	$(O)/render

$(O)/render: test/render.c $(SRC) $(TOOLS) $(wildcard include/*.h src/*.h test/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) $< $(SRC) $(TOOLS) -o $@ -lm

# Replay vectors for the HiFi4 simulator: make vectors, then hifi4/xcc.sh replay 1.
vectors: $(O)/gen_vectors
	mkdir -p $(O)/vectors
	$(O)/gen_vectors $(O)/vectors

$(O)/gen_vectors: test/vectors.c $(SRC) test/sim.c test/wav.c $(wildcard include/*.h src/*.h test/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) test/vectors.c $(SRC) test/sim.c test/wav.c -o $@ -lm

# Self-check: the same objects on the host must replay the vectors bit-exactly.
replay: $(O)/replay
	$(O)/replay $(O)/vectors

$(O)/replay: test/replay.c $(SRC) $(wildcard include/*.h src/*.h) | $(O)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(INC) $< $(SRC) -o $@ -lm

$(O):
	mkdir -p $@

clean:
	rm -rf $(O)
