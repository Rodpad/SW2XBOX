// ldtest: differential test of the JIT's page-table load path (SW2XBOX_PT_CSE: the kept lookup).
// A C workload of loads and stores is compiled as 32-bit x86 guest code (ldguest.c) and run through
// FEXCore in page-table mode; the same source runs here as the model on a flat image. Results and all
// test pages are compared. While the guest runs, guest pages are moved to other host pages (with both
// tables updated) inside system ops and inside the slow path, so a kept lookup that outlives a table
// change reads garbage and the comparison fails.
#include "Common/HostFeatures.h"

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/LogManager.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <utility>
#include <string>

#include "ldguest_bin.h"

namespace {
constexpr size_t RAM = 1 << 20, PAGES = RAM >> 12;
constexpr uint32_t T0 = 0x20000, TPAGES = 48, SLOW = 0x70000, SPARE = 64;
uint8_t* g_host;          // PAGES + SPARE host pages
uint64_t* g_table;        // stores, then loads (1 << 20 on)
uint64_t g_true[PAGES];   // host = g_true[page] + guest address
uint32_t g_spare[SPARE];  // free host page numbers
uint32_t g_x = 0x2468ace1;
int g_slow, g_stop, g_sys, g_moves, g_undecoded;
bool g_inv_on_slow = true, g_move_on_slow = true, g_move_on_sys = true;

uint32_t Rnd() { g_x ^= g_x << 13; g_x ^= g_x >> 17; g_x ^= g_x << 5; return g_x; }
uint8_t* H(uint32_t a) { return reinterpret_cast<uint8_t*>(g_true[a >> 12] + a); }

// Moves a test page to a spare host page; the old host page is filled with garbage and becomes spare.
void MovePage() {
  const uint32_t page = (T0 >> 12) + Rnd() % TPAGES, si = Rnd() % SPARE;
  uint8_t* old = H(page << 12);
  uint8_t* now = g_host + uint64_t(g_spare[si]) * 4096;
  memcpy(now, old, 4096);
  memset(old, 0xEE, 4096);
  g_spare[si] = static_cast<uint32_t>((old - g_host) / 4096);
  g_true[page] = reinterpret_cast<uint64_t>(now) - uint64_t(page) * 4096;
  g_table[page] = g_true[page];
  g_table[page + (1u << 20)] = g_true[page];
  g_moves++;
}

class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    const uint64_t Info = Frame->SystemOpInfo;
    if (!Info) { fprintf(stderr, "unexpected syscall at %08lx\n", (unsigned long)Frame->State.rip); abort(); }
    g_sys++;
    if (g_move_on_sys) { for (int i = 0; i < 6; i++) MovePage(); }
    Frame->State.rip += (Info >> 8) & 0xff;
    Frame->SystemOpInfo = 0;
  }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {0, 1ull << 32, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};
class Signals final : public FEXCore::SignalDelegator {};
void Msg(LogMan::DebugLevels L, const char* M) {
  if (L <= LogMan::DebugLevels::ERROR) fprintf(stderr, "fex %s %s\n", LogMan::DebugLevelStr(L), M);
}
void Assert(const char* M) { fprintf(stderr, "fex ASSERT %s\n", M); abort(); }

