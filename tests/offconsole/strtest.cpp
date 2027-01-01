// strtest: differential test of the JIT's native rep movs / rep stos path in page-table mode.
// Each case runs "[cld|std] rep movs/stos ; hlt" through FEXCore with host-set registers and
// compares registers and ALL of guest RAM (in host layout, pages shuffled) with a C model.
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
#include <vector>

namespace {
class Syscalls final : public FEXCore::HLE::SyscallHandler {
public:
  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    fprintf(stderr, "unexpected system op %lx at %08lx\n", (unsigned long)Frame->SystemOpInfo, (unsigned long)Frame->State.rip);
    abort();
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
  if (L <= LogMan::DebugLevels::INFO) fprintf(stderr, "fex %s %s\n", LogMan::DebugLevelStr(L), M);
}
void Assert(const char* M) {
  fprintf(stderr, "fex ASSERT %s\n", M);
  abort();
}

constexpr size_t RAM = 1 << 20, PAGES = RAM >> 12; // guest 0 .. 1 MiB
constexpr uint32_t CODE = 0x1000;                   // one code page
constexpr uint32_t T0 = 0x10000, TPAGES = 64;       // the test region, 64 pages
uint8_t* g_ram;
uint64_t* g_table;      // [0, 1<<20): stores, [1<<20, 2<<20): loads
uint64_t g_true[PAGES]; // the real mapping: host = g_true[page] + guest address
int g_slow, g_stop, g_str;

uint8_t* H(uint32_t a) { return (a >> 12) < PAGES ? reinterpret_cast<uint8_t*>(g_true[a >> 12] + a) : nullptr; }

// The handler: string-op descriptors only (nothing else in the test code touches memory).
uint64_t SlowMem(void*, void*, uint64_t* R, uint64_t PC) {
  const uint32_t* d = reinterpret_cast<const uint32_t*>(PC);
  g_slow++;
  if (d[0] >> 16) { fprintf(stderr, "slow: not a string op at %lx: %08x\n", (unsigned long)PC, d[0]); g_stop++; return 0; }
  g_str++;
  const unsigned kind = d[0] & 15, size = 1u << ((d[0] >> 4) & 3);
  const bool dir_inline = d[0] & 0x40, dir_neg = d[0] & 0x80;
  const unsigned r_a = d[1] & 31, r_b = (d[1] >> 5) & 31, r_len = (d[1] >> 10) & 31;
  const unsigned r_dir = d[2] & 31, r_out0 = (d[2] >> 5) & 31, r_out1 = (d[2] >> 10) & 31;
  const bool back = dir_inline ? dir_neg : ((R[r_dir] >> 1) & 1);
  const uint64_t len = R[r_len];
  const int64_t step = back ? -(int64_t)size : (int64_t)size;
  if (len > (1u << 16)) { g_stop++; return 0; }
  if (kind == 1) {
    uint32_t dst = (uint32_t)R[r_a], src = (uint32_t)R[r_b];
    for (uint64_t i = 0; i < len; i++) {
      uint8_t v[8];
      for (unsigned b = 0; b < size; b++) { uint8_t* p = H(src + b); if (!p) { g_stop++; return 0; } v[b] = *p; }
      for (unsigned b = 0; b < size; b++) { uint8_t* p = H(dst + b); if (!p) { g_stop++; return 0; } *p = v[b]; }
      dst += (uint32_t)step, src += (uint32_t)step;
    }
    const uint64_t o0 = R[r_a] + (uint64_t)((int64_t)len * step), o1 = R[r_b] + (uint64_t)((int64_t)len * step);
    R[r_out0] = o0;
    R[r_out1] = o1;
    return PC + 12;
  }
  if (kind == 2) {
    const bool has_prefix = d[0] & 0x100;
    uint32_t addr = (uint32_t)R[r_a] + (has_prefix ? (uint32_t)R[r_out1] : 0);
    const uint64_t value = r_b == 31 ? 0 : R[r_b];
    for (uint64_t i = 0; i < len; i++) {
      for (unsigned b = 0; b < size; b++) { uint8_t* p = H(addr + b); if (!p) { g_stop++; return 0; } *p = (uint8_t)(value >> (8 * b)); }
      addr += (uint32_t)step;
    }
    R[r_out0] = R[r_a] + (uint64_t)((int64_t)len * step);
    return PC + 12;
  }
  g_stop++;
  return 0;
}

// The model, on a second RAM image in the same host layout.
uint8_t* g_ref;
uint8_t* HR(uint32_t a) { return (a >> 12) < PAGES ? g_ref + (H(a) - g_ram) : nullptr; }
struct Regs { uint32_t esi, edi, ecx, eax; };
bool Model(bool movs, unsigned size, bool back, Regs& r) {
  const int32_t step = back ? -(int32_t)size : (int32_t)size;
  while (r.ecx) {
    uint8_t v[4];
    for (unsigned b = 0; b < size; b++) {
      if (movs) { uint8_t* p = HR(r.esi + b); if (!p) return false; v[b] = *p; }
      else v[b] = (uint8_t)(r.eax >> (8 * b));
    }
    for (unsigned b = 0; b < size; b++) { uint8_t* p = HR(r.edi + b); if (!p) return false; *p = v[b]; }
    r.edi += step;
    if (movs) r.esi += step;
    r.ecx--;
  }
  return true;
}
uint32_t g_x = 0x1234567;
uint32_t Rnd() { g_x ^= g_x << 13; g_x ^= g_x >> 17; g_x ^= g_x << 5; return g_x; }
} // namespace

