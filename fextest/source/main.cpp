// SW2XBOX fextest: first run of FEXCore's x86 JIT on Switch 2 under kaiHEN.
//
// Runs two small 32-bit x86 programs through FEXCore, set up the way hakuX sets it up
// (32-bit guest, system ops, exit on HLT, guest memory behind a base register), in two modes:
//   flat: guest address g lives at ram + g (SetGuestMemoryBase only)
//   pt:   guest pages go through the software page table, each of the 16384 RAM pages
//         placed at a fixed pseudo-random host page (SetGuestPageTable)
// Tests:
//   (a) memory loop: reads and writes 1 MiB of guest memory 64 times; eax and memory are
//       compared against the same loop in C. Timed (ms, ns per access).
//   (b) call/push/pop: 1,000,000 calls that add their argument into [0x200000].
// Each test runs twice per mode: "cold" includes translation, "warm" reuses it.
//
// Every line goes to stdout (nxlink -s) and to sdmc:/switch/sw2xbox/fextest.log, with a
// 40 ms pause so the last line before a crash makes it out. A line is logged before each
// risky step.
#include <switch.h>
#include <kaihen.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <optional>
#include <sys/stat.h>

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/HostFeatures.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/LogManager.h>

#define LOGPATH "sdmc:/switch/sw2xbox/fextest.log"

static void L(const char* f, ...) {
  va_list ap;
  va_start(ap, f);
  char b[1024];
  vsnprintf(b, sizeof b, f, ap);
  va_end(ap);
  FILE* lg = fopen(LOGPATH, "a");
  if (lg) {
    fputs(b, lg);
    fputc('\n', lg);
    fclose(lg);
  }
  printf("%s\n", b);
  fflush(stdout);
  svcSleepThread(40000000); // 40 ms: let the line leave over nxlink before a possible crash
}

static double ms(u64 t0, u64 t1) {
  return armTicksToNs(t1 - t0) / 1e6;
}

// ---------------------------------------------------------------- guest memory
static constexpr u64 RAM_SIZE = 64ull << 20;
static constexpr u32 RAM_PAGES = RAM_SIZE >> 12; // 16384
static constexpr u64 TABLE_ENTRIES = 1ull << 20;  // one per 4 KiB page of the 4 GiB guest space
static constexpr u64 NO_PAGE = 1ull << 63;

static u8* g_ram;
static u64* g_table; // null in flat mode
static u32 g_perm[RAM_PAGES];

static u8* host(u32 g) {
  return g_table ? reinterpret_cast<u8*>(g_table[g >> 12] + g) : g_ram + g;
}
static u32 gr32(u32 g) {
  u32 v;
  memcpy(&v, host(g), 4); // callers keep 4-byte accesses inside one page
  return v;
}
static void gw32(u32 g, u32 v) {
  memcpy(host(g), &v, 4);
}
static void gwrite(u32 g, const u8* p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    *host(g + i) = p[i];
  }
}

// Fixed shuffle of the RAM pages (xorshift Fisher-Yates, same every run).
static void make_perm() {
  for (u32 i = 0; i < RAM_PAGES; i++) {
    g_perm[i] = i;
  }
  u64 s = 0x5357325842u; // "SW2XB"
  for (u32 i = RAM_PAGES - 1; i > 0; i--) {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    u32 j = s % (i + 1);
    u32 t = g_perm[i];
    g_perm[i] = g_perm[j];
    g_perm[j] = t;
  }
}

// ---------------------------------------------------------------- FEX glue
class TestSignalDelegator final : public FEXCore::SignalDelegator {};

class TestSyscallHandler final : public FEXCore::HLE::SyscallHandler {
public:
  int Calls = 0;
  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    // Neither test makes a syscall or a system op: log the first few and carry on.
    if (Calls++ < 4) {
      L("  !! unexpected syscall/system op at rip %llx", (unsigned long long)Frame->State.rip);
    }
  }
  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return {0, 1ull << 32, true};
  }
  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t) override {
    return std::nullopt;
  }
};

static void fex_msg(LogMan::DebugLevels Level, const char* Message) {
  L("  fex[%d]: %s", (int)Level, Message);
}
static void fex_throw(const char* Message) {
  L("  fex ASSERT: %s", Message);
}

