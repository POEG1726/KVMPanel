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

.PHONY: test render vectors replay neural clean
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

# GTCRN post-filter (MICARRAY_GTCRN=1): the post-filter tests and the
# listening files with GTCRN selected, in $(O)/nn. NN_GAIN overrides the
# network input gain.
GTCRN = ../gtcrn
NN_SRC = $(GTCRN)/gtcrn.c $(GTCRN)/gtcrn_dns3.c
NN_DEFS = -DMICARRAY_GTCRN=1 -DTEST_POSTFILTER=MICARRAY_POSTFILTER_GTCRN -I$(GTCRN) \
	-DRENDER_DIR='"$(O)/nn"' $(if $(NN_GAIN),-DNN_IN_GAIN=$(NN_GAIN).0f)

neural: $(O)/nn/test_postfilter $(O)/nn/render
	$(O)/nn/test_postfilter
	$(O)/nn/render

$(O)/nn/%: test/%.c $(SRC) $(NN_SRC) $(TOOLS) $(wildcard include/*.h src/*.h test/*.h $(GTCRN)/*.h)
	mkdir -p $(@D)
	$(CC) $(CFLAGS) $(WARN) $(DEFS) $(NN_DEFS) $(INC) $< $(SRC) $(NN_SRC) $(TOOLS) -o $@ -lm

$(O):
	mkdir -p $@

clean:
	rm -rf $(O)
