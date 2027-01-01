/*
 * SW2XBOX headless: a self-test of the JIT's Horizon paths, before the title boots. Small
 * x86 programs run through the core's CPU (cpu.cpp, FEX in page-table mode) on a guest
 * memory of their own:
 *   (1) loads and stores to a device window (FEX's slow path: nc_slowmem), plain, byte,
 *       word, 64- and 128-bit SSE, a read-modify-write, and rep movs/stos to and from it
 *       (FEX's MemCpy/MemSet descriptors);
 *   (2) recursion 50000 calls deep (the call-return ring wraps three times);
 *   (3) a load from a page that has nothing: the guest stops, the app goes on.
 * Each step is logged before it runs (the log pauses 40 ms a line at this stage), so the
 * last line before a crash names it.
 */
#include "native/core/mmio.h"
#include "native/core/slowmem.h"
#include "native/core/vm.h"
#include "native/cpu/cpu.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define T(...) nc_log("selftest", __VA_ARGS__)

#define DEV  0xFEC00000u
#define CODE 0x00010000u
#define OUT  0x00001000u

static uint8_t g_dev[0x1000];
static unsigned g_rd, g_wr;
static bool g_stopped;
static uint32_t g_stop_va, g_stop_eip;

static uint64_t dev_read(void *o, uint32_t off, unsigned size)
{
    (void)o;
    g_rd++;
    uint64_t v = 0;
    memcpy(&v, g_dev + off, size);
    return v;
}

static void dev_write(void *o, uint32_t off, uint64_t v, unsigned size)
{
    (void)o;
    g_wr++;
    memcpy(g_dev + off, &v, size);
}

static bool sysop(void *opaque, NcFrame *f, enum NcSysOp op, unsigned size)
{
    (void)opaque; (void)size;
    T("  unexpected system op %d at %08x", (int)op, nc_frame_eip(f));
    return false;
}

static void slow_stop(void *opaque, const char *why, uint32_t va, uint32_t eip)
{
    (void)opaque;
    g_stopped = true;
    g_stop_va = va;
    g_stop_eip = eip;
    T("  slow path stop: %s at %08x (eip %08x)", why, va, eip);
}

/* a tiny assembler: bytes, then imm32s */
typedef struct {
    uint8_t b[512];
    unsigned n;
} Code;
static void e(Code *c, int count, ...)
{
    va_list ap;
    va_start(ap, count);
    for (int i = 0; i < count; i++) {
        c->b[c->n++] = (uint8_t)va_arg(ap, int);
    }
    va_end(ap);
}
static void d32(Code *c, uint32_t v)
{
    memcpy(c->b + c->n, &v, 4);
    c->n += 4;
}

static NcVm *g_test_vm;
static unsigned g_hits;

/* (5)'s write tracker: what video/source/dirty.c's hit does, counted */
static void test_hit(uint32_t va)
{
    const uint32_t pa = g_test_vm->pte[va / 4096] & ~4095u;
    g_hits++;
    g_test_vm->wp[pa / 4096] = NC_WP_WRITTEN;
    nc_vm_watch_pa(g_test_vm, pa, false);
}

static unsigned g_fail;
#define CHECK(cond, ...)                 \
    do {                                 \
        if (!(cond)) {                   \
            g_fail++;                    \
            T("  FAIL: " __VA_ARGS__);   \
        }                                \
    } while (0)

static void run(NcCpu *cpu, NcVm *vm, const Code *c, const char *name)
{
    nc_vm_wr(vm, CODE, c->b, c->n);
    nc_cpu_invalidate(cpu, CODE, 0x1000);
    NcCpuContext ctx;
    nc_context_init(cpu, &ctx, CODE, 0x00800000);
    T("(%s) running", name);
    nc_cpu_run(cpu, &ctx);
    T("(%s) back from the guest", name);
}

