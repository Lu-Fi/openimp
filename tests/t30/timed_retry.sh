#!/bin/sh
# timed_retry.sh <test> [args]: run a wall-clock-paced host test with P2_TIME_SCALE=1, then 2, then 4 (openimp #1339).
# Only a result that proves nothing is run again (#2221, #2557): exit 77 (a failure while a model sleep woke late) and
# exit 78 (a pass while a model sleep woke late: a starved model cannot overlap its jobs and can hide a lock-order
# fault). The scale ladder gives such a run more margin, at most 3 rounds, then the call fails.
# Every other result is final: 0 passes, anything else (exit 1: a failure on a quiet host, a crash, a timeout) fails
# at once and is never repeated at a larger scale, so a real fault stays red however often the call is made.
for round in 1 2 3; do
	for s in 1 2 4; do
		P2_TIME_SCALE=$s "$@"
		rc=$?
		if [ "$rc" = 0 ]; then
			[ "$s" = 1 ] && [ "$round" = 1 ] || echo "timed_retry: passed at P2_TIME_SCALE=$s, round $round (host under load?)" >&2
			exit 0
		fi
		if [ "$rc" != 77 ] && [ "$rc" != 78 ]; then
			echo "timed_retry: failed at P2_TIME_SCALE=$s (rc $rc): a real result, not repeated" >&2
			exit 1
		fi
		echo "timed_retry: no proof at P2_TIME_SCALE=$s (rc $rc, noisy host)" >&2
	done
	echo "timed_retry: round $round had no usable result, running the scales again" >&2
done
exit 1
