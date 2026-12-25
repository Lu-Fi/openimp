/* OSD types in the layout of the Ingenic T23 SDK 1.3.0 headers, which T23
 * streamers are compiled against.  They differ from T31 1.1.6 (region type
 * numbering, a 428-byte region attribute with line, ISP-draw, font and mosaic
 * members, a 16-byte attribute data union) and from OpenIMP's generic
 * include/imp/imp_osd.h, so the T23 OSD implementation uses these instead.
 * Sizes and offsets were checked against the vendor headers with the T23
 * toolchain. */
#ifndef OPENIMP_T23_OSD_ABI_H
#define OPENIMP_T23_OSD_ABI_H

#include <stdint.h>

typedef int IMPRgnHandle;

/* vendor IMP_ERR_OSD_* (imp_osd.h) */
#define T23_OSD_ERR_CHNID      ((int)0x80020001)
#define T23_OSD_ERR_PARAM      ((int)0x80020002)
#define T23_OSD_ERR_EXIST      ((int)0x80020004)
#define T23_OSD_ERR_UNEXIST    ((int)0x80020008)
#define T23_OSD_ERR_NULL_PTR   ((int)0x80020010)
#define T23_OSD_ERR_NOT_CONFIG ((int)0x80020020)
#define T23_OSD_ERR_NOT_SUPPORT ((int)0x80020040)
#define T23_OSD_ERR_PERM       ((int)0x80020080)
#define T23_OSD_ERR_NOMEM      ((int)0x80020100)
#define T23_OSD_ERR_SYS_NOTREADY ((int)0x80022000)
#define T23_OSD_ERR_RESOURCE   ((int)0x80028000)

typedef enum {
    OSD_REG_INV = 0,
    OSD_REG_HORIZONTAL_LINE = 1,
    OSD_REG_VERTICAL_LINE = 2,
    OSD_REG_RECT = 3,
    OSD_REG_FOUR_CORNER_RECT = 4,
    OSD_REG_BITMAP = 5,
    OSD_REG_COVER = 6,
    OSD_REG_PIC = 7,
    OSD_REG_PIC_RMEM = 8,
    OSD_REG_SLASH = 9,
    OSD_REG_ISP_PIC = 10,
    OSD_REG_ISP_LINE_RECT = 11,
    OSD_REG_ISP_COVER = 12,
    OSD_REG_MOSAIC = 13,
} IMPOsdRgnType;

/* vendor IMPPixelFormat values used by the OSD path */
enum {
    T23_OSD_PIX_MONOWHITE = 8,
    T23_OSD_PIX_NV12 = 10,
    T23_OSD_PIX_NV21 = 11,
    T23_OSD_PIX_ARGB = 14,
    T23_OSD_PIX_RGBA = 15,
    T23_OSD_PIX_ABGR = 16,
    T23_OSD_PIX_BGRA = 17,
    T23_OSD_PIX_RGB555LE = 21,
    T23_OSD_PIX_BGR555LE = 25,
    T23_OSD_PIX_2BIT = 43,          /* T32 2.x PIX_FMT_2BIT (IPU 2-bit OSD) */
};

typedef struct {
    int x;
    int y;
} T23OSDPoint;

/* inclusive corners */
typedef struct {
    T23OSDPoint p0;
    T23OSDPoint p1;
} T23OSDRect;

typedef struct {
    T23OSDPoint p0;
} T23OSDLine;

typedef union {
    void *bitmapData;
    struct {
        uint32_t color;             /* 0xAARRGGBB */
        uint32_t linewidth;
        uint32_t linelength;
        uint32_t rectlinelength;
    } lineRectData;
    struct {
        uint32_t color;             /* 0xAARRGGBB */
    } coverData;
    struct {
        void *pData;
    } picData;
} IMPOSDRgnAttrData;

/* ISP block attributes (imp_isp.h), opaque here: they are handed to the ISP
 * tuning layer unchanged.  The OSD picture block is read for its address.
 * T32 2.x: IMPISPDrawBlockAttr is 36 bytes (vendor 2.0.0 imp_isp.h, measured
 * with the T32 toolchain), 4 more than T23/T41. */
typedef struct {
#if defined(PLATFORM_T32)
    uint32_t words[9];
#else
    uint32_t words[8];
#endif
} T23ISPDrawBlockAttr;

typedef struct {
    uint8_t pinum;
    uint8_t osd_enable;
    uint16_t osd_left;
    uint16_t osd_top;
    uint16_t osd_width;
    uint16_t osd_height;
    char *osd_image;
    uint16_t osd_stride;
} T23ISPOSDBlockAttr;

