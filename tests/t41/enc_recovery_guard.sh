#!/bin/sh
# enc_recovery_guard.sh [project]   T40/T41 encoder completion recovery (source guard, no camera)
# #2282: a completed picture that is not published must restart the prediction chain with an IDR
#        on every platform (it was T31 only), else the next pictures are P against a picture the
#        decoder never saw and frame_num skips with gaps_in_frame_num_allowed 0.
# #2285: T41 ignores an EndEncoding IRQ whose status half has no size writeback (stale IRQ queued
#        across a timeout reset / slow writeback) instead of dropping the picture in flight and
#        releasing the core lease while the core may still run (the T31 gate).
P=${1:-$(dirname "$0")/../..}; C=$P/src/t40/codec-t40.c; fail=0
# #2282: in avpu_complete_frame the "!queued" branch clears reference_valid with no platform #if around it
awk '/^static void avpu_complete_frame\(/ { f = 1 } f && /if \(!queued\) \{/ { q = 1 }
     q && /^#if|^#elif|^#else/ { bad = NR } q && /ctx->reference_valid = 0;/ { ok = NR; exit }
     END { if (!ok || bad) { print "FAIL #2282: dropped completion does not force an IDR on all platforms (" ok ", " bad ")"; exit 1 } }' $C || fail=1
# #2285: the T41 completion block returns on a zero size word (after a short writeback poll)
awk '/^static void avpu_end_encoding_callback\(/ { f = 1 } f && /^#if defined\(PLATFORM_T41\)$/ { t = 1 }
     t && /memcpy\(&payload_size, status_regs.raw/ { m = NR }
     m && /if \(payload_size == 0u\) \{/ { z = NR } z && /avpu_is_enc1_running\(ctx->fd, 0, NULL\)/ { r = NR }
     r && /return;/ { ret = NR } ret && /ctx->t41_payload_size_by_buf\[buf_idx\] = payload_size;/ { s = NR; exit }
     END { if (!s || z - m > 12) { print "FAIL #2285: T41 completion has no stale-IRQ gate (" m ", " z ", " r ", " ret ", " s ")"; exit 1 } }' $C || fail=1
[ $fail = 0 ] && echo "enc_recovery_guard: PASS" || { echo "enc_recovery_guard: FAIL"; exit 1; }
