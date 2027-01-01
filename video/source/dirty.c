/*
 * SW2XBOX video: guest-RAM write tracking by page contents (in place of native/hle/dirty.c).
 *
 * hakuX's tracking write-protects guest pages (mprotect) and takes the faults; Horizon has
 * neither. Here a clean page is watched in the JIT's page table (vm.h NC_PT_WATCH): the
 * guest's first store to it takes the slow path, which calls watch_hit (the first-write
 * barrier, the page marked written and unwatched) and then runs the store. Host writes
 * mark pages as before (hle_host_mem_set_dirty). SW2XBOX_DIRTY=hash: a page counts as
 * written when its contents' hash changed since it was cleaned (the first fix, for
 * comparison). (Always dirty, before that, re-uploaded every render target from guest
 * RAM at each use: the GPU's frames were replaced by the zeros there.)
 */
#include "hw/xbox/hle/mem/barrier.h"
#include "native/core/core.h"
#include "native/hle/hle_native.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static NcVm *g_vm;
NcVm *g_vm_spy;      /* bring-up (r66): video.c reads the spied byte */
static bool g_hashing;       /* SW2XBOX_DIRTY=hash */
static uint64_t *g_hash;     /* per page: the hash when last cleaned */
static uint8_t *g_state;     /* per page: 0 never cleaned, 1 clean (hash valid), 2 marked written */

static uint64_t page_hash(uint32_t pa)
{
    const uint64_t *w = (const uint64_t *)(g_vm->ram + pa);
    uint64_t a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
    for (unsigned i = 0; i < 4096 / 8; i += 2) {
        a = (a ^ w[i]) * 0xFF51AFD7ED558CCDull;
        b = (b ^ w[i + 1]) * 0xC4CEB9FE1A85EC53ull;
        a ^= a >> 29;
        b ^= b >> 31;
    }
    return a ^ (b * 31);
}

static bool in_ram(uint32_t pa, uint32_t len)
{
    return g_vm && (uint64_t)pa + len <= g_vm->ram_size;
}

/* ---- watched pages ---- */

static void watch_hit(uint32_t va)
{
    const uint32_t pte = g_vm->pte[va / 4096];
    if (!(pte & NC_PTE_VALID)) {
        return;
    }
    const uint32_t pa = pte & ~4095u;
    if (pa >= g_vm->ram_size) {
        return;
    }
    if (__atomic_load_n(&g_vm->wp[pa / 4096], __ATOMIC_ACQUIRE) == NC_WP_CLEAN) {
        hle_mem_first_write(pa, 4);
    }
    __atomic_store_n(&g_vm->wp[pa / 4096], NC_WP_WRITTEN, __ATOMIC_RELEASE);
    nc_vm_watch_pa(g_vm, pa, false);
}

/* device writes reported (sw2_dirty_stats logs them): calls, pages, pages that held code */
static uint64_t g_dma_calls, g_dma_pages, g_dma_code;

static void dma_wrote(uint32_t pa, uint32_t len)
{
    if (!len || !in_ram(pa, len)) {
        return;
    }
    const uint32_t first = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096);
    uint32_t code = 0;
    for (uint32_t p = first; g_vm->code && p <= last; p++) {
        code += __atomic_load_n(&g_vm->code[p], __ATOMIC_ACQUIRE) != 0;
    }
    __atomic_fetch_add(&g_dma_calls, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_dma_pages, last - first + 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_dma_code, code, __ATOMIC_RELAXED);
    hle_host_mem_set_dirty(pa, len);
    /* logged every 2 s while there are any (the guest CPU's thread: kernel/io.c, vm.c relocate) */
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    static uint64_t last_log;
    if (now - last_log >= 2000000000ull) {
        last_log = now;
        nc_log("sw2-dirty", "device writes reported: %llu calls, %llu pages, %llu of them held code (dropped)",
               (unsigned long long)__atomic_exchange_n(&g_dma_calls, 0, __ATOMIC_RELAXED),
               (unsigned long long)__atomic_exchange_n(&g_dma_pages, 0, __ATOMIC_RELAXED),
               (unsigned long long)__atomic_exchange_n(&g_dma_code, 0, __ATOMIC_RELAXED));
    }
}

