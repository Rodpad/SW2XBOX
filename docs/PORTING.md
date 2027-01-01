# FEXCore on Switch 2 (devkitA64 + libounce): porting notes

Base: rfandango/FEX commit 52018bf (the FEX used by hakuX e11ee60), with its submodules, plus the local
changes hakuX's copy of that tree carries (`patches/hakux-fex-local.patch`: rpmalloc aborts with a message
when an aligned allocation fails; a `HAKUX_TRIMUI` CPU-feature path in `Source/Common/HostFeatures.cpp`, which
isn't built here). All SW2XBOX changes are in `patches/fex-horizon.patch`. `tools/setup_third_party.sh`
fetches FEX into `third_party/fex` and applies both.

## Build

```
tools/setup_third_party.sh  # clones FEX into third_party/fex, applies patches/fex-horizon.patch
tools/build-fexcore.sh      # configures build-fexcore/ and builds the static libraries
make -C fextest             # sw2xbox-fextest.nro, the on-console test
make -C probe               # sw2xbox-probe.nro, the platform probe
```

- Toolchain: `$DEVKITPRO/libounce/cmake/Switch2.cmake` (devkitPro's Switch toolchain with libounce as NX_ROOT),
  CMake + Ninja. Flags as in SW2PS2's `tools/build_core.sh`: `-mcpu=cortex-a78c+crypto -mtp=soft
  -ftls-model=local-exec -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ -fPIE`.
- Options mirror hakuX's fex.cmake: ENABLE_FEX_ALLOCATOR ON, ENABLE_JEMALLOC_GLIBC_ALLOC OFF,
  ENABLE_OFFLINE_TELEMETRY OFF, BUILD_FEXCONFIG OFF, ENABLE_GDB_SYMBOLS OFF, ENABLE_LTO OFF, ENABLE_CCACHE OFF,
  BUILD_THUNKS OFF, BUILD_TESTING OFF, ENABLE_VIXL_DISASSEMBLER OFF, ENABLE_VIXL_SIMULATOR OFF,
  BUILD_FEX_LINUX_TESTS OFF, ENABLE_ASSERTIONS OFF, TUNE_CPU none, TUNE_ARCH generic.
- Outputs (all static): `build-fexcore/FEXCore/Source/libFEXCore.a`, `libFEXCore_Base.a`, `libJemallocLibs.a`
  (FEXCore's allocator hooks + rpmalloc glue), `build-fexcore/External/rpmalloc/librpmalloc.a`, `External/fmt/libfmt.a`,
  `External/xxhash/cmake_unofficial/libxxhash.a`, `External/cephes/libcephes_128bit.a`,
  `External/SoftFloat-3e/libsoftfloat_3e.a`. range-v3, tiny-json, unordered_dense, CodeEmitter and
  FEXHeaderUtils are header-only here.
- Link them with `-Wl,--start-group … -Wl,--end-group`. Consumers that include FEXCore headers need
  `-std=gnu++20 -Wno-changes-meaning` (GCC rejects `IntervalList.h` otherwise), plus include paths
  `FEXCore/include`, `build-fexcore/include` (generated), `External/fmt/include`, `External/unordered_dense/include`,
  `FEXHeaderUtils`.

## Decisions

- **Compiler: GCC 16.1 (devkitA64), not clang.** FEX refuses GCC on Linux; the only clang-specific
  features it uses are `preserve_all`, which the configure check turns off on GCC
  (`FEX_HAS_PRESERVE_ALL_ATTR=0`, a path FEX supports), and `naked` (LongJump.cpp, fixed below).
  Clang was not an option anyway: it has no `-mtp=soft`, which libnx's TLS needs. GCC also needed the
  packed-field fix in JIT.cpp. The build prints ~1300 GCC warnings (mostly -Warray-bounds,
  -Wchanges-meaning, -Wmissing-braces); none are errors.
- **rpmalloc stays ON.** It compiles with the mman stand-in; its spans come from `memalign` through
  FEX's own `memory_map` hooks. Turning it off would be one CMake flag (`-DENABLE_FEX_ALLOCATOR=OFF`,
  then newlib malloc), if it misbehaves on hardware.
- **No 64-bit guest allocator** (`64BitAllocator.cpp` is not built): Linux-only, and Xbox guests are 32-bit.
- **No `InitializeStaticTables()`** in this snapshot: there is no such function in rfandango/FEX 52018bf.
  fextest does what FEXLoader does: `Config::Initialize()`, `Config::Load()`,
  `Allocator::SetupHooks(0x1000)`, `Context::CreateNewContext(HostFeatures)`.
- Signals: FEXCore itself calls no sigaction/sigprocmask/tgkill outside `SignalScopeGuards.h`,
  which now takes its existing WIN32 no-op path on Horizon. `SignalDelegator` is an interface the front
  end implements; nothing to stub in FEXCore.
- No direct `svc` anywhere. `getrandom` uses libnx's `randomGet()`.

## Files changed (paths relative to the FEX tree)

### Build
- `CMakeLists.txt` — accept `CMAKE_SYSTEM_NAME NintendoSwitch` (sets `FEX_HORIZON`); allow GCC when
  `FEX_HORIZON`; don't add `-march=armv8-a+crc` (the toolchain's `-mcpu` already covers it); stop
  before `Data/binfmts`, `Source/` (Linux front end, Tools), `Data/AppConfig`, ThunkLibs.
- `FEXCore/Source/CMakeLists.txt` — on Horizon: skip `64BitAllocator.cpp`, `dl` and `atomic` libs and
  the shared library; add `Utils/HorizonAtomic16.cpp` and `Interface/Core/HorizonCodeBuffer.cpp`.

### New files
- `FEXCore/include/FEXCore/Utils/HorizonMem.h` — `<sys/mman.h>` stand-in: PROT_/MAP_/MADV_ constants
  and static-inline `mmap` (anonymous private only → zeroed `memalign`, page-aligned; MAP_FIXED and
  files fail with ENOTSUP), `munmap` (= `free`, whole block only), `mprotect` (no-op success),
  `madvise` (DONTNEED zeroes the range). Data only, never executable.
- `FEXCore/Source/Interface/Core/HorizonCodeBuffer.h/.cpp` — **TODO hook** `HorizonAllocCodeBuffer(size)`
  returning `{rw, rx}` and `HorizonFreeCodeBuffer(rw, size)`. Currently memalign, so `rw == rx` and the
  memory is not executable. To be wired to libnx `jitCreate` with split RW/RX views.
- `FEXCore/Source/Utils/HorizonAtomic16.cpp` — `__atomic_load_16` / `__atomic_compare_exchange_16`
  with LSE `caspal` (GCC calls these for 128-bit atomics; devkitA64 has no libatomic). Used by
  `Utils/ArchHelpers/Arm64.cpp`.
- `FEXCore/include/FEXCore/Utils/HorizonFile.h` — `pread`/`pwrite` (lseek + read/write, offset restored)
  and `flock` (always succeeds): newlib declares them but libnx doesn't implement them.

### Patched sources (each change is under `#ifdef __SWITCH__` unless noted)
- `FEXCore/include/FEXCore/Utils/AllocatorHooks.h` — include `HorizonMem.h` instead of `<sys/mman.h>`.
- `FEXCore/Source/Utils/AllocatorHooks.cpp` — same include swap; rpmalloc glue otherwise unchanged.
- `FEXCore/Source/Utils/Allocator.cpp` — Horizon block: mmap/munmap hooks on HorizonMem, `VirtualName`
  no-op, `SetupHooks` only initialises rpmalloc, `GetHostVABits` = 39, no VA stealing
  (`StealMemoryRegion`/`Setup48BitAllocatorIfExists`/`CollectMemoryGaps` return empty), fork hooks no-op.
- `FEXCore/include/FEXCore/Utils/PrctlUtils.h` — `prctl()` stub returning -1/EINVAL (callers already treat
  that as "feature not available").
- `FEXCore/include/FEXCore/Utils/SignalScopeGuards.h` — Horizon uses the existing WIN32 dummies
  (std::mutex/std::shared_mutex, no signal masking).
- `FEXCore/include/FEXCore/Utils/WritePriorityMutex.h` — futex syscalls replaced by C++20
  `atomic_ref::wait`/`notify_all` (no bit-sets, so every wake is notify_all; waiters re-check).
- `FEXHeaderUtils/FEXHeaderUtils/Syscalls.h` — Horizon versions: `getcpu` → 0/0, `gettid` → per-thread
  counter, `tgkill` → fatal, `statx`/`renameat2`/`pidfd_open` → ENOSYS, `getrandom` → libnx `randomGet`.
- `FEXHeaderUtils/FEXHeaderUtils/Filesystem.h` — `<limits.h>` for PATH_MAX; `CopyFile` overwrite path
  copies through a buffer (no `sendfile`/`fchmod`).
- `FEXCore/Source/Utils/FileUtils.cpp` — `RecursiveRemoveDirectory`/`WalkDirectory` via
  opendir/readdir (no getdents64/openat).
- `FEXCore/include/FEXCore/Utils/File.h`, `FEXCore/Source/Utils/FileLoading.cpp` — use HorizonFile.h.
- `FEXCore/Source/Utils/Profiler.cpp` — skip `linux/magic.h`, `sys/vfs.h`.
- `FEXCore/Source/Interface/Core/JIT/MiscOps.cpp` — skip `<syscall.h>`; `ProcessorID` (RDTSCP/RDPID)
  emits a constant 0 instead of an inline `svc` getcpu syscall.
- `FEXCore/Source/Interface/Core/Interpreter/Fallbacks/F80Fallbacks.h` — `sin`/`cos` instead of `sincos`.
- `FEXCore/Source/Interface/Core/CodeCache.cpp` — no `mremap`: code-cache pages are copied and relocated
  in place, always eagerly. The code cache is disabled on Horizon (`InitCore` refuses it).
- `FEXCore/Source/Interface/Core/SharedCodeBufferManager.cpp`, `Dispatcher/Dispatcher.cpp` — JIT code
  buffers come from `HorizonAllocCodeBuffer` / go back via `HorizonFreeCodeBuffer`.
- `FEXCore/Source/Interface/Core/JIT/JIT.cpp` (all platforms, same code) — `atomic_ref` on a packed field
  through a pointer, because GCC won't bind a reference to a packed member.
- `External/rpmalloc/rpmalloc/rpmalloc.c` — include `HorizonMem.h`; page size constant instead of `sysconf`.
- `FEXCore/Source/Utils/LongJump.cpp` — GCC ignores `__attribute__((naked))` on AArch64, so SetJump/LongJump
  are defined in file-scope assembly on Horizon (same instructions). `ForcedAssert` keeps its naked
  attribute ignored: it only executes `hlt #1`, so a prologue doesn't matter.

## Software guest page table (SW2XBOX)

`Context::SetGuestPageTable(const uint64_t* Table)`: 1 << 20 entries, one per 4 KiB guest page, each
holding host page address minus guest page address (so host = entry + guest address). Bit 63 set means
no fast path. With a table set, every guest access the JIT emits goes through `PageTableLookupTo`
(JITClass.h): `ubfx` the page number, `ldr` the entry, `tbz` bit 63, else `brk #0x5701`, then
`add` the zero-extended guest address. REG_MEMBASE holds the table (`MemBaseRegValue()`), and
`GuestToHost` does the same lookup in C++. Push/Pop and memory operands with an offset use the
translated address. Needs `SetGuestMemoryBase` (any non-zero value) and a 32-bit guest; set before `InitCore`.
**`brk #0x5701` is not handled yet**: under kaiHEN any fault takes the console down, so for now every page
the guest touches must be mapped.

## Guest memory model on Switch (vs hakuX on Linux/Android)

**hakuX on Linux/Android** reserves 4 GiB of host address space and maps guest RAM (a memfd) into
it at every guest address that has memory: `nc_vm_host(va) = base + va`. One physical page can
appear at several guest addresses, and any guest-virtual range is one host range, however its
physical pages are scattered.

**On Switch** there is no memfd and no aliasing we may use (an ungranted svc takes the app down
under kaiHEN). Guest RAM is ONE contiguous host block (`vm->ram`, 64 MiB, 128 with NC_RAM_MB=128),
and every guest view is entries of the software page table (`vm->pt`, one per 4 KiB guest page:
host = entry + guest address) pointing into that block. The views hakuX sets up, all reproduced:

| Guest range | What | Physically contiguous? |
|---|---|---|
| 0x80000000 + pa (`NC_CONTIG_WINDOW`) | all RAM, one to one: contiguous allocations, kernel pool, KTHREAD/KPCR, the kernel image, D3D's push buffer | yes, whole RAM |
| 0xF0000000 + pa (`NC_GPU_WINDOW`) | all RAM again (NV2A BAR1, write-combined view) | yes, whole RAM |
| XBE image (0x10000...) | sections, header (`xbe_load.c`, `nc_vm_alloc_at`) | not guaranteed |
| NtAllocateVirtualMemory regions | title heaps (Halo: 003c0000...) | no |
| thread stacks | `ps.c` | not guaranteed |
| pages a title maps through its own page tables (`paging.c`) | Fable's pager | no |
| device windows (NV2A FD000000, APU FE800000, USB FED00000, AC97/NIC, ...) | bit 63 entries: the slow path | n/a |

So: a physically contiguous range is host-contiguous through the 0x80000000/0xF0000000 views. A
guest-*virtual* range need not be. Two consequences, both handled universally (not per game):

1. **The JIT** (FEX, page-table mode) looks up the page of every access's final address. An
   access of more than a byte that runs into the next page (`(addr & 0xfff) + size - 1 >= 4096`)
   goes to the slow stub, which does it page by page; push/pop pairs and ldp/stp pairs look up
   each element. (Halo's title screen was blocked by a push pair at a page's first dword.)
2. **Host code** that walks guest memory must not take `nc_vm_host(va)` and run past the end of
   va's page. Use `nc_vm_rd`/`nc_vm_wr`/`nc_vm_fill`/`nc_vm_move`, or chunks of `nc_vm_span`. (The
   DirectSound fixup scanned whole sections through one pointer and patched Halo's BINK code: the
   crash at the end of the Bungie movie.) The kernel was audited for this (Dec 2026).

