#!/bin/sh
# timed_retry.sh <test> [args]: run a wall-clock-paced host test with P2_TIME_SCALE=1, then 2, then 4 and pass if one
# scale passes (openimp #1339). A logic regression fails at every scale; a loaded host only fails the small ones.
# A test that fails while its own model sleeps woke up late exits 77 ("noisy host", #2221): that result proves
# nothing, so the three scales are run again (at most 3 rounds). Exit 1 (a failure on a quiet host) is never
# repeated beyond the scale ladder, and a run that stays noisy in every round fails.
for round in 1 2 3; do
	noisy=0
	for s in 1 2 4; do
		P2_TIME_SCALE=$s "$@"
		rc=$?
		if [ "$rc" = 0 ]; then
			[ "$s" = 1 ] || echo "timed_retry: passed at P2_TIME_SCALE=$s (host under load?)" >&2
			exit 0
		fi
		[ "$rc" = 77 ] && noisy=1
		echo "timed_retry: failed at P2_TIME_SCALE=$s (rc $rc)" >&2
	done
	[ "$noisy" = 1 ] || exit 1
	echo "timed_retry: round $round had a noisy result, running the scales again" >&2
done
exit 1