typedef struct {
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
    uint32_t words[6];              /* T41 1.2.0, T32 2.x: a leading chx byte */
#else
    uint32_t words[5];
#endif
} T23ISPMaskBlockAttr;

typedef struct {
    int osd_type;                   /* IMPISPPICTYPE */
    int osd_argb_type;              /* IMPISPARGBType */
    int osd_pixel_alpha_disable;    /* IMPISPTuningOpsMode */
} T23ISPOSDAttr;

#if defined(PLATFORM_T40)
/* T40 1.3.1: the ISP draw block holds draw, picture and a 288-byte
 * IMPISPMASKAttr (3 x 4 mask blocks): 1592 bytes.  ISP regions are not
 * drawn on T40, so the block stays opaque. */
typedef struct {
    uint8_t raw[1592];
} IMPOSDIspDraw;
#else
typedef struct {
    T23ISPDrawBlockAttr stDrawAttr;
    T23ISPOSDBlockAttr stpicAttr;
    T23ISPMaskBlockAttr stCoverAttr;
} IMPOSDIspDraw;
#endif

typedef struct {
    unsigned int fontWidth;
    unsigned int fontHeight;
} IMPOSDFontSizeAttrData;

typedef struct {
    unsigned int invertColorSwitch;
    unsigned int luminance;
    unsigned int length;
    IMPOSDFontSizeAttrData data;
    unsigned int istimestamp;
#if defined(PLATFORM_T32)
    unsigned int colType[20];       /* T32 2.x: 20 characters (104 bytes) */
#else
    unsigned int colType[64];
#endif
} IMPOSDFontAttrData;

typedef struct {
    int x;
    int y;
    int mosaic_width;
    int mosaic_height;
    int frame_width;
    int frame_height;
    int mosaic_min_size;
} IMPOSDMosaicAttr;

#if defined(PLATFORM_T32)
/* T32 2.x IMPOSD2BitAttr: the two colours of a PIX_FMT_2BIT picture and the
 * mask word, handed to the IPU (jz_ipu_v13 osd_chN_2bit_*) */
typedef struct {
    uint32_t twobit_mask;
    uint32_t twobit_bit0_fmt;       /* 0xAARRGGBB for pixel value 1 (bit0) */
    uint32_t twobit_bit1_fmt;       /* 0xAARRGGBB for pixel value 2 (bit1) */
} IMPOSD2BitAttr;
#endif

typedef struct {
    IMPOsdRgnType type;
    T23OSDRect rect;
    T23OSDLine line;
    int fmt;                        /* vendor IMPPixelFormat value */
    IMPOSDRgnAttrData data;
    IMPOSDIspDraw osdispdraw;
    IMPOSDFontAttrData fontData;
    IMPOSDMosaicAttr mosaicAttr;
#if defined(PLATFORM_T32)
    IMPOSD2BitAttr bitAttr;
#endif
} IMPOSDRgnAttr;

typedef struct {
    uint64_t ts;
    uint64_t minus;
    uint64_t plus;
} IMPOSDRgnTimestamp;

typedef struct {
    int show;
    T23OSDPoint offPos;
    float scalex;
    float scaley;
    int gAlphaEn;
    int fgAlhpa;
    int bgAlhpa;
    int layer;
} IMPOSDGrpRgnAttr;

typedef struct {
    int status;
} IMPOSDRgnCreateStat;

typedef struct {
    int status;
} IMPOSDRgnRegisterStat;

/* isp_osd.h / imp_isp.h ISP OSD region API */
typedef enum {
    ISP_OSD_REG_INV = 0,
    ISP_OSD_REG_PIC = 1,
} IMPISPOSDType;

typedef struct {
    int chx;
    int sensornum;
    T23ISPOSDAttr chnOSDAttr;
    T23ISPOSDBlockAttr pic;
} IMPISPOSDSingleAttr;

typedef struct {
    IMPISPOSDType type;
    union {
        IMPISPOSDSingleAttr stsinglepicAttr;
    };
} IMPIspOsdAttrAsm;

_Static_assert(sizeof(IMPOSDRgnAttrData) == 16, "T23 IMPOSDRgnAttrData");
#if defined(PLATFORM_T40)
_Static_assert(sizeof(IMPOSDIspDraw) == 1592, "T40 IMPOSDIspDraw");
#elif defined(PLATFORM_T41)
/* T41 1.2.0 imp_osd.h (measured with the T41 toolchain): the same layout
 * with a 24-byte IMPISPMaskBlockAttr, so the ISP draw block is 4 bytes
 * longer and fontData/mosaicAttr move by 4. */
