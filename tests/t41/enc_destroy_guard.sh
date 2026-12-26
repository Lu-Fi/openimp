#!/bin/sh
# enc_destroy_guard.sh [project]   (Lu-Fi/openimp#2284, source guard, no camera)
# T41 AL_Codec_Encode_Destroy of a channel whose own command is stuck on the core: nobody calls
# Process for it again, so the Process-time timeout recovery never runs. Destroy waited 2 s for the
# core lease, returned -1 and the lease stayed owned for good (every other channel then waited 2 s
# per picture). Destroy now resets the core itself when it owns the stuck lease and waits once more.
P=${1:-$(dirname "$0")/../..}; C=$P/src/t40/codec-t40.c; fail=0
awk '/^int AL_Codec_Encode_Destroy\(void \*codec\)/ { f = 1 }
     f && /openimp_core_acquire\(&g_t41_core, enc, 2000\)/ { a++ ; if (a == 1) a1 = NR; else a2 = NR }
     f && a == 1 && /t41_destroy_recover\(enc\)/ { r = NR }
     f && /al_codec_encode_destroy_impl\(codec\);/ && a { exit }
     END { if (!a1 || !r || !a2 || !(a1 < r && r < a2)) { print "FAIL #2284: Destroy does not recover its own stuck core (" a1 ", " r ", " a2 ")"; exit 1 } }' $C || fail=1
# the recovery needs the calling context to own the lease and does not wait for the 2 s age again (min_age 0, #2513)
awk '/^static int t41_destroy_recover\(AL_CodecEncode \*enc\)$/ { f = 1 } f && /t41_owns_core\(ctx\)/ { o = 1 }
     f && /t41_submit_ms/ { bad = 1 } f && /t41_reset_stuck_core\(enc, 0u\);/ { r = 1 } f && /^}/ { exit }
     END { if (!o || !r || bad) { print "FAIL #2284: t41_destroy_recover shape"; exit 1 } }' $C || fail=1
[ $fail = 0 ] && echo "enc_destroy_guard: PASS" || { echo "enc_destroy_guard: FAIL"; exit 1; }
