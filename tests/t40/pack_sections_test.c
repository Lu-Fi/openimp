/* #2495: T31 / T40 / T41 GetStream gives one pack per section as the vendor.
 * Vendor T41 1.2.6 on a camera (audit issue2499, 1920x1080): H.264 IDR
 * 7 / 8 / 5 at offsets 0 / 42 / 50, H.265 32 / 33 / 34 / 19 at 0 / 28 / 77 /
 * 88, P pictures and JPEG one pack; slice type -1 but for the slice, JPEG
 * types -1; the capture time in every pack.  T31 1.1.6 the same; T40 1.3.1 runs the same loop
 * (update_one_frmstrm 0x68b44). */
#include <assert.h>
#include "../../src/t40/openimp_p2_encoder.c"

int IMP_FrameSource_GetFrame(int channel, void **frame)
{ (void)channel; (void)frame; assert(0); return -1; }
static int frames_back, streams_back;
int IMP_FrameSource_ReleaseFrame(int channel, void *frame)
{ (void)channel; (void)frame; frames_back++; return 0; }
int AL_Codec_Encode_Process(void *codec, void *frame, void *user)
{ (void)codec; (void)frame; (void)user; assert(0); return -1; }
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user)
{ (void)codec; (void)stream; (void)user; assert(0); return -1; }
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user)
{ (void)codec; (void)stream; (void)user; streams_back++; return 0; }
int DMA_RmemFlushCache(void *address, uint32_t length, int direction)
{ (void)address; (void)length; (void)direction; return 0; }

typedef struct { uint32_t len; int nal, slice; } Sec;

static int fails;
static uint8_t bytes[8192];
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", what); \
    printf(__VA_ARGS__); putchar('\n'); } } while (0)

