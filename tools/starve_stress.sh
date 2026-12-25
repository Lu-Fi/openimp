#!/bin/bash
# starve_stress.sh RUNS BIN [CPUS] [HOGS] - run a host test binary RUNS times at nice 19 on two CPUs that
# HOGS (default 4) nice-0 busy loops share: the agent test setup (nice 19 by day) next to busy jobs.
# Shows waits that assume N frames per wall-clock window (#2410) where a CPU quota does not.
# The hogs are this script's own children (pids recorded) and are stopped on exit.
[ $# -ge 2 ] || { echo "usage: $0 RUNS BIN [CPUS] [HOGS]" >&2; exit 2; }
n=$1 b=$(realpath "$2") cpus=${3:-2,3} hogs=${4:-4}
pids=()
stop_hogs() { local p; for p in "${pids[@]}"; do kill "$p" 2> /dev/null; done; }
trap stop_hogs EXIT
for _ in $(seq "$hogs"); do
	taskset -c "$cpus" bash -c 'while :; do :; done' < /dev/null > /dev/null 2>&1 &
	pids+=($!)
done
f=0 msg=""
for _ in $(seq "$n"); do
	out=$(taskset -c "$cpus" nice -n 19 "$b" 2>&1) || { f=$((f + 1)); msg=$(echo "$out" | grep -m1 FAIL); }
done
echo "starve $cpus x$hogs $(basename "$b"): $f/$n fail $msg"
[ $f -eq 0 ]
