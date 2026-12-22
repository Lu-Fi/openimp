#!/bin/sh
# #1667 guard: the T40 GetFrame stamps the frame with the DQBUF capture time (vendor 1.3.1
# get_frame +0xfe0), not with the userspace dequeue time (jittery: equal/non-monotonic dts).
set -e
f=${1:-../../src/t40/openimp_p1.c}
s=${2:-../../src/t40/openimp_p0.c}
awk '/^#else/{e=NR} e && NR-e<4 && /buffer->frame.timeStamp = p1_dqbuf_ts\(words\[5\], words\[6\], OpenIMP_P0_TimeStampBase\(\)\);/{ok=1} END{exit ok?0:1}' "$f"
! awk '/^#else/{e=NR} e && NR-e<4 && /buffer->frame.timeStamp = IMP_System_GetTimeStamp\(\);/{bad=1} END{exit bad?0:1}' "$f"
awk '/^int64_t OpenIMP_P0_TimeStampBase\(void\)/{f=1} f && /base = state.timestamp_base_us;/{ok=1; exit} END{exit ok?0:1}' "$s"
echo "check_p1_ts: ok"
