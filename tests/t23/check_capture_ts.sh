#!/bin/sh
# #1036 guard: on T23 the encoded stream must carry the capture time read at
# the start of AL_Codec_Encode_Process (vendor 1.3.0 do_channel_process
# 0x5a040 copies frame +0x28 before the encode).  In IVDC direct mode the
# frame record is handed out again while the picture is coded, so a time
# read after the encode (frame->timeStamp in the Helix encoders) belongs to
# the next picture.  Both T23 Helix backends (native, OEM worker) must set
# hw_stream->timestamp from t23_capture_ts.
src=${1:-$(dirname "$0")/../../src/t40/codec-t40.c}
n=$(grep -c 'hw_stream->timestamp = t23_capture_ts;' "$src")
if ! grep -q 'const uint64_t t23_capture_ts = timestamp;' "$src" || [ "$n" -ne 2 ]; then
    echo "check_capture_ts: FAIL: T23 stream time stamp not taken at job start ($n of 2 backends) in $src" >&2
    exit 1
fi
echo "check_capture_ts: OK (T23 native + worker streams use the job-start capture time)"