/* one picture of the given sections; the packs must name them */
static void picture(const char *what, IMPEncoderEncType type, int idr,
                    const Sec *sec, unsigned int n)
{
    P2EncoderChannel *ch = &p2_channels[0];
    static P2HWStream raw;
    static P2SyntheticFrame frame;
    IMPEncoderStream st;
    IMPEncoderCHNStat stat;
    uint32_t len = 0, off = 0;
    unsigned int i, k;

    /* pairs of zeros, but no start code: the encoder escapes those */
    for (i = 0; i < n; i++) {
        uint8_t *p = bytes + len;

        for (k = 0; k < sec[i].len; k++)
            p[k] = (uint8_t)(k % 5u < 2u ? 0 : 0x80u | k);
        if (type != IMP_ENC_TYPE_JPEG) {
            p[0] = p[1] = p[2] = 0; p[3] = 1;
            p[4] = (uint8_t)(type == IMP_ENC_TYPE_HEVC ? sec[i].nal << 1
                                                      : 0x20 | sec[i].nal);
        } else {
            p[0] = 0xff; p[1] = 0xd8;
        }
        len += sec[i].len;
    }
    memset(&raw, 0, sizeof(raw));
    raw.virt_addr = (uint32_t)(uintptr_t)bytes;
    raw.phys_addr = 0x5000000u;
    raw.length = len;
    raw.timestamp = 836705u;
    raw.frame_type = idr ? 0u : 1u;
    ch->codec_type = type;
    ch->raw_stream = &raw;
    ch->raw_stream_out = 0;
    ch->source_frame = &frame;
    memset(ch->packs, 0xa5, sizeof(ch->packs));

    /* the picture is out of the stream buffer's size (#2503) */
    CHECK(IMP_Encoder_Query(0, &stat) == 0 &&
          stat.leftStreamBytes == ch->stream_buf_size - len &&
          stat.leftStreamFrames == 1, "Query leftStreamBytes %u before "
          "GetStream, want %u", stat.leftStreamBytes, ch->stream_buf_size - len);
#if !defined(PLATFORM_T31)
    CHECK(stat.curPacks == n,
          "Query curPacks %u before GetStream, want %u", stat.curPacks, n);
#else
    raw.reserved[3] = 1;        /* the codec has checked the picture */
#endif
    CHECK(IMP_Encoder_GetStream(0, &st, 0) == 0, "GetStream");
    CHECK(st.packCount == n, "packCount %u, vendor %u", st.packCount, n);
    CHECK(st.virAddr == raw.virt_addr && st.phyAddr == raw.phys_addr &&
          st.streamSize == len, "stream address or size");
    for (i = 0; i < st.packCount && i < n; i++) {
        const IMPEncoderPack *p = &st.pack[i];

        CHECK(p->offset == off && p->length == sec[i].len,
              "pack %u: %u + %u, vendor %u + %u", i, p->offset, p->length,
              off, sec[i].len);
        CHECK((int)p->nalType.h264NalType == sec[i].nal &&
              (int)p->sliceType == sec[i].slice, "pack %u: nal %d slice %d, "
              "vendor %d %d", i, (int)p->nalType.h264NalType,
              (int)p->sliceType, sec[i].nal, sec[i].slice);
        CHECK(p->timestamp == 836705, "pack %u: time stamp", i);
        CHECK(p->frameEnd == (i + 1u == n), "pack %u: frameEnd %d", i,
              p->frameEnd);
        off += p->length;
    }
    CHECK(off == len, "packs cover %u of %u bytes", off, len);
    frames_back = streams_back = 0;
    CHECK(IMP_Encoder_ReleaseStream(0, &st) == 0 && streams_back == 1 &&
          !ch->raw_stream, "ReleaseStream: %d streams back", streams_back);
    CHECK(IMP_Encoder_Query(0, &stat) == 0 &&
          stat.leftStreamBytes == ch->stream_buf_size - len,
          "Query leftStreamBytes %u after ReleaseStream, want %u",
          stat.leftStreamBytes, ch->stream_buf_size - len);
#if !defined(PLATFORM_T31)
    CHECK(stat.curPacks == n,
          "Query curPacks %u after ReleaseStream, want %u", stat.curPacks, n);
#endif
}
#define PIC(name, type, idr, ...) do { static const Sec s_[] = { __VA_ARGS__ }; \
    picture(name, type, idr, s_, sizeof(s_) / sizeof(s_[0])); } while (0)

int main(void)
{
    P2EncoderChannel *ch = &p2_channels[0];

    assert(EncoderInit() == 0);
    ch->created = ch->registered = ch->receiving = 1;
    ch->codec = ch;
    ch->source_channel = 0;
    ch->stream_buf_size = 0x23000u;
    ch->attr.rcAttr.outFrmRate.frmRateNum = 25;
    ch->attr.rcAttr.outFrmRate.frmRateDen = 1;

    PIC("H.264 IDR", IMP_ENC_TYPE_AVC, 1, { 42, 7, -1 }, { 8, 8, -1 }, { 3000, 5, 2 });
    PIC("H.264 IDR with SEI", IMP_ENC_TYPE_AVC, 1,
        { 42, 7, -1 }, { 8, 8, -1 }, { 31, 6, -1 }, { 3000, 5, 2 });
    PIC("H.264 P", IMP_ENC_TYPE_AVC, 0, { 700, 1, 1 });
    PIC("H.264 P with SEI", IMP_ENC_TYPE_AVC, 0, { 40, 6, -1 }, { 700, 1, 1 });
    PIC("H.265 IDR", IMP_ENC_TYPE_HEVC, 1,
        { 28, 32, -1 }, { 49, 33, -1 }, { 11, 34, -1 }, { 3000, 19, 2 });
    PIC("H.265 P", IMP_ENC_TYPE_HEVC, 0, { 700, 1, 1 });
    PIC("JPEG", IMP_ENC_TYPE_JPEG, 0, { 5000, -1, -1 });
    if (fails) {
        printf("pack_sections_test: %d failure(s)\n", fails);
        return 1;
    }
    puts("GetStream packs per section as the vendor (#2495): passed");
    return 0;
}
