/* Wii U: file reads below Aroma's file system hooks (pcsx_player, and pcsx_bench in diag builds).
 *
 * Aroma's ContentRedirection module hooks the app's FS/FSA calls and runs each on a priority-0 IO thread on the
 * caller's core. On the console that thread can spin forever in the middle of an ordinary read (seen while
 * reading Omega Boost's disc image), freezing that core and then the console. With wiiu_fsraw_on, reads of SD card
 * files opened read-only go straight to the FSA device with IOS_Ioctlv(FSA_COMMAND_READ_FILE) on wut's own client
 * and file handle, and their SEEK_SET/SEEK_CUR only move wut's offset (wut's seek calls the hooked FSASetPosFile).
 * Opens, closes, SEEK_END, writes and all other files still go through wut.
 *
 * Linked with -Wl,--wrap=__wut_fsa_read,--wrap=__wut_fsa_seek. The wrappers here are weak, so an app can
 * define its own (the bench adds a trace) and call wiiu_fs_read / wiiu_fs_seek. The apps' fsraw= key sets
 * wiiu_fsraw_on. */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/reent.h>
#include <coreinit/cache.h>
#include <coreinit/filesystem_fsa.h>
#include <coreinit/ios.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include "fsraw_wiiu.h"

extern void blog(const char *fmt, ...);
int wiiu_fsraw_on = 1;
ssize_t __real___wut_fsa_read(struct _reent *r, void *fd, char *ptr, size_t len);
off_t __real___wut_fsa_seek(struct _reent *r, void *fd, off_t pos, int dir);

/* wut's device and file structs, first fields only, as in wut 1.9.2's devoptab_fsa.h (fullPath at offset 12,
 * checked against __wut_fsa_open). The first raw read of an SD file is checked against a normal read. */
typedef struct {
    devoptab_t device;
    bool setup, mounted, isSDCard;
    char name[32];
    char mountPath[0x80];
    char cwd[FS_MAX_PATH + 1];
    FSAClientHandle clientHandle;
} wut_fsa_dev_t;
typedef struct {
    FSAFileHandle fd;
    int flags;
    uint32_t offset;
    char fullPath[FS_MAX_PATH + 1];	/* the FSA path, e.g. /vol/external01/... (wut's open fills it) */
} wut_fsa_file_t;
volatile int wiiu_fsraw_state;	/* 0 untested, 1 ok, -1 failed: plain reads */
/* SD card files only: Aroma serves other paths itself (a wuhb's /vol/content), so their handles mean nothing to
 * the FSA device, and a raw read of one would fail the self-test and turn fsraw off for the whole app.
 * Read-only opens only: wut writes at the FSA handle's own position, which the local seeks here never move, so a
 * file opened for writing (a memory card: fopen r+b, fseek, fwrite) must keep wut's real seeks. */
static int fs_raw_sd_file(const wut_fsa_file_t *f)
{
    return f && (f->flags & O_ACCMODE) == O_RDONLY && !strncmp(f->fullPath, "/vol/external01/", 16);
}
/* per-thread request and bounce buffers, so readers never share a lock: with one lock, a reader at the same
 * priority on the same core can re-take it after every read and starve the others (the CD-ROM thread) */
