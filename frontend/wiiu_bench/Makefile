# pcsx_bench, see bench.c. Shared Wii U parts are in ../wiiu_common (built by its common.mk).
#   make wiiu   CORE_A=<core .a> OUT=<name>   -> <name>.rpx/.elf   (wut, the bench)
#   make linux  CORE_A=<core .a> OUT=<name>   -> <name>            (host reference, core built STATIC_LINKING=1)
# The bench exists only in diag builds: build the core and this with WIIU_DIAG=1.
OUT      ?= pcsx_bench
WIIU_DIAG ?= 1
include ../wiiu_common/common.mk
BENCH_SRC := bench.c bench_stats.c bench_diag.c bench_io.c
BENCH_O  := $(BENCH_SRC:.c=.o)

.PHONY: wiiu linux
.DEFAULT_GOAL := wiiu

wiiu: common
	for f in $(BENCH_SRC); do $(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $$f -o $${f%.c}.o || exit 1; done
	$(PPC_CC) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT).map $(FSRAW_LD) $(BENCH_O) $(COMMON_O) $(CORE_A) -lwut -lm -o $(OUT).elf
	rm -f $(BENCH_O) $(COMMON_O)
	elf2rpl $(OUT).elf $(OUT).rpx

linux:
	$(CC) -O2 -g -Wall $(DEFS) $(INCLUDES) $(BENCH_SRC) $(CORE_A) -lm -lpthread -ldl -lz -o $(OUT)
