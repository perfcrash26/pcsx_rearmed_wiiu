/* pcsx_bench: per-core load (idle spinners), PC sampler and the periodic stats/prof lines */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sched.h>

#include "bench.h"

/* ---- per-core utilisation: lowest-priority spinners count idle time on each core ---- */

#ifdef __WIIU__
static volatile uint64_t idle_ticks[3];
volatile int spin_stop;
static OSThread spinner[3];
static uint8_t spinner_stack[3][16 * 1024] __attribute__((aligned(16)));

static volatile int samp2_want, samp2_armed;   /* sampler=2: core-2 alarm, armed by core 2's spinner */
static void samp2_arm(int on);

static int spinner_main(int core, void *argv)
{
    OSTime last = OSGetSystemTime();
    const OSTime gap = OSMicrosecondsToTicks(20);   /* a longer gap means something else ran on this core */
    (void)argv;
    while (!spin_stop) {
        OSTime t = OSGetSystemTime();
        if (core == 2 && samp2_want != samp2_armed) {
            samp2_arm(samp2_want);   /* an alarm fires on the core that set it */
            samp2_armed = samp2_want;
        }
        if (t - last < gap)
            idle_ticks[core] += t - last;
        last = t;
    }
    return 0;
}

void spinners_start(void)
{
    static const OSThreadAttributes aff[3] = { OS_THREAD_ATTRIB_AFFINITY_CPU0, OS_THREAD_ATTRIB_AFFINITY_CPU1,
                                               OS_THREAD_ATTRIB_AFFINITY_CPU2 };
    int c;
    for (c = 0; c < 3; c++) {
        OSCreateThread(&spinner[c], spinner_main, c, NULL, spinner_stack[c] + sizeof(spinner_stack[c]),
                       sizeof(spinner_stack[c]), 31, aff[c]);
        OSSetThreadName(&spinner[c], "pcsx idle");
        OSResumeThread(&spinner[c]);
    }
}

/* ---- PC sampler: a periodic alarm on the emulation core; ctx is the interrupted context ---- */

#define SAMP_SLOTS 65536
static uint32_t samp_pc[SAMP_SLOTS], samp_cnt[SAMP_SLOTS];
static uint32_t samp_lr[SAMP_SLOTS], samp_lr_cnt[SAMP_SLOTS];
static uint32_t samp_bucket[BP_NUM];
static volatile uint32_t samp_n, samp_lost;
static volatile int samp_active;
static OSAlarm samp_alarm;

static void samp_add(uint32_t *keys, uint32_t *counts, uint32_t key)
{
    uint32_t i = (key >> 2) * 2654435761u % SAMP_SLOTS, n;
    for (n = 0; n < 64; n++, i = (i + 1) % SAMP_SLOTS) {
        if (keys[i] == key) {
            counts[i]++;
            return;
        }
        if (!keys[i]) {
            keys[i] = key;
            counts[i] = 1;
            return;
        }
    }
    samp_lost++;
}

/* a sample in system code (coreinit, 0x01000000-0x017fffff): walk the PowerPC back chain to the first return
 * address in our own code (0x02000000+), so the report can name who called into the system */
static uint32_t samp_sys[SAMP_SLOTS], samp_sys_cnt[SAMP_SLOTS];
static uint32_t samp2_sys[SAMP_SLOTS], samp2_sys_cnt[SAMP_SLOTS];

static uint32_t samp_sys_caller(OSContext *ctx)
{
    OSThread *t = OSGetCurrentThread();
    uint32_t sp, lo, hi, i;
    if (!t)
        return 0;
    hi = (uint32_t)t->stackStart;
    lo = (uint32_t)t->stackEnd;
    if (lo > hi) {
        uint32_t x = lo;
        lo = hi;
        hi = x;
    }
    sp = ctx->gpr[1];
    for (i = 0; i < 8; i++) {
        uint32_t frame, ret;
        if (sp < lo || sp + 8 > hi || (sp & 3))
            return 0;
        frame = *(volatile uint32_t *)sp;
        if (frame < lo || frame + 8 > hi || frame <= sp)
            return 0;
        ret = *(volatile uint32_t *)(frame + 4);
        if (ret >= 0x02000000 && ret < 0x10000000)
            return ret;
        sp = frame;
    }
    return 0;
}

