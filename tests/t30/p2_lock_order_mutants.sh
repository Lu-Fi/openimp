#!/bin/sh
# p2_lock_order_mutants.sh <cc> (#2221): the old faults of #1072 must still turn p2_lock_order_t21_test red, and the
# noisy-host classifier must neither hide a fault (exit 1 on a quiet host) nor count a stalled model as a fault.
CC=${1:-cc}
ROOT=$(cd ../.. && pwd)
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
	$CC $FLAGS $ROOT/src/core/imp_log_emit.c -o "$T/$1" p2_lock_order_t21_test.c "$T/$1.c" \
		$ROOT/src/openimp_profile.c $ROOT/src/t40/t31_stream_layout.c -lpthread || return 1
}
build jpeg_outside_lock "n = t.replace('else if (frame && p2_helix_jpeg_in_order())', 'else if (0 && frame && p2_helix_jpeg_in_order())')" || exit 1
build plain_mutex "n = t.replace('#define p2_core_lock_take() p2_fair_lock(&p2_core_lock)', 'static pthread_mutex_t p2_mx = PTHREAD_MUTEX_INITIALIZER;\n#define p2_core_lock_take() (void)p2_core_lock, pthread_mutex_lock(&p2_mx)').replace('#define p2_core_lock_give() p2_fair_unlock(&p2_core_lock)', '#define p2_core_lock_give() pthread_mutex_unlock(&p2_mx)')" || exit 1
build good "pass" || exit 1
for m in jpeg_outside_lock plain_mutex; do
	# a loaded host can hide the old fault in one run (the model threads are held up as well): one death in 6 runs is the proof
	for try in 1 2 3 4 5 6; do
		"$T/$m" >/dev/null 2>"$T/$m.log"
		rc=$?
		[ "$rc" = 0 ] || [ "$rc" = 78 ] || break	# 78: passed on a noisy host, proves nothing
	done
	if [ "$rc" = 1 ]; then echo "ok: mutant $m died (exit 1, quiet host)"
	elif [ "$rc" = 77 ]; then echo "ok: mutant $m failed, host noisy (exit 77, would be run again)"
	else echo "FAIL: mutant $m survived (rc $rc)"; fail=1; fi
done
# the old fault under timed_retry.sh must fail the gate in every call (#2557: not "one of four"); MUTANT_RUNS=20 for the
# long proof under load
n=${MUTANT_RUNS:-3}
miss=0
for try in $(seq 1 "$n"); do
	P2_TIME_SCALE= ./timed_retry.sh "$T/jpeg_outside_lock" >/dev/null 2>&1 && miss=$((miss + 1))
done
if [ $miss = 0 ]; then echo "ok: timed_retry fails the old fault in $n of $n calls"; else echo "FAIL: timed_retry passed the mutant in $miss of $n calls"; fail=1; fi
# the wrapper itself (#2557): a fake test that returns a scripted list of exit codes, one per run
cat > "$T/fake" <<'FAKE'
#!/bin/sh
n=$(cat "$FAKE_STATE" 2>/dev/null || echo 0)
echo $((n + 1)) > "$FAKE_STATE"
set -- $FAKE_RCS
shift "$n" 2>/dev/null || exit 1
exit "${1:-1}"
FAKE
chmod +x "$T/fake"
wrap() { # <expect pass|fail> <rc list>
	rm -f "$T/state"
	FAKE_STATE="$T/state" FAKE_RCS="$2" ./timed_retry.sh "$T/fake" >/dev/null 2>&1 && got=pass || got=fail
	if [ "$got" = "$1" ]; then echo "ok: timed_retry [$2] -> $got"; else echo "FAIL: timed_retry [$2] -> $got, expected $1"; fail=1; fi
}
wrap pass "0"
wrap pass "77 0"
wrap pass "78 0"
wrap pass "77 78 0"
wrap fail "1 0"              # a real failure is never passed by a later scale
wrap fail "1 0 0 0"
wrap fail "77 1 0"
wrap fail "78 1 0"
wrap fail "139 0"            # a crash
wrap fail "77 77 77 77 77 77 77 77 77 0"   # no usable result in 3 rounds
# classifier: a forced late wake-up of a model thread on the good code gives 77 if it breaks the run, else 78 (passed, but
# proves nothing, #2557); never 1, and never 0: then the late wake-up was not noticed
P2_TEST_STALL_US=40000 "$T/good" >/dev/null 2>&1
rc=$?
if [ "$rc" = 77 ] || [ "$rc" = 78 ]; then echo "ok: stalled model on good code is not a fault (rc $rc)"; else echo "FAIL: stall gave rc $rc"; fail=1; fi
# the same stall on the old fault: a quiet-looking failure is not hidden by the classifier only when it is not noisy;
# with the stall it may be 77, without it must be 1 (checked above)
exit $fail