bool hl_selftest(void)
{
    g_fail = 0;
    T("JIT self-test: guest memory 16 MiB");
    static NcVm vm;
    if (!nc_vm_init(&vm, 16u << 20)) {
        T("  no memory for the test");
        return false;
    }
    nc_vm_map(&vm, 0, 0, 8u << 20);
    static const NcMmioDev dev = {"selftest", DEV, 0x1000, dev_read, dev_write, NULL};
    nc_mmio_register(&dev);
    for (unsigned i = 0; i < 0x20; i++) {
        g_dev[0x10 + i] = (uint8_t)(0x11 * (i + 1));
    }
    g_dev[0x30] = 0x10;
    for (unsigned i = 0; i < 64; i++) {
        nc_vm_wr32(&vm, 0x2000 + 4 * i, 0xa0000000u + i);
    }

    NcCpuConfig cfg = {
        .membase = vm.ram,
        .page_table = vm.pt,
        .vm = &vm,
        .slowmem_stop = slow_stop,
        .sysop = sysop,
    };
    T("creating the CPU (FEX context, page table, slow path, call-ret ring)");
    NcCpu *cpu = nc_cpu_create(&cfg, 0);
    if (!cpu) {
        T("  nc_cpu_create failed");
        nc_mmio_unregister(DEV);
        nc_vm_free(&vm);
        return false;
    }

    /* (0) the JIT alone: hlt, then a RAM store (the page table's fast path) */
    Code c = {{0}, 0};
    e(&c, 1, 0xF4);                                   /* hlt */
    run(cpu, &vm, &c, "0a: hlt");
    c.n = 0;
    e(&c, 1, 0xB8), d32(&c, 0x600d1234);              /* mov eax, 600d1234 */
    e(&c, 1, 0xA3), d32(&c, OUT + 0x48);              /* mov [OUT+48], eax */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "0b: RAM store");
    CHECK(nc_vm_rd32(&vm, OUT + 0x48) == 0x600d1234, "RAM store: %08x", nc_vm_rd32(&vm, OUT + 0x48));
    if (g_fail) {
        T("(0) FAILED: the rest is skipped");
        goto out;
    }

    /* (1) device accesses, one instruction a program (each its own block), every slow-path
     * entry logged */
    nc_slowmem_trace = 64;