_Static_assert(sizeof(IMPOSDIspDraw) == 76, "T41 IMPOSDIspDraw");
#elif defined(PLATFORM_T32)
/* T32 2.x (vendor 2.0.0 imp_osd.h / imp_isp.h, measured with the T32
 * toolchain): draw block 36, picture block at 36, mask block (24) at 56 */
_Static_assert(sizeof(IMPOSDIspDraw) == 80, "T32 IMPOSDIspDraw");
_Static_assert(__builtin_offsetof(IMPOSDIspDraw, stpicAttr) == 36, "T32 IMPOSDIspDraw pic");
_Static_assert(__builtin_offsetof(IMPOSDIspDraw, stCoverAttr) == 56, "T32 IMPOSDIspDraw mask");
#else
_Static_assert(sizeof(IMPOSDIspDraw) == 72, "T23 IMPOSDIspDraw");
#endif
#if defined(PLATFORM_T32)
_Static_assert(sizeof(IMPOSDFontAttrData) == 104, "T32 IMPOSDFontAttrData");
#else
_Static_assert(sizeof(IMPOSDFontAttrData) == 280, "T23 IMPOSDFontAttrData");
#endif
_Static_assert(sizeof(IMPOSDMosaicAttr) == 28, "T23 IMPOSDMosaicAttr");
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, fmt) == 28, "T23 OSD fmt");
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, data) == 32, "T23 OSD data");
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, osdispdraw) == 48,
               "T23 OSD osdispdraw");
#if defined(PLATFORM_T40)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, fontData) == 1640,
               "T40 OSD fontData");
#elif defined(PLATFORM_T41)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, fontData) == 124,
               "T41 OSD fontData");
#elif defined(PLATFORM_T32)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, fontData) == 128,
               "T32 OSD fontData");
#else
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, fontData) == 120,
               "T23 OSD fontData");
#endif
#if defined(PLATFORM_T40)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, mosaicAttr) == 1920,
               "T40 OSD mosaicAttr");
#elif defined(PLATFORM_T41)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, mosaicAttr) == 404,
               "T41 OSD mosaicAttr");
#elif defined(PLATFORM_T32)
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, mosaicAttr) == 232,
               "T32 OSD mosaicAttr");
#else
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, mosaicAttr) == 400,
               "T23 OSD mosaicAttr");
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/*
 * Caller ("served") layout of IMPOSDRgnAttr on T40/T41 (#2315).
 *
 * The internal type above is the long layout (colType[64], 280-byte
 * IMPOSDFontAttrData).  Vendor headers and libraries also use a short one
 * with colType[20] (104-byte IMPOSDFontAttrData); both are identical up to
 * fontData.colType[19], and mosaicAttr follows the font data in both, so in
 * the short layout it sits 176 bytes earlier.  Vendor copy sizes
 * (memcpy length in IMP_OSD_CreateRgn / SetRgnAttr / GetRgnAttr, uclibc
 * libimp.so of the thingino ingenic-lib set):
 *
 *   T40 libimp 1.2.0                      1772 (short)
 *   T40 libimp 1.3.1                      1948 (long), e.g. GetRgnAttr
 *                                         0xbc540 li a2,1948
 *   T40 headers 1.2.0/zh, 1.3.1/en        1772 (short)
 *   T41 libimp 1.1.1                       256 (short), GetRgnAttr 0xc8584
 *   T41 libimp 1.2.0, 1.2.5, 1.2.6         432 (long), 1.2.6 GetRgnAttr
 *                                         0xb43e0 li a2,432
 *   T41 headers 1.2.0/en, 1.2.5/en         256 (short)
 *   T41 headers 1.2.0/zh, 1.2.6            432 (long)
 *
 * IMP_OSD_GetRgnAttr writes into an object of the caller whose size the
 * library cannot see, so one layout has to be chosen per build and served in
 * full in both directions (T23_OSD_RGN_ATTR_SHORT: 1 = short, 0 = long):
 *
 *   T40: short (1772), always.  Every T40 consumer is built against the
 *        1.3.1/en header; the vendor 1.3.1 library copying 1948 bytes into it
 *        is the overrun of IMP_OSD_GetRgnAttr with the 1.3.x libraries.
 *   T41: OPENIMP_T41_OSD_RGN_ATTR=256 (default, short: callers built against
 *        the 1.2.0/en or 1.2.5/en header, which also hand IMP_OSD_GetRgnAttr
 *        a 256-byte object) or =432 (long, the 1.2.0/zh and 1.2.6 headers and
 *        the vendor 1.2.x libraries).  A 432 caller on a 256 build keeps
 *        colType[0..19]; its colType[20..26] are read/written as mosaicAttr.
 *
 * Short layout: the first T23_OSD_RGN_ATTR_SHORT_MOSAIC bytes are copied as
 * they are, mosaicAttr is moved between its short and long offset, the
 * internal colType[20..63] are zero.  IMP_OSD_GetRegionLuma writes at most
 * T23_OSD_RGN_ATTR_COLTYPES entries.
 */