static void samp_cb(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t pc, lr;
    (void)alarm;
    if (!samp_active || !ctx)
        return;
    pc = ctx->srr0;
    lr = ctx->lr;
    if (pc & 3)                      /* Cemu keeps srr0 byte-swapped; a real PC is word aligned */
        pc = __builtin_bswap32(pc);
    if (lr & 3)
        lr = __builtin_bswap32(lr);
    samp_add(samp_pc, samp_cnt, pc);
    samp_add(samp_lr, samp_lr_cnt, lr);
    if (pc >= 0x01000000 && pc < 0x01800000) {
        uint32_t c = (lr >= 0x02000000 && lr < 0x10000000) ? lr : samp_sys_caller(ctx);
        samp_add(samp_sys, samp_sys_cnt, c ? c : 1);
    }
    samp_bucket[bp_current()]++;
    samp_n++;
}

/* core 2 (GPU thread): own tables, no buckets (the bucket stack belongs to core 1) */
static uint32_t samp2_pc[SAMP_SLOTS], samp2_cnt[SAMP_SLOTS], samp2_lr[SAMP_SLOTS], samp2_lr_cnt[SAMP_SLOTS];
static volatile uint32_t samp2_n;
static OSAlarm samp2_alarm;

static void samp2_cb(OSAlarm *alarm, OSContext *ctx)
{
    uint32_t pc, lr;
    (void)alarm;
    if (!ctx)
        return;
    pc = ctx->srr0;
    lr = ctx->lr;
    if (pc & 3)
        pc = __builtin_bswap32(pc);
    if (lr & 3)
        lr = __builtin_bswap32(lr);
    samp_add(samp2_pc, samp2_cnt, pc);
    samp_add(samp2_lr, samp2_lr_cnt, lr);
    if (pc >= 0x01000000 && pc < 0x01800000) {
        uint32_t c = (lr >= 0x02000000 && lr < 0x10000000) ? lr : samp_sys_caller(ctx);
        samp_add(samp2_sys, samp2_sys_cnt, c ? c : 1);
    }
    samp2_n++;
}

static void samp2_arm(int on)
{
    if (on) {
        OSTime iv = OSNanosecondsToTicks(1000000000ull / (unsigned)sampler_hz);
        OSCreateAlarm(&samp2_alarm);
        OSSetPeriodicAlarm(&samp2_alarm, OSGetTime() + iv, iv, samp2_cb);
    } else
        OSCancelAlarm(&samp2_alarm);
}

void samp_start(void)
{
    OSTime iv = OSNanosecondsToTicks(1000000000ull / (unsigned)sampler_hz);
    memset(samp_pc, 0, sizeof(samp_pc));
    memset(samp_cnt, 0, sizeof(samp_cnt));
    memset(samp_lr, 0, sizeof(samp_lr));
    memset(samp_lr_cnt, 0, sizeof(samp_lr_cnt));
    memset(samp_bucket, 0, sizeof(samp_bucket));
    memset(samp_sys, 0, sizeof(samp_sys));
    memset(samp_sys_cnt, 0, sizeof(samp_sys_cnt));
    samp_n = samp_lost = 0;
    if (sampler_on == 2) {
        memset(samp2_pc, 0, sizeof(samp2_pc));
        memset(samp2_cnt, 0, sizeof(samp2_cnt));
        memset(samp2_lr, 0, sizeof(samp2_lr));
        memset(samp2_lr_cnt, 0, sizeof(samp2_lr_cnt));
        memset(samp2_sys, 0, sizeof(samp2_sys));
        memset(samp2_sys_cnt, 0, sizeof(samp2_sys_cnt));
        samp2_n = 0;
        samp2_want = 1;
    }
    OSCreateAlarm(&samp_alarm);
    samp_active = 1;
    OSSetPeriodicAlarm(&samp_alarm, OSGetTime() + iv, iv, samp_cb);   /* fires on this (the emulation) core */
}

