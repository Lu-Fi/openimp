/*
 * frm_used_test - #2719: IMP_Encoder_SetChnFrmUsedMode through the real encoder poll (T10/T20/T21/T23/T30), with a
 * fake FrameSource and a fake codec.  The patterns are the answers of the stock instructions for 16 frames (Unicorn,
 * T20 3.12.0 0x41708, T21 1.0.33 0x3edd0, T23 1.3.0 0x4a3ac, T30 1.0.5 0xa6e20, all four the same):
 * C = the frame is coded, A = the held first frame of the group is coded again, - = no picture.
 * OpenIMP differs in SKIP: the second picture of a group shows its own frame, not the first one again (stock gives
 * that buffer back after the first picture and reads it all the same).
 */
#define VBMGetFrame t_get_frame
#define VBMSpareBuffers t_spare
#define VBMReadySequence t_ready_seq
#define VBMWaitReady t_wait_ready
#define VBMWakeReaders t_wake
#define VBMNoteFrameReader t_note
#define IMP_FrameSource_ReleaseFrame t_release
#define AL_Codec_Encode_Process t_process
#define AL_Codec_Encode_GetStream t_get_stream
#define AL_Codec_Encode_ReleaseStream t_release_stream
#include "../../src/t40/openimp_p2_encoder.c"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define FRAMES 16
static IMPFrameInfo pool[FRAMES + 1];
static int held[FRAMES + 1], got, last_coded, coded_n, fail_at = -1;
static int64_t last_ts;
static char out[FRAMES + 2];
static P2HWStream hw;
static int spare = 1;           /* buffers the pool can give away for longer than a frame */
static int ring;                /* T10 / T20 / T30 ISP: DMA banks, each buffer goes back into its own one (#2746) */
static int outstanding(void);
static uint64_t slow_us, slow_from;     /* #2766: a frame every slow_us */
int OpenIMP_EncoderSourceFps(uint32_t *num, uint32_t *den);
int OpenIMP_EncoderSourceFps(uint32_t *num, uint32_t *den)
{
    *num = 4;
    *den = 1;
    return slow_us ? 0 : -1;
}

int t_spare(int chn);
int t_spare(int chn) { (void)chn; return spare; }
int t_get_frame(int chn, void **frame)
{
    (void)chn;
    if (got >= FRAMES || (ring && got >= ring && held[got - ring]))
        return -1;              /* the ring stands in front of the bank of a held buffer */
    if (slow_us && p2_monotonic_us() < slow_from + (uint64_t)got * slow_us)
        return -1;
    *frame = &pool[got];
    held[got]++;
    out[got++] = '-';
    return 0;
}
int t_release(int chn, void *frame)
{
    int i = (int)((IMPFrameInfo *)frame - pool);

    (void)chn;
    CHECK(i >= 0 && i < FRAMES && held[i] == 1);
    if (i >= 0 && i < FRAMES)
        held[i]--;
    return 0;
}
int t_process(void *codec, void *frame, void *user)
{
    IMPFrameInfo f;
    int i;

    (void)codec;
    (void)user;
    memcpy(&f, frame, sizeof(f));
    i = (int)((f.phyAddr - 0x1000u) / 0x1000u);
    CHECK(i >= 0 && i < got && held[i] == 1);       /* coded from a frame the FrameSource does not own */
    CHECK(f.timeStamp == pool[got - 1].timeStamp && f.timeStamp > last_ts);
    last_ts = f.timeStamp;
    CHECK(outstanding() == 1);  /* stock: the captured buffer is back while the held one is coded again (#2746) */
    if (coded_n++ == fail_at)
        return -1;
    out[got - 1] = i == got - 1 ? 'C' : 'A';
    last_coded = i;
    return 0;
}
int t_get_stream(void *codec, void **stream, void **user)
{
    (void)codec;
    *stream = &hw;
    *user = NULL;
    return 0;
}
int t_release_stream(void *codec, void *stream, void *user) { (void)codec; (void)stream; (void)user; return 0; }
unsigned int t_ready_seq(int chn) { (void)chn; return 0; }
int t_wait_ready(int chn, unsigned int seq, uint32_t us) { (void)chn; (void)seq; usleep(us < 1000u ? us : 1000u); return 0; }
void t_wake(int chn) { (void)chn; }
void t_note(int chn) { (void)chn; }
#if defined(PLATFORM_T23)
static IMPEncoderAttrFrmUsed t23_used;
int IMP_Encoder_SetChnFrmUsedMode(int channel, const IMPEncoderAttrFrmUsed *attr) { (void)channel; t23_used = *attr; return 0; }
void openimp_t23_enc_frm_used(int channel, IMPEncoderAttrFrmUsed *attr, int set)
{
    (void)channel;
    if (set)
        t23_used = *attr;
    else
        *attr = t23_used;
}
int OpenIMP_T23_IvdcFrame(const void *frame) { (void)frame; return 0; }
int OpenIMP_T23_IvdcChnDirect(int chn) { (void)chn; return 0; }
#endif

