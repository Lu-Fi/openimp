#!/bin/sh
# timed_retry.sh <test> [args]: run a wall-clock-paced host test with P2_TIME_SCALE=1, then 2, then 4 and pass if one
# scale passes (openimp #1339). A logic regression fails at every scale; a loaded host only fails the small ones.
for s in 1 2 4; do
	if P2_TIME_SCALE=$s "$@"; then
		[ "$s" = 1 ] || echo "timed_retry: passed at P2_TIME_SCALE=$s (host under load?)" >&2
		exit 0
	fi
	echo "timed_retry: failed at P2_TIME_SCALE=$s" >&2
done
exit 1
