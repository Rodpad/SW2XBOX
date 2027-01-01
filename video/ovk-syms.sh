#!/bin/sh
# OunceVK's libouncevk.a with its global vk* functions renamed ovk_vk*: volk defines every
# vk* name as a function pointer, so the driver's own entry points can't keep those names.
# Usage: ovk-syms.sh <libouncevk.a> <out.a>
set -e
BIN="$DEVKITPRO/devkitA64/bin"
syms="$2.syms"
"$BIN/aarch64-none-elf-nm" "$1" 2>/dev/null | awk '$2 == "T" && $3 ~ /^vk/ { print $3 " ovk_" $3 }' | sort -u > "$syms"
"$BIN/aarch64-none-elf-objcopy" --redefine-syms="$syms" "$1" "$2"
echo "OunceVK: $(wc -l < "$syms" | tr -d ' ') entry points renamed ovk_vk*"
