#!/bin/sh
# framechan_open_test.c on the real openimp_p1.c, T40 and T41 build, plus mutants (openimp #2614)
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
CC=${CC:-cc}
mkdir -p "$W/tests/t40"
cp "$ROOT/tests/t40/framechan_open_test.c" "$W/tests/t40/"
run() { # soc, "(old, new)" or ""
	x=
	[ "$1" = T41 ] && x="-no-pie -D_Static_assert(c,m)= $W/src/t40/openimp_t41_ivdc.c"
	rm -rf "$W/src" "$W/t"
	cp -r "$ROOT/src" "$W/src"
	if [ -n "$2" ]; then
		python3 -I -c "p='$W/src/t40/openimp_p1.c'; s=open(p).read(); o,n=$2
assert s.count(o)==1, 'mutant anchor'; open(p,'w').write(s.replace(o,n))" || return 0
	fi
	# shellcheck disable=SC2086
	$CC -std=gnu99 -O0 -w -DPLATFORM_"$1" -I"$W/src" -I"$ROOT/include" "$W/tests/t40/framechan_open_test.c" \
		"$W/src/openimp_testpattern.c" "$W/src/core/imp_log_emit.c" $x -lpthread -o "$W/t" || return 0
	(cd "$W" && timeout 60 "$W/t") >"$W/out" 2>&1
}
for u in T40 T41; do
	rm -f "$W/out"
	if ! run $u "" || ! grep -q "checks passed" "$W/out"; then
		echo "FAIL: $u"
		cat "$W/out"
		exit 1
	fi
done
n=0
for m in \
	"('tries >= OPENIMP_FRAMECHAN_TRIES', '1')" \
	"('tries >= OPENIMP_FRAMECHAN_TRIES', 'tries >= 256')" \
	"(' || !OPENIMP_FRAMECHAN_COMING(err)', '')" \
	"('!OPENIMP_FRAMECHAN_COMING(err)', 'err != ENOENT')" \
	"('usleep(OPENIMP_FRAMECHAN_WAIT_US)', 'usleep(1000)')" \
	"('        p1.last_errno = err;\n        unlock_p1();\n        if (tries', '        p1.last_errno = err;\n        if (tries')"; do
	if run T41 "$m"; then echo "FAIL: mutant survived or not built: $m"; exit 1; fi
	n=$((n + 1))
done
echo "framechan open: T40, T41 ok, $n mutants red"
