/* #2315 IMPOSDRgnAttr caller layout on T40/T41 (src/t23/openimp_t23_osd.c
 * rgn_attr_copy / rgn_attr_export, layout rule in
 * src/t23/openimp_t23_osd_abi.h).
 *
 * A caller object of the served size (T40 1772 short; T41 256 short or 432
 * long, OPENIMP_T41_OSD_RGN_ATTR) is filled with a byte pattern, followed by
 * guard bytes.  IMP_OSD_CreateRgn + IMP_OSD_GetRgnAttr and
 * IMP_OSD_SetRgnAttr + IMP_OSD_GetRgnAttr must give back every served byte
 * (including mosaicAttr at the served offset) and never touch the guard.
 * The internal state must hold mosaicAttr at the internal offset (what the
 * mosaic drawer reads) and zero colType entries the served layout lacks.
 * Built on the host (the module is #included for the internal view) for T40, T41/256 and T41/432 (offsets from offsetof, so
 * the 64-bit host layout is self-consistent). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* the module itself, for its static region table (internal state) */
#include "t23/openimp_t23_osd.c"

#define GUARD 64u
#define SERVED ((size_t)T23_OSD_RGN_ATTR_SERVED_SIZE)

static unsigned char buf[sizeof(IMPOSDRgnAttr) + GUARD];

static void fill(unsigned seed)
{
    size_t i;

    for (i = 0; i < SERVED; i++)
        buf[i] = (unsigned char)(i * 7u + seed);
    memset(buf + SERVED, 0xA5, sizeof(buf) - SERVED);
    /* a region type whose data the library does not dereference */
    ((IMPOSDRgnAttr *)(void *)buf)->type = OSD_REG_MOSAIC;
}

static void check_served_mosaic(const IMPOSDRgnAttr *in)
{
    IMPOSDMosaicAttr m;
#if T23_OSD_RGN_ATTR_SHORT
    memcpy(&m, (const char *)in + T23_OSD_RGN_ATTR_SHORT_MOSAIC, sizeof(m));
#else
    m = in->mosaicAttr;
#endif
    /* pattern value of the first mosaic byte, as the caller sees it */
    assert(m.x != 0);
}

/* internal state after Create/Set from the caller object in buf */
static void check_internal(IMPRgnHandle h, const unsigned char *in)
{
    const IMPOSDRgnAttr *ia = &osd_regions[h]->cur->attr;
#if T23_OSD_RGN_ATTR_SHORT
    unsigned i;

    assert(memcmp(ia, in, T23_OSD_RGN_ATTR_SHORT_MOSAIC) == 0);
    assert(memcmp(&ia->mosaicAttr, in + T23_OSD_RGN_ATTR_SHORT_MOSAIC,
                  sizeof(ia->mosaicAttr)) == 0);
    for (i = T23_OSD_RGN_ATTR_SHORT_COLTYPES; i < 64u; i++)
        assert(ia->fontData.colType[i] == 0);
#else
    assert(memcmp(ia, in, sizeof(*ia)) == 0);
#endif
}

static void roundtrip(IMPRgnHandle h, unsigned seed, int create)
{
    unsigned char want[sizeof(buf)];
    size_t i;

    fill(seed);
    check_served_mosaic((const IMPOSDRgnAttr *)(void *)buf);
    memcpy(want, buf, sizeof(buf));
    if (create)
        assert(h >= 0);
    else
        assert(IMP_OSD_SetRgnAttr(h, (IMPOSDRgnAttr *)(void *)buf) == 0);
    check_internal(h, want);
    /* Get into a scrambled object: every served byte must be written */
    memset(buf, 0x3C, SERVED);
    memset(buf + SERVED, 0xA5, sizeof(buf) - SERVED);
    assert(IMP_OSD_GetRgnAttr(h, (IMPOSDRgnAttr *)(void *)buf) == 0);
    for (i = 0; i < sizeof(buf); i++) {
        if (buf[i] != want[i]) {
            fprintf(stderr, "byte %zu: got 0x%02x want 0x%02x (served %zu)\n",
                    i, buf[i], want[i], SERVED);
            assert(0);
        }
    }
}

int main(void)
{
    IMPRgnHandle h;
    IMPOSDRgnAttr ref;

    fill(3);
    memcpy(&ref, buf, SERVED);
    h = IMP_OSD_CreateRgn((IMPOSDRgnAttr *)(void *)buf);
    assert(h >= 0);
    check_internal(h, (const unsigned char *)&ref);
    /* Create consumed the same pattern: Get must return it */
    memcpy(buf, &ref, SERVED);
    {
        unsigned char want[sizeof(buf)];
        size_t i;

        memcpy(want, buf, SERVED);
        memset(want + SERVED, 0xA5, sizeof(buf) - SERVED);
        memset(buf, 0x3C, SERVED);
        memset(buf + SERVED, 0xA5, sizeof(buf) - SERVED);
        assert(IMP_OSD_GetRgnAttr(h, (IMPOSDRgnAttr *)(void *)buf) == 0);
        for (i = 0; i < sizeof(buf); i++)
            assert(buf[i] == want[i]);
    }
    roundtrip(h, 11, 0);
    roundtrip(h, 0x5b, 0);

#if T23_OSD_RGN_ATTR_SHORT
    /* a known mosaic at the served offset reaches the internal one (what
     * the mosaic drawer reads) and comes back at the served offset */
    {
        IMPOSDMosaicAttr m = { 10, 20, 30, 40, 50, 60, 70 }, got;

        memset(buf, 0, sizeof(buf));
        ((IMPOSDRgnAttr *)(void *)buf)->type = OSD_REG_MOSAIC;
        memcpy(buf + T23_OSD_RGN_ATTR_SHORT_MOSAIC, &m, sizeof(m));
        assert(IMP_OSD_SetRgnAttr(h, (IMPOSDRgnAttr *)(void *)buf) == 0);
        assert(memcmp(&osd_regions[h]->cur->attr.mosaicAttr, &m, sizeof(m)) == 0);
        memset(buf, 0, sizeof(buf));
        assert(IMP_OSD_GetRgnAttr(h, (IMPOSDRgnAttr *)(void *)buf) == 0);
        memcpy(&got, buf + T23_OSD_RGN_ATTR_SHORT_MOSAIC, sizeof(got));
        assert(memcmp(&got, &m, sizeof(m)) == 0);
        assert(((IMPOSDRgnAttr *)(void *)buf)->type == OSD_REG_MOSAIC);
    }
#endif
    IMP_OSD_DestroyRgn(h);
    printf("osd_rgnattr_test: OK (served %zu of %zu bytes, %s layout)\n",
           SERVED, sizeof(IMPOSDRgnAttr),
           T23_OSD_RGN_ATTR_SHORT ? "short" : "long");
    return 0;
}
