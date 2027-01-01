/*
 * SW2XBOX off-console test (macOS/Linux arm64 or x86-64 host, clang): the Horizon guest
 * memory (vm.c's __SWITCH__ half) and FEX's slow-path handler (mmio.c nc_slowmem), fed
 * the instruction words FEX's page-table JIT emits, with a fake device window.
 *   tests/run_host_tests.sh
 */
#include "native/core/vm.h"
#include "native/core/mmio.h"
#include "native/core/slowmem.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void nc_log(const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("    log %s: ", tag);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static unsigned g_fail, g_pass;
#define CHECK(c, ...)                                         \
    do {                                                      \
        if (c) {                                              \
            g_pass++;                                         \
        } else {                                              \
            g_fail++;                                         \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c); \
            printf(__VA_ARGS__);                              \
            printf("\n");                                     \
        }                                                     \
    } while (0)

/* the fake device: 4 KiB of registers at 0xFE000000 that remember writes */
#define DEV 0xFE000000u
static uint8_t g_dev[0x1000];
static unsigned g_dev_rd, g_dev_wr;
static uint64_t dev_read(void *o, uint32_t off, unsigned size)
{
    (void)o;
    g_dev_rd++;
    uint64_t v = 0;
    memcpy(&v, g_dev + off, size);
    return v;
}
static void dev_write(void *o, uint32_t off, uint64_t v, unsigned size)
{
    (void)o;
    g_dev_wr++;
    memcpy(g_dev + off, &v, size);
}

static NcVm *g_tvm;
static unsigned g_hits, g_code_hits;
static void test_hit(uint32_t va)
{
    const uint32_t pa = g_tvm->pte[va / NC_PAGE] & ~(NC_PAGE - 1);
    g_hits++;
    g_tvm->wp[pa / NC_PAGE] = NC_WP_WRITTEN;
    nc_vm_watch_pa(g_tvm, pa, false);
}
static void test_code_hit(uint32_t pa)
{
    (void)pa;
    g_code_hits++;
}

static uint64_t regs[96]; /* x0-x30, NZCV, then q0-q31 at +256 (the stub's frame) */
static __uint128_t *q(unsigned n) { return (__uint128_t *)((uint8_t *)regs + 256) + n; }

static uint64_t run(NcVm *vm, uint32_t va, const uint32_t *code, const char **why)
{
    regs[0] = 0x1234; /* Idx: the stub's address in the real thing */
    regs[1] = va;
    return nc_slowmem(vm, va, regs, (uint64_t)(uintptr_t)code, why);
}

static bool g_t_on_cpu = true;
static bool test_on_cpu(void)
{
    return g_t_on_cpu;
}