/* ---- small render targets' readbacks (pbdraw.c writeback) and memory the guest gives up ----
 * A small target's pixels go back into guest memory one submission after the guest moved off it.
 * Super Monkey Ball Deluxe's level transition frees such a target and allocates the next, larger
 * one each step; the allocation moves heap pages onto the memory just freed, and the readback
 * then landed on them: a table of model pointers held ff000000, opaque black (crashes entering a
 * level). SW2XBOX_LANDFIX=0: as before, each case logged (A/B). */
unsigned hle_tl_land_drop(uint32_t pa, uint32_t len);
static bool g_landfix = true;
static unsigned g_land_dropped, g_land_skipped, g_move_waits;

static void land_note(const char *what, uint32_t pa, uint32_t len, unsigned n)
{
    if (n <= 16 || !(n & (n - 1))) {
        nc_log("sw2-land", "%s: %08x+%x (#%u)%s", what, pa, len, n, g_landfix ? "" : " [fix off]");
    }
}

static void mem_freed(uint32_t pa, uint32_t len)
{
    const unsigned n = hle_tl_land_drop(pa, len);
    if (n) {
        land_note("readback dropped, its memory was freed", pa, len, g_land_dropped += n);
    }
}

static void mem_settle(uint32_t pa, uint32_t len)
{
    const uint64_t v = hle_mem_write_fence(pa, len);
    if (v) {
        land_note(g_landfix ? "page move waited for the GPU" : "page moved under GPU work", pa, len, ++g_move_waits);
        if (g_landfix) {
            hle_mem_wait_fence(v);
        }
    }
}

/* Whether [pa, pa + len) can still be a render target's: its pages allocated, and none of them
 * virtual memory's (movable: a target's are contiguous, or locked). Decode thread. */
bool sw2_target_memory(uint32_t pa, uint32_t len)
{
    if (!len || !in_ram(pa, len)) {
        return true;
    }
    for (uint32_t p = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096); p <= last; p++) {
        if (!g_vm->page_used[p] || (g_vm->rmap[p] && !g_vm->pin[p])) {
            land_note("readback skipped, its memory has another owner", pa, len, ++g_land_skipped);
            return !g_landfix;
        }
    }
    return true;
}

void nc_hle_dirty_init(NcVm *vm)
{
    g_vm = vm;
    g_vm_spy = vm;
    const char *e = getenv("SW2XBOX_DIRTY");
    g_hashing = e && !strcmp(e, "hash");
    if (!g_hashing) {
        nc_vm_watch_hit = watch_hit;
        /* Device writes through the RAM view reported (nc_vm_dma.wrote): an overlapped
         * disc read's completion, a read in place once it has landed (kernel/io.c), a page
         * moved. Unset, none of them marked its pages written, and a texture defined from
         * that memory before stayed as it was: DOA3 streams each character-select face into
         * one buffer, and Hitomi's showed what was there before it (blue). The first-write
         * barrier's fence and wait (the GPU still reading the pages) are not set: as before. */
        nc_vm_dma.wrote = dma_wrote;
        const char *lf = getenv("SW2XBOX_LANDFIX");
        g_landfix = !(lf && !strcmp(lf, "0"));
        nc_vm_dma.settle = mem_settle;
        if (g_landfix) {
            nc_vm_dma.freed = mem_freed;
        }
        return;
    }
    const uint32_t pages = vm->ram_size / 4096;
    g_hash = calloc(pages, sizeof(*g_hash));
    g_state = calloc(pages, 1);
    if (!g_hash || !g_state) {
        free(g_hash);
        free(g_state);
        g_hash = NULL;
        g_state = NULL;
    }
}
bool hle_host_mem_dirty(uint32_t pa)
{
    if (!in_ram(pa, 1)) {
        return true;
    }
    const uint32_t p = pa / 4096;
    if (!g_hashing) {
        return __atomic_load_n(&g_vm->wp[p], __ATOMIC_ACQUIRE) != NC_WP_CLEAN;
    }
    return __atomic_load_n(&g_state[p], __ATOMIC_ACQUIRE) != 1 || page_hash(p * 4096) != g_hash[p];
}
/* bring-up: pages hashed, by caller (video.c logs them every 2 s) */
uint64_t g_sw2_hashed, g_sw2_hash_ns;
static struct { void *ra; uint64_t pages, calls; } g_by[8];

