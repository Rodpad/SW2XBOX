#!/bin/sh
# Builds the front end for this PC and runs a script through it (harness.cpp), with screenshots.
#   tests/ui/run.sh <work folder> <width> <height> "<script>"
# The work folder needs its own "sdmc:" (roms/xbox/*.iso, any contents; art is optional). Needs g++, Vulkan with
# any driver (lavapipe: mesa-vulkan-drivers), freetype, harfbuzz, libpng and curl. VALIDATE=1: the validation layer.
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:?work folder}; w=${2:?width}; h=${3:?height}; script=${4:?script}
mkdir -p "$work/obj" "$work/sdmc:/switch" "$work/sdmc:/roms/xbox"
[ -e "$work/romfs:" ] || ln -s "$root/ui/romfs" "$work/romfs:"
flags="-std=gnu++20 -fno-exceptions -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unused-function -Wno-unused-result
  -Wno-deprecated-enum-float-conversion -Wno-deprecated-enum-enum-conversion -DVK_NO_PROTOTYPES -g -O1 -DAPP_VERSION=\"test\"
  -I$root/ui/source -I$root/tests/ui/shim -I$root/sw2ui/source -I$root/sw2ui/third_party/stb -I$root/third_party/volk -I$root/third_party/hakux
  $(pkg-config --cflags freetype2 harfbuzz)"
objs=
for f in tests/ui/harness.cpp tests/ui/stb_image.cpp ui/source/front.cpp ui/source/uigfx_vk.cpp ui/source/picture_vk.cpp sw2ui/source/boxart.cpp sw2ui/source/updater.cpp; do
  o="$work/obj/$(basename "$f").o"; objs="$objs $o"
  g++ $flags -c "$root/$f" -o "$o"
done
g++ $objs -o "$work/harness" -lfreetype -lharfbuzz -lpng -lcurl -lz -lpthread -ldl
cd "$work" && exec ./harness "$w" "$h" "$script"
