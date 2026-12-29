#!/bin/sh
# p2_lock_order_mutants.sh <cc> (#2221, #2557): the old faults of #1072 must turn p2_lock_order_t21_test red with every
# seed (= every order of the threads), the unchanged code must stay green with every seed. The test runs on the virtual
# clock of vtime.c: a result does not depend on the host load, so nothing is repeated and there is no "noisy host".
CC=${1:-cc}
ROOT=$(cd ../.. && pwd)
SEEDS=${MUTANT_SEEDS:-8}
T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT
FLAGS="-O2 -g -std=gnu11 -Wall -Wextra -Werror -std=gnu99 -Wno-unused-result -D_Static_assert(c,m)= -I$ROOT/include -I$ROOT/src -I$ROOT/src/t40 -no-pie -DPLATFORM_T21"
fail=0
build() { # <name> <python edit expr on t>
	python3 - "$ROOT/src/t40/openimp_p2_encoder.c" "$T/$1.c" "$2" <<'PY' || return 1
import sys
t = open(sys.argv[1]).read()
n = t
exec(sys.argv[3])
if n == t and sys.argv[3] != "pass":
    sys.exit("mutation did not apply")
open(sys.argv[2], "w").write(n)
PY
	$CC $FLAGS @vtime.opt $ROOT/src/core/imp_log_emit.c -o "$T/$1" p2_lock_order_t21_test.c vtime.c "$T/$1.c" \
		$ROOT/src/openimp_profile.c $ROOT/src/t40/t31_stream_layout.c -lpthread || return 1
}
build jpeg_outside_lock "n = t.replace('else if (frame && p2_helix_jpeg_in_order())', 'else if (0 && frame && p2_helix_jpeg_in_order())')" || exit 1
build plain_mutex "n = t.replace('#define p2_core_lock_take() p2_fair_lock(&p2_core_lock)', 'static pthread_mutex_t p2_mx = PTHREAD_MUTEX_INITIALIZER;\n#define p2_core_lock_take() (void)p2_core_lock, pthread_mutex_lock(&p2_mx)').replace('#define p2_core_lock_give() p2_fair_unlock(&p2_core_lock)', '#define p2_core_lock_give() pthread_mutex_unlock(&p2_mx)')" || exit 1
build good "pass" || exit 1
seeds_red() { # <binary>: counts the seeds with exit 1 (a failed check) in red, all other failures in odd
	red=0 odd=0 seed=0
	while [ $seed -lt "$SEEDS" ]; do
		P2_SEED=$seed timeout 60 "$T/$1" >/dev/null 2>"$T/$1.log"
		rc=$?
		if [ $rc = 1 ]; then
			red=$((red + 1))
		elif [ $rc != 0 ]; then
			odd=$((odd + 1))
			echo "$1: seed $seed ended with rc $rc"
			tail -n 2 "$T/$1.log"
		fi
		seed=$((seed + 1))
	done
}
expect() { # <name> <red seeds>
	seeds_red "$1"
	if [ $red = "$2" ] && [ $odd = 0 ]; then echo "ok: $1 red in $red of $SEEDS seeds"; else echo "FAIL: $1 red in $red of $SEEDS seeds ($odd ended otherwise), expected $2"; fail=1; fi
}
[ "$SEEDS" -gt 0 ] || { echo "FAIL: no seeds"; exit 1; }
expect jpeg_outside_lock "$SEEDS"
expect plain_mutex "$SEEDS"
expect good 0
exit $fail
