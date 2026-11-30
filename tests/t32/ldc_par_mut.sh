#!/bin/sh
# ldc_par_mut.sh <header> <test.c> <include root>: the test passes on the header and fails on every mutant of it.
h=$1; t=$2; inc=$3
tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
run() { cc -std=c99 -O1 -Wall -Wextra -Werror -I"$1" -o "$tmp/t" "$t" 2>/dev/null && "$tmp/t" >/dev/null 2>&1; }
mkdir -p "$tmp/o/t32"; cp "$h" "$tmp/o/t32/"
cc -std=c99 -O1 -Wall -Wextra -Werror -I"$tmp/o" -o "$tmp/t" "$t" && "$tmp/t" || exit 1
bad=0
mut() {
	rm -rf "$tmp/m"; mkdir -p "$tmp/m/t32"; sed "$2" "$h" > "$tmp/m/t32/openimp_t32_ldc_par.h"
	cmp -s "$h" "$tmp/m/t32/openimp_t32_ldc_par.h" && { echo "mutant $1: not applied"; bad=1; return; }
	run "$tmp/m" && { echo "mutant $1 SURVIVED"; bad=1; }
}
mut size 's/fsize != LDC_PAR_FILE/0/'
mut bufsz 's/bufsize < LDC_PAR_BUF/bufsize < LDC_PAR_FILE/'
mut word0 's/ldc_par_u32(buf) != LDC_PAR_FILE/0/'
mut ident 's/memcmp(buf + 8, "PRJ007", 6) != 0/0/'
mut ident-short 's/memcmp(buf + 8, "PRJ007", 6)/memcmp(buf + 8, "PRJ00", 5)/'
mut dim-zero 's/!w || !h || //'
mut dim-w 's/ldc_par_u32(buf + LDC_PAR_HDR + 12) != w/0/'
mut dim-h 's/ldc_par_u32(buf + LDC_PAR_HDR + 16) != h/0/'
mut dim-off 's/LDC_PAR_HDR + 12/LDC_PAR_HDR + 8/'
mut buf-const 's/#define LDC_PAR_BUF (LDC_PAR_HDR + LDC_PAR_KCOPY)/#define LDC_PAR_BUF (LDC_PAR_HDR + LDC_PAR_KCOPY - 20)/'
# the row rule (#978, user OK 2026-11-30)
mut rows-offby1 's/res->hi >= (int64_t)(ph - 1) \* 1024/res->hi > (int64_t)(ph - 1) * 1024/'
mut burst-hi 's/(len \& 0x1f) > 15/0/'
mut burst2-lo "s/((len >> 8) \& 0x1f) < 1 || //"
mut pos-split 's/e \* (fz >> 41) + //'
mut zoom-mask 's/ldc_par_u32(blk + 36) \& 0xfff/ldc_par_u32(blk + 36) \& 0x1fff/'
mut k1-mask 's/ldc_par_u32(blk + 28) \& 0x1ff/ldc_par_u32(blk + 28) \& 0x3ff/'
mut k2-mask 's/ldc_par_u32(blk + 32) \& 0x1ff/ldc_par_u32(blk + 32) \& 0x3ff/'
mut maxdim 's/w > LDC_ROWS_MAXDIM || //'
[ $bad = 0 ] || exit 1
echo "ldc_par_mut: ok"
