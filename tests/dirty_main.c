/* SW2XBOX host test of video/source/dirty.c (watched-page tracking on Horizon): a span the HLE
 * cleaned (a texture defined from it) that a device write lands in (a disc read reported through
 * nc_vm_dma.wrote) reads as written again, and its next test-and-clear says so. */
#include "native/core/vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void nc_hle_dirty_init(NcVm *vm);
bool hle_host_mem_dirty(uint32_t pa);
bool hle_host_mem_test_and_clear(uint32_t pa, uint32_t len);
uint32_t g_sw2_spy_pa;
void hle_mem_first_write(uint64_t a, unsigned n) { (void)a; (void)n; }
void hle_mem_host_wrote(uint32_t pa, uint32_t len) { (void)pa; (void)len; }
uint64_t hle_mem_write_fence(uint32_t pa, uint32_t len);
void hle_mem_wait_fence(uint64_t v);
unsigned hle_tl_land_drop(uint32_t pa, uint32_t len);
bool sw2_target_memory(uint32_t pa, uint32_t len);
/* one readback on its way to g_land_pa (timeline.c's queue) */
static uint32_t g_land_pa;
static NcVm *g_tvm;
static unsigned g_waits;
static void land(void) { if (g_land_pa) { memset(g_tvm->ram + g_land_pa, 0xff, 4096); g_land_pa = 0; } }
uint64_t hle_mem_write_fence(uint32_t pa, uint32_t len) { return g_land_pa && g_land_pa < pa + len && pa < g_land_pa + 4096 ? 7 : 0; }
void hle_mem_wait_fence(uint64_t v) { if (v) { g_waits++; land(); } }
unsigned hle_tl_land_drop(uint32_t pa, uint32_t len) { const unsigned n = hle_mem_write_fence(pa, len) != 0; if (n) g_land_pa = 0; return n; }
static int fails, passes;
static unsigned g_hits;
static uint32_t g_hit_pa;
static void code_hit(uint32_t pa) { g_hits++; g_hit_pa = pa; }
#define CHECK(c, what) do { if (c) passes++; else { fails++; printf("FAIL: %s\n", what); } } while (0)
int main(void)
{
    static NcVm vm;
    CHECK(nc_vm_init(&vm, 16u << 20), "init");
    CHECK(nc_vm_map(&vm, 0x10000, 0x200000, 0x10000), "map");
    nc_hle_dirty_init(&vm);
    CHECK(nc_vm_dma.wrote != NULL, "device writes reported (nc_vm_dma.wrote set)");
    const uint32_t pa = 0x201280, len = 0x8000;      /* a 256x256 DXT1 texture, not page aligned */
    hle_host_mem_test_and_clear(pa, len);            /* defined: clean */
    CHECK(!hle_host_mem_test_and_clear(pa, len), "clean after the definition");
    for (uint32_t p = pa & ~4095u; p < pa + len; p += 4096) {
        CHECK(!hle_host_mem_dirty(p), "page clean");
    }
    /* a read lands in its middle, reported as kernel/io.c does once it has */
    memset(vm.ram + pa + 0x3000, 0x5a, 0x2000);
    nc_vm_dma.wrote(pa + 0x3000, 0x2000);
    CHECK(hle_host_mem_dirty((pa + 0x3000) & ~4095u), "read's page written");
    CHECK(hle_host_mem_test_and_clear(pa, len), "texture's span reads as written (redefined)");
    CHECK(!hle_host_mem_test_and_clear(pa, len), "clean again after the redefinition");
    /* and its watched mapping: unwatched while written, watched again once clean */
    nc_vm_dma.wrote(0x200000, 4096);
    CHECK(!(vm.pt[0x10000 / 4096] & NC_PT_FLAGS), "written page's mapping unwatched");
    hle_host_mem_test_and_clear(0x200000, 4096);
    CHECK(vm.pt[0x10000 / 4096] & NC_PT_FLAGS, "cleaned page's mapping watched");
    /* a disc read over a page with translated code: the code goes (nc_vm_code_hit), as a guest
     * store's would; before nc_vm_dma.wrote was set on Horizon the old translation stayed */
    static uint8_t code[(16u << 20) / 4096];
    vm.code = code;
    code[0x204000 / 4096] = 1;
    nc_vm_code_hit = code_hit;
    nc_vm_dma.wrote(0x204100, 0x200);
    CHECK(g_hits == 1 && g_hit_pa == 0x204000, "code page written by a read: its code dropped");
    CHECK(code[0x204000 / 4096] == 0, "code page no longer marked as code");
    nc_vm_dma.wrote(0x205000, 0x100);
    CHECK(g_hits == 1, "a page without code: nothing dropped");
    /* Monkey Ball's level transition: a small target freed with its readback on the way, then a
     * bigger block whose place a heap page must leave, for the page just freed */
    g_tvm = &vm;
    vm.code = NULL;
    const uint32_t ram = vm.ram_size;
    memset(vm.page_used, 1, ram / 4096);            /* nothing free or movable but: */
    memset(vm.rmap, 0, ram / 4096 * sizeof(*vm.rmap));
    const uint32_t tgt = 0x400000, heap = 0x300000, hva = 0x14ed000;
    vm.page_used[(heap + 4096) / 4096] = 0;
    CHECK(nc_vm_map(&vm, hva, heap, 4096), "heap page mapped");
    memset(vm.ram + heap, 0x11, 4096);
    hle_host_mem_test_and_clear(tgt, 4096);         /* armed for the readback: clean */
    g_land_pa = tgt;
    CHECK(sw2_target_memory(tgt, 4096), "an allocated target's memory is its own");
    nc_vm_free_phys(&vm, tgt, 4096);
    CHECK(!g_land_pa, "a freed target's readback is dropped");
    CHECK(!sw2_target_memory(tgt, 4096), "a freed target isn't written back");
    g_land_pa = tgt;                                /* one queued after the free: the move waits for it */
    uint32_t moved = 0;
    CHECK(nc_vm_alloc_phys_top(&vm, 8192, 0, ram, 4096, &moved) == heap && moved == 1, "the heap page moved");
    CHECK((vm.pte[hva / 4096] & ~4095u) == tgt, "to the page the target had");
    land();
    CHECK(g_waits == 1 && vm.ram[tgt] == 0x11 && vm.ram[tgt + 4095] == 0x11, "its contents survive the readback");
    CHECK(!sw2_target_memory(tgt, 4096), "a heap page isn't written back to");
    printf("dirty tracking: %d passed, %d failed\n", passes, fails);
    return fails != 0;
}
#include <stdarg.h>
void nc_log(const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("  [%s] ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
