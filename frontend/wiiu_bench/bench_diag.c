/* pcsx_bench: chaos points, TTY capture, system info, and on Wii U the stall watchdog with thread dumps, the crash
 * handler, heartbeats, breadcrumbs and the wait for a network address at start */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sched.h>

#include "bench.h"

/* chaos=N: at each async-GPU handshake point, 1 in N calls yields or sleeps 1-300 us (per-thread xorshift);
 * widens race windows for stress runs in Cemu, on x86 and on the console */
unsigned chaos_n;
volatile unsigned chaos_hits;
void chaos_point(int point)
{
    static uint32_t seed = 0x9e3779b9u;	/* shared, relaxed: a lost update only changes the random stream */
    uint32_t x = __atomic_load_n(&seed, __ATOMIC_RELAXED) ^ (uint32_t)(uintptr_t)&point;	/* stack differs per thread */
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    __atomic_store_n(&seed, x, __ATOMIC_RELAXED);
    if (!chaos_n || x % chaos_n)
        return;
    __atomic_fetch_add(&chaos_hits, 1, __ATOMIC_RELAXED);
#ifdef __WIIU__
    if (x & 0x10000)
        OSYieldThread();
    else
        OSSleepTicks(OSMicrosecondsToTicks(1 + (x >> 20) % 300));
#else
    if (x & 0x10000)
        sched_yield();
    else
        usleep(1 + (x >> 20) % 300);
#endif
}

/* ---- core log, TTY capture ---- */

int psxout_on;	/* psxout=1: log the program's TTY output as "tty:" lines */
static char tty_buf[256];
int tty_len;

void core_log(enum retro_log_level level, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    if (level < RETRO_LOG_INFO)
        return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (psxout_on) {
        /* TTY output arrives a character or a fragment at a time: collect everything into lines
         * (core messages in between end up as tty lines too) */
        const char *c;
        for (c = buf; *c; c++) {
            if (*c == '\n' || tty_len >= (int)sizeof(tty_buf) - 1) {
                tty_buf[tty_len] = 0;
                blog("tty: %s", tty_buf);
                tty_len = 0;
            } else if (*c != '\r')
                tty_buf[tty_len++] = *c;
        }
        return;
    }
    buf[strcspn(buf, "\r\n")] = 0;
    blog("core: %s", buf);
}
#ifdef __WIIU__
/* stall watchdog (Wii U): if the frame count stops for 3 s during a run, log every thread's state every 5 s
 * (emu PC, the GPU queue incl. split readers, the GX2 thread / GPU copy): a freeze then says where it stuck */
extern int gpu_async_dbg(uint32_t *out) __attribute__((weak));
extern void present_dbg(uint32_t *out);
volatile const char *wd_label;
int wd_core = 2;	/* wdcore=N: the watchdog's core (2: a core-0 hang still gets a thread dump) */
static OSThread wd_thread;
static uint8_t wd_stack[16 * 1024] __attribute__((aligned(16)));

/* every thread of the app (the active list through OSThread.activeLink): state, priority, the CPU time it used since
 * the last dump (a spinning thread stands out), and where it is (saved PC/LR; for the running thread of another core
 * that is where it last switched out) and which mutex it waits on */
static void wd_dump_threads(const char *label, int quiet)
{
    static OSThread *seen[48];
    static uint64_t seen_ns[48];
    OSThread *t = OSGetCurrentThread(), *first = t;
    int n = 0, i;
    while (t->activeLink.prev && n < 64)	/* back to the head of the list */
        t = t->activeLink.prev, n++;
    for (n = 0; t && n < 48; t = t->activeLink.next, n++) {
        uint64_t ns = t->coreTimeConsumedNs, d = 0;
        for (i = 0; i < 48; i++)
            if (seen[i] == t) {
                d = ns - seen_ns[i];
                break;
            }
        if (i == 48)
            for (i = 0; i < 48; i++)
                if (!seen[i]) {
                    seen[i] = t;
                    break;
                }
        if (i < 48)
            seen_ns[i] = ns;
        if (quiet)
            continue;
        blog("STALL %s thr %-24.24s st=%d pri=%d attr=%02x used=%ums pc=%08x lr=%08x mutex=%p%s", label,
             t->name ? t->name : "?", (int)t->state, (int)t->priority, (unsigned)t->attr, (unsigned)(d / 1000000),
             (unsigned)t->context.srr0, (unsigned)t->context.lr, (void *)t->mutex, t == first ? " (watchdog)" : "");
    }
}