int main(void)
{
    static NcVm vm;
    CHECK(nc_vm_init(&vm, 64u << 20), "init");
    /* va 0x10000: 2 pages at pa 0; va 0x12000: 1 page at pa 0x100000 (not contiguous) */
    CHECK(nc_vm_map(&vm, 0x10000, 0, 0x2000), "map1");
    CHECK(nc_vm_map(&vm, 0x12000, 0x100000, 0x1000), "map2");
    CHECK(nc_vm_contig(&vm, 0x10000, 0x2000), "contig");
    CHECK(!nc_vm_contig(&vm, 0x11000, 0x2000), "not contig");
    CHECK(nc_vm_span(&vm, 0x11800, 0x1000) == 0x800, "span %u", nc_vm_span(&vm, 0x11800, 0x1000));
    CHECK(nc_vm_span(&vm, 0x10800, 0x1000) == 0x1000, "span2 %u", nc_vm_span(&vm, 0x10800, 0x1000));
    CHECK(vm.pt[0x20000 / NC_PAGE] >> 63, "unmapped is slow");

    /* rd/wr/fill/move across the non-contiguous boundary */
    uint8_t buf[64], out[64];
    for (int i = 0; i < 64; i++) {
        buf[i] = (uint8_t)(i * 7 + 1);
    }
    nc_vm_wr(&vm, 0x11fe0, buf, 64);
    CHECK(vm.ram[0x1fe0] == buf[0] && vm.ram[0x100000] == buf[32], "wr split %02x %02x", vm.ram[0x1fe0],
          vm.ram[0x100000]);
    memset(out, 0, sizeof(out));
    nc_vm_rd(&vm, 0x11fe0, out, 64);
    CHECK(!memcmp(out, buf, 64), "rd split");
    CHECK(nc_vm_rd32(&vm, 0x11ffe) == (uint32_t)(buf[30] | buf[31] << 8 | buf[32] << 16 | (uint32_t)buf[33] << 24), "rd32 straddle");
    nc_vm_wr32(&vm, 0x11ffe, 0xdeadbeef);
    CHECK(nc_vm_rd32(&vm, 0x11ffe) == 0xdeadbeef && vm.ram[0x100001] == 0xde, "wr32 straddle");
    nc_vm_fill(&vm, 0x11ff0, 0xaa, 0x20);
    CHECK(vm.ram[0x1ff0] == 0xaa && vm.ram[0x10000f] == 0xaa && vm.ram[0x100010] != 0xaa, "fill");
    nc_vm_wr(&vm, 0x11fe0, buf, 64);
    nc_vm_move(&vm, 0x11fe8, 0x11fe0, 48); /* overlapping, forward */
    nc_vm_rd(&vm, 0x11fe8, out, 48);
    CHECK(!memcmp(out, buf, 48), "move overlap fwd");
    nc_vm_wr(&vm, 0x11fe0, buf, 64);
    nc_vm_move(&vm, 0x11fe0, 0x11fe8, 48); /* overlapping, backward */
    nc_vm_rd(&vm, 0x11fe0, out, 48);
    CHECK(!memcmp(out, buf + 8, 48), "move overlap back");
    CHECK(nc_vm_guest_of(&vm, vm.ram + 0x100010) == 0x12010, "guest_of %llx",
          (unsigned long long)nc_vm_guest_of(&vm, vm.ram + 0x100010));

    static const NcMmioDev dev = {"testdev", DEV, 0x1000, dev_read, dev_write, NULL};
    nc_mmio_register(&dev);
    const char *why;

    /* add x2, x0, w1, uxtw; ldr w3, [x2] */
    memcpy(g_dev + 0x10, "\x11\x22\x33\x44\x55\x66\x77\x88", 8);
    static const uint32_t ldr_w[] = {0x8b214002, 0xb9400043};
    regs[3] = ~0ull;
    CHECK(run(&vm, DEV + 0x10, ldr_w, &why) == (uintptr_t)ldr_w + 8 && regs[3] == 0x44332211, "ldr w %llx %s",
          (unsigned long long)regs[3], why ? why : "");
    /* str x5, [x2, #8] */
    static const uint32_t str_x[] = {0x8b214002, 0xf9000445};
    regs[5] = 0x0102030405060708ull;
    CHECK(run(&vm, DEV + 0x20, str_x, &why) && !memcmp(g_dev + 0x28, "\x08\x07\x06\x05\x04\x03\x02\x01", 8),
          "str x imm12 %s", why ? why : "");
    /* ldp w3, w4, [x2, #4] */
    static const uint32_t ldp_w[] = {0x8b214002, 0x29409043};
    CHECK(run(&vm, DEV + 0x0c, ldp_w, &why) && regs[3] == 0x44332211 && regs[4] == 0x88776655, "ldp %llx %llx",
          (unsigned long long)regs[3], (unsigned long long)regs[4]);
    /* ldrsb x3, [x2] */
    g_dev[0x40] = 0x80;
    static const uint32_t ldrsb[] = {0x8b214002, 0x39800043};
    CHECK(run(&vm, DEV + 0x40, ldrsb, &why) && regs[3] == 0xffffffffffffff80ull, "ldrsb %llx",
          (unsigned long long)regs[3]);
    /* ldursh w3, [x2, #-2] */
    g_dev[0x50] = 0x00, g_dev[0x51] = 0x90;
    static const uint32_t ldursh[] = {0x8b214002, 0x78dfe043};
    CHECK(run(&vm, DEV + 0x52, ldursh, &why) && regs[3] == 0xffff9000ull, "ldursh %llx",
          (unsigned long long)regs[3]);
    /* ldr q3, [x2] */
    static const uint32_t ldr_q[] = {0x8b214002, 0x3dc00043};
    CHECK(run(&vm, DEV + 0x10, ldr_q, &why) && (uint64_t)*q(3) == 0x8877665544332211ull, "ldr q");
    /* strb wzr, [x2] */
    g_dev[0x60] = 0x55;
    static const uint32_t strb_zr[] = {0x8b214002, 0x3900005f};
    CHECK(run(&vm, DEV + 0x60, strb_zr, &why) && g_dev[0x60] == 0, "strb wzr");
    /* prfm: skipped */
    static const uint32_t prfm[] = {0x8b214002, 0xf9800040};
    CHECK(run(&vm, DEV, prfm, &why) == (uintptr_t)prfm + 8, "prfm");
    /* an unmapped page: a clean refusal */
    CHECK(run(&vm, 0x00400000, ldr_w, &why) == 0 && why, "unmapped: %s", why ? why : "(no reason)");
    printf("    unmapped -> \"%s\"\n", why ? why : "");
    /* an atomic (ldaddal w5, w3, [x2]): emulated by slow_atomic since the misaligned-atomic work */
    static const uint32_t ldadd[] = {0x8b214002, 0xb8e50043};
    CHECK(run(&vm, DEV, ldadd, &why) == (uintptr_t)ldadd + 8, "atomic emulated: %s", why ? why : "");
    /* an unknown site */
    static const uint32_t junk[] = {0xd503201f, 0xd503201f};
    CHECK(run(&vm, DEV, junk, &why) == 0 && why, "unknown site refused");
    /* a straddling RAM access over the non-contiguous pages */
    nc_vm_wr32(&vm, 0x11ffe, 0xcafef00d);
    static const uint32_t ldr_x[] = {0x8b214002, 0xf9400043};
    CHECK(run(&vm, 0x11ffc, ldr_x, &why) && (uint32_t)(regs[3] >> 16) == 0xcafef00d, "straddle ldr x %llx",
          (unsigned long long)regs[3]);

    /* r188: a straddle over host-contiguous pages (va 0x10000-0x11fff at pa 0-0x1fff): the add's result
     * given, the load left to run natively (host_pc + 4) */
    {
        extern uint64_t g_slow_straddle_native;
        const uint64_t sn = g_slow_straddle_native;
        const uint64_t r = run(&vm, 0x10ffc, ldr_x, &why);
        CHECK(r == (uintptr_t)ldr_x + 4 && regs[2] == (uint64_t)(uintptr_t)&vm.ram[0xffc] && g_slow_straddle_native == sn + 1,
              "contiguous straddle native (ret +%lld, x2 %llx)", (long long)(r - (uintptr_t)ldr_x), (unsigned long long)regs[2]);
        /* r190: the same pages watched: a load goes natively (the loads' table has no watch), a store in C */
        nc_vm_watch_pa(&vm, 0x0000, true);
        nc_vm_watch_pa(&vm, 0x1000, true);
        const uint64_t r2 = run(&vm, 0x10ffc, ldr_x, &why);
        CHECK(r2 == (uintptr_t)ldr_x + 4 && g_slow_straddle_native == sn + 2, "watched straddling load native (ret +%lld)",
              (long long)(r2 - (uintptr_t)ldr_x));
        static const uint32_t str_xs[] = {0x8b214002, 0xf9000045};  /* str x5, [x2] */
        regs[5] = 0x1122334455667788ull;
        const uint64_t r3 = run(&vm, 0x10ffc, str_xs, &why);
        CHECK(r3 == (uintptr_t)str_xs + 8 && g_slow_straddle_native == sn + 2 && nc_vm_rd32(&vm, 0x11000) == 0x11223344,
              "watched straddling store in C (ret +%lld)", (long long)(r3 - (uintptr_t)str_xs));
        nc_vm_watch_pa(&vm, 0x0000, false);
        nc_vm_watch_pa(&vm, 0x1000, false);
    }
    /* memcpy (rep movsd) RAM -> device: dest x0, src x1, len x2; outs x3, x4 */
    static const uint32_t mc[] = {0x8b214002 /* unused */};
    static const uint32_t memcpy_d[] = {0x00000061, 0x00000820, 0x0000107f};
    (void)mc;
    for (int i = 0; i < 16; i++) {
        nc_vm_wr32(&vm, 0x11ff0 + 4 * i, 0xa0000000u + i);
    }
    regs[0] = DEV + 0x100, regs[1] = 0x11ff0, regs[2] = 16;
    unsigned wr0 = g_dev_wr;
    CHECK(nc_slowmem(&vm, DEV + 0x100, regs, (uint64_t)(uintptr_t)memcpy_d, &why) == (uintptr_t)memcpy_d + 12,
          "memcpy %s", why ? why : "");
    uint32_t w15;
    memcpy(&w15, g_dev + 0x100 + 60, 4);
    CHECK(w15 == 0xa000000f && g_dev_wr - wr0 == 16 && regs[3] == DEV + 0x140 && regs[4] == 0x12030, "memcpy result");
    /* memcpy RAM -> RAM backward (std; rep movsb): dest 0x12010, src 0x10010, 32 bytes */
    static const uint32_t memcpy_b[] = {0x00000001 | 0x40 | 0x80, 0x00000820, 0x0000107f};
    nc_vm_wr(&vm, 0x10000, buf, 64);
    regs[0] = 0x12010 + 31, regs[1] = 0x10010 + 31, regs[2] = 32;
    CHECK(nc_slowmem(&vm, 0, regs, (uint64_t)(uintptr_t)memcpy_b, &why) && regs[3] == 0x12010 - 1, "memcpy back");
    nc_vm_rd(&vm, 0x12010, out, 32);
    CHECK(!memcmp(out, buf + 16, 32), "memcpy back data");
    /* memset (rep stosd) on the device: addr x0, value x1, len x2; out x3 */
    static const uint32_t memset_d[] = {0x00000062, 0x00000820, 0x00007c7f};
    regs[0] = DEV + 0x200, regs[1] = 0x5a5a1234, regs[2] = 8;
    CHECK(nc_slowmem(&vm, DEV + 0x200, regs, (uint64_t)(uintptr_t)memset_d, &why) && regs[3] == DEV + 0x220,
          "memset dev");
    memcpy(&w15, g_dev + 0x21c, 4);
    CHECK(w15 == 0x5a5a1234, "memset dev value");
    /* memset bytes over the RAM boundary */
    static const uint32_t memset_b[] = {0x00000042, 0x00000820, 0x00007c7f};
    regs[0] = 0x11ff8, regs[1] = 0x77, regs[2] = 16;
    CHECK(nc_slowmem(&vm, 0, regs, (uint64_t)(uintptr_t)memset_b, &why) && vm.ram[0x1ff8] == 0x77 &&
              vm.ram[0x100007] == 0x77 && vm.ram[0x100008] != 0x77,
          "memset ram split");
    /* memcpy into an unmapped page: refused, not a crash */
    regs[0] = 0x00400000, regs[1] = 0x10000, regs[2] = 4;
    CHECK(nc_slowmem(&vm, 0, regs, (uint64_t)(uintptr_t)memcpy_d, &why) == 0 && why, "memcpy unmapped");

    /* write tracking (vm.h NC_PT_WATCH): pa 0 (va 0x10000 and the windows) clean and watched */
    {
        static const uint32_t ldr_w2[] = {0x8b214002, 0xb9400043};
        static const uint32_t str_x2[] = {0x8b214002, 0xf9000445};
        static const uint32_t ldadd2[] = {0x8b214002, 0xb8e50043};
        nc_vm_watch_hit = test_hit;
        nc_vm_code_hit = test_code_hit;
        g_tvm = &vm;
        nc_vm_wr32(&vm, 0x10000, 0x600df00d);
        vm.wp[0] = NC_WP_CLEAN;
        nc_vm_watch_pa(&vm, 0, true);
        CHECK((vm.pt[0x10000 / NC_PAGE] & NC_PT_FLAGS) == NC_PT_FLAGS && (vm.pt[NC_CONTIG_WINDOW / NC_PAGE] & NC_PT_WATCH),
              "watched in both mappings");
        CHECK(nc_vm_rd32(&vm, 0x10000) == 0x600df00d && nc_vm_contig(&vm, 0x10000, 0x2000), "host reads a watched page");
        CHECK(run(&vm, 0x10000, ldr_w2, &why) == (uintptr_t)ldr_w2 + 8 && (uint32_t)regs[3] == 0x600df00d && !g_hits &&
                  (vm.pt[0x10000 / NC_PAGE] & NC_PT_WATCH),
              "load: done, still watched, %u hits", g_hits);
        regs[5] = 0x1122334455667788ull;
        CHECK(run(&vm, 0x10000, str_x2, &why) == (uintptr_t)str_x2 + 8 && g_hits == 1 &&
                  nc_vm_rd32(&vm, 0x10008) == 0x55667788 && !(vm.pt[0x10000 / NC_PAGE] >> 62) &&
                  !(vm.pt[NC_CONTIG_WINDOW / NC_PAGE] >> 62),
              "store: one hit (%u), done, unwatched", g_hits);
        /* an atomic on a watched page: hit, then Xd = the add's result, resumed after the add */
        vm.wp[0] = NC_WP_CLEAN;
        nc_vm_watch_pa(&vm, 0, true);
        const uint64_t at = run(&vm, 0x10010, ldadd2, &why);
        CHECK(at == (uintptr_t)ldadd2 + 4 && g_hits == 2 && regs[2] == (uint64_t)(uintptr_t)(vm.ram + 0x10) &&
                  !(vm.pt[0x10000 / NC_PAGE] >> 62),
              "atomic: resumed at %llx, x2 %llx, %u hits", (unsigned long long)at, (unsigned long long)regs[2], g_hits);
        /* code pages: marked watched; a host write drops the code once and unwatches */
        nc_vm_code_mark(&vm, 0x10000);
        CHECK((vm.pt[0x10000 / NC_PAGE] & NC_PT_WATCH) && vm.code[0], "code page watched");
        nc_vm_wr32(&vm, 0x10020, 1);
        CHECK(g_code_hits == 1 && !vm.code[0] && !(vm.pt[0x10000 / NC_PAGE] >> 62), "code page written: %u", g_code_hits);
        /* both: clean and code; a write leaves it unwatched, both told */
        nc_vm_code_mark(&vm, 0x10000);
        vm.wp[0] = NC_WP_CLEAN;
        nc_vm_watch_pa(&vm, 0, true);
        nc_vm_watch_pa(&vm, 0, false);     /* refused: still clean and code */
        CHECK(vm.pt[0x10000 / NC_PAGE] & NC_PT_WATCH, "unwatch refused while clean/code");
        static const uint32_t memset_w[] = {0x00000062, 0x00000820, 0x00007c7f};
        regs[0] = 0x10100, regs[1] = 0x99, regs[2] = 4;
        CHECK(nc_slowmem(&vm, 0x10100, regs, (uint64_t)(uintptr_t)memset_w, &why) && g_code_hits == 2 && g_hits == 3 &&
                  nc_vm_rd32(&vm, 0x1010c) == 0x99 && !(vm.pt[0x10000 / NC_PAGE] >> 62),
              "rep stosd into a clean code page: code %u hits %u", g_code_hits, g_hits);
        /* a new mapping of a watched page comes up watched */
        nc_vm_code_mark(&vm, 0x10000);
        CHECK(nc_vm_map(&vm, 0x30000, 0, 0x1000) && (vm.pt[0x30000 / NC_PAGE] & NC_PT_WATCH), "new mapping watched");
        nc_vm_watch_hit = NULL;
        nc_vm_code_hit = NULL;
    }

    {   /* the scatter test: a run's pages in reverse, the slow path's page-by-page copy right */
        setenv("SW2XBOX_SCATTER", "1", 1);
        CHECK(nc_vm_scatter_on(), "scatter on");
        CHECK(nc_vm_map_any(&vm, 0x40000, 0x200000, 3 * NC_PAGE), "scatter map");
        CHECK(nc_vm_phys(&vm, 0x40000) == 0x202000 && nc_vm_phys(&vm, 0x41000) == 0x201000 &&
              nc_vm_phys(&vm, 0x42000) == 0x200000, "scatter: pages reversed");
        uint8_t src[3 * NC_PAGE], back[3 * NC_PAGE];
        for (unsigned i = 0; i < sizeof(src); i++) {
            src[i] = (uint8_t)(i * 7 + 3);
        }
        nc_vm_wr(&vm, 0x40800, src, 2 * NC_PAGE);
        nc_vm_rd(&vm, 0x40800, back, 2 * NC_PAGE);
        CHECK(!memcmp(src, back, 2 * NC_PAGE), "scatter: a range across reversed pages round-trips");
        CHECK(vm.ram[0x202800] == src[0] && vm.ram[0x201000] == src[0x800], "scatter: bytes on the mapped pages");
    }

    {   /* lines only on a page rewritten often: its code dropped 8 times by data-line stores,
         * then kept */
        static NcVm tv;
        CHECK(nc_vm_init(&tv, 16u << 20), "lines after: init");
        CHECK(tv.code_lines && tv.lines_after == 8, "lines after: on, 8");
        CHECK(nc_vm_map(&tv, 0x10000, 0, 0x1000), "lines after: map");
        nc_vm_code_hit = test_code_hit;
        nc_vm_on_cpu = test_on_cpu;
        unsigned dropped = 0;
        for (int i = 0; i < 12; i++) {
            nc_vm_code_lines(&tv, 0x10100, 0x40);
            nc_vm_code_mark(&tv, 0x10000);
            const unsigned h0 = g_code_hits;
            nc_vm_store_hit_len(&tv, 0x10800, 4);           /* a data line */
            dropped += g_code_hits != h0;
        }
        CHECK(dropped == 8, "lines after: the first 8 data stores drop the code, the rest keep it");
        nc_vm_code_hit = NULL;
        nc_vm_on_cpu = NULL;
        nc_vm_free(&tv);
    }

    {   /* line-granular code tracking (NC_SMC_LINES): a store to a code page's data lines keeps
         * its translations; one that touches a code line (or straddles into one) drops them */
        static NcVm lv;
        setenv("NC_SMC_LINES", "1", 1);
        setenv("NC_SMC_LINES_AFTER", "0", 1);   /* (every page: the threshold has its own test) */
        CHECK(nc_vm_init(&lv, 16u << 20), "lines: init");
        unsetenv("NC_SMC_LINES");
        unsetenv("NC_SMC_LINES_AFTER");
        CHECK(lv.code_lines != NULL, "lines: on");
        CHECK(nc_vm_map(&lv, 0x10000, 0, 0x2000), "lines: map");
        static const uint32_t str_w2[] = {0x8b214002, 0xb9000045};   /* str w5, [x2] */
        static const uint32_t str_x2b[] = {0x8b214002, 0xf9000045};  /* str x5, [x2] */
        static const uint32_t ldadd2[] = {0x8b214002, 0xb8e50043};
        static const uint32_t memset_w[] = {0x00000062, 0x00000820, 0x00007c7f};
        nc_vm_code_hit = test_code_hit;
        nc_vm_watch_hit = test_hit;
        g_tvm = &lv;
        unsigned c0 = g_code_hits;
#define MARK(va, n) do { nc_vm_code_lines(&lv, (va), (n)); nc_vm_code_mark(&lv, (va) & ~0xfffu); } while (0)
        nc_vm_on_cpu = test_on_cpu;
        MARK(0x10100, 0x40);                       /* code in line 4 only */
        {   /* another thread's store (the disc reader) to a data line: the page's code goes, as a
             * block being translated there may not have its lines marked yet */
            const unsigned h0 = g_code_hits;
            g_t_on_cpu = false;
            nc_vm_store_hit_len(&lv, 0x10800, 4);
            g_t_on_cpu = true;
            CHECK(g_code_hits == h0 + 1, "lines: another thread's data-line store drops the code");
            MARK(0x10100, 0x40);
            c0++;
        }
        CHECK(lv.code[0] && lv.code_lines[0] == (1ull << 4) && (lv.pt[0x10000 / NC_PAGE] & NC_PT_WATCH), "lines: marked");
        regs[5] = 0x12345678;
        CHECK(run(&lv, 0x10200, str_w2, &why) && g_code_hits == c0 && lv.code[0] && nc_vm_rd32(&lv, 0x10200) == 0x12345678 &&
                  (lv.pt[0x10000 / NC_PAGE] & NC_PT_WATCH), "lines: JIT store to a data line keeps the code, page still watched");
        CHECK(run(&lv, 0x100fc, str_w2, &why) && g_code_hits == c0 && lv.code[0], "lines: store ending just before the code line kept");
        CHECK(run(&lv, 0x100fd, str_w2, &why) && g_code_hits == c0 + 1 && !lv.code[0] && !lv.code_lines[0],
              "lines: store straddling into the code line drops (%u)", g_code_hits - c0);
        MARK(0x10100, 0x40);
        CHECK(run(&lv, 0x1013c, str_x2b, &why) && g_code_hits == c0 + 2 && !lv.code[0], "lines: 8-byte store from the code line's end drops");
        MARK(0x10100, 0x40);
        nc_vm_wr32(&lv, 0x10800, 7);
        CHECK(g_code_hits == c0 + 2 && lv.code[0], "lines: host write to a data line kept");
        nc_vm_wr32(&lv, 0x10140 - 2, 7);
        CHECK(g_code_hits == c0 + 3 && !lv.code[0], "lines: host write ending in the code line drops");
        MARK(0x10100, 0x40);
        regs[0] = 0x10400, regs[1] = 0x55, regs[2] = 16;
        CHECK(nc_slowmem(&lv, 0x10400, regs, (uint64_t)(uintptr_t)memset_w, &why) && g_code_hits == c0 + 3 && lv.code[0],
              "lines: rep stosd over data lines kept");
        regs[0] = 0x100c0, regs[1] = 0x55, regs[2] = 32;   /* 128 bytes: 0x100c0..0x1013f */
        CHECK(nc_slowmem(&lv, 0x100c0, regs, (uint64_t)(uintptr_t)memset_w, &why) && g_code_hits == c0 + 4 && !lv.code[0],
              "lines: rep stosd running into the code line drops");
        MARK(0x10100, 0x40);
        regs[5] = 1;
        CHECK(run(&lv, 0x10f00, ldadd2, &why) && g_code_hits == c0 + 4 && lv.code[0], "lines: atomic on a data line kept");
        CHECK(run(&lv, 0x10100, ldadd2, &why) && g_code_hits == c0 + 5 && !lv.code[0], "lines: atomic on the code line drops");
        {   /* rep movs (FEX's MemCpy), forward runs and backward elements, and a store crossing
             * into the next page's code line: each must be judged by the bytes it writes */
            static const uint32_t movs_f[] = {0x00000061, 0x00000820, 0x0000107f};   /* rep movsd */
            static const uint32_t movs_b[] = {0x000000e1, 0x00000820, 0x0000107f};   /* std; rep movsd */
            unsigned c2 = g_code_hits;
            MARK(0x10100, 0x40);
            regs[0] = 0x10400, regs[1] = 0x10800, regs[2] = 16;
            CHECK(nc_slowmem(&lv, 0x10400, regs, (uint64_t)(uintptr_t)movs_f, &why) && g_code_hits == c2 && lv.code[0],
                  "lines: rep movsd over data lines kept");
            regs[0] = 0x100c0, regs[1] = 0x10800, regs[2] = 32;   /* 0x100c0..0x1013f */
            CHECK(nc_slowmem(&lv, 0x100c0, regs, (uint64_t)(uintptr_t)movs_f, &why) && g_code_hits == c2 + 1 && !lv.code[0],
                  "lines: rep movsd running into the code line drops");
            MARK(0x10100, 0x40);
            regs[0] = 0x1013c, regs[1] = 0x1083c, regs[2] = 16;   /* down from 0x1013c: 0x10100..0x1013f */
            CHECK(nc_slowmem(&lv, 0x1013c, regs, (uint64_t)(uintptr_t)movs_b, &why) && g_code_hits == c2 + 2 && !lv.code[0],
                  "lines: backward rep movsd over the code line drops");
            regs[0] = 0x101fc, regs[1] = 0x108fc, regs[2] = 16;   /* 0x101c0..0x101ff: data */
            MARK(0x10100, 0x40);
            CHECK(nc_slowmem(&lv, 0x101fc, regs, (uint64_t)(uintptr_t)movs_b, &why) && g_code_hits == c2 + 2 && lv.code[0],
                  "lines: backward rep movsd over data lines kept");
            /* code in the second page's first line; a 4-byte store at 0x10ffe writes 2 bytes of it */
            MARK(0x11000, 0x40);
            const unsigned c3 = g_code_hits;
            regs[5] = 0xabcdef01;
            const bool ok = run(&lv, 0x10ffe, str_w2, &why);
            CHECK(ok && !lv.code[1], "lines: a store crossing into the next page's code line drops it (ok %d, hits %u, code %u)",
                  ok, g_code_hits - c3, lv.code[1]);
            c0 += g_code_hits - c2;             /* (the counts below go on from before this block) */
        }
        /* a store the slow path can't place (register offset: the add's address is only its base):
         * the line can't be told, so the code goes (r138's sm2: base in a data line, the store
         * itself in a code line, the code kept, then run stale) */
        {
            static const uint32_t str_roff[] = {0x8b214002, 0xb8266845};   /* str w5, [x2, x6] */
            MARK(0x10100, 0x40);
            const unsigned c1 = g_code_hits;
            regs[5] = 0x99, regs[6] = (uint64_t)-0x100;
            CHECK(run(&lv, 0x10200, str_roff, &why) && g_code_hits == c1 + 1 && !lv.code[0],
                  "lines: register-offset store from a data line's base drops the code (%u)", g_code_hits - c1);
        }
        /* code known as a page (no lines: a disk-cache hit marks whole pages, or lines were cleared) */
        nc_vm_code_mark(&lv, 0x10000);
        CHECK(!lv.code_lines[0], "lines: none known");
        {   /* a freed page's code goes with it: the next owner's stores aren't judged by old lines */
            NcVm fv;
            setenv("NC_SMC_LINES_AFTER", "0", 1);
            CHECK(nc_vm_init(&fv, 16u << 20), "free: init");
            unsetenv("NC_SMC_LINES_AFTER");
            const uint32_t fpa = nc_vm_alloc_phys(&fv, NC_PAGE, 0, fv.ram_size);
            CHECK(fpa != UINT32_MAX && nc_vm_map(&fv, 0x20000, fpa, NC_PAGE), "free: map");
            nc_vm_code_lines(&fv, 0x20100, 0x40);
            nc_vm_code_mark(&fv, 0x20000);
            g_tvm = &fv;
            const unsigned h = g_code_hits;
            CHECK(fv.code[fpa / NC_PAGE] && fv.code_lines[fpa / NC_PAGE], "free: code and lines marked");
            nc_vm_unmap(&fv, 0x20000, NC_PAGE);
            nc_vm_free_phys(&fv, fpa, NC_PAGE);
            CHECK(g_code_hits == h + 1 && !fv.code[fpa / NC_PAGE] && !fv.code_lines[fpa / NC_PAGE],
                  "free: the freed page's code dropped, flag and lines cleared (hits %u)", g_code_hits - h);
            nc_vm_free(&fv);
            g_tvm = &lv;
            c0 += g_code_hits - h;
        }
        nc_vm_wr32(&lv, 0x10f00, 1);
        CHECK(g_code_hits == c0 + 7 && !lv.code[0], "lines: with none known any store drops");
        /* the last line, and a store from the page before straddling into a code page's line 0 */
        MARK(0x10ff0, 0x10);
        CHECK(lv.code_lines[0] == (1ull << 63), "lines: last line %llx", (unsigned long long)lv.code_lines[0]);
        MARK(0x11000, 0x8);
        CHECK(lv.code_lines[1] == 1 && lv.code[1], "lines: second page line 0");
        nc_vm_wr32(&lv, 0x10fb0, 1);
        CHECK(g_code_hits == c0 + 7 && lv.code[0] && lv.code[1], "lines: data store below the last line kept");
        regs[5] = 0x0102030405060708ull;
        CHECK(run(&lv, 0x10ffc, str_x2b, &why) && g_code_hits >= c0 + 8 && !lv.code[1] && !lv.code[0],
              "lines: JIT store across the page end drops both pages' code (%u)", g_code_hits - c0);
        CHECK(nc_vm_rd32(&lv, 0x11000) == 0x01020304, "lines: straddling store landed");
        /* hypotheses for Halo's lines crash (r157/r158): a block over a line boundary marks both
         * lines; code run at the contiguous window's alias is marked on the same physical lines
         * a store through the page's own address meets */
        {
            const unsigned h = g_code_hits;
            MARK(0x1013c, 8);
            CHECK(lv.code_lines[0] == ((1ull << 4) | (1ull << 5)), "lines: a block over a line boundary marks both (%llx)",
                  (unsigned long long)lv.code_lines[0]);
            nc_vm_wr32(&lv, 0x10140, 1);
            CHECK(g_code_hits == h + 1 && !lv.code[0], "lines: a store to the block's second line drops");
            MARK(NC_CONTIG_WINDOW + 0x900, 0x20);
            CHECK(lv.code[0] && lv.code_lines[0] == (1ull << 36), "lines: code at the window alias marks the page (%llx)",
                  (unsigned long long)lv.code_lines[0]);
            nc_vm_wr32(&lv, 0x10800, 1);
            CHECK(g_code_hits == h + 1 && lv.code[0], "lines: a data store through the page's own address kept");
            nc_vm_wr32(&lv, 0x10910, 1);
            CHECK(g_code_hits == h + 2 && !lv.code[0], "lines: a store through the page's own address to the alias's code drops");
            /* a block translated while a device's write to its page waits to be dropped: the
             * page's lines are cleared with its code flag, the block's lines marked after */
            MARK(0x10100, 0x10);
            nc_vm_on_cpu = NULL;                    /* a device thread's store */
            nc_vm_wr32(&lv, 0x10100, 2);
            nc_vm_on_cpu = test_on_cpu;
            CHECK(!lv.code[0] && !lv.code_lines[0], "lines: a device store clears flag and lines together");
            nc_vm_code_lines(&lv, 0x10200, 0x10);   /* a block translated before the drop runs */
            nc_vm_wr32(&lv, 0x10800, 1);
            CHECK(!lv.code[0], "lines: no code flag, no lines kept: any store goes the page way");
        }
#undef MARK
        nc_vm_code_hit = NULL;
        nc_vm_code_hit = test_code_hit;
        {   /* a randomized run (NC_SMC_LINES stress, 200k stores): random code lines on the page, a
             * random store form at a random place; the code must go exactly when the bytes written
             * meet a code line (any register-offset store: always), and stay otherwise */
            static const struct { uint32_t insn; int off; unsigned size; bool roff; } k_forms[] = {
                {0x39000045, 0, 1, false},  {0x79000045, 0, 2, false},  {0xb9000045, 0, 4, false},
                {0xf9000045, 0, 8, false},  {0xa9001445, 0, 16, false}, {0xb81fc045, -4, 4, false},
                {0xb9000845, 8, 4, false},  {0xb8266845, 0, 4, true},
            };
            uint32_t seed = 12345, bad = 0, drops = 0, keeps = 0;
#define RND() (seed = seed * 1103515245u + 12345u, seed >> 8)
            const unsigned n_it = getenv("STRESS_N") ? (unsigned)atoi(getenv("STRESS_N")) : 200000;
            for (unsigned it = 0; it < n_it && bad < 8; it++) {
                if (lv.code[0]) {
                    nc_vm_store_hit(&lv, 0x10000);          /* a clean start: no code, no lines */
                }
                uint64_t lines = 0;
                const unsigned nl = 1 + RND() % 4;
                for (unsigned k = 0; k < nl; k++) {
                    const unsigned l = RND() % 64, len = 1 + RND() % 3;
                    for (unsigned j = l; j < l + len && j < 64; j++) {
                        lines |= 1ull << j;
                    }
                    nc_vm_code_lines(&lv, 0x10000 + l * 64, len * 64 > (64 - l) * 64 ? (64 - l) * 64 : len * 64);
                    nc_vm_code_mark(&lv, 0x10000);
                }
                const unsigned fi = RND() % (sizeof(k_forms) / sizeof(k_forms[0]));
                const uint32_t va = 0x10000 + 16 + RND() % (0x1000 - 48);   /* the access stays in the page */
                const uint32_t lo = (uint32_t)((int)va + k_forms[fi].off), hi = lo + k_forms[fi].size - 1;
                bool meets = k_forms[fi].roff;
                for (uint32_t b = lo; b <= hi; b++) {
                    meets |= (lines >> ((b - 0x10000) / 64)) & 1;
                }
                const uint32_t code[2] = {0x8b214002, k_forms[fi].insn};
                regs[5] = RND(), regs[6] = 0;
                const unsigned h0 = g_code_hits;
                const uint64_t pt0 = lv.pt[0x10000 / NC_PAGE];
                const uint32_t c0s = lv.code[0];
                const uint64_t cl0 = lv.code_lines[0];
                const uint8_t wp0 = lv.wp[0];
                const uint64_t rr = run(&lv, va, code, &why);
                const bool ran = rr != 0;
                const uint64_t roff = rr - (uint64_t)(uintptr_t)code;
                const bool dropped = c0s && !lv.code[0];
                if (!ran || dropped != meets) {
                    if (bad++ < 8) {
                        printf("  stress %u: form %u at %05x (bytes %05x-%05x) lines %016llx/%016llx before %016llx wp %u pt %016llx code %u hits %u ret +%llu: %s, %s\n", it, fi, va, lo, hi,
                               (unsigned long long)lines, (unsigned long long)lv.code_lines[0], (unsigned long long)cl0, wp0, (unsigned long long)pt0, c0s, g_code_hits - h0, (unsigned long long)roff, ran ? "ran" : "not run", dropped ? "dropped" : "kept");
                    }
                }
                if (dropped) { drops++; } else { keeps++; }
                nc_vm_watch_pa(&lv, 0, true);
            }
#undef RND
            CHECK(!bad && drops && keeps, "lines stress: %u wrong of %u (%u dropped, %u kept)", bad, n_it, drops, keeps);
            printf("lines stress: %u stores, %u dropped, %u kept, %u wrong\n", n_it, drops, keeps, bad);
        }
        nc_vm_watch_hit = NULL;
        nc_vm_free(&lv);
    }

    /* RAM's top as the kernel lays it out (nc_vm_boot_top) and blocks asked for at fixed addresses
     * (Burnout 2's start, from its log): virtual pages move out of their way, and nothing of the
     * kernel's stands below the top reserve, whatever its pool grows by. */
    {
        static NcVm bv;
        CHECK(nc_vm_init(&bv, 64u << 20), "init (boot)");
        CHECK(nc_vm_claim_phys(&bv, 0x10000, 0x40000), "the kernel");
        const uint32_t ram = bv.ram_size, res = ram - NC_TOP_RESERVE;
        const uint32_t pool = nc_vm_boot_top(&bv, 0x20000);
        CHECK(pool == 0x3fc0000, "pool %08x", pool);
        CHECK(nc_vm_alloc_at(&bv, 0x10000, 0x5b6000, NULL) && nc_vm_alloc_at(&bv, 0xd0000000u, 0x31000, NULL),
              "image and stacks");
        for (uint32_t va = 0x10000; va < 0x10000 + 0x5b6000; va += NC_PAGE) {
            nc_vm_wr32(&bv, va, va ^ 0x5a5a5a5au);
        }
        /* more pool, and large blocks of it, before the title asks */
        uint32_t ex[6], moved;
        for (unsigned i = 0; i < 6; i++) {
            ex[i] = nc_vm_alloc_phys_high(&bv, i & 1 ? 0x10000 : 0x3000);
            CHECK(ex[i] != UINT32_MAX && ex[i] >= res, "kernel block %u at %08x", i, ex[i]);
        }
        static const uint32_t k_ask[][3] = {   /* size, lowest, highest address */
            {0x40000, 0x3ec0000, 0x3efffff}, {0x64000, 0x381c000, 0x387ffff},
            {0x640000, 0x3880000, 0x3ebffff}, {0x20000, 0x318c000, 0x31abfff}};
        for (unsigned i = 0; i < 4; i++) {
            const uint32_t pa = nc_vm_alloc_phys_top(&bv, k_ask[i][0], k_ask[i][1], k_ask[i][2] + 1, NC_PAGE, &moved);
            CHECK(pa == k_ask[i][1], "fixed block %u: %08x, not %08x", i, pa, k_ask[i][1]);
        }
        bool same = true;
        for (uint32_t va = 0x10000; va < 0x10000 + 0x5b6000; va += NC_PAGE) {
            same &= nc_vm_rd32(&bv, va) == (va ^ 0x5a5a5a5au);
        }
        CHECK(same, "the image's pages after they moved");
        /* the instance memory was nobody's until the title claims it; the rest of its range is then free */
        const uint32_t f0 = nc_vm_free_bytes(&bv);
        CHECK(!nc_vm_claim_instance(&bv, NC_TOP_INSTANCE + 1), "more instance memory than kept");
        CHECK(nc_vm_claim_instance(&bv, 0x5000) && nc_vm_free_bytes(&bv) == f0 + 0xb000, "instance memory");
        bool used = true;
        for (uint32_t pa = 0x3feb000; pa < ram; pa += NC_PAGE) {
            used &= bv.page_used[pa / NC_PAGE];
        }
        CHECK(used && !bv.page_used[0x3feaf00 / NC_PAGE], "its pages");
        /* Halo's low blocks still fit, just above the kernel */
        CHECK(nc_vm_alloc_phys_top(&bv, 0x345000, 0x61000, 0x3a6000, NC_PAGE, &moved) == 0x61000, "low block");
        /* a full reserve: the kernel's next block goes below it */
        uint32_t pa;
        while ((pa = nc_vm_alloc_phys_high(&bv, 0x10000)) != UINT32_MAX && pa >= res) {
        }
        CHECK(pa != UINT32_MAX && pa < res, "past the reserve: %08x", pa);
        nc_vm_free(&bv);
    }

    nc_vm_free(&vm);
    printf("%u passed, %u failed\n", g_pass, g_fail);
    return g_fail != 0;
}
