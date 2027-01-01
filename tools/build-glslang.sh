#!/bin/sh
# Builds glslang (third_party/glslang) as static libraries for Switch 2 (devkitA64 +
# libounce): the video app compiles hakuX's generated GLSL at run time. Output: build-glslang/.
set -e
cd "$(dirname "$0")/.."
DKP=${DEVKITPRO:-/opt/devkitpro}
TC=$DKP/libounce/cmake/Switch2.cmake
SW2FLAGS="-isystem $DKP/libounce/include -isystem $DKP/portlibs/switch2/include -mcpu=cortex-a78c+crypto -mtp=soft -ftls-model=local-exec -ffunction-sections -fdata-sections -D__SWITCH__ -D__SWITCH2__ -fPIE"
cmake -G Ninja -S third_party/glslang -B build-glslang \
  -DCMAKE_TOOLCHAIN_FILE="$TC" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_FLAGS="$SW2FLAGS" -DCMAKE_CXX_FLAGS="$SW2FLAGS" \
  -DENABLE_OPT=OFF -DENABLE_HLSL=OFF -DENABLE_GLSLANG_BINARIES=OFF -DENABLE_SPVREMAPPER=OFF \
  -DGLSLANG_TESTS=OFF -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF -DGLSLANG_ENABLE_INSTALL=OFF
ninja -C build-glslang glslang glslang-default-resource-limits "$@"
