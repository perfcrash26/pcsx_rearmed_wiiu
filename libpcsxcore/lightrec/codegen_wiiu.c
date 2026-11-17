/*
 * Wii U: Lightrec's code buffer in the system codegen area (build with WIIU_CODEGEN=1).
 *
 * Under Aroma the old 0x00802000 RWX range of the homebrew launcher is not available to RPX apps. The
 * codegen area is, but it is either writable or executable, never both; OSSwitchSecCodeGenMode flips it
 * and only works on the codegen core. Lightrec calls lightrec_code_write_begin/end (nested) around every
 * write to its code buffer (emitting a block, its allocator's in-pool metadata, pool create/destroy), so the
 * area is writable only then. Emitted code is flushed from the data cache by lightrec_code_inv while still
 * writable; the instruction cache lines are invalidated after the switch back to executable.
 * Because only the codegen core (core 1) may switch the area, every compile runs on the emulation thread there:
 * Lightrec's threaded compiler can't be used, so compiles past a per-frame budget are deferred instead.
 */
#if defined(HW_WUP) && defined(WIIU_CODEGEN)
#include <stdint.h>
#include <stdio.h>
#include <coreinit/cache.h>
#include <coreinit/codegen.h>
#include <coreinit/core.h>
#include <coreinit/time.h>
#include "mem.h"

static uint8_t *area;
static uint32_t area_size;
static int depth, writable = 1;	/* the area starts out writable */
static uintptr_t inv_lo = UINTPTR_MAX, inv_hi;
static unsigned switches, failures;
#ifdef WIIU_DIAG	/* diag builds: switch cost and window openers for the bench and its crash report */
static uint64_t switch_ticks;	/* time spent in OSSwitchSecCodeGenMode (a system call) */
static uintptr_t open_ra;	/* who opened the current (or last) write window, for the crash report */
static void note_opener(uintptr_t ra);
#define DIAG_TICK(t_) OSTick t_ = OSGetSystemTick()
#define DIAG_TICKS_ADD(t_) (switch_ticks += (uint32_t)(OSGetSystemTick() - (t_)))
#else
#define note_opener(ra_) do { } while (0)
#define DIAG_TICK(t_) do { } while (0)
#define DIAG_TICKS_ADD(t_) do { } while (0)
#endif

/* the last CG_RING mode switches, for debugging with gdb (plain stores, no system calls):
 * per entry tick (low 32 bits), caller, new mode (1 = RW, 0 = RX), switch number */
#define CG_RING 64
uint32_t wiiu_cg_ring[CG_RING * 4];
unsigned wiiu_cg_ring_pos;
static inline void cg_note(int w, uintptr_t ra)
{
	uint32_t *e = &wiiu_cg_ring[(wiiu_cg_ring_pos++ % CG_RING) * 4];
	e[0] = (uint32_t)OSGetSystemTick();
	e[1] = (uint32_t)ra;
	e[2] = w;
	e[3] = switches;
}

void *wiiu_codegen_area(uint32_t *size)
{
	if (!area) {
		void *a = NULL;
		uint32_t s = 0;
		OSGetCodegenVirtAddrRange(&a, &s);
		area = a;
		area_size = s;
		printf("lightrec: codegen area %p size 0x%x, codegen core %d, this core %d\n", a, s,
		       (int)OSGetCodegenCore(), (int)OSGetCoreId());
	}
	*size = area_size;
	return area;
}

static void set_writable(int w, uintptr_t ra)
{
	if (writable == w)
		return;
	cg_note(w, ra);
	/* nonzero means success (hardware returns a pointer-like value) */
	DIAG_TICK(t0);
	if (!OSSwitchSecCodeGenMode(w ? CODEGEN_RW_ : CODEGEN_R_X) && failures++ < 10)
		printf("lightrec: codegen switch to %s failed\n", w ? "RW" : "RX");
	DIAG_TICKS_ADD(t0);
	writable = w;
	switches++;
}

void __attribute__((noinline)) lightrec_code_write_begin(void)
{
	if (depth++ == 0) {
		uintptr_t ra = (uintptr_t)__builtin_return_address(0);
		note_opener(ra);
		set_writable(1, ra);
	}
}

#ifdef WIIU_DIAG
/* which callers open write windows (outermost only): return address -> count, for debugging */
#define CG_SITES 12
static uintptr_t site_ra[CG_SITES];
static unsigned site_n[CG_SITES];

static void note_opener(uintptr_t ra)
{
	int i;
	open_ra = ra;
	for (i = 0; i < CG_SITES; i++)
		if (site_ra[i] == ra || !site_ra[i]) {
			site_ra[i] = ra;
			site_n[i]++;
			break;
		}
}

/* " ra=count ..." of the window openers so far (then reset) */
int wiiu_codegen_sites(char *out, int size)
{
	int i, n = 0;
	for (i = 0; i < CG_SITES && site_ra[i] && n < size - 24; i++) {
		n += snprintf(out + n, size - n, " %08x=%u", (unsigned)site_ra[i], site_n[i]);
		site_ra[i] = 0;
		site_n[i] = 0;
	}
	return n;
}
#endif

void __attribute__((noinline)) lightrec_code_write_end(void)
{
	if (--depth > 0)
		return;
	depth = 0;
	set_writable(0, (uintptr_t)__builtin_return_address(0));
	if (inv_lo < inv_hi) {
		ICInvalidateRange((void *)inv_lo, inv_hi - inv_lo);
		inv_lo = UINTPTR_MAX;
		inv_hi = 0;
	}
}

/* lightrec ops.code_inv: called right after a block is emitted (area still writable) */
void lightrec_code_inv(void *ptr, uint32_t len)
{
	uintptr_t lo = (uintptr_t)ptr & ~31u, hi = ((uintptr_t)ptr + len + 31) & ~31u;
	DCFlushRange((void *)lo, hi - lo);
	if (lo < inv_lo)
		inv_lo = lo;
	if (hi > inv_hi)
		inv_hi = hi;
}

#ifdef WIIU_DIAG
unsigned wiiu_codegen_switches(void) { return switches; }

/* for debugging: area, size, writable, depth, switches, failures, last window opener,
 * pending icache range */
void wiiu_codegen_state(uint32_t *o)
{
	o[0] = (uint32_t)(uintptr_t)area;
	o[1] = area_size;
	o[2] = writable;
	o[3] = depth;
	o[4] = switches;
	o[5] = failures;
	o[6] = open_ra;
	o[7] = inv_lo < inv_hi ? (uint32_t)(inv_hi - inv_lo) : 0;
}
uint64_t wiiu_codegen_switch_ticks(void) { return switch_ticks; }
#endif
#endif
