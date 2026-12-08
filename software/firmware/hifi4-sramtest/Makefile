# SPDX-License-Identifier: GPL-2.0-only
# HiFi4 local-SRAM probe firmware. See README.md.
#
#   make                                  build build/hifi4-sramtest.elf
#   make SIM_FAULT=1                      sim variant: 3 extra risky probe points
#   make SIM_KVEX=1                       sim variant: illegal instruction after DONE
# SIM_* builds are for the Cadence ISS only; on the board PIF-backed extra
# points read fine and the unaligned point just records a fault.

O ?= build
XTENSA_CROSS_COMPILE ?= xtensa-hifi4-elf-
CC = $(XTENSA_CROSS_COMPILE)gcc
SIM_FAULT ?= 0
SIM_KVEX ?= 0

COMMON_FLAGS = -Os -g -Wall -Wextra -Werror -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-asynchronous-unwind-tables -nostdlib -static \
	-Wl,--build-id=none -mtext-section-literals

DEFS =
ifeq ($(SIM_FAULT),1)
ELF = $(O)/hifi4-sramtest-simfault.elf
DEFS += -DSIM_FAULT_VARIANT
else ifeq ($(SIM_KVEX),1)
ELF = $(O)/hifi4-sramtest-simkvex.elf
DEFS += -DSIM_KVEX
else
ELF = $(O)/hifi4-sramtest.elf
endif

SRCS = start.S probe.S sramtest.c

.PHONY: all clean
all: $(ELF)

$(O):
	mkdir -p "$@"

$(O)/sramtest.ld: link.ld.S | $(O)
	$(CC) -DSTACK_SIZE=0x900 -E -P -x assembler-with-cpp $< -o "$@"

$(ELF): $(SRCS) $(O)/sramtest.ld $(MAKEFILE_LIST)
	$(CC) $(COMMON_FLAGS) $(DEFS) -Wl,-T,$(O)/sramtest.ld $(SRCS) -lgcc -o "$@"

clean:
	rm -rf "$(O)"
