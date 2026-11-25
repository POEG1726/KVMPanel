SDCC ?= sdcc
MAKEBIN ?= makebin
HOSTCC ?= cc
OUT ?= ../../../build/stc8
BOARD_CPPFLAGS ?=

MCU_FLAGS := -mmcs51 --model-small --stack-auto --iram-size 256 --xram-size 1024 --opt-code-size
OBJECTS := $(addprefix $(OUT)/,stc8g1k08a.rel power.rel journal.rel)

.PHONY: all test FORCE
all: $(OUT)/kvmpanel-stc8.ihx $(OUT)/kvmpanel-stc8.bin $(OUT)/kvmpanel-stc8.version

$(OUT):
	mkdir -p $@

$(OUT)/board-flags: FORCE | $(OUT)
	@printf '%s\n' "$(MCU_FLAGS) $(BOARD_CPPFLAGS)" > $@.new
	@cmp -s $@.new $@ || cp $@.new $@
	@rm $@.new

$(OUT)/%.rel: %.c board.h protocol.h power.h journal.h $(OUT)/board-flags
	$(SDCC) $(MCU_FLAGS) $(BOARD_CPPFLAGS) -c $< -o $@

$(OUT)/kvmpanel-stc8.ihx: $(OBJECTS)
	$(SDCC) $(MCU_FLAGS) --code-size 7936 $(OBJECTS) -o $@

$(OUT)/kvmpanel-stc8.bin: $(OUT)/kvmpanel-stc8.ihx
	$(MAKEBIN) -p -s 8192 $< $@

$(OUT)/kvmpanel-stc8.version: protocol.h | $(OUT)
	awk '$$1 == "#define" && $$2 == "STC_APP_VERSION" { \
		if ($$3 !~ /^0x[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]$$/ || seen++) exit 1; \
		print tolower(substr($$3, 3)) \
	} END { if (!seen) exit 1 }' "$<" > "$@.tmp"
	mv "$@.tmp" "$@"

$(OUT)/power-test: test_power.c power.c journal.c board.h protocol.h power.h journal.h | $(OUT)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -O2 \
		test_power.c power.c journal.c -o $@

test: $(OUT)/power-test
	$(OUT)/power-test
