#!/bin/sh
# Fetches FEX at the commit SW2XBOX builds on (patches/upstreams.txt), with the submodules
# FEXCore needs, and hakuX, and applies SW2XBOX's changes (patches/fex-horizon.patch,
# patches/hakux-horizon.patch). Run from anywhere.
set -e
cd "$(dirname "$0")/.."
grep -v '^#' patches/upstreams.txt | while read -r dir url commit; do
  [ -n "$dir" ] || continue
  if [ ! -d "third_party/$dir/.git" ]; then
    git init -q "third_party/$dir"
    git -C "third_party/$dir" remote add origin "$url"
  fi
  git -C "third_party/$dir" fetch -q --depth 1 origin "$commit"
  git -C "third_party/$dir" checkout -q "$commit"
done
F=third_party/fex
# Only the submodules the FEXCore build uses (the test-binary ones are large).
git -C $F submodule update --init --depth 1 External/fmt External/range-v3 External/rpmalloc \
  External/unordered_dense External/xxhash Source/Common/cpp-optparse
if [ -f $F/.sw2xbox-patched ]; then
  echo "third_party/fex already patched"
else
  # patch(1), not git apply: rpmalloc.c is inside a submodule.
  patch -s -d $F -p1 --no-backup-if-mismatch < patches/hakux-fex-local.patch
  patch -s -d $F -p1 --no-backup-if-mismatch < patches/fex-horizon.patch
  patch -s -d $F -p1 --no-backup-if-mismatch < patches/fex-horizon-2.patch
  touch $F/.sw2xbox-patched
fi
H=third_party/hakux
if [ -f $H/.sw2xbox-patched ]; then
  echo "third_party/hakux already patched"
else
  git -C $H apply ../../patches/hakux-horizon.patch
  touch $H/.sw2xbox-patched
fi
# The OunceVK driver release the video app links, unpacked from its pacman package: not
# 20261118 or later, which crash on exit to hbmenu after some rendering (SW2PS2's finding).
OVK=20261117.1; OVK_SHA=061dd6a172255e272c5258578745533db043aff05e8b321d8a86850fd702ffeb
if [ ! -d "third_party/ouncevk-$OVK/lib" ]; then
  tmp=$(mktemp -d)
  curl -fsSL -o "$tmp/ovk.pkg.tar.zst" "https://github.com/ouncebrew/ouncevk/releases/download/$OVK/ouncevk-$OVK-1-any.pkg.tar.zst"
  echo "$OVK_SHA  $tmp/ovk.pkg.tar.zst" | shasum -a 256 -c -
  mkdir -p "$tmp/x" "third_party/ouncevk-$OVK" && tar -xf "$tmp/ovk.pkg.tar.zst" -C "$tmp/x"
  cp -R "$tmp/x/opt/devkitpro/portlibs/switch2/." "third_party/ouncevk-$OVK/"
  rm -rf "$tmp"
fi
echo "third_party ready"
