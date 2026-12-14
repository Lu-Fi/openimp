#!/bin/sh
# #1442 guards (T33): a JPEG picture over IVDC does not hold the encoder group's frame (vendor 2.0.2.1 input thread
# 0xedba8 posts it to the JPEG thread at 0xdfafc and goes on at 0xde02c): (1) enc_sink hands it over with its own
# frame copy and skips the group reference; (2) enc_thread codes that copy and does not drop a group reference.
set -e
e=${1:-../../src/t32/openimp_t32_encoder.c}
sink=$(sed -n '/^static int enc_sink(/,/^}/p' "$e")
thr=$(sed -n '/^static void \*enc_thread(/,/^}/p' "$e" | sed 's|/\*[^*]*\*/||g')
printf '%s\n' "$sink" | grep -A5 'if (OpenIMP_T33_JpegDetached(e->h264, frame->phyAddr)) {' |
    tr -d ' \n' | grep -q 'e->detached=1;e->dframe=\*frame;pthread_cond_signal(&e->work);continue;}'
# the hand-over comes before the group reference
printf '%s\n' "$sink" | awk '/OpenIMP_T33_JpegDetached/ {d = NR} /refs\+\+;/ {r = NR} END {exit !(d && r && d < r)}'
printf '%s\n' "$thr" | tr -d ' \n' | grep -q 'if(e->detached)frame=&e->dframe;'
printf '%s\n' "$thr" | tr -d ' \n' | grep -q 'if(e->detached)e->detached=0;else#endifif(--g->refs==0){'
echo "check_jpeg_detach1442: ok"