void sw2_dirty_stats(void (*logf)(const char *fmt, ...))
{
    for (int i = 0; i < 8 && g_by[i].ra; i++) {
        logf("dirty: caller %p: %llu calls %llu pages", g_by[i].ra, (unsigned long long)g_by[i].calls,
             (unsigned long long)g_by[i].pages);
        g_by[i].calls = g_by[i].pages = 0;
    }
}

static void count(void *ra, uint32_t pages)
{
    for (int i = 0; i < 8; i++) {
        if (!g_by[i].ra || g_by[i].ra == ra) {
            g_by[i].ra = ra;
            g_by[i].calls++;
            g_by[i].pages += pages;
            return;
        }
    }
}

bool hle_host_mem_test_and_clear(uint32_t pa, uint32_t len)
{
    if (len && in_ram(pa, len)) {
        count(__builtin_return_address(0), (uint32_t)(((uint64_t)pa + len - 1) / 4096 - pa / 4096 + 1));
    }
    if (!len || !in_ram(pa, len)) {
        return true;
    }
    bool any = false;
    if (!g_hashing) {
        for (uint32_t p = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096); p <= last; p++) {
            /* clean, then watched: a store in between is missed (a short window; mprotect had none) */
            if (__atomic_exchange_n(&g_vm->wp[p], NC_WP_CLEAN, __ATOMIC_ACQ_REL) != NC_WP_CLEAN) {
                any = true;
                nc_vm_watch_pa(g_vm, p * 4096, true);
            }
        }
        return any;
    }
    for (uint32_t p = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096); p <= last; p++) {
        const uint8_t st = __atomic_exchange_n(&g_state[p], 1, __ATOMIC_ACQ_REL);
        const uint64_t h = page_hash(p * 4096);
        any |= st != 1 || h != g_hash[p];
        g_hash[p] = h;
    }
    return any;
}
void hle_host_mem_set_dirty(uint32_t pa, uint32_t len)
{
    if (!len || !in_ram(pa, len)) {
        return;
    }
    {
        extern uint32_t g_sw2_spy_pa;
        if (g_sw2_spy_pa && g_sw2_spy_pa / 4096 >= pa / 4096 && g_sw2_spy_pa / 4096 <= (pa + len - 1) / 4096) {
            nc_log("sw2-spy", "host write %08x+%u from %p", pa, len, __builtin_return_address(0));
        }
    }
    if (!g_hashing) {
        hle_mem_host_wrote(pa, len);    /* its cache lines, before the GPU reads them */
        for (uint32_t p = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096); p <= last; p++) {
            nc_vm_code_written(g_vm, p * 4096);      /* translated code there goes */
            __atomic_store_n(&g_vm->wp[p], NC_WP_WRITTEN, __ATOMIC_RELEASE);
            nc_vm_watch_pa(g_vm, p * 4096, false);
        }
        return;
    }
    for (uint32_t p = pa / 4096, last = (uint32_t)(((uint64_t)pa + len - 1) / 4096); p <= last; p++) {
        __atomic_store_n(&g_state[p], 2, __ATOMIC_RELEASE);
    }
}
void hle_host_mem_noaccess(uint32_t pa, uint32_t len, bool on) { (void)pa; (void)len; (void)on; }
bool nc_hle_watch_pa(uint32_t pa) { (void)pa; return false; }
void nc_hle_watch_store(uint32_t va, uint32_t pa, uint32_t eip, uint32_t len)
{
    (void)va; (void)pa; (void)eip; (void)len;
}
void nc_hle_watch_rearm(void) {}
void hle_va_store(uint32_t va, uint32_t len) { (void)va; (void)len; }
unsigned nc_hle_dirty_top(uint32_t *pages, uint32_t *counts, unsigned max)
{
    (void)pages; (void)counts; (void)max;
    return 0;
}
bool nc_hle_dirty_fault(const siginfo_t *info) { (void)info; return false; }