#define ESI_DEV() (e(&c, 1, 0xBE), d32(&c, DEV))       /* mov esi, DEV */
    c.n = 0, ESI_DEV();
    e(&c, 3, 0x8B, 0x46, 0x10);                       /* mov eax, [esi+10] */
    e(&c, 1, 0xA3), d32(&c, OUT);                     /* mov [OUT], eax */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1a: device load dword");
    c.n = 0, ESI_DEV();
    e(&c, 3, 0xC7, 0x46, 0x20), d32(&c, 0x11223344);  /* mov dword [esi+20], 11223344 */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1b: device store imm dword");
    c.n = 0, ESI_DEV();
    e(&c, 4, 0x0F, 0xB6, 0x4E, 0x13);                 /* movzx ecx, byte [esi+13] */
    e(&c, 2, 0x89, 0x0D), d32(&c, OUT + 4);           /* mov [OUT+4], ecx */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1c: device movzx byte");
    c.n = 0, ESI_DEV();
    e(&c, 4, 0x66, 0x8B, 0x46, 0x14);                 /* mov ax, [esi+14] */
    e(&c, 2, 0x66, 0xA3), d32(&c, OUT + 8);           /* mov [OUT+8], ax */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1d: device load word");
    c.n = 0, ESI_DEV();
    e(&c, 5, 0xF3, 0x0F, 0x7E, 0x46, 0x10);           /* movq xmm0, [esi+10] */
    e(&c, 4, 0x66, 0x0F, 0xD6, 0x05), d32(&c, OUT + 0x10); /* movq [OUT+10], xmm0 */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1e: device movq");
    c.n = 0, ESI_DEV();
    e(&c, 4, 0x0F, 0x10, 0x4E, 0x10);                 /* movups xmm1, [esi+10] */
    e(&c, 3, 0x0F, 0x11, 0x0D), d32(&c, OUT + 0x20);  /* movups [OUT+20], xmm1 */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1f: device movups");
    c.n = 0, ESI_DEV();
    e(&c, 4, 0x83, 0x46, 0x30, 0x05);                 /* add dword [esi+30], 5 */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1g: device add (read-modify-write)");
    c.n = 0;
    e(&c, 1, 0xBE), d32(&c, 0x2000);                  /* mov esi, 2000 */
    e(&c, 1, 0xBF), d32(&c, DEV + 0x100);             /* mov edi, DEV+100 */
    e(&c, 1, 0xB9), d32(&c, 16);                      /* mov ecx, 16 */
    e(&c, 3, 0xFC, 0xF3, 0xA5);                       /* cld; rep movsd */
    e(&c, 2, 0x89, 0x35), d32(&c, OUT + 0x30);        /* mov [OUT+30], esi */
    e(&c, 2, 0x89, 0x3D), d32(&c, OUT + 0x34);        /* mov [OUT+34], edi */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1h: rep movsd to the device");
    c.n = 0;
    e(&c, 1, 0xBF), d32(&c, DEV + 0x200);             /* mov edi, DEV+200 */
    e(&c, 1, 0xB8), d32(&c, 0x5A5A1234);              /* mov eax, 5A5A1234 */
    e(&c, 1, 0xB9), d32(&c, 8);                       /* mov ecx, 8 */
    e(&c, 3, 0xFC, 0xF3, 0xAB);                       /* cld; rep stosd */
    e(&c, 2, 0x89, 0x3D), d32(&c, OUT + 0x38);        /* mov [OUT+38], edi */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1i: rep stosd to the device");
    c.n = 0;
    e(&c, 1, 0xBE), d32(&c, DEV + 0x100);             /* mov esi, DEV+100 */
    e(&c, 1, 0xBF), d32(&c, 0x3000);                  /* mov edi, 3000 */
    e(&c, 1, 0xB9), d32(&c, 64);                      /* mov ecx, 64 */
    e(&c, 3, 0xFC, 0xF3, 0xA4);                       /* cld; rep movsb */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1j: rep movsb from the device");
    nc_slowmem_trace = 0;
    T("  device: %u reads, %u writes", g_rd, g_wr);
    uint64_t q;
    CHECK(nc_vm_rd32(&vm, OUT) == 0x44332211, "load dword: %08x", nc_vm_rd32(&vm, OUT));
    uint32_t w;
    memcpy(&w, g_dev + 0x20, 4);
    CHECK(w == 0x11223344, "store imm dword: %08x", w);
    CHECK(nc_vm_rd32(&vm, OUT + 4) == 0x44, "movzx byte: %08x", nc_vm_rd32(&vm, OUT + 4));
    CHECK((nc_vm_rd32(&vm, OUT + 8) & 0xffff) == 0x6655, "load word: %08x", nc_vm_rd32(&vm, OUT + 8));
    nc_vm_rd(&vm, OUT + 0x10, &q, 8);
    CHECK(q == 0x8877665544332211ull, "movq: %016llx", (unsigned long long)q);
    uint8_t x[16];
    nc_vm_rd(&vm, OUT + 0x20, x, 16);
    CHECK(!memcmp(x, g_dev + 0x10, 16), "movups: %02x..%02x", x[0], x[15]);
    CHECK(g_dev[0x30] == 0x15, "add to device: %02x", g_dev[0x30]);
    memcpy(&w, g_dev + 0x100 + 60, 4);
    CHECK(w == 0xa000000f, "rep movsd to device: last %08x", w);
    CHECK(nc_vm_rd32(&vm, OUT + 0x30) == 0x2040 && nc_vm_rd32(&vm, OUT + 0x34) == DEV + 0x140,
          "rep movsd pointers: esi %08x edi %08x", nc_vm_rd32(&vm, OUT + 0x30), nc_vm_rd32(&vm, OUT + 0x34));
    memcpy(&w, g_dev + 0x21c, 4);
    CHECK(w == 0x5A5A1234 && nc_vm_rd32(&vm, OUT + 0x38) == DEV + 0x220, "rep stosd to device: %08x edi %08x", w,
          nc_vm_rd32(&vm, OUT + 0x38));
    CHECK(nc_vm_rd32(&vm, 0x303c) == 0xa000000f, "rep movsb from device: %08x", nc_vm_rd32(&vm, 0x303c));
    T("(1) %s", g_fail ? "FAILED" : "OK");
    const unsigned fail1 = g_fail;

    /* (1s) accesses across a page boundary whose two pages aren't adjacent in host memory
     * (guest 6000 moved to pa 900000): a push pair, a pop pair, an unaligned dword and an
     * unaligned 16-byte SSE store and load (FEX: one lookup per element, straddles to the
     * slow path) */
    nc_vm_unmap(&vm, 0x6000, 0x2000);
    nc_vm_map(&vm, 0x6000, 0x900000, 0x1000);
    nc_vm_map(&vm, 0x7000, 0x902000, 0x1000);
    nc_cpu_invalidate(cpu, 0x6000, 0x2000);
    c.n = 0;
    e(&c, 1, 0xB8), d32(&c, 0xA1A1A1A1);              /* mov eax, A1A1A1A1 */
    e(&c, 1, 0xBB), d32(&c, 0xB2B2B2B2);              /* mov ebx, B2B2B2B2 */
    e(&c, 1, 0xBC), d32(&c, 0x6004);                  /* mov esp, 6004 */
    e(&c, 2, 0x50, 0x53);                             /* push eax; push ebx (6000, 5ffc) */
    e(&c, 2, 0x59, 0x5A);                             /* pop ecx; pop edx */
    e(&c, 2, 0x89, 0x0D), d32(&c, OUT + 0x50);        /* mov [OUT+50], ecx */
    e(&c, 2, 0x89, 0x15), d32(&c, OUT + 0x54);        /* mov [OUT+54], edx */
    e(&c, 2, 0xC7, 0x05), d32(&c, 0x7ffe), d32(&c, 0xC3C4C5C6); /* mov dword [7ffe], C3C4C5C6 */
    e(&c, 1, 0xA1), d32(&c, 0x7ffe);                  /* mov eax, [7ffe] */
    e(&c, 1, 0xA3), d32(&c, OUT + 0x58);              /* mov [OUT+58], eax */
    e(&c, 3, 0x0F, 0x10, 0x05), d32(&c, 0x2000);       /* movups xmm0, [2000] */
    e(&c, 3, 0x0F, 0x11, 0x05), d32(&c, 0x6ff8);      /* movups [6ff8], xmm0 (6000/7000 apart too) */
    e(&c, 3, 0x0F, 0x10, 0x0D), d32(&c, 0x6ff8);      /* movups xmm1, [6ff8] */
    e(&c, 3, 0x0F, 0x11, 0x0D), d32(&c, OUT + 0x60);  /* movups [OUT+60], xmm1 */
    e(&c, 1, 0xF4);
    run(cpu, &vm, &c, "1s: accesses across non-adjacent pages");
    CHECK(nc_vm_rd32(&vm, 0x6000) == 0xA1A1A1A1 && nc_vm_rd32(&vm, 0x5ffc) == 0xB2B2B2B2, "push pair: [6000] %08x [5ffc] %08x",
          nc_vm_rd32(&vm, 0x6000), nc_vm_rd32(&vm, 0x5ffc));
    CHECK(nc_vm_rd32(&vm, OUT + 0x50) == 0xB2B2B2B2 && nc_vm_rd32(&vm, OUT + 0x54) == 0xA1A1A1A1, "pop pair: %08x %08x",
          nc_vm_rd32(&vm, OUT + 0x50), nc_vm_rd32(&vm, OUT + 0x54));
    CHECK(nc_vm_rd32(&vm, 0x7ffe) == 0xC3C4C5C6 && nc_vm_rd32(&vm, OUT + 0x58) == 0xC3C4C5C6, "unaligned dword: mem %08x load %08x",
          nc_vm_rd32(&vm, 0x7ffe), nc_vm_rd32(&vm, OUT + 0x58));
    {
        uint8_t a[16], b[16];
        nc_vm_rd(&vm, 0x6ff8, a, 16);
        nc_vm_rd(&vm, OUT + 0x60, b, 16);
        CHECK(nc_vm_rd32(&vm, 0x6ff8) == 0xa0000000u && nc_vm_rd32(&vm, 0x7004) == 0xa0000003u && !memcmp(a, b, 16),
              "unaligned movups: %08x .. %08x, load %s", nc_vm_rd32(&vm, 0x6ff8), nc_vm_rd32(&vm, 0x7004),
              memcmp(a, b, 16) ? "differs" : "same");
    }
    T("(1s) %s", g_fail > fail1 ? "FAILED" : "OK");
    nc_vm_unmap(&vm, 0x6000, 0x2000);                 /* as it was: the later cases use these pages */
    nc_vm_map(&vm, 0x6000, 0x6000, 0x2000);
    nc_cpu_invalidate(cpu, 0x6000, 0x2000);
    {   /* (1a) the same across adjacent pages (6000/7000 next to each other again): through the
         * slow path too (an inline check of the two pages' entries was tried in r146: correct,
         * but its code at every access cost Halo ~30% of its frame rate) */
        extern uint64_t g_slow_straddle;
        const unsigned f = g_fail;
        const uint64_t s0 = g_slow_straddle;
        nc_vm_wr32(&vm, 0x7ffe, 0), nc_vm_wr32(&vm, 0x6000, 0), nc_vm_wr32(&vm, 0x5ffc, 0);
        nc_vm_wr32(&vm, 0x6ff8, 0);
        run(cpu, &vm, &c, "1a: accesses across adjacent pages");
        CHECK(nc_vm_rd32(&vm, 0x6000) == 0xA1A1A1A1 && nc_vm_rd32(&vm, 0x5ffc) == 0xB2B2B2B2 &&
                  nc_vm_rd32(&vm, OUT + 0x50) == 0xB2B2B2B2 && nc_vm_rd32(&vm, OUT + 0x54) == 0xA1A1A1A1,
              "adjacent push/pop pair: %08x %08x", nc_vm_rd32(&vm, 0x6000), nc_vm_rd32(&vm, 0x5ffc));
        CHECK(nc_vm_rd32(&vm, 0x7ffe) == 0xC3C4C5C6 && nc_vm_rd32(&vm, OUT + 0x58) == 0xC3C4C5C6,
              "adjacent unaligned dword: mem %08x load %08x", nc_vm_rd32(&vm, 0x7ffe), nc_vm_rd32(&vm, OUT + 0x58));
        uint8_t a[16], b[16];
        nc_vm_rd(&vm, 0x6ff8, a, 16);
        nc_vm_rd(&vm, OUT + 0x60, b, 16);
        CHECK(nc_vm_rd32(&vm, 0x6ff8) == 0xa0000000u && nc_vm_rd32(&vm, 0x7004) == 0xa0000003u && !memcmp(a, b, 16),
              "adjacent unaligned movups: %08x .. %08x", nc_vm_rd32(&vm, 0x6ff8), nc_vm_rd32(&vm, 0x7004));
        T("(1a) %s, %llu slow-path straddles", g_fail > f ? "FAILED" : "OK",
          (unsigned long long)(g_slow_straddle - s0));
    }
    const unsigned fail1s = g_fail;

    /* (2) deep recursion: f(n) = n ? f(n-1) + 3 : 0 */
    c.n = 0;
    e(&c, 1, 0xBC), d32(&c, 0x00800000);     /*  0 mov esp, 800000 */
    e(&c, 1, 0xB9), d32(&c, 50000);          /*  5 mov ecx, 50000 */
    e(&c, 1, 0xE8), d32(&c, 21 - 15);        /* 10 call f */
    e(&c, 1, 0xA3), d32(&c, OUT + 0x40);     /* 15 mov [OUT+40], eax */
    e(&c, 1, 0xF4);                          /* 20 hlt */
    e(&c, 4, 0x85, 0xC9, 0x74, 35 - 25);     /* 21 f: test ecx, ecx; jz base */
    e(&c, 1, 0x49);                          /* 25 dec ecx */
    e(&c, 1, 0xE8), d32(&c, (uint32_t)(21 - 31)); /* 26 call f */
    e(&c, 4, 0x83, 0xC0, 0x03, 0xC3);        /* 31 add eax, 3; ret */
    e(&c, 3, 0x31, 0xC0, 0xC3);              /* 35 base: xor eax, eax; ret */
    /* first 10 deep (no wrap), then 50000 */
    memcpy(c.b + 6, &(uint32_t){10}, 4);
    run(cpu, &vm, &c, "2a: recursion 10 deep");
    CHECK(nc_vm_rd32(&vm, OUT + 0x40) == 30, "recursion 10: %u", nc_vm_rd32(&vm, OUT + 0x40));
    memcpy(c.b + 6, &(uint32_t){50000}, 4);
    run(cpu, &vm, &c, "2b: recursion 50000 deep");
    CHECK(nc_vm_rd32(&vm, OUT + 0x40) == 150000, "recursion: %u", nc_vm_rd32(&vm, OUT + 0x40));
    T("(2) %s", g_fail > fail1s ? "FAILED" : "OK");
    const unsigned fail2 = g_fail;

    /* (3) a page with nothing: a clean stop */
    c.n = 0;
    e(&c, 1, 0xA1), d32(&c, 0x09000000);     /* mov eax, [9000000] */
    e(&c, 1, 0xA3), d32(&c, OUT + 0x44);     /* mov [OUT+44], eax: not reached */
    e(&c, 1, 0xF4);
    nc_vm_wr32(&vm, OUT + 0x44, 0x600d);
    run(cpu, &vm, &c, "3: unmapped load");
    CHECK(g_stopped && g_stop_va == 0x09000000 && g_stop_eip == CODE, "unmapped: stopped %d va %08x eip %08x",
          g_stopped, g_stop_va, g_stop_eip);
    CHECK(nc_vm_rd32(&vm, OUT + 0x44) == 0x600d, "the instruction after the stop ran");
    T("(3) %s", g_fail > fail2 ? "FAILED" : "OK");
    const unsigned fail3 = g_fail;

    /* (4) an instruction across two guest pages that are not next to each
     * other in host memory (Halo's D3D at 00189fff): each byte from its own
     * page. 0x900000 and 0x901000 map 9 MiB and 12 MiB of RAM. */
    nc_vm_map(&vm, 0x900000, 0x900000, 0x1000);
    nc_vm_map(&vm, 0x901000, 0xC00000, 0x1000);
    nc_vm_fill(&vm, 0x900000, 0xCC, 0x2000);
    c.n = 0;
    e(&c, 1, 0xA1), d32(&c, 0x2008);         /* 900ffe: mov eax, [2008] (A1 08 | 20 00 00) */
    e(&c, 1, 0xA3), d32(&c, OUT + 0x48);     /* mov [OUT+48], eax */
    e(&c, 1, 0xF4);
    nc_vm_wr32(&vm, OUT + 0x48, 0);
    g_stopped = false;
    nc_vm_wr(&vm, 0x900ffe, c.b, c.n);
    nc_cpu_invalidate(cpu, 0x900000, 0x2000);
    {
        NcCpuContext ctx;
        nc_context_init(cpu, &ctx, 0x900ffe, 0x00800000);
        T("(4: straddling instruction) running");
        nc_cpu_run(cpu, &ctx);
        T("(4: straddling instruction) back from the guest");
    }
    CHECK(!g_stopped && nc_vm_rd32(&vm, OUT + 0x48) == 0xa0000002u, "straddle: stopped %d (va %08x) value %08x",
          g_stopped, g_stop_va, nc_vm_rd32(&vm, OUT + 0x48));
    T("(4) %s", g_fail > fail3 ? "FAILED" : "OK");

    /* (5) write tracking through the page table (vm.h NC_PT_WATCH): loads from a watched
     * page leave it watched, the first store calls the hit once and later stores run
     * fast; rep stosd into a watched page hits it too. */
    {
        const unsigned fail5 = g_fail;
        static const uint32_t pages[] = { 0x3000, 0x6000 };
        g_hits = 0;
        nc_vm_watch_hit = test_hit;
        nc_vm_wr32(&vm, 0x3000, 0x5eed0001);
        for (unsigned i = 0; i < 2; i++) {
            vm.wp[pages[i] / 4096] = NC_WP_CLEAN;
            nc_vm_watch_pa(&vm, pages[i], true);
        }
        g_test_vm = &vm;
        c.n = 0;
        e(&c, 1, 0xA1), d32(&c, 0x3000);                          /* mov eax, [3000] */
        e(&c, 1, 0xA3), d32(&c, OUT + 0x50);                      /* mov [OUT+50], eax */
        e(&c, 1, 0xA1), d32(&c, 0x3000);                          /* mov eax, [3000] (again) */
        e(&c, 2, 0xC7, 0x05), d32(&c, 0x3004), d32(&c, 0x11111111); /* mov dword [3004], 11111111 */
        e(&c, 2, 0xC7, 0x05), d32(&c, 0x3008), d32(&c, 0x22222222); /* mov dword [3008], 22222222 */
        e(&c, 1, 0xB8), d32(&c, 0x33);                            /* mov eax, 33 */
        e(&c, 1, 0xBF), d32(&c, 0x6000);                          /* mov edi, 6000 */
        e(&c, 1, 0xB9), d32(&c, 4);                               /* mov ecx, 4 */
        e(&c, 2, 0xF3, 0xAB);                                     /* rep stosd */
        e(&c, 1, 0xF4);
        g_stopped = false;
        run(cpu, &vm, &c, "5: watched pages");
        const bool w3 = (vm.pt[0x3000 / 4096] & NC_PT_WATCH) != 0, w6 = (vm.pt[0x6000 / 4096] & NC_PT_WATCH) != 0;
        CHECK(!g_stopped && nc_vm_rd32(&vm, OUT + 0x50) == 0x5eed0001 && nc_vm_rd32(&vm, 0x3004) == 0x11111111 &&
                  nc_vm_rd32(&vm, 0x3008) == 0x22222222 && nc_vm_rd32(&vm, 0x600c) == 0x33,
              "watched: stopped %d load %08x stores %08x %08x stos %08x", g_stopped, nc_vm_rd32(&vm, OUT + 0x50),
              nc_vm_rd32(&vm, 0x3004), nc_vm_rd32(&vm, 0x3008), nc_vm_rd32(&vm, 0x600c));
        CHECK(g_hits == 2 && !w3 && !w6, "watched: %u hits (want 2: one a page), still watched %d %d", g_hits, w3, w6);
        nc_vm_watch_hit = NULL;
        T("(5) %s", g_fail > fail5 ? "FAILED" : "OK");
    }

out:
    T("freeing the test CPU");
    nc_cpu_destroy(cpu);
    nc_mmio_unregister(DEV);
    nc_vm_free(&vm);
    T("JIT self-test %s (%u checks failed)", g_fail ? "FAILED" : "passed", g_fail);
    return g_fail == 0;
}
