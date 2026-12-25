/*
 * #2281 (E1a-02): settings made between CreateChn and the first picture.
 *
 * Builds the real src/t40/codec-t40.c for the host (PLATFORM_T40, T41 or
 * T31). The lazy AVPU init at the first picture resets the session context;
 * ROI windows, the ROI map and (T40) the SEI attribute set before it must
 * survive that reset, as the QP window and uMaxPictureSize already did.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/codec-t40.c"

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    AL_CodecEncode *enc = calloc(1, sizeof(*enc));
    IMPEncoderRoiAttr roi;
    int8_t *map_before;

    if (!enc)
        return 2;
    enc->avpu.enc_w = 640;
    enc->avpu.enc_h = 360;
    enc->avpu.qp = 30;
    memset(&roi, 0, sizeof(roi));
    roi.st_roi[0].enable = 1;
    roi.st_roi[0].mode = IMP_ROI_QPMODE_DELTA;
    roi.st_roi[0].qp = -6;
    roi.st_roi[0].rect.x = 16;
    roi.st_roi[0].rect.y = 32;
    roi.st_roi[0].rect.w = 64;
    roi.st_roi[0].rect.h = 48;
    CHECK(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
#if defined(PLATFORM_T41) || defined(AVPU_T40_NATIVE)
    {
        uint32_t mb = 40u * 23u, i;
        uint8_t *m = calloc(mb, 1);
        CodecMapRoiAttr ma = { m, (int)mb, 0, 0, 0 };

        for (i = 0; i < mb; i++)
            m[i] = (uint8_t)((((uint8_t)-4) << 2) | 2u); /* relative -4 */
        CHECK(AL_Codec_Encode_SetMapRoi(enc, &ma) == 0);
        free(m);
    }
#endif
#if defined(AVPU_T40_NATIVE)
    {
        uint8_t uuid[OPENIMP_T40_SEI_UUID] = { 1, 2, 3, 4 };
        uint8_t data[4] = { 9, 8, 7, 6 };

        CHECK(AL_Codec_Encode_SetSei(enc, 1, uuid, data, sizeof(data)) == 0);
    }
#endif
    map_before = enc->avpu.roi_map;
    enc->avpu.fd = 77;              /* session state: must be reset */
    enc->avpu.frames_encoded = 99;

    avpu_reset_session_context(&enc->avpu);

    CHECK(enc->avpu.fd == 0);
    CHECK(enc->avpu.frames_encoded == 0);
    CHECK(enc->avpu.roi_pending == 1);
    CHECK(enc->avpu.roi_win[0].enable == 1u);
    CHECK(enc->avpu.roi_win[0].qp == -6);
    CHECK(enc->avpu.roi_win[0].x == 16 && enc->avpu.roi_win[0].w == 64);
#if defined(PLATFORM_T31) || defined(AVPU_T40_NATIVE)
    CHECK(enc->avpu.roi_base_qp == 30u);
#endif
#if defined(PLATFORM_T41) || defined(AVPU_T40_NATIVE)
    CHECK(map_before != NULL);
    CHECK(enc->avpu.roi_map == map_before); /* not lost (leak) */
    CHECK(enc->avpu.roi_map_n == 40u * 23u);
    CHECK(enc->avpu.roi_map && enc->avpu.roi_map[0] == -4);
#else
    (void)map_before;
#endif
#if defined(AVPU_T40_NATIVE)
    CHECK(enc->avpu.sei.mode == 1 && enc->avpu.sei.size == 4);
    CHECK(enc->avpu.sei.uuid[3] == 4 && enc->avpu.sei.data[0] == 9);
#endif
    /* the locks are free again */
#if defined(PLATFORM_T31) || defined(PLATFORM_T41) || defined(AVPU_T40_NATIVE)
    CHECK(pthread_mutex_trylock(&avpu_roi_lock) == 0);
    pthread_mutex_unlock(&avpu_roi_lock);
#endif
    free(enc->avpu.roi_map);
    free(enc);
    if (fails) {
        fprintf(stderr, "enc-settings: %d failure(s)\n", fails);
        return 1;
    }
    printf("enc-settings: OK\n");
    return 0;
}
