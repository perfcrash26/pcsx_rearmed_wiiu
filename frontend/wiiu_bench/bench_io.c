/* pcsx_bench: screenshots (BMP writer), and on Wii U the GPU-time capture, the I/O stress thread and the file
 * system trace (fstrace) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sched.h>

#include "bench.h"

/* 24-bit BMP of the last frame (config shots=1), built in memory so both builds write the same file */
static uint8_t *put_le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; return p + 4; }
static uint8_t *put_le16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; return p + 2; }

void write_shot(const char *label, int frame)
{
    char path[800];
    unsigned x, y, pad, rowbytes, size;
    uint8_t *buf, *p;
    FILE *f;
    int raw = last_is_raw && shot_ok;
    unsigned sw = raw ? (unsigned)shot_w : last_w, sh = raw ? (unsigned)shot_h : last_h;
    if (!raw && !last_frame)
        return;
    rowbytes = sw * 3;
    pad = (4 - rowbytes % 4) % 4;
    size = 54 + (rowbytes + pad) * sh;
    buf = p = (uint8_t *)calloc(1, size);
    if (!buf)
        return;
    *p++ = 'B'; *p++ = 'M';
    p = put_le32(p, size); p = put_le32(p, 0); p = put_le32(p, 54); p = put_le32(p, 40);
    p = put_le32(p, sw); p = put_le32(p, sh); p = put_le16(p, 1); p = put_le16(p, 24);
    p = put_le32(p, 0); p = put_le32(p, (rowbytes + pad) * sh);
    p = put_le32(p, 2835); p = put_le32(p, 2835); p = put_le32(p, 0); p = put_le32(p, 0);
    for (y = sh; y-- > 0;) {
        const uint8_t *row = raw ? (const uint8_t *)(shot_buf + y * sw) : (const uint8_t *)last_frame + y * last_pitch;
        for (x = 0; x < sw; x++) {
            uint8_t r, g, b;
            if (raw) {
                /* PS1 VRAM pixel, little-endian: red bits 0-4, green 5-9, blue 10-14 */
                uint16_t v = row[2 * x] | row[2 * x + 1] << 8;
                r = (v & 31) << 3; g = ((v >> 5) & 31) << 3; b = ((v >> 10) & 31) << 3;
            } else if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888) {
                uint32_t v = ((const uint32_t *)row)[x];
                r = v >> 16; g = v >> 8; b = v;
            } else if (pixfmt == RETRO_PIXEL_FORMAT_RGB565) {
                uint16_t v = ((const uint16_t *)row)[x];
                r = ((v >> 11) & 31) << 3; g = ((v >> 5) & 63) << 2; b = (v & 31) << 3;
            } else {
                uint16_t v = ((const uint16_t *)row)[x];
                r = ((v >> 10) & 31) << 3; g = ((v >> 5) & 31) << 3; b = (v & 31) << 3;
            }
            *p++ = b; *p++ = g; *p++ = r;
        }
        p += pad;
    }
    snprintf(path, sizeof(path), "%s/shots/%s_%05d.bmp", bench_dir, label, frame);
    f = fopen(path, "wb");
    if (f) {
        fwrite(buf, 1, size, f);
        fclose(f);
    }
    free(buf);
}

#ifdef __WIIU__
/* iostress=<core>: a thread on that core reads the game's disc image back to back at random offsets
 * (iosize= bytes per read, default 2352; iogap= us between reads, default 0), unbuffered, so every read is a file
 * system call through Aroma. iosolo=<s>: stress alone for that long after the game loads, emulator not running. */
