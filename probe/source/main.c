// SW2XBOX probe: checks the Horizon / kaiHEN features an original Xbox emulator
// (hakuX: FEX JIT + native kernel) depends on. Results go to stdout (nxlink -s
// shows them on the PC) and to sdmc:/switch/sw2xbox/probe.log, flushed line by
// line so a crash shows which step it was in.
//
// What it answers:
//   [reserve]   can we find and keep a 4 GiB + guards window for guest memory?
//   [alias]     can one heap page be seen at several addresses (hakuX's memfd + MAP_FIXED)?
//   [shared]    can a 64 / 128 MB shared-memory block be mapped twice (the RAM windows)?
//   [jit]       FEX-sized JIT buffers (64 / 256 MB)
//   [exc]       do exceptions reach us, on the main thread and on a worker thread, and how
//               much does a round trip cost (write-protect fault, unmapped-page fault)?
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <sys/stat.h>
#include <switch.h>
#include <kaihen.h>

#define LOGPATH "sdmc:/switch/sw2xbox/probe.log"

static void L(const char* f, ...) {
  va_list ap; va_start(ap, f); char b[1024]; vsnprintf(b, sizeof b, f, ap); va_end(ap);
  FILE* lg = fopen(LOGPATH, "a"); if (lg) { fputs(b, lg); fputc('\n', lg); fclose(lg); }
  printf("%s\n", b); fflush(stdout);
  svcSleepThread(40000000);  // 40 ms: let the line leave over nxlink before a possible crash
}
static double us(u64 t0, u64 t1) { return armTicksToNs(t1 - t0) / 1000.0; }

// ---------------------------------------------------------------- exceptions
typedef struct { u64 x[9]; u64 lr, sp, pc; u32 pstate, afsr0, afsr1, esr; u64 far; } ExcFrame;
static volatile u64 g_protPage;   // write-protected page: handler makes it writable again
static volatile u64 g_holePage;   // unmapped page: handler skips the faulting instruction
static volatile int g_faults, g_logged;
static volatile u64 g_lastFar, g_lastPc; static volatile u32 g_lastEsr, g_lastDesc;

int sw2_exception(u32 desc, ExcFrame* f) {
  g_faults++; g_lastFar = f->far; g_lastPc = f->pc; g_lastEsr = f->esr; g_lastDesc = desc;
  u64 page = f->far & ~0xfffULL;
  if (g_protPage && page == g_protPage) {
    if (R_SUCCEEDED(svcSetMemoryPermission((void*)g_protPage, 0x1000, Perm_Rw))) return 1;
  }
  if (g_holePage && page == g_holePage) { f->pc += 4; return 1; }  // emulate: skip the load (MMIO-style)
  if (!g_logged) { g_logged = 1; L("  UNHANDLED exception desc 0x%x pc %lx far %lx esr %x", desc, f->pc, f->far, f->esr); }
  return 0;
}

// ---------------------------------------------------------------- svc gate
// Under kaiHEN a syscall the app may not use takes the whole console down (runs 2 and 3), so
// every test asks the loader's syscall hints first and is skipped when the call isn't granted.
static bool can(unsigned svc, const char* name) {
  bool h = envIsSyscallHinted(svc); L("  svc 0x%02x %-26s %s", svc, name, h ? "granted" : "NOT granted"); return h;
}
static void hints(void) {
  static const struct { unsigned id; const char* n; } s[] = {
    {0x02, "SetMemoryPermission"}, {0x04, "MapMemory"}, {0x13, "MapSharedMemory"}, {0x28, "ReturnFromException"},
    {0x4B, "CreateCodeMemory"}, {0x4C, "ControlCodeMemory"}, {0x50, "CreateSharedMemory"}, {0x51, "MapTransferMemory"},
    {0x73, "SetProcessMemoryPermission"}, {0x74, "MapProcessMemory"}, {0x77, "MapProcessCodeMemory"}, {0x2C, "MapPhysicalMemory"}};
  for (unsigned i = 0; i < sizeof s / sizeof *s; i++) can(s[i].id, s[i].n);
}

