# Shared build parts of the Wii U frontends (../wiiu_bench, ../wiiu_player): toolchain flags, the objects from
# ../wiiu_common and the "common" rule that builds them. Each frontend Makefile sets OUT and includes this file
# from its own directory.
# WIIU_FSRAW=1 (default): disc and file reads below Aroma's FS hooks (../wiiu_common/fsraw_wiiu.c, linked with
# --wrap=__wut_fsa_read,--wrap=__wut_fsa_seek; the Omega Boost console freeze fix). WIIU_FSRAW=0 leaves it out:
# no fsraw_wiiu.c, no --wrap, no bench fstrace; the fsraw= keys then only log that the build has none.
ROOT     := ../..
COMMON   := ../wiiu_common
CORE_A   ?= $(ROOT)/pcsx_rearmed_libretro_wiiu.a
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
COMMON_O := present_gx2.o audio_ax.o blit_gsh.o filters_gsh.o $(FSRAW_O)

.PHONY: common

common:
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c $(COMMON)/present_gx2.c -o present_gx2.o
	$(PPC_CC) $(PPC_CFLAGS) -c $(COMMON)/audio_ax.c -o audio_ax.o
	$(if $(FSRAW_O),$(PPC_CC) $(PPC_CFLAGS) -c $(COMMON)/fsraw_wiiu.c -o fsraw_wiiu.o)
	$(PPC_CC) $(PPC_ARCH) -c $(COMMON)/blit_gsh.c -o blit_gsh.o
	$(PPC_CC) $(PPC_ARCH) -c $(COMMON)/filters_gsh.c -o filters_gsh.o
