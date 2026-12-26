#!/bin/sh
# bind_cell_test.sh <project>   (Lu-Fi/openimp#2329)
# openimp_cell_outputs() on every platform against owners of the cells: output counts of the vendor
# modules (Create functions, field 308: FS 3, OSD 3, IVS 1), 0 for a missing cell. The hooks are weak,
# so the second half checks that every library source set really has its owners.
P=${1:-$(dirname "$0")/../..}; W=$(mktemp -d) || exit 1; trap 'rm -rf "$W"' EXIT; fail=0
cat >"$W/t.c" <<'EOC'
#include <stdio.h>
#include "core/openimp_cell.h"
#ifndef NO_OWNER
int OpenIMP_IVS_GroupCreated(int g) { return g == 1; }
int OpenIMP_OSD_GroupCreated(int g) { return g == 2; }
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
int OpenIMP_P1_ChannelCreated(int c) { return c == 0; }
int OpenIMP_FSInject_Active(int c) { return c == 3; }
#define INJECT 3
#else
int OpenIMP_FS_ChannelCreated(int c) { return c == 0; }
#define INJECT 0
#endif
#define MISSING 0
#else
#define INJECT 3
#define MISSING 3
#endif
static int f;
static void ck(int dev, int grp, int want)
{
    IMPCell c = { dev, grp, 0 };
    int got = openimp_cell_outputs(&c);
    if (got != want) { printf("FAIL #2329: cell %d.%d has %d outputs, want %d\n", dev, grp, got, want); f = 1; }
}
int main(void)
{
    ck(DEV_ID_FS, 0, 3); ck(DEV_ID_FS, 1, MISSING); ck(DEV_ID_FS, 3, INJECT);
    ck(DEV_ID_IVS, 1, 1); ck(DEV_ID_OSD, 2, 3); ck(DEV_ID_OSD, 1, MISSING);
    ck(2, 0, 0); ck(5, 0, 0); ck(99, 0, 0); ck(-1, 0, 0);
    return f;
}
EOC
for s in T20 T21 T23 T30 T31 T40 T41; do
	for o in "" -DNO_OWNER; do
		${CC:-cc} -std=gnu99 -Wall -Wextra -Werror -DPLATFORM_$s $o -I"$P/include" -I"$P/src" "$W/t.c" -o "$W/t" &&
			"$W/t" || { echo "FAIL: PLATFORM_$s $o"; fail=1; }
	done
done
own() { grep -q "^int $1(int [a-z]*)\$" "$P/$2" || { echo "FAIL #2329: $2 has no $1"; fail=1; }; }
own OpenIMP_FS_ChannelCreated src/framesource/framesource_tseries.c
own OpenIMP_P1_ChannelCreated src/t40/openimp_p1.c
own OpenIMP_FSInject_Active src/t40/t4x_fs_inject.c
own OpenIMP_IVS_GroupCreated src/t31/openimp_t31_ivs.c
own OpenIMP_OSD_GroupCreated src/t31/openimp_t31_services.c
own OpenIMP_OSD_GroupCreated src/t23/openimp_t23_osd.c
[ $fail = 0 ] && echo "bind_cell_test: PASS"
exit $fail
