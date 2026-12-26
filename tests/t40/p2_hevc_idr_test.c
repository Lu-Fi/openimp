/* #2213: T40 GetStream pack metadata for H.265 key frames.  The vendor T40
 * 1.3.1 libimp copies pack nalType/sliceType from the encoder's own stream
 * section (picture type), never from an H.264 parse of the bitstream; ours
 * takes the codec's frame_type.  H.264 keeps the Annex-B scan. */
#include <assert.h>
#include "../../src/t40/openimp_p2_encoder.c"

int IMP_FrameSource_GetFrame(int channel, void **frame)
{ (void)channel; (void)frame; assert(0); return -1; }
int IMP_FrameSource_ReleaseFrame(int channel, void *frame)
{ (void)channel; (void)frame; assert(0); return -1; }
int AL_Codec_Encode_Process(void *codec, void *frame, void *user)
{ (void)codec; (void)frame; (void)user; assert(0); return -1; }
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user)
{ (void)codec; (void)stream; (void)user; assert(0); return -1; }
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user)
{ (void)codec; (void)stream; (void)user; assert(0); return -1; }
int DMA_RmemFlushCache(void *address, uint32_t length, int direction)
{ (void)address; (void)length; (void)direction; return 0; }

static void check(P2EncoderChannel *ch, P2HWStream *raw, uint8_t *bytes,
                  uint32_t len, uint32_t frame_type, int want_idr)
{
    IMPEncoderStream stream;

    raw->virt_addr = (uint32_t)(uintptr_t)bytes;
    raw->length = len;
    raw->frame_type = frame_type;
    ch->raw_stream = raw;
    assert(IMP_Encoder_GetStream(0, &stream, 0) == 0);
    /* one pack per section since #2495; the slice is the last one */
    const IMPEncoderPack *last = &stream.pack[stream.packCount - 1u];
    assert(last->sliceType ==
           (want_idr ? IMP_ENC_SLICE_I : IMP_ENC_SLICE_P));
    if (ch->codec_type == IMP_ENC_TYPE_HEVC)
        assert(last->nalType.h265NalType ==
               (want_idr ? IMP_H265_NAL_SLICE_IDR_W_RADL
                         : IMP_H265_NAL_SLICE_TRAIL_R));
}

int main(void)
{
    /* VPS SPS PPS IDR_W_RADL / TRAIL_R (nal_unit_type = byte0 >> 1). */
    static uint8_t hevc_idr[] = {0, 0, 0, 1, 0x40, 1, 0xc, 0, 0, 0, 1, 0x42,
                                 1, 1, 0, 0, 0, 1, 0x44, 1, 0xc1, 0, 0, 0, 1,
                                 0x26, 1, 0xaf, 0x10};
    static uint8_t hevc_p[] = {0, 0, 0, 1, 0x02, 1, 0xd0, 0x10, 0x20};
    static uint8_t avc_idr[] = {0, 0, 0, 1, 0x67, 0x64, 0, 0, 0, 0, 1, 0x68,
                                0xee, 0, 0, 0, 1, 0x65, 0x88, 0x84};
    static uint8_t avc_p[] = {0, 0, 0, 1, 0x41, 0x9a, 0x20, 0x10};
    P2HWStream raw = {.timestamp = 1000};
    P2EncoderChannel *ch;

    assert(EncoderInit() == 0);
    ch = &p2_channels[0];
    ch->created = ch->registered = ch->receiving = 1;
    ch->attr.rcAttr.outFrmRate.frmRateNum = 25;
    ch->attr.rcAttr.outFrmRate.frmRateDen = 1;

    ch->codec_type = IMP_ENC_TYPE_HEVC;
    check(ch, &raw, hevc_idr, sizeof(hevc_idr), 0u, 1);
    check(ch, &raw, hevc_p, sizeof(hevc_p), 1u, 0);

    /* H.264 stays on the Annex-B NAL scan (frame_type deliberately wrong). */
    ch->codec_type = IMP_ENC_TYPE_AVC;
    check(ch, &raw, avc_idr, sizeof(avc_idr), 1u, 1);
    check(ch, &raw, avc_p, sizeof(avc_p), 0u, 0);
    puts("T40 P2 H.265 IDR/TRAIL pack metadata (#2213): passed");
    return 0;
}
