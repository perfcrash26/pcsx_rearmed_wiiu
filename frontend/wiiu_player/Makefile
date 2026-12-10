# pcsx_player, see player.c: the playable frontend, with the same core and present/audio parts as the bench.
# Shared Wii U parts are in ../wiiu_common (built by its common.mk).
#   make player CORE_A=<core .a> OUT=<name>   -> <name>.rpx/.elf   (wut)
OUT      ?= pcsx_player
include ../wiiu_common/common.mk

.PHONY: player
.DEFAULT_GOAL := player

player: common
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c player.c -o $(OUT).o
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c player_config.c -o player_config.o
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c player_input.c -o player_input.o
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c player_menu.c -o player_menu.o
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c player_settings.c -o player_settings.o
	$(PPC_CC) $(PPC_CFLAGS) $(DEFS) $(INCLUDES) -c gun.c -o gun.o
	$(PPC_CC) $(PPC_CFLAGS) $(INCLUDES) -c gun_db.c -o gun_db.o
	$(PPC_CC) $(PPC_CFLAGS) $(INCLUDES) -c $(COMMON)/ui/ui.c -o ui.o
	$(PPC_CC) $(PPC_ARCH) -g -specs=$(WUT_ROOT)/share/wut.specs -L$(WUT_ROOT)/lib -Wl,-Map,$(OUT).map $(FSRAW_LD) $(OUT).o player_config.o player_input.o player_menu.o player_settings.o gun.o gun_db.o ui.o $(COMMON_O) $(CORE_A) -lwut -lm -o $(OUT).elf
	rm -f $(OUT).o player_config.o player_input.o player_menu.o player_settings.o gun.o gun_db.o ui.o $(COMMON_O)
	elf2rpl $(OUT).elf $(OUT).rpx
