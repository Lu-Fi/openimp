#!/bin/bash
# quota_stress.sh RUNS QUOTA BIN... - run each host test binary RUNS times inside a CPU-quota cgroup
# (systemd-run --user, e.g. QUOTA=2%): a starved process shows sleep/time based waits that a quiet host
# hides (#2389). Prints "<quota> <bin>: <fails>/<runs> fail <first FAIL line>"; rc 1 if any run failed.
[ $# -ge 3 ] || { echo "usage: $0 RUNS QUOTA BIN..." >&2; exit 2; }
n=$1 q=$2; shift 2; rc=0
for b in "$@"; do
	f=0 msg=""
	for _ in $(seq "$n"); do
		out=$(systemd-run --user --wait --pipe -q -p CPUQuota="$q" -p CPUQuotaPeriodSec=100ms "$(realpath "$b")" 2>&1) ||
			{ f=$((f + 1)); msg=$(echo "$out" | grep -m1 FAIL); }
	done
	echo "$q $(basename "$b"): $f/$n fail $msg"
	[ $f -eq 0 ] || rc=1
done
exit $rc
