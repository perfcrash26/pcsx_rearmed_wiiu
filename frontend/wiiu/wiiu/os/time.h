/* libretro-common's features_cpu.c includes RetroArch's vendored <wiiu/os/time.h>; with wut use coreinit */
#include <coreinit/time.h>
#ifndef ticks_to_us
#define ticks_to_us(t) OSTicksToMicroseconds(t)
#endif
