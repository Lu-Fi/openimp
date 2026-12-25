#!/bin/sh
# enc_recovery_guard.sh [project]   T40/T41 encoder completion recovery (source guard, no camera)
# #2282: a completed picture that is not published must restart the prediction chain with an IDR
#        on every platform (it was T31 only), else the next pictures are P against a picture the
#        decoder never saw and frame_num skips with gaps_in_frame_num_allowed 0.
P=${1:-$(dirname "$0")/../..}; C=$P/src/t40/codec-t40.c; fail=0
# #2282: in avpu_complete_frame the "!queued" branch clears reference_valid with no platform #if around it
awk '/^static void avpu_complete_frame\(/ { f = 1 } f && /if \(!queued\) \{/ { q = 1 }
     q && /^#if|^#elif|^#else/ { bad = NR } q && /ctx->reference_valid = 0;/ { ok = NR; exit }
     END { if (!ok || bad) { print "FAIL #2282: dropped completion does not force an IDR on all platforms (" ok ", " bad ")"; exit 1 } }' $C || fail=1
[ $fail = 0 ] && echo "enc_recovery_guard: PASS" || { echo "enc_recovery_guard: FAIL"; exit 1; }