#define FS_RAW_BOUNCE (512 * 1024)
#define FS_RAW_SLOTS 8
static struct { OSThread *t; FSAShimBuffer *shim; uint8_t *bounce; } fs_raw_slot[FS_RAW_SLOTS];
static OSMutex fs_raw_setup_lock;
__attribute__((constructor)) static void fs_raw_setup_lock_init(void)
{
    OSInitMutex(&fs_raw_setup_lock);	/* before main, so no reader can find it half set up */
}
static int fs_raw_slot_get(void)
{
    OSThread *t = OSGetCurrentThread();
    int i, free_i = -1;
    for (i = 0; i < FS_RAW_SLOTS; i++)
        if (fs_raw_slot[i].t == t)
            return i;
    OSLockMutex(&fs_raw_setup_lock);
    for (i = 0; i < FS_RAW_SLOTS; i++) {
        if (fs_raw_slot[i].t == t) {
            free_i = i;
            break;
        }
        if (free_i < 0 && !fs_raw_slot[i].t)
            free_i = i;
    }
    if (free_i >= 0 && fs_raw_slot[free_i].t != t) {
        if (!fs_raw_slot[free_i].shim)
            fs_raw_slot[free_i].shim = memalign(0x40, sizeof(FSAShimBuffer));
        if (!fs_raw_slot[free_i].bounce)
            fs_raw_slot[free_i].bounce = memalign(0x40, FS_RAW_BOUNCE);
        if (fs_raw_slot[free_i].shim && fs_raw_slot[free_i].bounce)
            fs_raw_slot[free_i].t = t;
        else
            free_i = -1;
    }
    OSUnlockMutex(&fs_raw_setup_lock);
    return free_i;
}
static int fs_raw_read1(int k, FSAClientHandle client, FSAFileHandle h, uint32_t pos, uint32_t n)
{
    FSAShimBuffer *b = fs_raw_slot[k].shim;
    uint8_t *bounce = fs_raw_slot[k].bounce;
    memset(&b->request, 0, sizeof(b->request));
    memset(&b->response, 0, sizeof(b->response));
    b->request.readFile.buffer = bounce;
    b->request.readFile.size = 1;
    b->request.readFile.count = n;
    b->request.readFile.pos = pos;
    b->request.readFile.handle = h;
    b->request.readFile.readFlags = FSA_READ_FLAG_READ_WITH_POS;
    b->ioctlvVec[0].vaddr = &b->request;
    b->ioctlvVec[0].len = sizeof(b->request);
    b->ioctlvVec[1].vaddr = bounce;
    b->ioctlvVec[1].len = n;
    b->ioctlvVec[2].vaddr = &b->response;
    b->ioctlvVec[2].len = sizeof(b->response);
    DCFlushRange(&b->request, sizeof(b->request));
    DCFlushRange(&b->response, sizeof(b->response));
    DCFlushRange(bounce, n);
    {
        int ret = IOS_Ioctlv(client, FSA_COMMAND_READ_FILE, 1, 2, b->ioctlvVec);
        DCInvalidateRange(bounce, n);
        return ret;
    }
}
/* move the FSA file position to pos through wut. wut's seek skips FSASetPosFile when pos equals its offset, but
 * after local seeks or a plain read that offset need not be where FSA is, so make the two differ first. */
