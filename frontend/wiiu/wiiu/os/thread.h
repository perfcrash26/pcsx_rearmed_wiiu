/* shim: RetroArch vendored <wiiu/os/thread.h> -> wut coreinit (libretro-common rthreads/timers) */
#include <coreinit/thread.h>
#include <coreinit/time.h>
#ifndef ms_to_ticks
#define ms_to_ticks(ms) OSMillisecondsToTicks(ms)
#endif
