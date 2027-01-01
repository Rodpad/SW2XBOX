#!/bin/sh
# Configures and builds FEXCore's static libraries for Switch 2 (devkitA64 + libounce),
# mirroring hakuX's fex.cmake options. Run tools/setup_third_party.sh first. Output: build-fexcore/.
set -e
cd "$(dirname "$0")/.."
DKP=${DEVKITPRO:-/opt/devkitpro}
TC=$DKP/libounce/cmake/Switch2.cmake
SW2FLAGS="-isystem $DKP/libounce/include -isystem $DKP/portlibs/switch2/include -mcpu=cortex-a78c+crypto -mtp=soft -ftls-model=local-exec -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ -fPIE"
cmake -G Ninja -S third_party/fex -B build-fexcore \
  -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="$SW2FLAGS" -DCMAKE_CXX_FLAGS="$SW2FLAGS" -DCMAKE_ASM_FLAGS="$SW2FLAGS" \
  -DENABLE_FEX_ALLOCATOR=ON -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_OFFLINE_TELEMETRY=OFF \
  -DBUILD_FEXCONFIG=OFF -DENABLE_GDB_SYMBOLS=OFF -DENABLE_LTO=OFF -DENABLE_CCACHE=OFF \
  -DBUILD_THUNKS=OFF -DBUILD_TESTING=OFF -DENABLE_VIXL_DISASSEMBLER=OFF -DENABLE_VIXL_SIMULATOR=OFF \
  -DBUILD_FEX_LINUX_TESTS=OFF -DENABLE_ASSERTIONS=OFF -DTUNE_CPU=none -DTUNE_ARCH=generic \
  -DOVERRIDE_VERSION=hakuX-52018bf -DOVERRIDE_HASH=52018bf
ninja -C build-fexcore -k 0 FEXCore FEXCore_Base JemallocLibs "$@"
