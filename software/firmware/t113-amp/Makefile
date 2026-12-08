# SPDX-License-Identifier: GPL-2.0-only
O ?= build
RISCV_CROSS_COMPILE ?= riscv64-unknown-elf-
XTENSA_CROSS_COMPILE ?= xtensa-hifi4-elf-
MICARRAY ?= ../micarray
# XCC=1 builds the HiFi4 firmware with Cadence xt-clang and the full array path.
XCC ?= 0
XTENSA_TOOLS ?= $(HOME)/opt/xtensa-ri-2020.4/RI-2020.4-linux/XtensaTools
NDSP ?= $(HOME)/work/KVMPanel/build/ndsp/v510/NDSP_HiFi4_v510
HOSTCC ?= gcc

COMMON_FLAGS = -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-asynchronous-unwind-tables -nostdlib -static \
	-Wl,--build-id=none

MIC_SRC = $(wildcard $(MICARRAY)/src/*.c)
MIC_DEPS = $(MIC_SRC) $(wildcard $(MICARRAY)/include/*.h $(MICARRAY)/src/*.h)
MIC_FLAGS = -std=gnu11 -I$(MICARRAY)/include -I$(MICARRAY)/src

.PHONY: all test
all: $(O)/c906-echo.elf $(O)/hifi4-echo.elf

$(O):
	mkdir -p "$@"

$(O)/c906.ld: firmware.ld.S | $(O)
	$(RISCV_CROSS_COMPILE)gcc -E -P -x assembler-with-cpp $< -o "$@"

$(O)/c906-echo.elf: c906-start.S echo.c $(O)/c906.ld
	$(RISCV_CROSS_COMPILE)gcc $(COMMON_FLAGS) -march=rv64imac_zicsr -mabi=lp64 \
		-mcmodel=medany -msmall-data-limit=0 -Wl,-T,$(O)/c906.ld \
		c906-start.S echo.c -o "$@"

ifeq ($(XCC),1)
# The float state is about 100 KB; array_hop nests several 2-5 KB frames.
XT_CC = timeout 300 $(XTENSA_TOOLS)/bin/xt-clang --xtensa-system=$(XTENSA_TOOLS)/config \
	--xtensa-core=aw_axi_cfg0
NDSP_LIB = $(NDSP)/build/bin/NatureDSP_Signal-aw_axi_cfg0_llvm-Xtensa-release.a
XT_FLAGS = -Wall -Wextra -Werror -ffreestanding -fno-stack-protector \
	-DHIFI4 -DMICARRAY_FLOAT=1 -DMICARRAY_NDSP=1 $(MIC_FLAGS) -I$(NDSP)/library/include
XT_OBJ = $(patsubst $(MICARRAY)/src/%.c,$(O)/xcc/%.o,$(MIC_SRC))

# GTCRN=1 (the default) builds in the GTCRN post-filter next to Wiener; KVC1
# picks one at run time. It costs 92 KB of weights and 167 KB of state in
# dsp_data, and about 70-80 MHz more on the simulator while selected.
# GTCRN=0 builds Wiener only.
GTCRN ?= 1
ifeq ($(GTCRN),1)
GTCRN_DIR ?= ../gtcrn
XT_FLAGS += -DMICARRAY_GTCRN=1 -I$(GTCRN_DIR)
MIC_DEPS += $(wildcard $(GTCRN_DIR)/gtcrn*.c $(GTCRN_DIR)/gtcrn.h)
XT_OBJ += $(O)/xcc/gtcrn/gtcrn.o $(O)/xcc/gtcrn/gtcrn_dns3.o

$(O)/xcc/gtcrn/%.o: $(GTCRN_DIR)/%.c $(MIC_DEPS)
	@mkdir -p "$(@D)"
	$(XT_CC) -O3 $(XT_FLAGS) -c $< -o "$@"
endif

$(O)/hifi4.ld: firmware.ld.S | $(O)
	$(XT_CC) -DHIFI4 -DSTACK_SIZE=0x8000 -E -P -x assembler-with-cpp $< -o "$@"

# xt-clang 6.0 has hung at -O3 on small files: the library gets -O3, echo.c -O2.
$(O)/xcc/%.o: $(MICARRAY)/src/%.c $(MIC_DEPS)
	@mkdir -p "$(@D)"
	$(XT_CC) -O3 $(XT_FLAGS) -Wno-unused-function -c $< -o "$@"

$(O)/xcc/echo.o: echo.c $(MIC_DEPS)
	@mkdir -p "$(@D)"
	$(XT_CC) -O2 $(XT_FLAGS) -c $< -o "$@"

$(O)/hifi4-echo.elf: hifi4-start.S $(O)/xcc/echo.o $(XT_OBJ) $(O)/hifi4.ld
	$(XT_CC) -nostdlib -static -Wl,-T,$(O)/hifi4.ld hifi4-start.S $(O)/xcc/echo.o \
		$(XT_OBJ) $(NDSP_LIB) -lgcc -o "$@"
else
$(O)/hifi4.ld: firmware.ld.S | $(O)
	$(XTENSA_CROSS_COMPILE)gcc -DHIFI4 -DSTACK_SIZE=0x1000 -E -P -x assembler-with-cpp $< -o "$@"

# No usable FPU with GCC: the library keeps only the fixed-point raw path.
$(O)/hifi4-echo.elf: hifi4-start.S echo.c $(MIC_DEPS) $(O)/hifi4.ld
	$(XTENSA_CROSS_COMPILE)gcc $(COMMON_FLAGS) -DHIFI4 -DMICARRAY_FLOAT=0 $(MIC_FLAGS) \
		-Wno-unused-function -mtext-section-literals -Wl,-T,$(O)/hifi4.ld \
		hifi4-start.S echo.c $(MIC_SRC) -lgcc -o "$@"
endif

# Host check of the KVA2/KVC1 handler: raw only, full, and full with GTCRN.
TEST_FLAGS = -O2 -g -Wall -Wextra -Werror -fno-strict-aliasing -DHIFI4 $(MIC_FLAGS) \
	-Wno-unused-function
TEST_GTCRN = ../gtcrn

$(O)/test/mic_test_%: test/mic_test.c echo.c $(MIC_DEPS)
	@mkdir -p "$(@D)"
	$(HOSTCC) $(TEST_FLAGS) -DMICARRAY_FLOAT=$* $< $(MIC_SRC) -o "$@" -lm

$(O)/test/mic_test_gtcrn: test/mic_test.c echo.c $(MIC_DEPS) $(wildcard $(TEST_GTCRN)/gtcrn*.c $(TEST_GTCRN)/gtcrn.h)
	@mkdir -p "$(@D)"
	$(HOSTCC) $(TEST_FLAGS) -DMICARRAY_FLOAT=1 -DMICARRAY_GTCRN=1 -I$(TEST_GTCRN) $< $(MIC_SRC) \
		$(TEST_GTCRN)/gtcrn.c $(TEST_GTCRN)/gtcrn_dns3.c -o "$@" -lm

test: $(O)/test/mic_test_0 $(O)/test/mic_test_1 $(O)/test/mic_test_gtcrn
	$(O)/test/mic_test_0
	$(O)/test/mic_test_1
	$(O)/test/mic_test_gtcrn
