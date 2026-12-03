#!/bin/sh
# ep3_runtime_guard.sh [project]   (Lu-Fi/openimp#604)
# T31 / T40: a run-time RC change must reach the EP3 HWRC tables before the next picture, as the vendor
# AL_ApplyNewGOPAndRCParams -> PreprocessHwRateCtrl (T31 1.1.6 0x6fe40 / call at 0x6ff08, reached per picture from
# 0x6ad50; T40 1.3.1 DynamicCommand.c AL_ApplyNewGOPAndRCParams +0x2c8).  OpenIMP built the ring once at the lazy
# context init, so SetChnAttrRcMode / SetChnBitRate never changed EP3.  Source guard: the setters mark the ring
# dirty only on a change, the ring init clears the mark, the push rebuilds it before the Enc1 command, and the T31
# SetChnAttrRcMode passes the new uMaxPictureSize (vendor set_rc_param 0x7e430 at 0x86bfc, no CreateChn floor).
P=${1:-$(dirname "$0")/../..}; C=$P/src/t40/codec-t40.c; E=$P/src/t40/openimp_p2_encoder.c; fail=0
need() { n=$(grep -c -- "$2" "$1"); [ "$n" -ge "${3:-1}" ] || { echo "FAIL $(basename $1): '$2' found $n, want >= ${3:-1}"; fail=1; }; }
need $C 'avpu.ep3_dirty = 1u;' 4
need $C '    ctx->ep3_dirty = 0u;'
need $C 'static int avpu_t40_ep3_refresh(ALAvpuContext \*ctx, int fd)'
need $E 'AL_Codec_Encode_SetMaxPictureSizeT31(' 3
# the refresh runs before the Enc1 command build of the same picture
awk '/\(void\)avpu_t40_ep3_refresh\(ctx, fd\);/ { r = NR } /fill_cmd_regs_enc1\(ctx, cmd, buf_idx/ { f = NR }
     END { if (!r || !f || r > f || f - r > 4) { print "FAIL refresh not right before fill_cmd_regs_enc1 (" r ", " f ")"; exit 1 } }' $C || fail=1
# dirty only on a change (an unchanged SetChnAttrRcMode must not rewrite the ring under the hardware)
need $C 'avpu.t31_max_picture_bits != i_bits'
need $C 'avpu.t40_max_picture_bits != i_bits'
need $C 'enc->avpu.bitrate != bitrate_bps'
[ $fail = 0 ] && echo "ep3_runtime_guard: PASS" || { echo "ep3_runtime_guard: FAIL"; exit 1; }
