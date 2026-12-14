/*
 * #1442: a T33 JPEG channel on an IVDC frame is coded without the group keeping the frame (vendor libimp 2.0.2.1
 * input thread 0xedba8: frame type 3 at 0xde854 -> IVDC source + sem_post of the JPEG thread 0xdfadc..0xdfafc ->
 * next channel 0xde02c); H.264 / H.265 and memory frames keep the group's frame.  With the group held by the JPEG
 * picture the H.264 channel of the same group lost every frame until the JPEG engine got its IVDC frame (box: ch0
 * 4-5 fps of 25, 8/10 snapshots "No frame").
 */
#include <stdio.h>

#include "t32/openimp_t32_ivdc.h"

static int fails;

static void expect(int got, int want, const char *what)
{
    if (got != want) {
        fprintf(stderr, "jpeg_detach1442: %s: got %d, want %d\n", what, got, want);
        fails++;
    }
}

int main(void)
{
    expect(OpenIMP_T33_JpegDetached(0, OI_T32_IVDC_SRC_Y), 1, "JPEG on an IVDC frame");
    expect(OpenIMP_T33_JpegDetached(1, OI_T32_IVDC_SRC_Y), 0, "H.264 / H.265 on an IVDC frame");
    expect(OpenIMP_T33_JpegDetached(0, 0x05a00000u), 0, "JPEG on a memory frame");
    expect(OpenIMP_T33_JpegDetached(0, OI_T32_IVDC_SRC_C), 0, "JPEG on the IVDC UV address");
    expect(OpenIMP_T33_JpegDetached(1, 0x05a00000u), 0, "H.264 on a memory frame");
    if (fails)
        return 1;
    printf("jpeg_detach1442: ok\n");
    return 0;
}