static FEXCore::HostFeatures host_features() {
  // Switch 2's Cortex-A78C: ARMv8.2 with LSE atomics, RCPC, AES/SHA/PMULL, 64-byte lines.
  FEXCore::HostFeatures F {};
  F.DCacheLineLog2 = 4; // 4 << 4 = 64 bytes
  F.SupportsCacheMaintenanceOps = 1;
  F.SupportsAES = 1;
  F.SupportsCRC = 1;
  F.SupportsAtomics = 1;
  F.SupportsRCPC = 1;
  F.SupportsSHA = 1;
  F.SupportsPMULL_128Bit = 1;
  return F;
}

struct Session {
  fextl::unique_ptr<FEXCore::Context::Context> CTX;
  FEXCore::Core::InternalThreadState* Thread {};
  void* CallRet {};
  TestSignalDelegator Signals;
  TestSyscallHandler Syscalls;
  FEXCore::Core::CPUState::gdt_segment GDT[32] {};
};

static bool open_session(Session& S, bool PageTable) {
  L("  CreateNewContext");
  S.CTX = FEXCore::Context::Context::CreateNewContext(host_features());
  if (!S.CTX) {
    L("  !! CreateNewContext returned null");
    return false;
  }
  S.CTX->SetSignalDelegator(&S.Signals);
  S.CTX->SetSyscallHandler(&S.Syscalls);
  S.CTX->SetGuestMemoryBase(reinterpret_cast<uint64_t>(g_ram));
  if (PageTable) {
    S.CTX->SetGuestPageTable(g_table);
  }
  S.CTX->EnableSystemOps();
  S.CTX->EnableExitOnHLT();

  L("  InitCore (dispatcher: first jitCreate + publish)");
  if (!S.CTX->InitCore()) {
    L("  !! InitCore failed");
    return false;
  }
  L("  CreateThread (lookup cache, JIT core)");
  S.Thread = S.CTX->CreateThread(nullptr);
  if (!S.Thread) {
    L("  !! CreateThread returned null");
    return false;
  }

  // Call-ret stack: plain memory, no guard pages (FEX's Linux frontend puts guards around it).
  constexpr size_t CRS = FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE;
  S.CallRet = memalign(0x1000, CRS);
  if (!S.CallRet) {
    L("  !! call-ret stack allocation failed");
    return false;
  }
  memset(S.CallRet, 0, CRS);
  S.Thread->CallRetStackBase = S.CallRet;

  auto& St = S.Thread->CurrentFrame->State;
  St.callret_sp = reinterpret_cast<uint64_t>(S.CallRet) + CRS / 4;

  // Flat 4 GiB 32-bit code segment: D=1, P=1, S=1, G=1, limit 0xFFFFF.
  auto& CS = S.GDT[FEXCore::Core::CPUState::DEFAULT_USER_CS];
  CS.Limit0 = 0xFFFF;
  CS.Limit1 = 0xF;
  CS.Type = 0xB; // execute/read, accessed
  CS.S = 1;
  CS.P = 1;
  CS.D = 1;
  CS.G = 1;
  St.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = S.GDT;
  St.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = S.GDT;
  St.cs_idx = FEXCore::Core::CPUState::DEFAULT_USER_CS << 3;
  St.cs_cached = 0;
  St.mxcsr = 0x1F80;
  return true;
}

static void close_session(Session& S) {
  L("  closing session");
  if (S.Thread) {
    S.CTX->DestroyThread(S.Thread);
    S.Thread = nullptr;
  }
  S.CTX.reset();
  free(S.CallRet);
  S.CallRet = nullptr;
}

// Runs guest code at Rip until HLT. Returns elapsed ms.
static double run(Session& S, u32 Rip) {
  auto& St = S.Thread->CurrentFrame->State;
  memset(St.gregs, 0, sizeof(St.gregs));
  S.CTX->SetFlagsFromCompactedEFLAGS(S.Thread, 0x202);
  St.rip = Rip;
  u64 t0 = armGetSystemTick();
  S.CTX->ExecuteThread(S.Thread);
  u64 t1 = armGetSystemTick();
  return ms(t0, t1);
}

// ---------------------------------------------------------------- tests
static constexpr u32 CODE_A = 0x10000, CODE_B = 0x20000;
static constexpr u32 DATA = 0x100000, DATA_SIZE = 0x100000, OUTER = 64;
static constexpr u32 SUM_ADDR = 0x200000, N_CALLS = 1000000;

