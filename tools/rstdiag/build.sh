#!/bin/sh
# Build rstdiag.ko and tiguard.ko (TEST=1: also the rsthang.ko test module) against a thingino build dir.
#   tools/rstdiag/build.sh <thingino-out/<profile>-<tag>[-<ip>]> [out dir, default .]
set -e
O=${1:?thingino output dir}; OUT=${2:-.}; D=$(cd "$(dirname "$0")" && pwd)
K=$(ls -d "$O"/build/linux-*/ | grep -v headers | head -1)
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
cp "$D/rstdiag.c" "$D/tiguard.c" "$B/"; echo 'obj-m := rstdiag.o tiguard.o' > "$B/Kbuild"
[ "${TEST:-0}" = 1 ] && { cp "$D/rsthang.c" "$B/"; echo 'obj-m += rsthang.o' >> "$B/Kbuild"; }
make -s -C "$K" M="$B" ARCH=mips CROSS_COMPILE="$O/host/bin/mipsel-linux-" modules
cp "$B"/*.ko "$OUT/"
modinfo -F vermagic "$OUT/rstdiag.ko"
