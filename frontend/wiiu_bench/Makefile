# pcsx_bench and pcsx_player, see bench.c and player.c. Shared Wii U parts are in ../wiiu_common.
#   make wiiu   CORE_A=<core .a> OUT=<name>   -> <name>.rpx/.elf   (wut, the bench)
#   make linux  CORE_A=<core .a> OUT=<name>   -> <name>            (host reference, core built STATIC_LINKING=1)
# WIIU_FSRAW=1 (default): disc and file reads below Aroma's FS hooks (../wiiu_common/fsraw_wiiu.c, linked with
# --wrap=__wut_fsa_read,--wrap=__wut_fsa_seek; the Omega Boost console freeze fix). WIIU_FSRAW=0 leaves it out:
# no fsraw_wiiu.c, no --wrap, no bench fstrace; the fsraw= keys then only log that the build has none.
ROOT     := ../..
COMMON   := ../wiiu_common
CORE_A   ?= $(ROOT)/pcsx_rearmed_libretro_wiiu.a
OUT      ?= pcsx_bench
BUILD_ID ?= dev
WIIU_FSRAW ?= 1
INCLUDES := -I$(ROOT)/deps/libretro-common/include -I$(ROOT)/libpcsxcore -I$(COMMON)
DEFS     := -DBENCH_BUILD=\"$(BUILD_ID)\" $(if $(PCSX_PROF),-DPCSX_PROF=$(PCSX_PROF)) $(if $(BENCH_APP),-DBENCH_APP=\"$(BENCH_APP)\")

WUT_ROOT ?= /opt/devkitpro/wut
PPC_CC   := $(DEVKITPPC)/bin/powerpc-eabi-gcc
PPC_ARCH := -mcpu=750 -meabi -mhard-float
PPC_CFLAGS := -O2 -g -Wall $(PPC_ARCH) -D__WIIU__ -D__WUT__ -DWIIU_FSRAW=$(WIIU_FSRAW) -isystem $(WUT_ROOT)/include
ifeq ($(WIIU_FSRAW),1)
FSRAW_O  := fsraw_wiiu.o
FSRAW_LD := -Wl,--wrap=__wut_fsa_read,--wrap=__wut_fsa_seek
else
FSRAW_O  :=
FSRAW_LD :=
endif
COMMON_O := present_gx2.o audio_ax.o blit_gsh.o $(FSRAW_O)
BENCH_SRC := bench.c bench_stats.c bench_diag.c bench_io.c
BENCH_O  := $(BENCH_SRC:.c=.o)

.PHONY: wiiu linux player common

common:
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $(COMMON)/present_gx2.c -o present_gx2.o
	$(PPC_CC) $(PPC_CFLAGS) -c $(COMMON)/audio_ax.c -o audio_ax.o
	$(if $(FSRAW_O),$(PPC_CC) $(PPC_CFLAGS) -c $(COMMON)/fsraw_wiiu.c -o fsraw_wiiu.o)
	$(PPC_CC) $(PPC_ARCH) -c $(COMMON)/blit_gsh.c -o blit_gsh.o

wiiu: common
	for f in $(BENCH_SRC); do $(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $$f -o $${f%.c}.o || exit 1; done
	$(PPC_CC) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT).map $(FSRAW_LD) $(BENCH_O) $(COMMON_O) $(CORE_A) -lwut -lm -o $(OUT).elf
	rm -f $(BENCH_O) $(COMMON_O)
	elf2rpl $(OUT).elf $(OUT).rpx

linux:
	$(CC) -O2 -g -Wall $(DEFS) $(INCLUDES) $(BENCH_SRC) $(CORE_A) -lm -lpthread -ldl -lz -o $(OUT)