static void load_programs() {
  // (a) mov esi,DATA; mov edi,OUTER; xor eax,eax
  //  outer: mov ebx,0
  //  inner: add eax,[esi+ebx]; mov [esi+ebx+4],eax; add ebx,8; cmp ebx,DATA_SIZE; jb inner
  //         dec edi; jnz outer; hlt
  u8 a[] = {0xBE, 0, 0, 0, 0, 0xBF, 0, 0, 0, 0, 0x31, 0xC0, 0xBB, 0, 0, 0, 0, 0x03, 0x04, 0x1E, 0x89, 0x44, 0x1E, 0x04,
            0x83, 0xC3, 0x08, 0x81, 0xFB, 0, 0, 0, 0, 0x72, 0xEE, 0x4F, 0x75, 0xE6, 0xF4};
  memcpy(&a[1], &DATA, 4);
  memcpy(&a[6], &OUTER, 4);
  memcpy(&a[29], &DATA_SIZE, 4);
  gwrite(CODE_A, a, sizeof a);

  // (b) mov esp,0x80000; mov ecx,N
  //  top: push ecx; call f; pop ecx; loop top; hlt
  //  f:   mov eax,[esp+4]; add [SUM_ADDR],eax; ret
  u8 b[] = {0xBC, 0x00, 0x00, 0x08, 0x00, 0xB9, 0, 0, 0, 0, 0x51, 0xE8, 0x04, 0x00, 0x00, 0x00, 0x59, 0xE2, 0xF7, 0xF4,
            0x8B, 0x44, 0x24, 0x04, 0x01, 0x05, 0, 0, 0, 0, 0xC3};
  memcpy(&b[6], &N_CALLS, 4);
  memcpy(&b[26], &SUM_ADDR, 4);
  gwrite(CODE_B, b, sizeof b);
}

static u32 seed_word(u32 i) {
  return i * 2654435761u + 0x1234567u;
}
static void seed_data() {
  for (u32 off = 0; off < DATA_SIZE + 8; off += 4) {
    gw32(DATA + off, seed_word(off));
  }
}

// The same loop in C, on a private copy. Returns eax; fills Ref with the final data.
static u32 reference_a(u32* Ref) {
  const u32 Words = (DATA_SIZE + 8) / 4;
  for (u32 i = 0; i < Words; i++) {
    Ref[i] = seed_word(i * 4);
  }
  u32 eax = 0;
  for (u32 o = 0; o < OUTER; o++) {
    for (u32 ebx = 0; ebx < DATA_SIZE; ebx += 8) {
      eax += Ref[ebx / 4];
      Ref[ebx / 4 + 1] = eax;
    }
  }
  return eax;
}

struct Result2 {
  double a_cold, a_warm, b_cold, b_warm;
  bool ok;
};

static Result2 run_mode(const char* Name, bool PageTable, const u32* Ref, u32 RefEax) {
  Result2 R {};
  R.ok = true;
  L("[%s] %s", Name, PageTable ? "software page table, shuffled pages" : "SetGuestMemoryBase(ram), no table");
  memset(g_ram, 0, RAM_SIZE);
  g_table = nullptr;
  if (PageTable) {
    L("  filling page table (%u RAM pages shuffled)", RAM_PAGES);
    g_table = static_cast<u64*>(memalign(0x1000, TABLE_ENTRIES * 8));
    if (!g_table) {
      L("  !! page table allocation failed");
      R.ok = false;
      return R;
    }
    for (u64 i = 0; i < TABLE_ENTRIES; i++) {
      g_table[i] = NO_PAGE;
    }
    for (u32 i = 0; i < RAM_PAGES; i++) {
      g_table[i] = reinterpret_cast<u64>(g_ram) + u64(g_perm[i]) * 4096 - u64(i) * 4096;
    }
  }
  load_programs();

  Session S;
  if (!open_session(S, PageTable)) {
    R.ok = false;
    close_session(S);
    free(g_table);
    g_table = nullptr;
    return R;
  }

  const double accesses = double(OUTER) * (DATA_SIZE / 8) * 2;
  for (int pass = 0; pass < 2; pass++) {
    const char* P = pass ? "warm" : "cold";
    seed_data();
    L("  (a) %s: running memory loop at %x", P, CODE_A);
    double t = run(S, CODE_A);
    u32 eax = (u32)S.Thread->CurrentFrame->State.gregs[FEXCore::X86State::REG_RAX];
    u32 bad = 0, first_bad = 0;
    for (u32 off = 0; off < DATA_SIZE + 8; off += 4) {
      if (gr32(DATA + off) != Ref[off / 4]) {
        if (!bad++) {
          first_bad = off;
        }
      }
    }
    bool ok = eax == RefEax && bad == 0;
    R.ok &= ok;
    L("  (a) %s: %s  eax %08x (C %08x), %u bad words%s%x; %.2f ms, %.2f ns/access", P, ok ? "OK" : "FAIL", eax, RefEax, bad,
      bad ? " from +" : "", bad ? first_bad : 0, t, t * 1e6 / accesses);
    (pass ? R.a_warm : R.a_cold) = t;

    gw32(SUM_ADDR, 0);
    L("  (b) %s: running call/push/pop at %x", P, CODE_B);
    t = run(S, CODE_B);
    u32 sum = gr32(SUM_ADDR);
    u32 want = (u32)((u64)N_CALLS * (N_CALLS + 1) / 2);
    ok = sum == want;
    R.ok &= ok;
    L("  (b) %s: %s  [%x] = %08x (want %08x), esp %08x; %.2f ms, %.1f ns/call", P, ok ? "OK" : "FAIL", SUM_ADDR, sum, want,
      (u32)S.Thread->CurrentFrame->State.gregs[FEXCore::X86State::REG_RSP], t, t * 1e6 / N_CALLS);
    (pass ? R.b_warm : R.b_cold) = t;
  }

  close_session(S);
  free(g_table);
  g_table = nullptr;
  return R;
}