#if !defined(PLATFORM_T23)
int OpenIMP_HelixJpeg_AvailableNoWait(void) { return 0; }
#endif
#if defined(PLATFORM_T20)
int AL_Codec_Encode_GetPictureQp(void *codec, int *qp) { (void)codec; (void)qp; return -1; }
#endif
static int outstanding(void)
{
    int i, n = 0;

    for (i = 0; i < FRAMES; i++)
        n += held[i];
    return n;
}

static void begin(int enable, int mode, uint32_t times)
{
    P2EncoderChannel *ch = &p2_channels[0];
    IMPEncoderAttrFrmUsed a;
    int i;

    memset(&a, 0, sizeof(a));
    a.enable = enable != 0;
    a.frmUsedMode = (EncFrmUsedMode)mode;
    a.frmUsedTimes = times;
    CHECK(IMP_Encoder_SetChnFrmUsedMode(0, &a) == 0);
    memset(held, 0, sizeof(held));
    memset(out, 0, sizeof(out));
    got = coded_n = 0;
    last_ts = 0;
    for (i = 0; i < FRAMES; i++) {
        pool[i].phyAddr = 0x1000u + 0x1000u * (uint32_t)i;
        pool[i].timeStamp = 1000 + 40000 * i;
    }
    ch->receiving = 1;
}

/* one poll; the picture is taken at once */
static int poll_one(void)
{
    P2EncoderChannel *ch = &p2_channels[0];
    int r;

    ch->next_frame_due_us = 0;
    r = p2_polling_stream(0, slow_us ? 1000 : 20, 0);
    pthread_mutex_lock(&ch->lock);
    ch->raw_stream = NULL;
    ch->source_frame = NULL;
    pthread_mutex_unlock(&ch->lock);
    return r;
}

static void run(int enable, int mode, uint32_t times, const char *stock)
{
    char want[FRAMES + 1];
    int i;

    for (i = 0; i <= FRAMES; i++)
        want[i] = mode == 2 && stock[i] == 'A' ? 'C' : stock[i];
    begin(enable, mode, times);
    while (got < FRAMES)
        (void)poll_one();
    if (strcmp(out, want) != 0) {
        failures++;
        fprintf(stderr, "FAIL enable %d mode %d times %u: %s, wanted %s\n", enable, mode, times, out, want);
    }
    CHECK(outstanding() <= 1);
    CHECK(IMP_Encoder_StopRecvPic(0) == 0);
    CHECK(outstanding() == 0);
}