#define T23_OSD_RGN_ATTR_SHORT_COLTYPES 20u
#define T23_OSD_RGN_ATTR_SHORT_MOSAIC                                          \
    (__builtin_offsetof(IMPOSDRgnAttr, fontData) +                             \
     __builtin_offsetof(IMPOSDFontAttrData, colType) +                         \
     T23_OSD_RGN_ATTR_SHORT_COLTYPES * sizeof(unsigned int))
#define T23_OSD_RGN_ATTR_SHORT_SIZE                                            \
    (T23_OSD_RGN_ATTR_SHORT_MOSAIC + sizeof(IMPOSDMosaicAttr))
#if defined(PLATFORM_T40)
#define T23_OSD_RGN_ATTR_SHORT 1
_Static_assert(T23_OSD_RGN_ATTR_SHORT_MOSAIC == 1744, "T40 short mosaicAttr");
_Static_assert(T23_OSD_RGN_ATTR_SHORT_SIZE == 1772, "T40 short IMPOSDRgnAttr");
_Static_assert(sizeof(IMPOSDRgnAttr) == 1948, "T40 IMPOSDRgnAttr");
#else
#ifndef OPENIMP_T41_OSD_RGN_ATTR
#define OPENIMP_T41_OSD_RGN_ATTR 256
#endif
#if OPENIMP_T41_OSD_RGN_ATTR == 256
#define T23_OSD_RGN_ATTR_SHORT 1
#elif OPENIMP_T41_OSD_RGN_ATTR == 432
#define T23_OSD_RGN_ATTR_SHORT 0
#else
#error "OPENIMP_T41_OSD_RGN_ATTR must be 256 or 432"
#endif
_Static_assert(T23_OSD_RGN_ATTR_SHORT_MOSAIC == 228, "T41 short mosaicAttr");
_Static_assert(T23_OSD_RGN_ATTR_SHORT_SIZE == 256, "T41 short IMPOSDRgnAttr");
_Static_assert(sizeof(IMPOSDRgnAttr) == 432, "T41 IMPOSDRgnAttr");
#endif
#if T23_OSD_RGN_ATTR_SHORT
#define T23_OSD_RGN_ATTR_COLTYPES T23_OSD_RGN_ATTR_SHORT_COLTYPES
#define T23_OSD_RGN_ATTR_SERVED_SIZE T23_OSD_RGN_ATTR_SHORT_SIZE
#else
#define T23_OSD_RGN_ATTR_COLTYPES 64u
#define T23_OSD_RGN_ATTR_SERVED_SIZE sizeof(IMPOSDRgnAttr)
#endif
#elif defined(PLATFORM_T32)
/* T32 2.x: one layout (vendor 2.0.0 header = libimp 2.2.0, which copies 272
 * bytes in IMP_OSD_CreateRgn / GetRgnAttr), so plain struct copies */
_Static_assert(__builtin_offsetof(IMPOSDRgnAttr, bitAttr) == 260, "T32 OSD bitAttr");
_Static_assert(sizeof(IMPOSDRgnAttr) == 272, "T32 IMPOSDRgnAttr");
#else
_Static_assert(sizeof(IMPOSDRgnAttr) == 428, "T23 IMPOSDRgnAttr");
#endif
_Static_assert(sizeof(IMPOSDGrpRgnAttr) == 36, "T23 IMPOSDGrpRgnAttr");
_Static_assert(sizeof(T23ISPOSDBlockAttr) == 20, "T23 IMPISPOSDBlockAttr");
_Static_assert(sizeof(IMPISPOSDSingleAttr) == 40, "T23 IMPISPOSDSingleAttr");
_Static_assert(sizeof(IMPIspOsdAttrAsm) == 44, "T23 IMPIspOsdAttrAsm");

#endif