static off_t fs_raw_resync(struct _reent *r, wut_fsa_file_t *f, uint32_t pos)
{
    off_t ret;
    f->offset = ~pos;
    ret = __real___wut_fsa_seek(r, f, pos, SEEK_SET);
    if (ret < 0)
        f->offset = pos;
    return ret;
}
static ssize_t fs_raw_read(struct _reent *r, void *fdp, char *ptr, size_t len)
{
    wut_fsa_dev_t *dev = r ? (wut_fsa_dev_t *)r->deviceData : NULL;
    wut_fsa_file_t *f = fdp;
    size_t done = 0;
    int k;
    if (!dev || !fs_raw_sd_file(f) || wiiu_fsraw_state < 0)
        return __real___wut_fsa_read(r, fdp, ptr, len);
    if ((k = fs_raw_slot_get()) < 0) {
        /* no buffers for this thread: a plain read, from where the local seeks put f->offset */
        if (wiiu_fsraw_state > 0 && fs_raw_resync(r, f, f->offset) < 0)
            return -1;
        return __real___wut_fsa_read(r, fdp, ptr, len);
    }
    if (wiiu_fsraw_state == 0) {
        /* check once: a normal read of the same bytes must match. Until then reads are plain: one too small to test
         * goes through wut, and the test runs under the setup lock (one shared reference buffer) */
        uint32_t pos0 = f->offset, n = len < 4096 ? len : 4096;
        static char ref[4096];
        ssize_t a;
        int b;
        if (len < 64)
            return __real___wut_fsa_read(r, fdp, ptr, len);
        OSLockMutex(&fs_raw_setup_lock);
        if (wiiu_fsraw_state == 0) {
            a = __real___wut_fsa_read(r, fdp, ref, n);
            if (a == 0) {
                OSUnlockMutex(&fs_raw_setup_lock);
                return 0;	/* end of file: nothing to compare, test on a later read */
            }
            b = fs_raw_read1(k, dev->clientHandle, f->fd, pos0, n);
            wiiu_fsraw_state = (a > 0 && b == (int)a && !memcmp(ref, fs_raw_slot[k].bounce, a)) ? 1 : -1;
            blog("fsraw: self-test %s (client=%d file=%d pos=%u: plain %d, raw %d bytes)",
                 wiiu_fsraw_state > 0 ? "ok, reads go to FSA directly" : "FAILED, plain reads", (int)dev->clientHandle,
                 (int)f->fd, (unsigned)pos0, (int)a, b);
            /* wut's plain read moved the FSA file position as well as f->offset: back for the fallback; raw reads
             * take the position from f->offset, wherever FSA is */
            if (wiiu_fsraw_state < 0 && a > 0 && fs_raw_resync(r, f, pos0) < 0) {
                OSUnlockMutex(&fs_raw_setup_lock);
                return -1;
            }
            f->offset = pos0;
        }
        OSUnlockMutex(&fs_raw_setup_lock);
        if (wiiu_fsraw_state < 0)
            return __real___wut_fsa_read(r, fdp, ptr, len);
    }
    while (done < len) {
        uint32_t n = len - done > FS_RAW_BOUNCE ? FS_RAW_BOUNCE : (uint32_t)(len - done);
        int ret = fs_raw_read1(k, dev->clientHandle, f->fd, f->offset, n);
        if (ret < 0) {
            blog("fsraw: read error %d at %u", ret, (unsigned)f->offset);
            if (done)
                return done;
            r->_errno = EIO;
            return -1;
        }
        memcpy(ptr + done, fs_raw_slot[k].bounce, ret);
        f->offset += ret;
        done += ret;
        if ((uint32_t)ret < n)
            break;
    }
    return done;
}
ssize_t wiiu_fs_read(struct _reent *r, void *fd, char *ptr, size_t len)
{
    return wiiu_fsraw_on ? fs_raw_read(r, fd, ptr, len) : __real___wut_fsa_read(r, fd, ptr, len);
}
/* with fsraw, SEEK_SET/SEEK_CUR only move wut's offset: wut's own seek calls FSASetPosFile, which Aroma hooks (a
 * ContentRedirection IO thread round trip per seek, the path that can hang), and raw reads pass the position
 * anyway. SEEK_END (file size, at open) still goes to wut, and so does every seek until the self-test has passed,
 * so the FSA position matches f->offset for the test's plain read. */
off_t wiiu_fs_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
    wut_fsa_file_t *f = fd;
    if (wiiu_fsraw_on && wiiu_fsraw_state > 0 && fs_raw_sd_file(f) && (dir == SEEK_SET || dir == SEEK_CUR)) {
        int64_t np = (dir == SEEK_SET ? 0 : (int64_t)f->offset) + pos;
        if (np < 0 || np > 0xffffffffLL) {
            if (r)
                r->_errno = EINVAL;
            return -1;
        }
        f->offset = (uint32_t)np;
        return (off_t)np;
    }
    return __real___wut_fsa_seek(r, fd, pos, dir);
}

__attribute__((weak)) ssize_t __wrap___wut_fsa_read(struct _reent *r, void *fd, char *ptr, size_t len)
{
    return wiiu_fs_read(r, fd, ptr, len);
}
__attribute__((weak)) off_t __wrap___wut_fsa_seek(struct _reent *r, void *fd, off_t pos, int dir)
{
    return wiiu_fs_seek(r, fd, pos, dir);
}