// ---------------------------------------------------------------- tests
static void info(void) {
  static const struct { int id; const char* n; } ids[] = {
    {2, "alias base"}, {3, "alias size"}, {4, "heap base"}, {5, "heap size"}, {6, "total memory"}, {7, "used memory"},
    {12, "aslr base"}, {13, "aslr size"}, {14, "stack base"}, {15, "stack size"}, {36, "address space size"}};
  for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++) { u64 v = 0; Result r = svcGetInfo(&v, ids[i].id, CUR_PROCESS_HANDLE, 0); L("  %-20s rc %x  0x%lx (%lu MB)", ids[i].n, r, v, v >> 20); }
  L("  own process handle 0x%x", envGetOwnProcessHandle());
}

static void* g_resv;            // 4 GiB + guards, the guest address space
static VirtmemReservation* g_rv;
static void reserve(void) {
  const u64 sz = (1ULL << 32) + 0x20000;
  virtmemLock(); void* a = virtmemFindAslr(sz, 0x10000); if (a) g_rv = virtmemAddReservation(a, sz); virtmemUnlock();
  L("  4 GiB + 128 KB window: %p, reservation %s", a, g_rv ? "kept" : "FAILED");
  if (!a) return;
  MemoryInfo mi; u32 pi; svcQueryMemory(&mi, &pi, (u64)a); L("  window state: type 0x%x perm %x, free run %lu MB", mi.type, mi.perm, mi.size >> 20);
  g_resv = (u8*)a + 0x10000;
}

static void alias(void) {
  Handle self = envGetOwnProcessHandle();
  const size_t ram = 64 << 20; u8* heap = memalign(0x10000, ram);
  L("  64 MB guest RAM at %p", heap); if (!heap || !g_resv) { L("  skipped (no RAM or no window)"); free(heap); return; }
  memset(heap, 0, ram);
  u8* base = g_resv;

  // 1. One page at the contiguous window (0x80000000 + pa).
  u8* src = heap + 0x5000; u8* dst = base + 0x80000000ULL + 0x5000;
  Result r = svcMapProcessMemory(dst, self, (u64)src, 0x1000);
  L("  svcMapProcessMemory 1 page -> %p: rc %x", dst, r);
  if (R_SUCCEEDED(r)) {
    src[0x10] = 0x11; u8 a = dst[0x10]; dst[0x20] = 0x22; u8 b = src[0x20];
    MemoryInfo mi; u32 pi; svcQueryMemory(&mi, &pi, (u64)src);
    L("  src->alias %s, alias->src %s, source perm after map %x", a == 0x11 ? "ok" : "NO", b == 0x22 ? "ok" : "NO", mi.perm);
    // 2. The same page at two more addresses (GPU window 0xF0000000 and a virtual address).
    u8* d2 = base + 0xF0000000ULL + 0x5000; u8* d3 = base + 0x00012000ULL;
    Result r2 = svcMapProcessMemory(d2, self, (u64)src, 0x1000), r3 = svcMapProcessMemory(d3, self, (u64)src, 0x1000);
    L("  second alias rc %x, third alias rc %x", r2, r3);
    if (R_SUCCEEDED(r2) && R_SUCCEEDED(r3)) { d3[0x30] = 0x33; L("  three views agree: %s", (src[0x30] == 0x33 && dst[0x30] == 0x33 && d2[0x30] == 0x33) ? "yes" : "NO"); }
    if (R_SUCCEEDED(r3)) svcUnmapProcessMemory(d3, self, (u64)src, 0x1000);
    if (R_SUCCEEDED(r2)) svcUnmapProcessMemory(d2, self, (u64)src, 0x1000);
    svcUnmapProcessMemory(dst, self, (u64)src, 0x1000);
  }
  // 3. Whole 64 MB at the contiguous window in one call, then cost per 4 KB page.
  u64 t0 = armGetSystemTick(); r = svcMapProcessMemory(base + 0x80000000ULL, self, (u64)heap, ram); u64 t1 = armGetSystemTick();
  L("  map all 64 MB at 0x80000000: rc %x, %.0f us", r, us(t0, t1));
  if (R_SUCCEEDED(r)) {
    heap[ram - 1] = 0x44; L("  last byte via window: %s", base[0x80000000ULL + ram - 1] == 0x44 ? "ok" : "NO");
    int ok = 0; t0 = armGetSystemTick();
    for (int i = 0; i < 1024; i++) if (R_SUCCEEDED(svcMapProcessMemory(base + 0x10000000ULL + (u64)i * 0x2000, self, (u64)heap + (u64)i * 0x1000, 0x1000))) ok++;
    t1 = armGetSystemTick(); L("  1024 single-page aliases on top: %d ok, %.1f us each", ok, us(t0, t1) / 1024);
    t0 = armGetSystemTick();
    for (int i = 0; i < ok; i++) svcUnmapProcessMemory(base + 0x10000000ULL + (u64)i * 0x2000, self, (u64)heap + (u64)i * 0x1000, 0x1000);
    t1 = armGetSystemTick(); L("  unmap: %.1f us each", ok ? us(t0, t1) / ok : 0.0);
    svcUnmapProcessMemory(base + 0x80000000ULL, self, (u64)heap, ram);
  }
  // 4. svcMapMemory for comparison (known to hide the source).
  virtmemLock(); u8* st = virtmemFindStack(0x10000, 0x10000); r = st ? svcMapMemory(st, heap + 0x10000, 0x10000) : (Result)-1; virtmemUnlock();
  L("  svcMapMemory 64 KB (stack region): rc %x", r);
  if (R_SUCCEEDED(r)) { MemoryInfo mi; u32 pi; svcQueryMemory(&mi, &pi, (u64)heap + 0x10000); L("  source perm after svcMapMemory: %x", mi.perm); svcUnmapMemory(st, heap + 0x10000, 0x10000); }
  free(heap);
}