// The slow path: a load or store (the instruction after the lookup's add) at Frame->SlowMemAddr,
// done byte by byte through the real mapping (so page-straddling accesses work).
uint64_t SlowMem(void*, void* Frame, uint64_t* R, uint64_t PC) {
  auto* F = static_cast<FEXCore::Core::CpuStateFrame*>(Frame);
  const uint32_t A = static_cast<uint32_t>(F->SlowMemAddr);
  const uint32_t* I = reinterpret_cast<const uint32_t*>(PC);
  g_slow++;
  const uint32_t W = I[1];
  uint32_t size, opc, rt;
  int64_t off;
  if ((W & 0x3B000000u) == 0x39000000u) {          // unsigned offset
    size = 1u << (W >> 30); opc = (W >> 22) & 3; rt = W & 31; off = int64_t((W >> 10) & 0xfff) * size;
  } else if ((W & 0x3B200C00u) == 0x38000000u) {   // unscaled
    size = 1u << (W >> 30); opc = (W >> 22) & 3; rt = W & 31; off = (int64_t(W >> 12 & 0x1ff) ^ 0x100) - 0x100;
  } else {
    if (g_undecoded++ < 8) fprintf(stderr, "slow: undecoded %08x after %08x at guest %08x\n", W, I[0], A);
    g_stop++;
    return 0;
  }
  const uint32_t va = A + static_cast<uint32_t>(off);
  for (uint32_t b = 0; b < size; b++) { if (((va + b) >> 12) >= PAGES) { g_stop++; return 0; } }
  if (opc == 0) {
    const uint64_t v = rt == 31 ? 0 : R[rt];
    for (uint32_t b = 0; b < size; b++) *H(va + b) = static_cast<uint8_t>(v >> (8 * b));
  } else {
    uint64_t v = 0;
    for (uint32_t b = 0; b < size; b++) v |= uint64_t(*H(va + b)) << (8 * b);
    if (opc >= 2 && size < 8) {
      const int64_t sv = static_cast<int64_t>(v << (64 - 8 * size)) >> (64 - 8 * size);
      v = opc == 2 ? static_cast<uint64_t>(sv) : static_cast<uint32_t>(sv);
    }
    if (rt != 31) R[rt] = v;
  }
  if (g_move_on_slow) {
    MovePage();
    MovePage();
    if (g_inv_on_slow) R[22] = 1u << 20;   // what the emulator's handler must do when it changes the tables
  }
  return PC + 8;
}

// The model
uint8_t g_ref[RAM];
} // namespace
extern "C" {
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
}
static u8 LD8(u32 a) { return g_ref[a]; }
static u16 LD16(u32 a) { u16 v; memcpy(&v, g_ref + a, 2); return v; }
static u32 LD32(u32 a) { u32 v; memcpy(&v, g_ref + a, 4); return v; }
static void ST8(u32 a, u32 v) { g_ref[a] = (u8)v; }
static void ST16(u32 a, u32 v) { u16 x = (u16)v; memcpy(g_ref + a, &x, 2); }
static void ST32(u32 a, u32 v) { memcpy(g_ref + a, &v, 4); }
namespace model {
#define SYS() ((void)0)
#define CPUID() ((void)0)
#define SLOWPAGE 0x00070000u
static inline u32 rnd(u32* s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }
#include "ldwork_body.inc"
}

