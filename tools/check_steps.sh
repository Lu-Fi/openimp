#!/usr/bin/env bash
# check_steps.sh STEP...: run the `make check` steps (one argument = one CHECK_STEPS entry = make arguments).
# Called by `make check`.  CHECK_JOBS steps run at a time (default: nproc, max 8; CHECK_JOBS=1 = the old serial run).
# Steps listed in CHECK_SERIAL (exact step text, '|' separated) run one by one AFTER the parallel part, with nothing
# else running: they hold timing-sensitive tests (lock order, push threads, AEC frame windows, enc-lock waits).
# Every step runs (no stop at the first failure).  Each step's output goes to its own log and is printed as one block,
# in CHECK_STEPS order, followed by "=== step <st>: PASS|FAIL <s> s".  rc = AND of all steps; the last lines are
# "check summary: N passed, M failed" and "FAILED: [step] ..." (same as the serial rule).
MAKE=${MAKE:-make}
nproc_=$(nproc 2>/dev/null || echo 4)
J=${CHECK_JOBS:-$nproc_}; [ -n "${CHECK_JOBS:-}" ] || [ "$J" -le 8 ] || J=8   # make check passes CHECK_JOBS
case $J in ''|*[!0-9]*|0) echo "check_steps: bad CHECK_JOBS '$J'" >&2; exit 2;; esac
d=$(mktemp -d "${TMPDIR:-/tmp}/oimp-check.XXXXXX") || exit 2
trap 'rm -rf "$d"' EXIT
n=$#; i=0; steps=("$@")
is_serial() { local IFS='|' s; for s in ${CHECK_SERIAL:-}; do [ "$s" = "$1" ] && return 0; done; return 1; }
run_one() {   # index: step output -> $d/<i>.log, "<rc> <seconds>" -> $d/<i>.res
	local k=$1 t0 rc
	t0=$(date +%s)
	# shellcheck disable=SC2086 # a step is a list of make arguments
	$MAKE --no-print-directory ${steps[$k]} > "$d/$k.log" 2>&1 < /dev/null; rc=$?
	echo "$rc $(( $(date +%s) - t0 ))" > "$d/$k.res"
	[ $rc -eq 0 ] && v=PASS || v=FAIL
	echo "=== done ($v, $(( $(date +%s) - t0 )) s): make ${steps[$k]}"
}
par=(); ser=()
for ((i = 0; i < n; i++)); do if is_serial "${steps[$i]}"; then ser+=("$i"); else par+=("$i"); fi; done
T0=$(date +%s)
echo "check: ${#par[@]} steps parallel (CHECK_JOBS=$J), ${#ser[@]} serial after them${CHECK_SERIAL:+ (CHECK_SERIAL)}"
running=0
for k in "${par[@]}"; do
	while [ "$running" -ge "$J" ]; do wait -n; running=$((running - 1)); done
	run_one "$k" & running=$((running + 1))
done
wait
TP=$(( $(date +%s) - T0 ))
for k in "${ser[@]}"; do run_one "$k"; done
np=0; nf=0; failed=""
echo
for ((k = 0; k < n; k++)); do
	st=${steps[$k]}
	echo "=== make $st"
	cat "$d/$k.log" 2>/dev/null
	read -r rc sec < "$d/$k.res" 2>/dev/null || { rc=norun; sec=0; }
	if [ "$rc" = 0 ]; then np=$((np + 1)); v=PASS; else nf=$((nf + 1)); failed="$failed [$st]"; v=FAIL; echo "=== FAILED: make $st"; fi
	is_serial "$st" && m=" (serial)" || m=""
	echo "=== step $st: $v $sec s$m"
done
echo
echo "check durations (s, longest first; parallel part ${TP} s, total $(( $(date +%s) - T0 )) s):"
for ((k = 0; k < n; k++)); do read -r _ sec < "$d/$k.res" 2>/dev/null || sec=0; echo "$sec ${steps[$k]}"; done | sort -rn | sed 's/^/  /'
echo; echo "check summary: $np passed, $nf failed"
if [ $nf -ne 0 ]; then echo "FAILED:$failed"; exit 1; fi
exit 0