static void shared_twice(size_t sz) {
  if (!envIsSyscallHinted(0x50) || !envIsSyscallHinted(0x13)) { L("  %zu MB: skipped (CreateSharedMemory / MapSharedMemory not granted)", sz >> 20); return; }
  Handle h; Result r = svcCreateSharedMemory(&h, sz, Perm_Rw, Perm_Rw); L("  svcCreateSharedMemory %zu MB: rc %x", sz >> 20, r);
  if (R_FAILED(r)) return;
  u8* a = g_resv ? (u8*)g_resv + 0x80000000ULL : NULL; u8* b = g_resv ? (u8*)g_resv + 0xF0000000ULL : NULL;
  if (!a) { virtmemLock(); a = virtmemFindAslr(sz, 0x10000); b = virtmemFindAslr(sz * 2, 0x10000); if (b) b += sz; virtmemUnlock(); }
  Result r1 = svcMapSharedMemory(h, a, sz, Perm_Rw), r2 = svcMapSharedMemory(h, b, sz, Perm_Rw);
  L("  map at %p rc %x, second map at %p rc %x", a, r1, b, r2);
  if (R_SUCCEEDED(r1) && R_SUCCEEDED(r2)) { a[sz - 7] = 0x5a; b[3] = 0xa5; L("  mirror %s", (b[sz - 7] == 0x5a && a[3] == 0xa5) ? "works" : "does NOT mirror"); }
  if (R_SUCCEEDED(r2)) svcUnmapSharedMemory(h, b, sz);
  if (R_SUCCEEDED(r1)) svcUnmapSharedMemory(h, a, sz);
  svcCloseHandle(h);
}

static void jit(void) {
  static const u32 mb[] = {64, 256};
  for (int i = 0; i < 2; i++) {
    Jit j; u64 t0 = armGetSystemTick(); Result r = jitCreate(&j, (size_t)mb[i] << 20); u64 t1 = armGetSystemTick();
    L("  jitCreate %u MB: rc %x, %.0f us, rw %p rx %p", mb[i], r, us(t0, t1), R_SUCCEEDED(r) ? jitGetRwAddr(&j) : NULL, R_SUCCEEDED(r) ? jitGetRxAddr(&j) : NULL);
    if (R_FAILED(r)) continue;
    u32* p = (u32*)((u8*)jitGetRwAddr(&j) + ((size_t)mb[i] << 20) - 0x1000); p[0] = 0x52800540; p[1] = 0xd65f03c0;  // mov w0,#42; ret
    KaihenJitRange rg = {((u64)mb[i] << 20) - 0x1000, 8}; r = kaihenJitPublishRanges(&j, &rg, 1);
    int (*fn)(void) = (int (*)(void))((u8*)jitGetRxAddr(&j) + ((size_t)mb[i] << 20) - 0x1000);
    L("  publish at end rc %x, call -> %d (expect 42)", r, R_SUCCEEDED(r) ? fn() : -1);
    jitClose(&j);
  }
}