static int wd_main(int argc, void *argv)
{
    int last = -1, still = 0;
    (void)argc; (void)argv;
    for (;;) {
        OSSleepTicks(OSMillisecondsToTicks(1000));
        if (!wd_label) {
            last = -1;
            still = 0;
            continue;
        }
        if (frame_no != last) {
            last = frame_no;
            still = 0;
            continue;
        }
        if (++still == 1)
            wd_dump_threads(NULL, 1);	/* CPU-time baseline: the 3 s dump then shows what each thread used since */
        if (still >= 3 && (still - 3) % 5 == 0) {
            uint32_t r[6] = { 0 }, q[8] = { 0 }, p[8] = { 0 };
            if (pcsx_dbg_regs)
                pcsx_dbg_regs(r);
            if (gpu_async_dbg)
                gpu_async_dbg(q);
            present_dbg(p);
            blog("STALL %s frame=%d for %ds pc=%08x ra=%08x sr=%08x", (const char *)wd_label, frame_no, still, r[0],
                 r[1], r[3]);
            blog("STALL %s gpuq added=%u used=%u idle=%u wait=%u snap=%u split=%u a=%u b=%u", (const char *)wd_label,
                 q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7]);
            blog("STALL %s gx2 gc=%u gc_timeouts=%u gc_giveups=%u submitted=%u drawn=%u frame=%u ready=%d cur=%d",
                 (const char *)wd_label, p[0], p[1], p[2], p[3], p[4], p[5], (int)p[6], (int)p[7]);
            wd_dump_threads((const char *)wd_label, 0);
        }
    }
    return 0;
}

/* stalltest=2: a priority-1 thread spins 8 s on core 0 (above every app thread but the watchdog) and the emu thread
 * waits for it, like a hung handshake; the watchdog must still report, with the spinner's used time in the dump */
