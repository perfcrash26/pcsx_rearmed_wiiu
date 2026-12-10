/* AX audio output for the Wii U frontends, see audio_ax.c */
#ifndef AUDIO_AX_H
#define AUDIO_AX_H
#include <stddef.h>
#include <stdint.h>
extern int audio_ax_pace;
extern int (*audio_ax_idle)(void);
int audio_ax_init(void);
void audio_ax_shutdown(void);
void audio_ax_reset(void);
void audio_ax_push(const int16_t *data, size_t frames);
#ifdef WIIU_DIAG
int audio_ax_stats(char *out, int size);	/* the stats line (diag builds) */
#endif
#ifdef WIIU_DIAG
extern volatile uint32_t audio_ax_waited_ms;	/* bench: ms slept for pacing so far (1 ms steps) */
#endif
#endif