int io_core = -1, io_size = 2352, io_gap_us, io_solo, io_prio = -1;
volatile uint32_t io_reads, io_errs;	/* iostress (below) */
static volatile int io_run;
static char io_path[700];
static OSThread io_thread;
static uint8_t io_stack[32 * 1024] __attribute__((aligned(16)));
static uint8_t io_buf[65536];
static int io_main(int argc, void *argv)
{
    FILE *f = fopen(io_path, "rb");
    uint32_t x = 0x2545f491;
    long size;
    (void)argc; (void)argv;
    if (!f) {
        blog("iostress: can't open %s", io_path);
        return 0;
    }
    setvbuf(f, NULL, _IONBF, 0);
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    while (io_run) {
        long off;
        x = x * 1664525u + 1013904223u;
        off = size > io_size ? (long)((x >> 4) % (uint32_t)(size - io_size)) : 0;
        if (fseek(f, off, SEEK_SET) || fread(io_buf, 1, io_size, f) != (size_t)io_size)
            io_errs++;
        else
            io_reads++;
        if (io_gap_us)
            OSSleepTicks(OSMicrosecondsToTicks(io_gap_us));
    }
    fclose(f);
    return 0;
}
void io_start(const char *label, const char *game)
{
    size_t n;
    if (io_core < 0 || io_core > 2)
        return;
    if (io_size < 1 || io_size > (int)sizeof(io_buf))
        io_size = 2352;
    snprintf(io_path, sizeof(io_path), "%s", game);
    n = strlen(io_path);
    if (n > 4 && !strcasecmp(io_path + n - 4, ".cue"))
        memcpy(io_path + n - 4, ".bin", 4);
    io_reads = io_errs = 0;
    io_run = 1;
    if (!OSCreateThread(&io_thread, io_main, 0, NULL, io_stack + sizeof(io_stack), sizeof(io_stack),
                        io_prio >= 0 ? io_prio : OSGetThreadPriority(OSGetCurrentThread()),
                        OS_THREAD_ATTRIB_AFFINITY_CPU0 << io_core)) {
        blog("iostress %s: thread create failed", label);
        io_run = 0;
        return;
    }
    OSSetThreadName(&io_thread, "pcsx_bench iostress");
    OSResumeThread(&io_thread);
    blog("iostress %s: core %d prio %d size=%d gap=%dus solo=%ds file=%s", label, io_core,
         OSGetThreadPriority(&io_thread), io_size, io_gap_us, io_solo, io_path);
    if (io_solo > 0) {
        /* frame_no counts 100 ms ticks here so the watchdog and heartbeats see progress; the run resets it */
        int i;
        for (i = 0; i < io_solo * 10; i++) {
            OSSleepTicks(OSMillisecondsToTicks(100));
            frame_no = i + 1;
            if (i % 50 == 49)
                blog("iostress %s solo %ds reads=%u errs=%u", label, (i + 1) / 10, io_reads, io_errs);
        }
        blog("iostress %s solo done reads=%u errs=%u", label, io_reads, io_errs);
    }
}
void io_stop(const char *label)
{
    if (!io_run)
        return;
    io_run = 0;
    OSJoinThread(&io_thread, NULL);
    blog("iostress %s: end reads=%u errs=%u", label, io_reads, io_errs);
}

/* GPU-time screenshots (shots=1, present=3): at each checkpoint the GX2 thread is asked to copy the next
 * zero-copy frame's rectangle right before it draws it; written as <label>_<frame>_gx2.bmp beside the flip-time
 * shot. A difference between the two = the GPU thread changed the displayed buffer after the flip (the suspected
 * cause of the black rectangles on the console) */