int main(void)
{
    P2EncoderChannel *ch = &p2_channels[0];

    setenv("OPENIMP_ENC_RATE", "0", 1);           /* the fake codec has no rate control */
    setenv("OPENIMP_T23_ENC_RATE", "0", 1);
    EncoderInit();
    pthread_mutex_lock(&ch->lock);
    ch->created = 1;
    ch->registered = 1;
    ch->source_channel = 0;
    ch->osd_group = -1;
    ch->codec = &hw;
    ch->codec_type = IMP_ENC_TYPE_AVC;
    pthread_mutex_unlock(&ch->lock);

    run(0, 1, 3, "CCCCCCCCCCCCCCCC");
    run(1, 0, 3, "CCCCCCCCCCCCCCCC");
    run(1, 1, 0, "CCCCCCCCCCCCCCCC");
    run(1, 1, 1, "CCCCCCCCCCCCCCCC");
    run(1, 1, 2, "CACACACACACACACA");
    run(1, 1, 3, "CAACAACAACAACAAC");
    run(1, 1, 5, "CAAAACAAAACAAAAC");
    run(1, 2, 0, "CCCCCCCCCCCCCCCC");
    run(1, 2, 1, "CCCCCCCCCCCCCCCC");
    run(1, 2, 2, "CACACACACACACACA");
    run(1, 2, 3, "CA-CA-CA-CA-CA-C");
    run(1, 2, 4, "CA--CA--CA--CA--");
    run(1, 2, 7, "CA-----CA-----CA");
    run(1, 3, 4, "CCCCCCCCCCCCCCCC");

    /* #2746: a pool without a buffer to spare: each frame is coded, nothing is held */
    spare = 0;
    run(1, 1, 5, "CCCCCCCCCCCCCCCC");
    spare = 1;
    /* #2746: the capture stops over the held frame: it goes back, the stream goes on without the mode until it is
     * switched off */
    {
        IMPEncoderAttrFrmUsed a;
        int tries;

        begin(1, 1, 8);
        ring = 3;
        for (tries = 0; got < 8 && tries < 100; tries++)
            (void)poll_one();
        CHECK(!strcmp(out, "CAACCCCC") && outstanding() == 0);
        memset(&a, 0, sizeof(a));
        CHECK(IMP_Encoder_SetChnFrmUsedMode(0, &a) == 0 && poll_one() == 0);
        a.enable = 1;
        a.frmUsedMode = ENC_FRM_REUSED;
        a.frmUsedTimes = 3;
        CHECK(IMP_Encoder_SetChnFrmUsedMode(0, &a) == 0);
        while (got < FRAMES && tries++ < 200)
            (void)poll_one();
        CHECK(!strcmp(out, "CAACCCCCCCAACAAC"));
        ring = 0;
        CHECK(IMP_Encoder_StopRecvPic(0) == 0 && outstanding() == 0);
    }
    /* #2766: 1 fps from a 4 fps source: 600 ms between two pictures, but the capture runs: the mode stays on */
    begin(1, 1, 8);
    ch->attr.rcAttr.outFrmRate.frmRateNum = ch->attr.rcAttr.outFrmRate.frmRateDen = 1;
    slow_us = 150000;
    slow_from = p2_monotonic_us();
    while (got < FRAMES - 3)
        (void)poll_one();
    CHECK(!strcmp(out, "C---A---A---A") && !ch->used_nohold);
    if (failures)
        fprintf(stderr, "1 fps: %s\n", out);
    slow_us = 0;
    ch->attr.rcAttr.outFrmRate.frmRateNum = ch->attr.rcAttr.outFrmRate.frmRateDen = 0;
    CHECK(IMP_Encoder_StopRecvPic(0) == 0 && outstanding() == 0);
    /* a snapshot takes the frame it waited for, not the held one: a new group */
    {
        P2EncoderChannel *j = &p2_channels[1];

        begin(1, 1, 8);
        CHECK(poll_one() == 0 && poll_one() == 0);
        j->created = j->registered = j->receiving = 1;
        j->codec_type = IMP_ENC_TYPE_JPEG;
        j->source_channel = 0;
        j->jpeg_frame_requested = 1;
        CHECK(poll_one() == 0);
        j->created = j->registered = j->receiving = j->jpeg_frame_requested = 0;
        CHECK(poll_one() == 0 && !strcmp(out, "CACA") && outstanding() == 1);
        CHECK(IMP_Encoder_StopRecvPic(0) == 0 && outstanding() == 0);
    }

    /* switched off inside a group: the held frame goes back with the next picture */
    {
        IMPEncoderAttrFrmUsed a;

        begin(1, 1, 8);
        CHECK(poll_one() == 0 && poll_one() == 0 && !strcmp(out, "CA") && outstanding() == 1);
        memset(&a, 0, sizeof(a));
        CHECK(IMP_Encoder_SetChnFrmUsedMode(0, &a) == 0);
        CHECK(poll_one() == 0 && !strcmp(out, "CAC") && outstanding() == 0);
    }
    /* a picture that fails ends the group */
    begin(1, 1, 8);
    fail_at = 1;
    CHECK(poll_one() == 0 && poll_one() != 0 && outstanding() == 0);
    fail_at = -1;
    CHECK(poll_one() == 0 && !strcmp(out, "C-C"));
    CHECK(IMP_Encoder_StopRecvPic(0) == 0 && outstanding() == 0);

    if (failures) {
        fprintf(stderr, "frm_used_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("frm_used_test: PASS");
    return 0;
}
