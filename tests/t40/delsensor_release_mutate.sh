#!/bin/sh
# Mutation check for delsensor_release_test.c (openimp #1437): the unmodified
# source must pass, the pre-#1437 code and every mutant must fail.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
CC=${CC:-cc}
run() { # $1 label, $2 python replace (old, new) or "" for unmodified
	rm -rf "$W/src" "$W/tests"
	mkdir -p "$W/tests/t40"
	cp -r "$ROOT/src" "$W/src"
	cp "$ROOT/tests/t40/delsensor_release_test.c" "$W/tests/t40/"
	if [ -n "$2" ]; then
		python3 -c "import sys
p='$W/src/t40/openimp_p1.c'; s=open(p).read(); o,n=$2
assert s.count(o)==1, 'mutant anchor'; open(p,'w').write(s.replace(o,n))" || { echo "ANCHOR $1"; return 2; }
	fi
	$CC -std=gnu99 -O2 -w -DPLATFORM_T40 -I"$W/src" -I"$ROOT/include" \
		"$W/tests/t40/delsensor_release_test.c" "$W/src/openimp_testpattern.c" \
		"$W/src/core/imp_log_emit.c" -lpthread -o "$W/t" 2>/dev/null || return 3
	(ulimit -c 0; "$W/t") >/dev/null 2>&1
}
run base "" || { echo "FAIL: unmodified code does not pass"; exit 1; }
killed=0; total=0
R='record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR,\n                              info);'
for m in \
	"old_skip|('$R', '0;')" \
	"wrong_arg|('$R', 'record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR, &input);')" \
	"no_gate|('    if (result == 0)\n        result = record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR', '    result = record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR')" \
	"ignore_fail|('$R', '(record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR, info), 0);')" \
	"order|('    result = record_ioctl(p1.isp_fd, TISP_VIDIOC_S_INPUT, &input);\n    /* vendor', '    result = record_ioctl(p1.isp_fd, TISP_VIDIOC_UNREGISTER_SENSOR, info);\n    if (result == 0) result = record_ioctl(p1.isp_fd, TISP_VIDIOC_S_INPUT, &input);\n    /* vendor')" \
	; do
	name=${m%%|*}; total=$((total + 1))
	if run "$name" "${m#*|}"; then echo "SURVIVED $name"; else killed=$((killed + 1)); fi
done
echo "delsensor mutants killed $killed/$total"
[ "$killed" -eq "$total" ]
