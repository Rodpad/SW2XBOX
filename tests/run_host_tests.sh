#!/bin/sh
# Off-console tests of SW2XBOX's Horizon guest memory and slow path, built for this
# computer with the Horizon (__SWITCH__) code paths. Needs third_party/hakux set up.
set -e
cd "$(dirname "$0")"
H=../third_party/hakux
OUT=${TMPDIR:-/tmp}/sw2xbox-host-tests
mkdir -p "$OUT"
cc -std=gnu11 -g -O1 -fsanitize=address,undefined -D__SWITCH__ -DSW2XBOX_HOST_TEST -Imacshim -I$H \
  -Wno-unused-function -o "$OUT/slowmem_test" slowmem_test.c host_glue.c $H/native/core/vm.c $H/native/core/mmio.c
"$OUT/slowmem_test"
# The thread stop (headless/source/compat.c): threads in a condition wait, in a sleep and
# blocked on a lock whose holder ended all end.
{ cat threads_prelude.h
  awk '/hakuX.s device threads \(clock/{f=1} /A host crash: Horizon hands/{f=0} f' ../headless/source/compat.c | sed '1s/^/\/*\n/' | \
    sed -e '/^int __real_/d' -e 's/extern void nc_log(const char \*tag, const char \*fmt, ...);//'
  cat threads_main.c; } > "$OUT/threads_test.c"
cc -std=gnu11 -O1 -w -fsanitize=thread -o "$OUT/threads_test" "$OUT/threads_test.c"
"$OUT/threads_test" 2>&1 | tail -1 || true
# Write-behind (kernel/io.c): queued cache-drive writes, reads after wb_wait, a drain: the files
# equal a model written in place.
{ printf '#include <pthread.h>\n#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>\n'
  awk '/SW2XBOX: write-behind for the cache drives/{f=1; print "/*"; next} /^static bool cache_drive_path/{f=0} f' $H/native/kernel/io.c
  cat wb_main.c; } > "$OUT/wb_test.c"
cc -std=gnu11 -O1 -w -fsanitize=thread -o "$OUT/wb_test" "$OUT/wb_test.c"
"$OUT/wb_test"
# Shared descriptors (kernel/io.c r195): a second open of an open file shares its descriptor; closes drain.
{ printf '#include <errno.h>\n#include <fcntl.h>\n#include <pthread.h>\n#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\n#include <dirent.h>\n'
  printf 'static int test_stat(const char *p, struct stat *st);\n#define stat(p, s) test_stat(p, s)\n'   # (Horizon refuses a stat of an open file)
  printf 'enum { F_DISC, F_HOST };\n#define MAX_FILES 8\ntypedef struct NcFile { bool used; int kind; int fd; char path[512]; char host[512]; bool is_dir; char old_path[320]; } NcFile;\ntypedef struct NcKernel NcKernel;\nstatic NcFile g_files[MAX_FILES];\nstatic void nc_log(const char *t, const char *f, ...) { (void)t; (void)f; }\n'
  awk '/^static bool fd_shared/{f=1} f{print} f&&/^}/{exit}' $H/native/kernel/io.c
  awk '/^typedef struct CloseJob \{/{f=1} /^\/\* NtFlushBuffersFile/{f=0} f' $H/native/kernel/io.c
  awk '/^typedef struct DirEntry/{f=1} f{print} f&&/^}/{exit}' $H/native/kernel/io.c
  awk '/^typedef struct DirList/{f=1} /^static bool disc_entry/{f=0} f' $H/native/kernel/io.c
  awk '/^static void list_dir/{f=1} f{print} f&&/^}/{exit}' $H/native/kernel/io.c | sed '/if (nf->kind != F_HOST) {/,/^    }$/d'
  cat share_main.c; } > "$OUT/share_test.c"