/* dump "samp" lines, 24 pc:count pairs each, paced so the UDP link keeps up */
static void samp_dump_table(const char *label, const char *kind, uint32_t *keys, uint32_t *counts)
{
    char line[1200];
    int n = 0, len = 0, i, lines = 0;
    for (i = 0; i < SAMP_SLOTS; i++) {
        if (!keys[i])
            continue;
        len += snprintf(line + len, sizeof(line) - len, " %x:%u", keys[i], counts[i]);
        if (++n == 24) {
            blog("samp %s %s #%d%s", label, kind, lines, line);
            n = len = 0;
            if (++lines % 8 == 0)
                OSSleepTicks(OSMillisecondsToTicks(4));
        }
    }
    if (n)
        blog("samp %s %s #%d%s", label, kind, lines, line);
    blog("samp %s %s_lines=%d", label, kind, lines + (n ? 1 : 0));
}

/* samples in Lightrec's generated code, by PS1 block (the block table is in pcsx_prof.c) */
#define JIT_TOP 400
static uint32_t jit_key[SAMP_SLOTS], jit_cnt[SAMP_SLOTS];

static int cnt_desc(const void *a, const void *b)
{
    uint32_t x = jit_cnt[*(const uint32_t *)a], y = jit_cnt[*(const uint32_t *)b];
    return x < y ? 1 : x > y ? -1 : 0;
}

static void samp_dump_jit(const char *label)
{
    static uint32_t order[SAMP_SLOTS];
    uint32_t i, n = 0, in_jit = 0, blocks = 0;
    char line[1200];
    int len = 0, k = 0;
    bp_jit_prepare();
    memset(jit_key, 0, sizeof(jit_key));
    memset(jit_cnt, 0, sizeof(jit_cnt));
    for (i = 0; i < SAMP_SLOTS; i++) {
        uint32_t g;
        if (!samp_pc[i] || !(g = bp_jit_lookup(samp_pc[i], NULL)))
            continue;
        in_jit += samp_cnt[i];
        {
            uint32_t h = (g >> 2) * 2654435761u % SAMP_SLOTS, t;
            for (t = 0; t < 64; t++, h = (h + 1) % SAMP_SLOTS) {
                if (jit_key[h] == g) { jit_cnt[h] += samp_cnt[i]; break; }
                if (!jit_key[h]) { jit_key[h] = g; jit_cnt[h] = samp_cnt[i]; blocks++; break; }
            }
        }
    }
    for (i = 0; i < SAMP_SLOTS; i++)
        if (jit_key[i])
            order[n++] = i;
    qsort(order, n, sizeof(order[0]), cnt_desc);
    blog("samp %s jit_summary in_jit=%u of %u blocks_sampled=%u blocks_compiled=%u", label, in_jit, samp_n, blocks,
         bp_jit_count());
    for (i = 0; i < n && i < JIT_TOP; i++) {
        len += snprintf(line + len, sizeof(line) - len, " %x:%u", jit_key[order[i]], jit_cnt[order[i]]);
        if (++k == 24) {
            blog("samp %s jit%s", label, line);
            k = len = 0;
            OSSleepTicks(OSMillisecondsToTicks(2));
        }
    }
    if (k)
        blog("samp %s jit%s", label, line);
}

