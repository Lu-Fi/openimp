#!/bin/sh
# hdr_prewrite_guard.sh [project]   (Lu-Fi/openimp#2287, source guard, no camera)
# T40 / T41: a submit whose header prewrite failed must not be published with the header size left
# from the previous use of that buffer or the context-wide one of another picture (IDR vs P). The
# T31 rule for all: the per-buffer header size is reset at stream-buffer acquire (it was T31 only,
# with a second unreachable T31 arm) and a completion without it is dropped.
P=${1:-$(dirname "$0")/../..}; C=$P/src/t40/codec-t40.c; fail=0
# reset at acquire, outside any platform arm, right after the "no free AVPU stream buffer" return
awk '/Process: no free AVPU stream buffer/ { f = 1 } f && /^#if|^#elif/ { bad = 1 }
     f && /ctx->stream_header_offset_by_buf\[buf_idx\] = 0u;/ { ok = 1; exit }
     END { if (!ok || bad) { print "FAIL #2287: header size not reset at acquire on every platform"; exit 1 } }' $C || fail=1
# T40/T41 completion: no fallback to the context-wide header size, refuse instead
awk '/^static uint32_t avpu_stream_buffer_effective_size\(/ { f = 1 } f && /^}/ { exit }
     f && /const uint32_t payload_offset = 0x220u;/ { t = 1 }
     t && /uint32_t header_size = ctx->stream_header_offset;/ { bad = 1 }
     t && /stream_header_offset_by_buf\[buf_idx\] == 0u\)/ { r = 1 } r && /return 0u;/ { ok = 1; t = 0 }
     END { if (!ok || bad) { print "FAIL #2287: T40/T41 completion without a header is not dropped"; exit 1 } }' $C || fail=1
[ $fail = 0 ] && echo "hdr_prewrite_guard: PASS" || { echo "hdr_prewrite_guard: FAIL"; exit 1; }