static OSThread spin_thread;
static uint8_t spin_stack[16 * 1024] __attribute__((aligned(16)));
static int spin_main(int argc, void *argv)
{
    OSTime t0 = OSGetSystemTime();
    (void)argc; (void)argv;
    while (OSGetSystemTime() - t0 < OSMillisecondsToTicks(8000))
        ;
    return 0;
}
void stall_spin_core0(void)
{
    if (OSCreateThread(&spin_thread, spin_main, 0, NULL, spin_stack + sizeof(spin_stack), sizeof(spin_stack), 1,
                       OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        OSSetThreadName(&spin_thread, "stalltest spinner");
        OSResumeThread(&spin_thread);
        OSJoinThread(&spin_thread, NULL);
    }
}

void wd_start(void)
{
    static int up;
    if (up++)
        return;
    /* priority 0: above every app thread, so a thread spinning on core 0 can't starve it (it sleeps 1 s per check) */
    if (OSCreateThread(&wd_thread, wd_main, 0, NULL, wd_stack + sizeof(wd_stack), sizeof(wd_stack), 0,
                       (OS_THREAD_ATTRIB_AFFINITY_CPU0 << (wd_core >= 0 && wd_core <= 2 ? wd_core : 2)) |
                       OS_THREAD_ATTRIB_DETACHED)) {
        OSSetThreadName(&wd_thread, "pcsx_bench watchdog");
        OSResumeThread(&wd_thread);
    }
}

/* ---- crash handler, heartbeats, breadcrumbs (for console freezes) ----
 * crash: DSI/ISI/program exceptions on every core. The callback saves the context and sends the thread to
 * crash_report() on a spare stack (the exception returns there), which logs the registers, the codegen state and a
 * stack backtrace to UDP, then parks the thread (the watchdog's STALL dumps follow).
 * heartbeats: a priority-0 thread on each core logs "hb cN" every 500 ms during a run, so a freeze shows which cores
 * still ran. breadcrumbs: the emu thread logs "bc" every 50 ms (frame, emu PC, codegen state, GPU queue). */
extern void wiiu_codegen_state(uint32_t *o) __attribute__((weak));
static struct {
    uint32_t type, core, gpr[32], cr, lr, ctr, srr0, srr1, dsisr, dar;
    const char *thread;
} crash_ctx;
static volatile uint32_t crash_count;
static uint8_t crash_stack[3][16 * 1024] __attribute__((aligned(16)));
int crash_test;
int crash_handler = 1;	/* crash=0: leave faults to the OS / an attached gdb stub */
int hb_on = 1;	/* hb=0: no heartbeat threads (none are created in a process whose runs all say hb=0) */
extern int pcsxr_wiiu_cdr_core __attribute__((weak));	/* cdcore=N: CD-ROM read-ahead thread's core */
extern int pcsxr_wiiu_cd_bufsize __attribute__((weak));	/* cdbuf=N: disc image stdio buffer (default 128 KB) */
extern int pcsxr_wiiu_cd_preload __attribute__((weak));	/* cdpreload=1: whole image in RAM, no FS calls in play */
int bc_mode = 1;	/* bc=0 off, 1 UDP + memory ring, 2 memory ring only (for gdb: no system calls) */

static int in_codegen(uint32_t a)
{
    uint32_t cg[8] = { 0 };
    if (!wiiu_codegen_state)
        return 0;
    wiiu_codegen_state(cg);
    return cg[0] && a >= cg[0] && a - cg[0] < cg[1];
}

static void __attribute__((noreturn)) crash_report(void)
{
    static const char *names[] = { [2] = "DSI", [3] = "ISI", [6] = "PROGRAM" };
    uint32_t cg[8] = { 0 }, sp, i;
    blog("CRASH %s core=%u thread=%s srr0=%08x srr1=%08x lr=%08x ctr=%08x dar=%08x dsisr=%08x cr=%08x",
         crash_ctx.type < 7 && names[crash_ctx.type] ? names[crash_ctx.type] : "?", crash_ctx.core,
         crash_ctx.thread ? crash_ctx.thread : "?", crash_ctx.srr0, crash_ctx.srr1, crash_ctx.lr, crash_ctx.ctr,
         crash_ctx.dar, crash_ctx.dsisr, crash_ctx.cr);
    if (wiiu_codegen_state)
        wiiu_codegen_state(cg);
    blog("CRASH codegen area=%08x size=%x writable=%u depth=%u switches=%u failures=%u opener=%08x inv_pending=%u "
         "pc_in_area=%d dar_in_area=%d frame=%d run=%s", cg[0], cg[1], cg[2], cg[3], cg[4], cg[5], cg[6], cg[7],
         in_codegen(crash_ctx.srr0), in_codegen(crash_ctx.dar), frame_no, wd_label ? (const char *)wd_label : "-");
    for (i = 0; i < 32; i += 8)
        blog("CRASH r%-2u %08x %08x %08x %08x %08x %08x %08x %08x", i, crash_ctx.gpr[i], crash_ctx.gpr[i + 1],
             crash_ctx.gpr[i + 2], crash_ctx.gpr[i + 3], crash_ctx.gpr[i + 4], crash_ctx.gpr[i + 5],
             crash_ctx.gpr[i + 6], crash_ctx.gpr[i + 7]);
    /* back chain: [sp] = caller's sp, [caller sp + 4] = saved lr */
    sp = crash_ctx.gpr[1];
    for (i = 0; i < 20 && sp && !(sp & 3) && OSIsAddressValid(sp) && OSIsAddressValid(sp + 4); i++) {
        uint32_t next = *(volatile uint32_t *)sp, ra;
        if (!next || (next & 3) || !OSIsAddressValid(next) || !OSIsAddressValid(next + 4))
            break;
        ra = *(volatile uint32_t *)(next + 4);
        blog("CRASH bt %2u sp=%08x ra=%08x%s", i, next, ra, in_codegen(ra) ? " (jit code)" : "");
        sp = next;
    }
    if (crash_ctx.srr0 && !(crash_ctx.srr0 & 3) && OSIsAddressValid(crash_ctx.srr0) && OSIsAddressValid(crash_ctx.srr0 + 28)) {
        volatile uint32_t *c = (volatile uint32_t *)(crash_ctx.srr0 - 16);
        if (OSIsAddressValid((uint32_t)c))
            blog("CRASH code @srr0-16 %08x %08x %08x %08x [%08x] %08x %08x %08x", c[0], c[1], c[2], c[3], c[4], c[5],
                 c[6], c[7]);
    }
    blog("CRASH done (thread parked; reset the console)");
    for (;;)
        OSSleepTicks(OSSecondsToTicks(10));
}

static volatile uint32_t crash_more_srr0, crash_more_dar, crash_more_core;
static void __attribute__((noreturn)) crash_park(void)
{
    blog("CRASH another fault #%u core=%u srr0=%08x dar=%08x (parked)", crash_count, crash_more_core, crash_more_srr0,
         crash_more_dar);
    for (;;)
        OSSleepTicks(OSSecondsToTicks(10));
}

static BOOL crash_cb(OSContext *c, uint32_t type)
{
    uint32_t core = OSGetCoreId();
    if (__atomic_fetch_add(&crash_count, 1, __ATOMIC_SEQ_CST) == 0) {
        memcpy(crash_ctx.gpr, c->gpr, sizeof(crash_ctx.gpr));
        crash_ctx.type = type;
        crash_ctx.core = core;
        crash_ctx.cr = c->cr;
        crash_ctx.lr = c->lr;
        crash_ctx.ctr = c->ctr;
        crash_ctx.srr0 = c->srr0;
        crash_ctx.srr1 = c->srr1;
        crash_ctx.dsisr = c->dsisr;
        crash_ctx.dar = c->dar;
        crash_ctx.thread = OSGetThreadName(OSGetCurrentThread());
        c->srr0 = (uint32_t)crash_report;
    } else {	/* a later fault (another thread, or the report itself): one line, then park */
        crash_more_srr0 = c->srr0;
        crash_more_dar = c->dar;
        crash_more_core = core;
        c->srr0 = (uint32_t)crash_park;
    }
    c->gpr[1] = (uint32_t)(crash_stack[core < 3 ? core : 0] + sizeof(crash_stack[0]) - 64);
    return TRUE;
}
static BOOL crash_dsi(OSContext *c) { return crash_cb(c, OS_EXCEPTION_TYPE_DSI); }
static BOOL crash_isi(OSContext *c) { return crash_cb(c, OS_EXCEPTION_TYPE_ISI); }
static BOOL crash_prog(OSContext *c) { return crash_cb(c, OS_EXCEPTION_TYPE_PROGRAM); }

void crash_install(void)
{
    static int installed;
    if (!crash_handler) {
        if (installed) {	/* an earlier run of this process installed it: back to the default handling */
            OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, NULL);
            OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, NULL);
            OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, NULL);
            installed = 0;
        }
        blog("crash handler off (crash=0)");
        return;
    }
    installed = 1;
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, crash_dsi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, crash_isi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, crash_prog);
}