void samp_stop_and_dump(const char *label)
{
    int b;
    char line[600];
    int len = 0;
    samp_active = 0;
    OSCancelAlarm(&samp_alarm);
    for (b = 0; b < BP_NUM; b++)
        len += snprintf(line + len, sizeof(line) - len, " %s=%u", bp_name(b), samp_bucket[b]);
    blog("samp %s summary n=%u lost=%u hz=%d%s", label, samp_n, samp_lost, sampler_hz, line);
    samp_dump_table(label, "pc", samp_pc, samp_cnt);
    samp_dump_table(label, "lr", samp_lr, samp_lr_cnt);
    samp_dump_table(label, "sys", samp_sys, samp_sys_cnt);
    samp_dump_jit(label);
    if (samp2_want) {
        char l2[200];
        int i;
        samp2_want = 0;
        for (i = 0; i < 200 && samp2_armed; i++)   /* core 2's spinner disarms it once core 2 has idle time */
            OSSleepTicks(OSMillisecondsToTicks(5));
        snprintf(l2, sizeof(l2), "%s@c2", label);
        blog("samp %s summary n=%u lost=%u hz=%d disarmed=%d", l2, samp2_n, samp_lost, sampler_hz, !samp2_armed);
        samp_dump_table(l2, "pc", samp2_pc, samp2_cnt);
        samp_dump_table(l2, "lr", samp2_lr, samp2_lr_cnt);
        samp_dump_table(l2, "sys", samp2_sys, samp2_sys_cnt);
        blog("samp %s end", l2);
    }
    blog("samp %s end", label);
}
#endif

/* ---- stats ---- */

uint64_t win_t0;
static uint64_t win_frames0, win_idle0[3];
static uint64_t win_bp0[BP_NUM];

void stats_window_reset(void)
{
    int c;
    win_t0 = now_us();
    win_frames0 = frame_no;
#ifdef __WIIU__
    for (c = 0; c < 3; c++)
        win_idle0[c] = idle_ticks[c];
#else
    (void)c;
#endif
    bp_snapshot(win_bp0);
}

