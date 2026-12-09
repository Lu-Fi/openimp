#!/bin/sh
# openimp #1306: every P2_PUSH build (T21 family, T41/T40) must initialise push_cond with the monotonic clock,
# because p2_push_wait() waits with a CLOCK_MONOTONIC deadline; a default (realtime) cond makes PollingStream
# return -1 at once.  Source guard: the init block is under a condition that covers P2_PUSH.  --mutate = self test.
src=${1:-$(dirname "$0")/../../src/t40/openimp_p2_encoder.c}
check() {
	awk '/openimp_cond_init_mono\(&p2_channels\[i\]\.push_cond\)/ {found=1; exit} {prev3=prev2; prev2=prev1; prev1=prev0; prev0=$0; hist[NR]=$0}
	     END {if (!found) exit 2; for (i=NR; i>NR-8 && i>0; i--) if (hist[i] ~ /^#if.*P2_PUSH\)/ && hist[i] !~ /P2_PUSH_SELF/) ok=1; exit ok ? 0 : 1}' "$1"
}
check "$src" || { echo "p2_push_cond_mono: push_cond is not initialised monotonic for every P2_PUSH build (#1306)"; exit 1; }
if [ "$2" = --mutate ] || [ "$1" = --mutate ]; then
	t=$(mktemp); sed 's/^#if defined(PLATFORM_T20) || defined(P2_PUSH)$/#if defined(PLATFORM_T20) || defined(P2_PUSH_SELF)/' "$src" > "$t"
	if check "$t"; then echo "p2_push_cond_mono: mutation not detected"; rm -f "$t"; exit 1; fi
	rm -f "$t"; echo "p2_push_cond_mono: mutation detected"
fi
echo "p2_push_cond_mono: ok"