static int zcap_frame = -1;
static void write_bmp555(const char *label, int frame, const char *tag, const uint16_t *px, unsigned w, unsigned h)
{
    char path[800];
    unsigned x, y, rowbytes = w * 3, pad = (4 - rowbytes % 4) % 4, size = 54 + (rowbytes + pad) * h;
    uint8_t *buf = calloc(1, size), *p = buf;
    FILE *f;
    if (!buf)
        return;
    *p++ = 'B'; *p++ = 'M';
    p = put_le32(p, size); p = put_le32(p, 0); p = put_le32(p, 54); p = put_le32(p, 40);
    p = put_le32(p, w); p = put_le32(p, h); p = put_le16(p, 1); p = put_le16(p, 24);
    p = put_le32(p, 0); p = put_le32(p, (rowbytes + pad) * h);
    p = put_le32(p, 2835); p = put_le32(p, 2835); p = put_le32(p, 0); p = put_le32(p, 0);
    for (y = h; y-- > 0;) {
        const uint8_t *row = (const uint8_t *)(px + y * w);
        for (x = 0; x < w; x++) {
            uint16_t v = row[2 * x] | row[2 * x + 1] << 8;
            *p++ = ((v >> 10) & 31) << 3; *p++ = ((v >> 5) & 31) << 3; *p++ = (v & 31) << 3;
        }
        p += pad;
    }
    snprintf(path, sizeof(path), "%s/shots/%s_%05d_%s.bmp", bench_dir, label, frame, tag);
    if ((f = fopen(path, "wb"))) {
        fwrite(buf, 1, size, f);
        fclose(f);
    }
    free(buf);
}
void zcap_flush(const char *label)
{
    if (zcap_frame >= 0 && present_zcap_done && present_zcap_buf)
        write_bmp555(label, zcap_frame, "gx2", present_zcap_buf, present_zcap_w, present_zcap_h);
    present_zcap_req = 0;
    present_zcap_done = 0;
    zcap_frame = -1;
}
void zcap_request(int frame)
{
    if (present_on != 3 || !present_thread_active())
        return;
    if (!present_zcap_buf && !(present_zcap_buf = malloc(1024 * 512 * 2)))
        return;
    zcap_frame = frame;
    present_zcap_done = 0;
    present_zcap_req = 1;
}

/* fstrace=1: log every real file system read and seek below stdio (wut's devoptab, linked with
 * --wrap) except the iostress thread's: sequence number, thread, core, frame, size/position, result. The last
 * "fsr N >" without its "fsr N <" is the call that hung. */
int fs_trace;
#if WIIU_FSRAW	/* the wrappers need fsraw_wiiu.c and its --wrap link flags */
static volatile uint32_t fs_seq;
struct _reent;
ssize_t __real___wut_fsa_read(struct _reent *r, void *fd, char *ptr, size_t len);
off_t __real___wut_fsa_seek(struct _reent *r, void *fd, off_t pos, int dir);
#include "fsraw_wiiu.h"
ssize_t __wrap___wut_fsa_read(struct _reent *r, void *fd, char *ptr, size_t len)
{
    OSThread *t = OSGetCurrentThread();
    uint32_t n;
    ssize_t ret;
    if (!fs_trace || t == &io_thread)
        return wiiu_fs_read(r, fd, ptr, len);	/* the iostress thread too: fsraw applies to it, the trace doesn't */
    n = __atomic_add_fetch(&fs_seq, 1, __ATOMIC_RELAXED);
    blog("fsr %u > read %s c%d f=%d fd=%08x len=%u buf=%08x", n, OSGetThreadName(t), OSGetCoreId(), frame_no,
         (unsigned)(uintptr_t)fd, (unsigned)len, (unsigned)(uintptr_t)ptr);
    ret = wiiu_fs_read(r, fd, ptr, len);
    blog("fsr %u < %d", n, (int)ret);
    return ret;
}
off_t __wrap___wut_fsa_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
    OSThread *t = OSGetCurrentThread();
    uint32_t n;
    off_t ret;
    if (!fs_trace || t == &io_thread)
        return wiiu_fs_seek(r, fd, pos, dir);
    n = __atomic_add_fetch(&fs_seq, 1, __ATOMIC_RELAXED);
    blog("fsr %u > seek %s c%d f=%d fd=%08x pos=%lld dir=%d", n, OSGetThreadName(t), OSGetCoreId(), frame_no,
         (unsigned)(uintptr_t)fd, (long long)pos, dir);
    ret = wiiu_fs_seek(r, fd, pos, dir);
    blog("fsr %u < %lld", n, (long long)ret);
    return ret;
}
#endif	/* WIIU_FSRAW */
#endif