void stats_window_emit(const char *label, double fps_target)
{
    char line[1200];
    int len, b, c;
    uint64_t t = now_us(), dt = t - win_t0, bp[BP_NUM], bp_total = 0;
    double frames = (double)(frame_no - win_frames0);
    double fps = dt ? frames * 1e6 / dt : 0;
    len = snprintf(line, sizeof(line), "stats %s f=%d fps=%.2f speed=%.1f", label, frame_no, fps,
                   fps_target > 0 ? fps * 100.0 / fps_target : 0);
#ifdef __WIIU__
    for (c = 0; c < 3; c++) {
        uint64_t idle = OSTicksToMicroseconds(idle_ticks[c] - win_idle0[c]);
        double busy = dt ? 100.0 - idle * 100.0 / dt : 0;
        len += snprintf(line + len, sizeof(line) - len, " c%d=%.1f", c, busy < 0 ? 0 : busy);
    }
#else
    (void)c;
#endif
#ifdef __WIIU__
    if (present_on)
        len += present_stats(line + len, sizeof(line) - len, dt);
    if (present_on && present_thread_active())
        len += present_thread_stats(line + len, sizeof(line) - len);
#endif
    bp_snapshot(bp);
    for (b = 0; b < BP_NUM; b++)
        bp_total += bp[b] - win_bp0[b];
    if (bp_total) {
        len += snprintf(line + len, sizeof(line) - len, " |");
        for (b = 0; b < BP_NUM; b++) {
            uint64_t d = bp[b] - win_bp0[b];
            if (d)
                len += snprintf(line + len, sizeof(line) - len, " %s=%.1f", bp_name(b), d * 100.0 / dt / bp_ticks_per_us());
        }
    }
    blog("%s", line);
    if (gpulib_flip_stats) {
        static unsigned int fs0[7];
        blog("lace %s flips=%u draw2disp=%u ilace=%u dheight=%u lace_render=%u written=%u same_buf=%u", label,
             gpulib_flip_stats[0] - fs0[0], gpulib_flip_stats[1] - fs0[1], gpulib_flip_stats[2] - fs0[2],
             gpulib_flip_stats[3] - fs0[3], gpulib_flip_stats[4] - fs0[4], gpulib_flip_stats[5] - fs0[5],
             gpulib_flip_stats[6] - fs0[6]);
        memcpy(fs0, gpulib_flip_stats, sizeof(fs0));
    }
    if (gpu_async_stats) {
        static unsigned int as0[5];
        blog("agpu %s kicks=%u gpu_sleeps=%u emu_waits=%u locks_emu=%u locks_gpu=%u", label, gpu_async_stats[0] - as0[0],
             gpu_async_stats[1] - as0[1], gpu_async_stats[2] - as0[2], gpu_async_stats[3] - as0[3], gpu_async_stats[4] - as0[4]);
        memcpy(as0, gpu_async_stats, sizeof(as0));
    }
    if (&lightrec_defer_stats && lightrec_defer_max) {
        static unsigned int ds0[4];
        blog("defer %s deferred=%u interp=%u hot=%u idle=%u", label, lightrec_defer_stats[0] - ds0[0],
             lightrec_defer_stats[1] - ds0[1], lightrec_defer_stats[2] - ds0[2], lightrec_defer_stats[3] - ds0[3]);
        memcpy(ds0, lightrec_defer_stats, sizeof(ds0));
    }
    if (pcdump_on && pcsx_dbg_regs) {
        uint32_t r[6];
        pcsx_dbg_regs(r);
        blog("pc %s pc=%08x ra=%08x v0=%08x sr=%08x istat=%08x imask=%08x", label, r[0], r[1], r[2], r[3], r[4], r[5]);
        if (&pcsx_pc_ring && pcdump_on == 2) {
            static int dumped;
            int k;
            if (!dumped++)
                for (k = 0; k < 256; k += 8) {
                    unsigned n0 = pcsx_pc_n + k;
                    blog("ring %s %08x %08x %08x %08x %08x %08x %08x %08x", label, pcsx_pc_ring[n0 & 255],
                         pcsx_pc_ring[(n0 + 1) & 255], pcsx_pc_ring[(n0 + 2) & 255], pcsx_pc_ring[(n0 + 3) & 255],
                         pcsx_pc_ring[(n0 + 4) & 255], pcsx_pc_ring[(n0 + 5) & 255], pcsx_pc_ring[(n0 + 6) & 255],
                         pcsx_pc_ring[(n0 + 7) & 255]);
                }
        }
    }
    if (split_req && &gpu_async_split_stats) {
        static unsigned int ss0[4];
        blog("splitstat %s hazards=%u barriers=%u a_waits=%u b_waits=%u", label, gpu_async_split_stats[0] - ss0[0],
             gpu_async_split_stats[1] - ss0[1], gpu_async_split_stats[2] - ss0[2], gpu_async_split_stats[3] - ss0[3]);
        memcpy(ss0, gpu_async_split_stats, sizeof(ss0));
    }
    if (snap_on) {
        blog("snap %s queued=%u drops=%u syncs=%u", label, snap_queued, snap_drops, snap_syncs);
        snap_queued = snap_drops = snap_syncs = 0;
    }
#ifdef __WIIU__
    if (wiiu_codegen_switches && wiiu_codegen_switch_ticks) {
        /* codegen-area RW/RX switches (each a system call) in this window, and the time they took */
        static unsigned last_sw;
        static uint64_t last_t;
        unsigned sw = wiiu_codegen_switches();
        uint64_t tk = wiiu_codegen_switch_ticks();
        blog("codegen %s switches=%u ms=%.2f", label, sw - last_sw, OSTicksToMicroseconds(tk - last_t) / 1000.0);
        last_sw = sw;
        last_t = tk;
    }
    if (audio_on) {	/* own line: the stats line is near the ~256-character log limit */
        char al[300];
        if (audio_ax_stats(al, sizeof(al)))
            blog("aud %s%s", label, al + 4);
    }
#endif
    if (bp_enabled()) {
        bp_counters_line(label);
        bp_gwait_line(label);
        bp_gthr_line(label);
        bp_cdwait_line(label);
    }
    stats_window_reset();
}