int main(int argc, char** argv) {
  const uint32_t random_cases = argc > 1 ? strtoul(argv[1], nullptr, 0) : 4000;
  LogMan::Throw::InstallHandler(Assert);
  LogMan::Msg::InstallHandler(Msg);

  // guard pages around both images: a stray native access outside RAM faults here
  auto Img = [] {
    auto* m = static_cast<uint8_t*>(mmap(nullptr, RAM + 0x20000, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    mprotect(m + 0x10000, RAM, PROT_READ | PROT_WRITE);
    return m + 0x10000;
  };
  g_ram = Img();
  g_ref = Img();
  g_table = static_cast<uint64_t*>(malloc(sizeof(uint64_t) << 21));
  for (uint32_t i = 0; i < (2u << 20); i++) g_table[i] = 1ull << 63;
  static uint32_t perm[PAGES];
  for (uint32_t i = 0; i < PAGES; i++) perm[i] = i;
  for (uint32_t i = PAGES - 1; i > 0; i--) { uint32_t j = Rnd() % (i + 1); std::swap(perm[i], perm[j]); }
  for (uint32_t i = 0; i < PAGES; i++) {
    g_true[i] = reinterpret_cast<uint64_t>(g_ram) + uint64_t(perm[i]) * 4096 - uint64_t(i) * 4096;
    g_table[i] = g_true[i];
    g_table[i + (1u << 20)] = g_true[i];
  }
  // test region page kinds: every 5th page watched (stores slow, loads fast), every 11th slow for both
  auto Kind = [](uint32_t page) { const uint32_t k = page - (T0 >> 12); return k % 11 == 7 ? 2 : k % 5 == 3 ? 1 : 0; };
  for (uint32_t p = T0 >> 12; p < (T0 >> 12) + TPAGES; p++) {
    if (Kind(p) >= 1) g_table[p] |= 1ull << 63;
    if (Kind(p) == 2) g_table[p + (1u << 20)] |= 1ull << 63;
  }

  // code variants: df mode (0 none: run-time flag, 1 cld, 2 std) x op (movs, stos) x size (1, 2, 4)
  uint32_t entry[3][2][3];
  {
    uint32_t a = CODE;
    for (int df = 0; df < 3; df++) for (int op = 0; op < 2; op++) for (int sz = 0; sz < 3; sz++) {
      entry[df][op][sz] = a;
      if (df == 1) *H(a++) = 0xFC;
      if (df == 2) *H(a++) = 0xFD;
      *H(a++) = 0xF3;
      if (sz == 1) *H(a++) = 0x66;
      *H(a++) = (op == 0 ? 0xA4 : 0xAA) + (sz ? 1 : 0);
      *H(a++) = 0xF4;
      a = (a + 15) & ~15u;
    }
  }

  FEXCore::Config::Initialize();
  FEXCore::Config::ReloadMetaLayer();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::CONFIG_MULTIBLOCK, "1");

  Syscalls Sys; Signals Sig;
  auto CTX = FEXCore::Context::Context::CreateNewContext(FEX::FetchHostFeatures());
  CTX->SetSignalDelegator(&Sig);
  CTX->SetSyscallHandler(&Sys);
  CTX->SetGuestMemoryBase(reinterpret_cast<uint64_t>(g_ram));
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

  const bool forced_c = getenv("SW2XBOX_STRING_C") && getenv("SW2XBOX_STRING_C")[0] == '1';
  unsigned cases = 0, fails = 0, fast = 0, slow = 0, stops = 0, fast_wrong = 0;
  uint32_t fill = 1;
  auto Run = [&](int df, bool movs, int sz, bool back_flag, Regs in) {
    const unsigned size = 1u << sz;
    const bool back = df == 2 || (df == 0 && back_flag);
    // fresh, identical contents in the test region of both images
    for (uint32_t a = T0; a < T0 + TPAGES * 4096; a += 4) { fill = fill * 1664525u + 1013904223u; memcpy(H(a), &fill, 4); memcpy(HR(a), &fill, 4); }
    Regs want = in;
    const bool model_ok = Model(movs, size, back, want);
    S.gregs[FEXCore::X86State::REG_RSI] = in.esi;
    S.gregs[FEXCore::X86State::REG_RDI] = in.edi;
    S.gregs[FEXCore::X86State::REG_RCX] = in.ecx;
    S.gregs[FEXCore::X86State::REG_RAX] = in.eax;
    S.gregs[FEXCore::X86State::REG_RSP] = 0x8000;
    S.callret_sp = reinterpret_cast<uint64_t>(T->CallRetStackBase) + CRS / 4;
    CTX->SetFlagsFromCompactedEFLAGS(T, 0x202 | (df == 0 && back_flag ? 0x400 : 0));
    S.rip = entry[df][movs ? 0 : 1][sz];
    const int s0 = g_str, st0 = g_stop;
    CTX->ExecuteThread(T);
    cases++;
    const bool stopped = g_stop != st0, went_slow = g_str != s0;
    if (!model_ok || in.ecx > (1u << 16)) {
      // outside RAM or huge: must have gone to the handler and stopped there (nothing native may run)
      stops++;
      memcpy(g_ref, g_ram, RAM); // the model ran off the end of RAM: both images start equal again
      if (!stopped) { fails++; if (fails <= 20) fprintf(stderr, "FAIL (no stop): df %d %s%u esi %08x edi %08x ecx %08x\n", df, movs ? "movs" : "stos", size * 8, in.esi, in.edi, in.ecx); }
      return;
    }
    // what the native path may take: forward, 1..4095 bytes, each range in one page, dest page fast in the
    // stores' table, source page fast in the loads' table
    const uint64_t bytes = uint64_t(in.ecx) * size;
    auto In1 = [&](uint32_t a) { return (a & 0xfff) + bytes - 1 < 4096; };
    const bool eligible = !forced_c && !back && in.ecx && bytes <= 4095 && In1(in.edi) && Kind(in.edi >> 12) == 0 &&
                          (!movs || (In1(in.esi) && Kind(in.esi >> 12) != 2));
    if (went_slow) slow++; else fast++;
    if (went_slow == eligible) fast_wrong++;
    Regs got {(uint32_t)S.gregs[FEXCore::X86State::REG_RSI], (uint32_t)S.gregs[FEXCore::X86State::REG_RDI],
              (uint32_t)S.gregs[FEXCore::X86State::REG_RCX], (uint32_t)S.gregs[FEXCore::X86State::REG_RAX]};
    const bool regs_ok = got.esi == want.esi && got.edi == want.edi && got.ecx == want.ecx && got.eax == want.eax;
    const bool mem_ok = !memcmp(g_ram + 0x2000, g_ref + 0x2000, RAM - 0x2000) || [&] {
      // code page lives in g_ram only; compare all but the code page's host page
      for (uint32_t p = 0; p < PAGES; p++) { if (p == (CODE >> 12)) continue; if (memcmp(H(p << 12), HR(p << 12), 4096)) return false; }
      return true; }();
    if (stopped || !regs_ok || !mem_ok || went_slow == eligible) {
      fails++;
      if (fails <= 20) fprintf(stderr, "FAIL: df %d %s%u back %d esi %08x edi %08x ecx %08x eax %08x -> esi %08x edi %08x ecx %08x (want %08x %08x %08x) mem %s%s path %s (eligible %d)\n",
                               df, movs ? "movs" : "stos", size * 8, back, in.esi, in.edi, in.ecx, in.eax, got.esi, got.edi, got.ecx, want.esi, want.edi, want.ecx,
                               mem_ok ? "ok" : "DIFFERS", stopped ? " STOPPED" : "", went_slow ? "handler" : "native", eligible);
    }
  };

  // directed cases
  const uint32_t offs[] = {0, 1, 2, 3, 4, 0x7fc, 0xff0, 0xff8, 0xffc, 0xffd, 0xffe, 0xfff};
  const uint32_t lens[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 100, 511, 512, 1023, 1024, 1025, 2047, 2048, 4095, 4096, 4097, 5000};
  const uint32_t pages[] = {0, 1, 2, 3, 4, 7, 8, 18, 19}; // fast, fast, fast, watched, fast, slow, watched, slow(18%11==7), fast
  const bool quick = argc > 2;
  for (int df = 0; df < 3; df++) for (int op = 0; op < 2; op++) for (int sz = 0; sz < 3; sz++) for (int bf = 0; bf < (df == 0 ? 2 : 1); bf++)
    for (uint32_t pg : pages) if (!quick || pg < 2) for (uint32_t off : offs) for (uint32_t len : lens) {
      Regs r {T0 + 0x20000 + (off ^ 0x10), T0 + pg * 4096 + off, len, 0xA1B2C3D4};
      Run(df, op == 0, sz, bf, r);
    }
  // overlaps and page kinds for the source
  for (int df = 0; df < 3; df++) for (int sz = 0; sz < 3; sz++) for (int bf = 0; bf < (df == 0 ? 2 : 1); bf++)
    for (uint32_t pg : pages) for (int32_t delta : {-4097, -4096, -9, -8, -4, -3, -2, -1, 0, 1, 2, 3, 4, 8, 9, 64, 4095, 4096, 4097})
      for (uint32_t off : {0u, 5u, 0x800u, 0xff0u}) for (uint32_t len : {1u, 2u, 5u, 16u, 33u, 256u, 1000u, 4095u}) {
        const uint32_t src = T0 + 0x10000 + pg * 4096 + off;
        Regs r {src, src + delta, len, 0};
        Run(df, true, sz, bf, r);
      }
  // outside RAM and huge counts: the handler must get them
  for (int df = 0; df < 3; df++) for (int op = 0; op < 2; op++) for (int sz = 0; sz < 3; sz++) {
    Run(df, op == 0, sz, false, Regs {T0, 0x00200000, 16, 1});
    Run(df, op == 0, sz, false, Regs {T0, 0xFFFFF000, 16, 1});
    Run(df, op == 0, sz, false, Regs {T0, T0 + 0x1000, 0x40000000, 1});
    Run(df, op == 0, sz, false, Regs {T0, T0 + 0x1000, 0x80000001, 1});
    Run(df, op == 0, sz, false, Regs {T0, T0 + 0x1000, 0xFFFFFFFF, 1});
    Run(df, op == 0, sz, false, Regs {T0, T0 + 0x1000, 0x00100001, 1});
    if (op == 0) Run(df, true, sz, false, Regs {0x00300000, T0 + 0x1000, 16, 1});
  }
  memcpy(g_ref, g_ram, RAM);
  const unsigned directed = cases;
  // random cases
  for (uint32_t i = 0; i < random_cases; i++) {
    const int df = Rnd() % 3, sz = Rnd() % 3;
    const bool movs = Rnd() & 1, bf = Rnd() & 1;
    const uint32_t lsel = Rnd() % 8;
    const uint32_t len = lsel < 4 ? Rnd() % 64 : lsel < 7 ? Rnd() % 1200 : Rnd() % 6000;
    uint32_t edi = T0 + 0x8000 + Rnd() % (40 * 4096), esi = (Rnd() & 3) ? T0 + 0x8000 + Rnd() % (40 * 4096) : edi + (int32_t)(Rnd() % 64) - 32;
    if (Rnd() % 4 == 0) edi = (edi & ~0xfffu) | (0xff0 + Rnd() % 16);
    Run(df, movs, sz, bf, Regs {esi, edi, len, Rnd()});
  }
  printf("strtest%s: %u cases (%u directed, %u random), native %u, handler %u, stops %u, wrong path %u, FAILS %u\n", forced_c ? " (SW2XBOX_STRING_C=1)" : "",
         cases, directed, cases - directed, fast, slow, stops, fast_wrong, fails);
  return fails ? 2 : 0;
}
