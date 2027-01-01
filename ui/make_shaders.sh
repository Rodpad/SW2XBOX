#!/bin/sh
# The interface's and the picture's shaders to SPIR-V, into source/ui_spv.h and source/picture_spv.h (committed:
# the app's build needs no glslangValidator). Run after changing shaders/.
set -e
cd "$(dirname "$0")"
tmp=$(mktemp -d)
# spv <stage> <name> <file>: one shader as an array
spv() {
  glslangValidator -V --target-env vulkan1.1 -g0 -S "$1" --vn "$2" -o "$tmp/s.h" "$3" >"$tmp/log" || { cat "$tmp/log" >&2; exit 1; }
  grep -v '^\s*//' "$tmp/s.h" | grep -v '#pragma once' | sed 's/^const uint32_t/static const uint32_t/'
}
top() { echo "// Made by ui/make_shaders.sh from ui/$1: do not edit."; echo "#pragma once"; echo "#include <stdint.h>"; }
{
  top shaders
  for s in ui.vert ui.frag blur.vert blur.frag; do spv "${s#*.}" "$(echo "SPV_$s" | tr . _ | tr a-z A-Z)" "shaders/$s"; done
} > source/ui_spv.h
p=shaders/picture
{
  top $p
  for s in full.vert ramp.frag ntsc.frag luma.frag coarse.frag medium.frag motion.frag pick.frag made.frag; do spv "${s#*.}" "$(echo "PIC_${s%.*}" | tr a-z A-Z)" "$p/$s"; done
  for i in 1 2 3; do for st in vert frag; do
    {
      printf '#version 450\n#define SMAA_GLSL_4\n#define SMAA_PRESET_HIGH\nlayout(push_constant) uniform P { vec4 rtMetrics; };\n'
      printf '#define SMAA_RT_METRICS rtMetrics\n#define SMAA_PASS %s\n' $i
      if [ $st = vert ]; then printf '#define SMAA_INCLUDE_PS 0\n#define SMAA_STAGE_VS 1\n'; else printf '#define SMAA_INCLUDE_VS 0\n'; fi
      cat $p/smaa/SMAA.hlsl $p/smaa/pass.glsl
    } > "$tmp/smaa.glsl"
    spv $st "PIC_SMAA${i}_$(echo $st | tr a-z A-Z)" "$tmp/smaa.glsl"
  done; done
  for f in $p/*.glsl; do
    n=$(basename "$f" .glsl); [ "$n" != prelude ] || continue
    cat $p/prelude.glsl "$f" > "$tmp/f.glsl"
    spv frag "PIC_F_$(echo "$n" | tr a-z A-Z)" "$tmp/f.glsl"
  done
} > source/picture_spv.h
rm -rf "$tmp"
