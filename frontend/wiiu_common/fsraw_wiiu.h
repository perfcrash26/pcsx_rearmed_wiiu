/* Wii U file reads below Aroma's FS hooks, see fsraw_wiiu.c. The app provides void blog(const char *fmt, ...)
 * for fsraw's log lines. */
#pragma once
#include <sys/types.h>
struct _reent;
extern int wiiu_fsraw_on;		/* 1 (default): raw FSA reads + local seeks; 0: plain wut */
extern volatile int wiiu_fsraw_state;	/* 0 untested, 1 self-test passed, -1 failed (plain reads) */
ssize_t wiiu_fs_read(struct _reent *r, void *fd, char *ptr, size_t len);
off_t wiiu_fs_seek(struct _reent *r, void *fd, off_t pos, int dir);