static int hole_load(volatile u32* p) {  // the load is skipped by the handler: returns 7
  int v;
  __asm__ volatile("mov w9, #7\n\tldr w9, [%1]\n\tmov %w0, w9" : "=r"(v) : "r"(p) : "x9", "memory");
  return v;
}

static void exc_body(const char* where) {
  u8* heap = memalign(0x1000, 0x10000); memset(heap, 0, 0x10000);
  g_faults = 0; g_protPage = (u64)(heap + 0x4000);
  Result r = svcSetMemoryPermission((void*)g_protPage, 0x1000, Perm_R); L("  [%s] protect page rc %x; writing to it...", where, r);
  if (R_SUCCEEDED(r)) {
    u64 t0 = armGetSystemTick(); ((volatile u8*)g_protPage)[5] = 0x99; u64 t1 = armGetSystemTick();
    L("  [%s] write resumed: %d fault(s), value %x, %.0f us, esr %x", where, g_faults, ((u8*)g_protPage)[5], us(t0, t1), g_lastEsr);
    double acc = 1.5; u64 k = 7; int bad = 0; t0 = armGetSystemTick();
    for (int i = 0; i < 500; i++) { svcSetMemoryPermission((void*)g_protPage, 0x1000, Perm_R); double before = acc * 1.25 + i; u64 kb = k * 31 + i; ((volatile u8*)g_protPage)[i] = (u8)i; acc = before; k = kb; if (((u8*)g_protPage)[i] != (u8)i) bad++; }
    t1 = armGetSystemTick(); L("  [%s] 500 write-fault round trips: %.1f us each (incl. re-protect), %d faults, %d bad, regs %s", where, us(t0, t1) / 500, g_faults, bad, (k > 7 && acc > 1.5) ? "kept" : "LOST");
  }
  g_protPage = 0; free(heap);
  // MMIO-style: a load from an unmapped page inside the guest window.
  if (g_resv) {
    g_holePage = (u64)g_resv + 0xFD000000ULL; g_faults = 0;
    L("  [%s] load from unmapped %lx...", where, g_holePage);
    u64 t0 = armGetSystemTick(); int v = hole_load((volatile u32*)g_holePage); u64 t1 = armGetSystemTick();
    L("  [%s] resumed: %d fault(s), value %d (expect 7), %.0f us", where, g_faults, v, us(t0, t1));
    t0 = armGetSystemTick(); int s = 0; for (int i = 0; i < 1000; i++) s += hole_load((volatile u32*)(g_holePage + (i & 0x3ff) * 4)); t1 = armGetSystemTick();
    L("  [%s] 1000 unmapped-load round trips: %.2f us each, sum %d (expect 7000)", where, us(t0, t1) / 1000, s);
    g_holePage = 0;
  }
}

static void exc_thread(void* arg) { exc_body("core 1 thread"); }

static void exceptions(void) {
  if (!envIsSyscallHinted(0x02) || !envIsSyscallHinted(0x28)) { L("  skipped (SetMemoryPermission / ReturnFromException not granted)"); return; }
  exc_body("main thread");
  Thread t; Result r = threadCreate(&t, exc_thread, NULL, NULL, 0x20000, 0x2C, 1);
  if (R_SUCCEEDED(r)) r = threadStart(&t);
  L("  worker thread start rc %x", r);
  if (R_SUCCEEDED(r)) { threadWaitForExit(&t); threadClose(&t); }
}

int main(int argc, char** argv) {
  socketInitializeDefault(); int nx = nxlinkStdio();
  mkdir("sdmc:/switch", 0777); mkdir("sdmc:/switch/sw2xbox", 0777); remove(LOGPATH);
  L("SW2XBOX probe 4 (nxlink %s)", nx >= 0 ? "on" : "off");
  L("[memory]"); info();
  L("[svc hints]"); hints();
  L("[reserve]"); reserve();
  L("[alias] skipped: svcMapProcessMemory on our own process crashed the console (run 2)");
  L("[shared]"); shared_twice(64 << 20); shared_twice(128 << 20);
  L("[jit]"); jit();
  L("[exc]"); exceptions();
  L("[done]");
  if (g_rv) { virtmemLock(); virtmemRemoveReservation(g_rv); virtmemUnlock(); }
  socketExit();
  return 0;
}