/* crashtest=N at frame 100: 1 write to NULL (DSI), 2 jump to NULL (ISI), 3 trap (program), 4 write into the codegen
 * area while it is executable (DSI on the console; Cemu doesn't protect the area, so nothing happens there) */
void crash_test_now(int n)
{
    uint32_t cg[8] = { 0 };
    blog("crashtest=%d now", n);
    switch (n) {
    case 1: *(volatile uint32_t *)0 = 1; break;
    case 2: ((void (*)(void))0)(); break;
    case 3: __builtin_trap(); break;
    case 4:
        if (wiiu_codegen_state) {
            wiiu_codegen_state(cg);
            if (cg[0] && !cg[2])
                *(volatile uint32_t *)(cg[0] + cg[1] - 4) = 0;
        }
        blog("crashtest=4: no fault (writable=%u)", cg[2]);
        break;
    }
}

static OSThread hb_thread[3];
static uint8_t hb_stack[3][8 * 1024] __attribute__((aligned(16)));
static int hb_main(int argc, void *argv)
{
    int core = argc;
    unsigned n = 0;
    (void)argv;
    for (;;) {
        OSSleepTicks(OSMillisecondsToTicks(500));
        if (wd_label && hb_on)
            blog("hb c%d n=%u f=%d io=%u", core, n++, frame_no, io_reads);
        else
            n = 0;
    }
    return 0;
}
void hb_start(void)
{
    static int up;
    int c;
    if (!hb_on || up++)
        return;
    for (c = 0; c < 3; c++)
        if (OSCreateThread(&hb_thread[c], hb_main, c, NULL, hb_stack[c] + sizeof(hb_stack[c]), sizeof(hb_stack[c]), 0,
                           (OS_THREAD_ATTRIB_AFFINITY_CPU0 << c) | OS_THREAD_ATTRIB_DETACHED)) {
            OSSetThreadName(&hb_thread[c], "pcsx_bench heartbeat");
            OSResumeThread(&hb_thread[c]);
        }
}

uint64_t bc_last;
/* the last BC_RING frames, for gdb after a console freeze: per entry frame, emu pc, codegen switches, writable,
 * last window opener, GPU queue added, used, time (us, low 32 bits) */
