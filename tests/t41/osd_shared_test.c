/*
 * osd_shared_test - #2543: two video channels on one FrameSource channel get
 * the same frame; every OSD group draws it once, all before the first channel
 * encodes.  The real encoder with the stub codec of yuv_encode_test.c; the
 * once-per-frame rule itself (OpenIMP_P1_FrameOverlay) is in frame_share_test.c.
 */
#define main yuv_encode_main
#include "yuv_encode_test.c"
#undef main

static FakeFrame shared;
static char trace[256];                 /* digits: group drawn, E: encoded */

static void note(char c)
{
    size_t n = strlen(trace);

    if (n + 1 < sizeof(trace))
        trace[n] = c;
}

int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, uint32_t wait_ms)
{
    (void)enc; (void)wait_ms;
    if (channel != 0)
        return -1;
    shared.width = 640;
    shared.height = 360;
    shared.pixel_format = 0x3231564e;
    shared.size = sizeof(fs_pixels[0]);
    shared.virtual_address = (uint32_t)(uintptr_t)fs_pixels[0];
    *frame = &shared;
    return 0;
}

static int capture = 1, drawn;
int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame))
{
    CHECK(channel == 0 && frame == &shared, "overlay of source %d", channel);
    if (!capture)
        return 0;
    if (!drawn++)
        draw(channel, frame);
    return 1;
}

static void osd(int group, void *frame)
{
    CHECK(frame == &shared, "group %d draws another frame", group);
    note((char)('0' + group));
}

static void encode(void *frame)
{
    CHECK(frame == &shared, "another frame encoded");
    note('E');
}

static void frame_of(const char *what, const char *want)
{
    int c;

    memset(trace, 0, sizeof(trace));
    drawn = 0;
    shared.timestamp += 40000;
    for (c = 0; c < 2; c++) {
        p2_channels[c].next_frame_due_us = 0;
        if (IMP_Encoder_PollingStream(c, 200) == 0) {
            IMPEncoderStream st;

            CHECK(IMP_Encoder_GetStream(c, &st, 1) == 0, "get stream %d", c);
            CHECK(IMP_Encoder_ReleaseStream(c, &st) == 0, "release stream %d", c);
        }
    }
    CHECK(strcmp(trace, want) == 0, "%s: %s, want %s", what, trace, want);
}

int main(void)
{
    IMPEncoderCHNAttr attr;
    int c;

    setenv("OPENIMP_T4X_PUSH", "0", 1);          /* the test polls the channels itself */
    IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                IMP_ENC_RC_MODE_CBR, 640, 360, 25, 1, 50,
                                2, -1, 1000);
    for (c = 0; c < 2; c++) {
        CHECK(IMP_Encoder_CreateGroup(c) == 0, "create group");
        CHECK(IMP_Encoder_CreateChn(c, &attr) == 0, "create channel");
        CHECK(IMP_Encoder_RegisterChn(c, c) == 0, "register");
        CHECK(IMP_Encoder_StartRecvPic(c) == 0, "start");
        p2_channels[c].source_channel = 0;
        p2_channels[c].osd_group = 1;
    }
    on_osd = osd;
    on_encode = encode;
    frame_of("one group", "1EE");
    p2_channels[0].osd_group = 0;
    frame_of("two groups", "01EE");
    p2_channels[0].osd_group = -1;
    frame_of("first channel without a group", "1EE");
    p2_channels[1].source_channel = 1;
    p2_channels[0].osd_group = 0;
    frame_of("second channel on another source", "0E");
    p2_channels[1].source_channel = 0;
    capture = 0;                        /* fallback, injected: not shared */
    frame_of("own frames", "0E1E");
    if (failures) {
        fprintf(stderr, "osd shared: %d failures\n", failures);
        return 1;
    }
    printf("osd shared: OK\n");
    return 0;
}
