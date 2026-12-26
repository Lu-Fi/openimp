#!/bin/sh
# #1655 guard: the T32 dequeue thread stamps the frame with the DQBUF capture time (vendor 2.2.0 0x11a9b8),
# not with the userspace dequeue time (jittery: equal/non-monotonic dts in the RTSP client).
# The base is read under its lock (#2345), so the last test looks for the read in that function.
set -e
f=${1:-../../src/t32/openimp_t32_fs.c}
s=${2:-../../src/t32/openimp_t32_skeleton.c}
awk '/OI_T32_IOC_DQBUF, &q/{d=NR} d && NR-d<16 && /b->frame.timeStamp = t32_fs_dqbuf_ts\(q.ts_sec, q.ts_usec, OpenIMP_T32_TimeStampBase\(\)\);/{ok=1} END{exit ok?0:1}' "$f"
! awk '/OI_T32_IOC_DQBUF, &q/{d=NR} d && NR-d<16 && /b->frame.timeStamp = .*fs_now_us/{bad=1} END{exit bad?0:1}' "$f"
awk '/^int64_t OpenIMP_T32_TimeStampBase\(void\)/{f=1} f && /^}/{exit} f && /base = ts_base_us;/{ok=1; exit} END{exit ok?0:1}' "$s"
echo "check_fs_ts: ok"