#define BC_RING 64
uint32_t bench_bc_ring[BC_RING * 8];
unsigned bench_bc_pos;
void breadcrumb(void)
{
    uint32_t r[6] = { 0 }, q[8] = { 0 }, cg[8] = { 0 }, *e;
    uint64_t t;
    if (!bc_mode)
        return;
    t = now_us();
    if (pcsx_dbg_regs)
        pcsx_dbg_regs(r);
    if (gpu_async_dbg)
        gpu_async_dbg(q);
    if (wiiu_codegen_state)
        wiiu_codegen_state(cg);
    e = &bench_bc_ring[(bench_bc_pos++ % BC_RING) * 8];
    e[0] = frame_no; e[1] = r[0]; e[2] = cg[4]; e[3] = cg[2]; e[4] = cg[6]; e[5] = q[0]; e[6] = q[1]; e[7] = (uint32_t)t;
    if (bc_mode != 1 || t - bc_last < 50000)
        return;
    bc_last = t;
    blog("bc f=%d pc=%08x sw=%u w=%u op=%08x gq=%u/%u idle=%u wait=%u", frame_no, r[0], cg[4], cg[2], cg[6], q[0], q[1],
         q[2], q[3]);
}
#endif

void log_system(void)
{
#ifdef __WIIU__
    uint32_t free_mem2 = MEMGetTotalFreeSizeForExpHeap(MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2));
    blog("system: core=%u busclock=%u coreclock=%u mem2_free_kb=%u", OSGetCoreId(), OSGetSystemInfo()->busClockSpeed,
         OSGetSystemInfo()->coreClockSpeed, free_mem2 / 1024);
    {
        /* where system functions really are, to name PC samples outside our text ("anchors", as the FBNeo bench) */
        static const char *const names[] = { "DCFlushRange", "DCInvalidateRange", "DCStoreRange", "ICInvalidateRange",
                                              "OSBlockMove", "OSBlockSet", "memcpy", "memset", "OSGetSystemTime",
                                              "OSFastMutex_Lock", "OSFastMutex_Unlock", "OSLockMutex", "OSUnlockMutex",
                                              "OSWaitCond", "OSSignalCond", "OSSignalEvent", "OSWaitEvent",
                                              "OSSwitchSecCodeGenMode", "OSCodegenCopy", "OSGetCodegenVirtAddrRange",
                                              "OSSleepTicks", "OSYieldThread", "__OSLockScheduler", NULL };
        OSDynLoad_Module h;
        char line[900];
        int n = 0, k;
        if (OSDynLoad_Acquire("coreinit.rpl", &h) == OS_DYNLOAD_OK) {
            n = snprintf(line, sizeof(line), "anchors coreinit");
            for (k = 0; names[k] && n < (int)sizeof(line) - 40; k++) {
                void *a = NULL;
                if (OSDynLoad_FindExport(h, OS_DYNLOAD_EXPORT_FUNC, names[k], &a) == OS_DYNLOAD_OK && a)
                    n += snprintf(line + n, sizeof(line) - n, " %s=%08x", names[k], (unsigned)(uintptr_t)a);
                if (n > 200) {	/* keep log lines short */
                    blog("%s", line);
                    n = snprintf(line, sizeof(line), "anchors coreinit");
                }
            }
            blog("%s", line);
        }
    }
    {
        /* uncontended lock/unlock cost (the async GPU handoff takes rthreads' OSFastMutex ~500x per frame): times
         * the "agpu locks=" counts give its cost per frame */
        static OSFastMutex fm;
        static OSMutex m;
        const int N = 100000;
        OSTime t0, t1, t2;
        int k;
        OSFastMutex_Init(&fm, "probe");
        OSInitMutex(&m);
        t0 = OSGetSystemTime();
        for (k = 0; k < N; k++) {
            OSFastMutex_Lock(&fm);
            OSFastMutex_Unlock(&fm);
        }
        t1 = OSGetSystemTime();
        for (k = 0; k < N; k++) {
            OSLockMutex(&m);
            OSUnlockMutex(&m);
        }
        t2 = OSGetSystemTime();
        blog("probe locks pairs=%d fastmutex_ns=%u mutex_ns=%u", N,
             (unsigned)(OSTicksToNanoseconds(t1 - t0) / N), (unsigned)(OSTicksToNanoseconds(t2 - t1) / N));
    }
#endif
}

#ifdef __WIIU__
/* after a cold boot the app can start before the console has its address, and the UDP log of that launch is lost:
 * connect and wait for an address first (bounded, 30 s); returns the time waited in ms, *ip = 0 if none came */
int bench_net_wait(uint32_t *ip_out)
{
    uint32_t ip = 0;
    int ms = 0;
    ACInitialize();
    ACConnect();
    while (NNResult_IsFailure(ACGetAssignedAddress(&ip)) || !ip) {
        if (ms >= 30000)
            break;
        OSSleepTicks(OSMillisecondsToTicks(250));
        ms += 250;
    }
    *ip_out = ip;
    return ms;
}
#endif