int main(int argc, char** argv) {
  const uint32_t runs = argc > 1 ? strtoul(argv[1], nullptr, 0) : 200;
  const uint32_t n = argc > 2 ? strtoul(argv[2], nullptr, 0) : 20000;
  if (getenv("LD_NOINV")) g_inv_on_slow = false;
  if (getenv("LD_NOMOVE")) g_move_on_slow = g_move_on_sys = false;
  LogMan::Throw::InstallHandler(Assert);
  LogMan::Msg::InstallHandler(Msg);

  g_host = static_cast<uint8_t*>(mmap(nullptr, (PAGES + SPARE) * 4096 + 0x20000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) + 0x10000;
  mprotect(g_host, (PAGES + SPARE) * 4096, PROT_READ | PROT_WRITE);
  g_table = static_cast<uint64_t*>(malloc(sizeof(uint64_t) << 21));
  for (uint32_t i = 0; i < (2u << 20); i++) g_table[i] = 1ull << 63;
  static uint32_t perm[PAGES + SPARE];
  for (uint32_t i = 0; i < PAGES + SPARE; i++) perm[i] = i;
  for (uint32_t i = PAGES + SPARE - 1; i > 0; i--) { uint32_t j = Rnd() % (i + 1); std::swap(perm[i], perm[j]); }
  for (uint32_t i = 0; i < PAGES; i++) {
    g_true[i] = reinterpret_cast<uint64_t>(g_host) + uint64_t(perm[i]) * 4096 - uint64_t(i) * 4096;
    g_table[i] = g_true[i];
    g_table[i + (1u << 20)] = g_true[i];
  }
  for (uint32_t i = 0; i < SPARE; i++) { g_spare[i] = perm[PAGES + i]; memset(g_host + uint64_t(g_spare[i]) * 4096, 0xEE, 4096); }
  g_table[SLOW >> 12] |= 1ull << 63;                 // a page that is slow for loads and stores
  g_table[(SLOW >> 12) + (1u << 20)] |= 1ull << 63;
  for (uint32_t i = 0; i < sizeof(ldguest_bin); i++) *H(0x10000 + i) = ldguest_bin[i];

  FEXCore::Config::Initialize();
  FEXCore::Config::ReloadMetaLayer();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");

  Syscalls Sys; Signals Sig;
  auto CTX = FEXCore::Context::Context::CreateNewContext(FEX::FetchHostFeatures());
  CTX->SetSignalDelegator(&Sig);
  CTX->SetSyscallHandler(&Sys);
  CTX->SetGuestMemoryBase(reinterpret_cast<uint64_t>(g_host));
  CTX->SetGuestPageTable(g_table);
  CTX->SetGuestSlowMemHandler(SlowMem, nullptr);
  CTX->EnableSystemOps();
  CTX->EnableExitOnHLT();
  if (!CTX->InitCore()) { fprintf(stderr, "InitCore failed\n"); return 1; }

  using FEXCore::Core::CPUState;
  auto* T = CTX->CreateThread();
  auto& S = T->CurrentFrame->State;
  constexpr size_t CRS = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
  auto* crs = static_cast<uint8_t*>(mmap(nullptr, CRS + 0x2000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  mprotect(crs + 0x1000, CRS, PROT_READ | PROT_WRITE);
  T->CallRetStackBase = crs + 0x1000;
  static FEXCore::Core::CPUState::gdt_segment Gdt[32] {};
  for (auto& G : Gdt) {
    CPUState::SetGDTBase(&G, 0); CPUState::SetGDTLimit(&G, 0xF'FFFFu);
    G.L = 0; G.D = 1; G.P = 1; G.S = 1; G.G = 1;
  }
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_GDT] = Gdt;
  S.segment_arrays[CPUState::SEGMENT_ARRAY_INDEX_LDT] = Gdt;
  S.cs_idx = CPUState::DEFAULT_USER_CS << 3;
  S.cs_cached = 0;
  if (!S.mxcsr) S.mxcsr = 0x1F80;

  unsigned fails = 0;
  uint32_t fill = 7;
  for (uint32_t run = 0; run < runs; run++) {
    // same contents for the guest and the model: test pages, the slow page
    for (uint32_t a = T0; a < T0 + TPAGES * 4096; a += 4) { fill = fill * 1664525u + 1013904223u; memcpy(H(a), &fill, 4); memcpy(g_ref + a, &fill, 4); }
    for (uint32_t a = SLOW; a < SLOW + 4096; a += 4) { fill = fill * 1664525u + 1013904223u; memcpy(H(a), &fill, 4); memcpy(g_ref + a, &fill, 4); }
    const uint32_t seed = Rnd(), flags = run % 8;
    const uint32_t params[5] = {seed, n, T0, TPAGES, flags};
    memcpy(H(0x8000), params, sizeof params);
    const uint32_t want = model::work(seed, n, T0, TPAGES, flags);
    S.gregs[FEXCore::X86State::REG_RSP] = 0x90000;
    S.callret_sp = reinterpret_cast<uint64_t>(T->CallRetStackBase) + CRS / 4;
    CTX->SetFlagsFromCompactedEFLAGS(T, 0x202);
    S.rip = ldguest_entry;
    const int st0 = g_stop;
    CTX->ExecuteThread(T);
    uint32_t got;
    memcpy(&got, H(0x8020), 4);
    bool mem_ok = true;
    for (uint32_t p = T0 >> 12; p < (T0 >> 12) + TPAGES; p++) mem_ok = mem_ok && !memcmp(H(p << 12), g_ref + (p << 12), 4096);
    if (got != want || !mem_ok || g_stop != st0) {
      fails++;
      if (fails <= 10) fprintf(stderr, "FAIL run %u flags %u seed %08x: result %08x want %08x, memory %s%s, eip %08lx\n", run, flags, seed, got, want,
                               mem_ok ? "ok" : "DIFFERS", g_stop != st0 ? ", STOPPED" : "", (unsigned long)S.rip);
    }
  }
  const char* cse = getenv("SW2XBOX_PT_CSE");
  printf("ldtest (PT_CSE %s%s%s): %u runs x %u steps, slow calls %d, system ops %d, page moves %d, FAILS %u\n", cse && cse[0] == '0' ? "off" : "on",
         g_inv_on_slow ? "" : ", no invalidate in the slow path", g_move_on_slow ? "" : ", no moves", runs, n, g_slow, g_sys, g_moves, fails);
  return fails ? 2 : 0;
}
