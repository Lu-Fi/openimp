/* #1221: T41 IVDC direct mode helpers against the vendor libimp T41 1.2.5
 * values (IMP_Encoder_CreateChn 0x6174 register 0xc0, FrameSource
 * EnableChn 0x9318 ring size, ivdc_write_runfifo 0x25f4, Com_Encoder
 * source UV, VBMCreatePool frame record). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t40/openimp_t41_ivdc.h"

static int fails;

#define EQ(a, b) do { unsigned long _a = (unsigned long)(a), _b = (unsigned long)(b); \
    if (_a != _b) { printf("FAIL %s:%d %s = 0x%lx, want 0x%lx\n", __FILE__, __LINE__, #a, _a, _b); fails++; } } while (0)

#define AVC  ((0u << 24) | 100u)
#define HEVC ((1u << 24) | 1u)
#define JPEG (4u << 24)

int main(void)
{
    uint8_t rec[0x30];
    uint32_t v;

    /* 0xc0: flag<<15 | flag<<7 | pad | pad/2 << 8 */
    EQ(OpenIMP_T41_IvdcThresholdWord(AVC, 1440), 0);
    EQ(OpenIMP_T41_IvdcThresholdWord(AVC, 1080), 0x8488);
    EQ(OpenIMP_T41_IvdcThresholdWord(JPEG, 1080), 0x8488);
    EQ(OpenIMP_T41_IvdcThresholdWord(HEVC, 1080), 0x8488);
    EQ(OpenIMP_T41_IvdcThresholdWord(HEVC, 1440), 0);
    EQ(OpenIMP_T41_IvdcThresholdWord(HEVC, 720), 0x8890);
    EQ(OpenIMP_T41_IvdcThresholdWord(AVC, 720), 0);
    EQ(OpenIMP_T41_IvdcThresholdWord(2u << 24, 1080), 0);

    /* ring: align256(width) * lines * 3 / 2, w * h * 3 / 8 without lines */
    EQ(OpenIMP_T41_IvdcRingSize(2560, 1440, 0), 1382400);
    EQ(OpenIMP_T41_IvdcRingSize(2560, 1440, 360), 1382400);
    EQ(OpenIMP_T41_IvdcRingSize(1920, 1080, 0), 829440);
    EQ(OpenIMP_T41_IvdcRingSize(1920, 1080, 540), 1658880);

    EQ(OpenIMP_T41_IvdcRunFifoWord(0), 0);
    EQ(OpenIMP_T41_IvdcRunFifoWord(1), 0x1000000);
    EQ(OpenIMP_T41_IvdcRunFifoWord(31), 0x1f000000);
    EQ(OpenIMP_T41_IvdcRunFifoWord(33), 0x1000000);
    /* #1257: the first job queues entry 2 like the vendor (0 never completed on the T41) */
    EQ(T41_IVDC_RUNFIFO_FIRST, 2);
    EQ(OpenIMP_T41_IvdcSourcePitch(0x80000000u, 1920), 0x1000);
    EQ(OpenIMP_T41_IvdcSourcePitch(0x06000000u, 1920), 1920);
    EQ(OpenIMP_T41_IvdcSourcePitch(0x06000000u, 0), 0);
    EQ(OpenIMP_T41_IvdcRunFifoWord(T41_IVDC_RUNFIFO_FIRST), 0x2000000);

    EQ(OpenIMP_T41_IvdcSourceUv(T41_IVDC_SRC_Y, 0x1234), 0x81000000);
    EQ(OpenIMP_T41_IvdcSourceUv(0x05000000, 0x05200000), 0x05200000);

    /* frame record: phys 0, virt 0, +0x20 the IVDC source */
    memset(rec, 0, sizeof(rec));
    v = T41_IVDC_SRC_Y;
    memcpy(rec + 0x20, &v, 4);
    EQ(OpenIMP_T41_IvdcFrame(rec), 1);
    v = 0x05000000;
    memcpy(rec + 0x18, &v, 4);
    EQ(OpenIMP_T41_IvdcFrame(rec), 0);
    memset(rec, 0, sizeof(rec));
    EQ(OpenIMP_T41_IvdcFrame(rec), 0);
    EQ(OpenIMP_T41_IvdcFrame(NULL), 0);

    printf("t41-ivdc-test: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails ? 1 : 0;
}
