# Off-console JIT tests (arm64 Linux under qemu)

`strtest.cpp` runs `rep movs` / `rep stos` through the patched FEXCore in page-table mode and compares
registers and all guest RAM with a C model (shuffled pages, watched and slow pages, overlaps, page ends,
both direction modes, huge counts). It also checks that the native path is taken exactly when allowed.

Build: clone FEX at the commit in `patches/upstreams.txt` as `../fex3` next to this folder's copy, apply
`patches/fex-horizon.patch` and `patches/fex-horizon-2.patch` with `patch -p1`, init the submodules
fmt, range-v3, rpmalloc, unordered_dense, xxhash, jemalloc_glibc, vixl, then

    cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=<aarch64 clang toolchain> -DCMAKE_BUILD_TYPE=Release
    ninja -C build strtest
    qemu-aarch64 -cpu max build/strtest 60000          # all directed cases + 60000 random
    SW2XBOX_STRING_C=1 qemu-aarch64 -cpu max build/strtest 2000 quick   # the handler path only

`pttest` in the same CMake file is the older page-table loop test (its source is not in this folder).

`ldtest.cpp` tests the page-table load path (SW2XBOX_PT_CSE, the kept lookup). `ldwork_body.inc` is a C
workload of loads and stores built twice: as 32-bit x86 guest code (`ldguest.c`, prebuilt into
`ldguest_bin.h`; rebuild with gcc -m32 -O2 -march=i686 -mno-sse -ffreestanding -fno-pic -nostdlib,
ld -m elf_i386 -Ttext=0x10000 -e entry, objcopy -O binary) and as the model. While the guest runs, pages are
moved to other host pages inside system ops and inside the slow path, so a kept lookup that outlives a
table change reads garbage and fails the comparison.

    qemu-aarch64 -cpu max build/ldtest 400 20000                    # kept lookup on
    SW2XBOX_PT_CSE=0 qemu-aarch64 -cpu max build/ldtest 40 20000    # off
    LD_NOINV=1 qemu-aarch64 -cpu max build/ldtest 40 20000          # must FAIL: shows the test has teeth

The slow-path handler must set regs[22] = 1 << 20 before it returns whenever it may have changed the loads'
table (the test's handler does; LD_NOINV=1 leaves that out and fails).