The JIT self-test (`headless/source/selftest.c`, case 1s, before every boot) maps a guest page
to a non-adjacent physical page and checks push/pop pairs, an unaligned dword and an unaligned
16-byte SSE access across the boundary. Any unmapped access stops the guest cleanly with a
diagnostic (the slow path; a jump to unmapped code too).

To do: a host-test mode that scatters every virtual allocation's pages, so a contiguity
assumption in host code fails on the Mac; straddling LOCK/atomic ops.

## JIT memory (jitCreate, kaiHEN publish)

- `HorizonCodeBuffer.cpp`: `HorizonAllocCodeBuffer` = `jitCreate` + `jitTransitionToExecutable` once,
  then a registry of {Jit, rx, rw, size} (16 slots). `HorizonCodeRWDelta(rx)` / `HorizonCodeRW(ptr)` give the
  writable alias of an rx address (0 / unchanged for non-JIT memory). `FEXHorizonPublishCode(rx, len)` calls
  `kaihenJitPublishRanges` (which also invalidates the icache) and logs, rather than faulting, on error.
- FEX works in rx addresses everywhere: `CodeBuffer::Ptr`, the dispatcher's buffer, entry points, block
  links, lookup-cache entries. Bytes are written through rw at exactly these places:
  - `ARMEmitter::Buffer` has a `WriteDelta` used by `dcn`, `EmitString`, `Align` and the `Bind`
    back-patches in Emitter.h. Only the dispatcher sets it: it emits straight into its JIT buffer.
  - JIT.cpp: the `memcpy` of a compiled block from the temp buffer (plain memory) into the code buffer,
    the code-cache load `memcpy`, the block link/delink patches and the `Record->HostCode` store
    (`FEX_CODE_RW`).
  - `ARMEmitter::Buffer::ClearICache` → `FEXHorizonPublishCode` on Horizon. After a block compile the
    whole block (header, code, tail data) is published; after each link patch, 4 or 8 bytes.