int main(int, char**) {
  socketInitializeDefault();
  int nx = nxlinkStdio();
  mkdir("sdmc:/switch", 0777);
  mkdir("sdmc:/switch/sw2xbox", 0777);
  remove(LOGPATH);
  L("SW2XBOX fextest 1 (nxlink %s)", nx >= 0 ? "on" : "off");
  {
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    L("  memory: %lu MB total, %lu MB used", total >> 20, used >> 20);
  }

  // JIT memory is jitCreate, which libkaihen routes through kaiHEN's ldr:ro commands
  // (the probe ran it at 64 and 256 MB). The code-memory svc hints are logged for reference only.
  L("  svc hints: 0x4B CreateCodeMemory %s, 0x4C ControlCodeMemory %s", envIsSyscallHinted(0x4B) ? "granted" : "no",
    envIsSyscallHinted(0x4C) ? "granted" : "no");

  L("[setup] FEX config: 32-bit, TSO off, multiblock on");
  LogMan::Msg::InstallHandler(fex_msg);
  LogMan::Throw::InstallHandler(fex_throw);
  FEXCore::Config::Initialize();
  FEXCore::Config::Load();
  FEXCore::Config::Set(FEXCore::Config::ConfigOption::CONFIG_IS64BIT_MODE, "0");
  FEXCore::Config::Set(FEXCore::Config::ConfigOption::CONFIG_TSOENABLED, "0");
  FEXCore::Config::Set(FEXCore::Config::ConfigOption::CONFIG_MULTIBLOCK, "1");
  FEXCore::Allocator::SetupHooks(0x1000);

  L("  allocating %llu MB guest RAM", (unsigned long long)(RAM_SIZE >> 20));
  g_ram = static_cast<u8*>(memalign(0x1000, RAM_SIZE));
  if (!g_ram) {
    L("  !! guest RAM allocation failed");
    L("[done]");
    socketExit();
    return 0;
  }
  make_perm();

  L("  C reference for (a)");
  u32* Ref = static_cast<u32*>(malloc(DATA_SIZE + 8));
  u64 t0 = armGetSystemTick();
  u32 RefEax = reference_a(Ref);
  u64 t1 = armGetSystemTick();
  const double accesses = double(OUTER) * (DATA_SIZE / 8) * 2;
  L("  C reference: eax %08x, %.2f ms, %.2f ns/access", RefEax, ms(t0, t1), ms(t0, t1) * 1e6 / accesses);

  Result2 F = run_mode("flat", false, Ref, RefEax);
  Result2 P = run_mode("pt", true, Ref, RefEax);

  L("[summary]            flat        pt");
  L("  (a) cold ms   %9.2f %9.2f", F.a_cold, P.a_cold);
  L("  (a) warm ms   %9.2f %9.2f   (%.2f / %.2f ns per access)", F.a_warm, P.a_warm, F.a_warm * 1e6 / accesses,
    P.a_warm * 1e6 / accesses);
  L("  (b) cold ms   %9.2f %9.2f", F.b_cold, P.b_cold);
  L("  (b) warm ms   %9.2f %9.2f", F.b_warm, P.b_warm);
  L("  results: flat %s, pt %s", F.ok ? "OK" : "FAIL", P.ok ? "OK" : "FAIL");

  free(Ref);
  free(g_ram);
  FEXCore::Config::Shutdown();
  L("[done]");
  socketExit();
  return 0;
}