cc -std=gnu11 -O1 -w -fsanitize=address -o "$OUT/share_test" "$OUT/share_test.c"
"$OUT/share_test"
# Texture formats (hle/vk/draw.c tex_format): each colour format's texel read through its Vulkan
# format and swizzle gives the channels its name says.
H2=$H/hw/xbox/hle
{ cat texfmt_prelude.h; awk '/X_D3DFORMAT codes/{f=1;next} f{print} f&&/^};/{f=0}' $H2/tex/xdk.h
  awk '/^typedef struct TexFmt/{f=1} /^\/\* ---- descriptors/{f=0} f' $H2/vk/draw.c; cat texfmt_main.c; } > "$OUT/texfmt_test.c"
cc -std=gnu11 -w -o "$OUT/texfmt_test" "$OUT/texfmt_test.c"
"$OUT/texfmt_test"
# Write tracking on Horizon (video/source/dirty.c): a cleaned texture span that a device write
# (a disc read, reported through nc_vm_dma.wrote) lands in reads as written again.
cc -std=gnu11 -g -O1 -fsanitize=address,undefined -D__SWITCH__ -DSW2XBOX_HOST_TEST -Imacshim -I$H -I$H/native/compat/glib \
  -I$H/hw/xbox/hle/compat -Wno-unused-function -o "$OUT/dirty_test" dirty_main.c ../video/source/dirty.c host_glue.c \
  $H/native/core/vm.c $H/native/core/mmio.c
"$OUT/dirty_test" | tail -1
# The file position on overlapped and synchronous handles (kernel/io.c file_advance).
{ printf '#include <stdbool.h>\n#include <stdint.h>\n#include <stdio.h>\ntypedef struct NcVm { int x; } NcVm;\ntypedef struct NcKernel { NcVm *vm; } NcKernel;\ntypedef struct NcFile { bool async; uint64_t pos; } NcFile;\nstatic uint32_t g_mem[2];\nstatic uint32_t nc_vm_rd32(NcVm *v, uint32_t a) { (void)v; return g_mem[(a - 4) / 4]; }\n'
  awk '/^static void file_advance/{f=1} f{print} f&&/^}/{exit}' $H/native/kernel/io.c
  cat filepos_main.c; } > "$OUT/filepos_test.c"
cc -std=gnu11 -O1 -w -fsanitize=address,undefined -o "$OUT/filepos_test" "$OUT/filepos_test.c"
"$OUT/filepos_test"
# Folder listings (kernel/io.c list_dir, core/xdvdfs.c nc_disc_dir_walk): every file of folders with
# thousands, balanced or a chain as deep as the folder, and a damaged tree ends.
{ printf '#include <dirent.h>\n#include <strings.h>\n#include "native/core/xdvdfs.c"\nenum { F_DISC, F_HOST };\ntypedef struct NcFile { int kind; char path[512], host[512]; NcDiscFile disc; } NcFile;\ntypedef struct NcKernel { NcDisc *disc; } NcKernel;\nvoid nc_log(const char *t, const char *f, ...) { (void)t; (void)f; }\nstatic bool host_stat(const char *p, struct stat *s) { return stat(p, s) == 0; }\nstatic int device_of(const char *p, const char **rel) { *rel = p; return -1; }\n'
  awk '/^typedef struct DirEntry/{f=1} f{print} f&&/^}/{exit}' $H/native/kernel/io.c
  awk '/^typedef struct DirList/{f=1} /^\/\* NtQueryDirectoryFile\(/{f=0} f' $H/native/kernel/io.c
  cat dirlist_main.c; } > "$OUT/dirlist_test.c"
cc -std=gnu11 -O1 -w -fsanitize=address,undefined -I$H -I$H/native/compat/glib -o "$OUT/dirlist_test" "$OUT/dirlist_test.c"
"$OUT/dirlist_test"
# The lookup cache's L2 backing on Horizon: one page's piece taken back in turn when full
# (FEX SW2L2Backing.h), not the whole L2 cleared.
c++ -std=c++17 -O1 -fsanitize=address,undefined -I../third_party/fex/FEXCore/Source/Interface/Core -o "$OUT/l2backing_test" l2backing_test.cpp
"$OUT/l2backing_test"