- Sizes on Horizon: code buffer starts at 32 MiB (doubles up to 128 MiB if outgrown); `LookupCache` block
  backing `CODE_SIZE` 32 MiB and L1 up to 128k entries (2 MiB). For a 32-bit guest a lookup cache is then
  8 + 32 + 2 = 42 MiB of committed heap per thread.
- `InitCore` refuses code caching and the disk cache on Horizon.
- No guard page on the temp compile buffer: `CompileCode` checks the cursor against `UsableBufferRange`
  after every IR op and at the end, and restarts with a larger buffer (the restart path Linux takes from
  the guard-page fault).
- Call-ret stack and other per-thread stacks are the embedder's: memalign, no guard pages (see fextest).
- `-lkaihen` is needed when linking (libkaihen.a is a linker script pulling in kaiHEN's jit hooks).

## fextest (on-console test app)

`fextest/` builds `sw2xbox-fextest.nro`. It logs to nxlink and `sdmc:/switch/sw2xbox/fextest.log`
(40 ms pause per line, a line before each risky step). Setup follows hakuX: 32-bit, TSO off, multiblock,
system ops, exit on HLT, `SetGuestMemoryBase`, flat GDT code segment, EFLAGS 0x202, MXCSR 0x1F80. 64 MiB of
guest RAM. Two modes: flat (base only) and pt (page table with the RAM pages shuffled). Tests:
(a) a read/modify/write loop over 1 MiB, 64 passes, checked against C (eax and memory), timed;
(b) 1,000,000 call/push/pop iterations summing into [0x200000]. Each runs cold then warm.

## Video, pacing and display (video/)

- The presenter (hakuX's swapchain.c on `VK_NN_vi_surface`) owns the window; two swapchain images.
- The emulated NV2A vblank locks to the panel: the presenter's acquire return is taken as the vsync
  (`nc_dev_nv2a_display_vsync`), as Android's Choreographer gives it. In VRR mode the vblank runs free at
  59.94 Hz and each new guest frame is presented when it's ready (polled every 0.5 ms), repeated below
  about 50 fps so the panel stays in its VRR range.
- Modes go through libounce's `nwindowSetFrameRates` and VI2's 120 Hz/VRR capabilities. VRR asked at the
  start leaves the panel at 60 Hz, so with VRR saved the first two seconds run fixed 120 Hz.
- Never open a libnx framebuffer on the window before the Vulkan device exists: it holds the GPU, and
  OunceVK then finds no physical device (r91/r92). The agent loop's waiting screen opens only after Vulkan
  is gone; the boot screen is drawn by the presenter through the overlay while the back end prebuilds its
  pipelines (`hle_vk_present_early`).
- Pipeline caches: SPIR-V in `hle/hle_spirv`, the Vulkan pipeline cache blob in `hle/hle_pipeline_cache`
  (saved at exit on its own thread, written .new then renamed), and the per-title pipeline record in
  `hle/hle_pipelines`. The prebuild uses two threads on Switch: six crashed at a level load (r86), one
  took 27 s for 92 pipelines (r90).

## Known gaps

1. Misaligned guest atomics that straddle a page take the slow path's emulation (`slow_atomic` in
   mmio.c); FEX's check for them in the JIT (PTAlign) is written but not built or tested yet.
2. `brk #0x5701` (page-table miss) and any other host fault are fatal under kaiHEN: no exception handler
   is ever called.
3. The slow path runs about a million times a second in Halo (two hot guest addresses), not investigated.
4. Bring-up logging (with fsync) is on in every build.
5. Docked output (1080p120 / 4K60 fallback) is written but not yet tried docked.

## Known gaps for the first on-console step (historical)

1. Nothing has run on the console yet: fextest is the first run.
2. `brk #0x5701` (page-table miss) and any other host fault are fatal under kaiHEN; no exception handler
   is installed yet.
3. Guard pages: `CodeBuffer`'s last-page mprotect is a no-op on Horizon; the temp compile buffer is checked
   in software instead.
4. `ProcessorID`/`getcpu` report CPU 0.
5. rpmalloc decommit (`MADV_DONTNEED`) zeroes memory with memset; set `disable_decommit` if it shows up in
   profiles.
