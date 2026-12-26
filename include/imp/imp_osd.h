/**
 * IMP OSD (On-Screen Display) Module
 * 
 * On-screen display region management
 */

#ifndef __IMP_OSD_H__
#define __IMP_OSD_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "imp_common.h"

/*
 * Region types in the layout of the vendor imp_osd.h of each SoC, which is
 * the layout the library reads and writes (src/t31/openimp_t31_osd_abi.h,
 * src/t23/openimp_t23_osd_abi.h).  sizeof(IMPOSDRgnAttr) on o32 (#2311):
 *   T10/T20/T21/T30/T31/C100  32
 *   T23                       428
 *   T32/T33                   272
 *   T40                       1772 (1.3.1 header, #2315)
 *   T41                       256 (1.2.0/1.2.5 en header) or 432 (1.2.6 and
 *                             1.2.0 zh header): the library is built for one
 *                             of them with OPENIMP_T41_OSD_RGN_ATTR (default
 *                             256, #2315); define the same value here
 * Checked by tests/abi.
 */
#define INVHANDLE (-1)

typedef struct {
    uint32_t color;             /* 0xAARRGGBB */
} coverData;

typedef struct {
    void *pData;
} picData;

typedef struct {
    uint64_t ts;
    uint64_t minus;             /* lower limit */
    uint64_t plus;              /* upper limit */
} IMPOSDRgnTimestamp;

#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
#include "imp_isp.h"

enum {
    IMP_OK_OSD_ALL                 = 0x0,
    IMP_ERR_OSD_CHNID              = (int)0x80020001,
    IMP_ERR_OSD_PARAM              = (int)0x80020002,
    IMP_ERR_OSD_EXIST              = (int)0x80020004,
    IMP_ERR_OSD_UNEXIST            = (int)0x80020008,
    IMP_ERR_OSD_NULL_PTR           = (int)0x80020010,
    IMP_ERR_OSD_NOT_CONFIG         = (int)0x80020020,
    IMP_ERR_OSD_NOT_SUPPORT        = (int)0x80020040,
    IMP_ERR_OSD_PERM               = (int)0x80020080,
    IMP_ERR_OSD_NOMEM              = (int)0x80020100,
    IMP_ERR_OSD_NOBUF              = (int)0x80020200,
    IMP_ERR_OSD_BUF_EMPTY          = (int)0x80020400,
    IMP_ERR_OSD_BUF_FULL           = (int)0x80020800,
    IMP_ERR_OSD_BUF_SIZE           = (int)0x80021000,
    IMP_ERR_OSD_SYS_NOTREADY       = (int)0x80022000,
    IMP_ERR_OSD_OVERTIME           = (int)0x80024000,
    IMP_ERR_OSD_RESOURCE_REQUEST   = (int)0x80028000,
};

typedef enum {
    OSD_IPU_BLACK = 0xff000000,
    OSD_IPU_WHITE = 0xffffffff,
    OSD_IPU_RED   = 0xffff0000,
    OSD_IPU_GREEN = 0xff00ff00,
    OSD_IPU_BLUE  = 0xff0000ff,
} IMPIpuColour;

typedef enum {
    OSD_REG_INV              = 0,
    OSD_REG_HORIZONTAL_LINE  = 1,
    OSD_REG_VERTICAL_LINE    = 2,
    OSD_REG_RECT             = 3,
    OSD_REG_FOUR_CORNER_RECT = 4,
    OSD_REG_BITMAP           = 5,
    OSD_REG_COVER            = 6,
    OSD_REG_PIC              = 7,   /* logo / time stamp */
    OSD_REG_PIC_RMEM         = 8,   /* the same from rmem */
    OSD_REG_SLASH            = 9,
    OSD_REG_ISP_PIC          = 10,
    OSD_REG_ISP_LINE_RECT    = 11,
    OSD_REG_ISP_COVER        = 12,
    OSD_REG_MOSAIC           = 13,
} IMPOsdRgnType;
typedef IMPOsdRgnType IMPOSDRgnType;    /* OpenIMP name */

typedef struct {
    uint32_t color;             /* 0xAARRGGBB */
    uint32_t linewidth;
    uint32_t linelength;
    uint32_t rectlinelength;    /* half border line length */
} lineRectData;

typedef union {
    void *bitmapData;
    lineRectData lineRectData;
    coverData coverData;
    picData picData;
} IMPOSDRgnAttrData;

/* characters of a time stamp region with their own colour inversion */
#if defined(PLATFORM_T41)
#ifndef OPENIMP_T41_OSD_RGN_ATTR
#define OPENIMP_T41_OSD_RGN_ATTR 256
#endif
#if OPENIMP_T41_OSD_RGN_ATTR == 256
#define IMP_OSD_FONT_COLTYPES 20
#elif OPENIMP_T41_OSD_RGN_ATTR == 432
#define IMP_OSD_FONT_COLTYPES 64
#else
#error "OPENIMP_T41_OSD_RGN_ATTR must be 256 or 432"
#endif
#elif defined(PLATFORM_T23)
#define IMP_OSD_FONT_COLTYPES 64
#else
#define IMP_OSD_FONT_COLTYPES 20
#endif

typedef struct {
    unsigned int fontWidth;
    unsigned int fontHeight;
} IMPOSDFontSizeAttrData;

typedef struct {
    unsigned int invertColorSwitch;     /* time stamp colour inversion */
    unsigned int luminance;             /* reference, default 190 */
    unsigned int length;
    IMPOSDFontSizeAttrData data;
    unsigned int istimestamp;
    unsigned int colType[IMP_OSD_FONT_COLTYPES];    /* per-character inversion mark */
} IMPOSDFontAttrData;

typedef struct {
#if defined(PLATFORM_T40)
    IMPISPDrawAttr stDrawAttr;          /* ISP lines and boxes */
    IMPISPOSDAttr stpicAttr;            /* ISP pictures */
    IMPISPMASKAttr stCoverAttr;         /* ISP covers */
#else
    IMPISPDrawBlockAttr stDrawAttr;     /* ISP lines and boxes */
    IMPISPOSDBlockAttr stpicAttr;       /* ISP picture */
    IMPISPMaskBlockAttr stCoverAttr;    /* ISP cover */
#endif
} IMPOSDIspDraw;

typedef struct mosaicPointAttr {
    int x;                      /* 2-aligned */
    int y;
    int mosaic_width;
    int mosaic_height;
    int frame_width;            /* channel resolution */
    int frame_height;
    int mosaic_min_size;
} IMPOSDMosaicAttr;

#if defined(PLATFORM_T32)
typedef struct twoBitAttr {
    uint32_t twobit_mask;
    uint32_t twobit_bit0_fmt;   /* 0xAARRGGBB for pixel value 1 */
    uint32_t twobit_bit1_fmt;   /* 0xAARRGGBB for pixel value 2 */
} IMPOSD2BitAttr;
#endif

typedef struct {
    IMPOsdRgnType type;
    IMPRect rect;               /* inclusive corners p0 / p1 */
    IMPLine line;
    IMPPixelFormat fmt;
    IMPOSDRgnAttrData data;
    IMPOSDIspDraw osdispdraw;
    IMPOSDFontAttrData fontData;
    IMPOSDMosaicAttr mosaicAttr;
#if defined(PLATFORM_T32)
    IMPOSD2BitAttr bitAttr;
#endif
} IMPOSDRgnAttr;

typedef struct stRgnCreateStat {
    int status;
} IMPOSDRgnCreateStat;

typedef struct stRgnRigsterStat {
    int status;
} IMPOSDRgnRegisterStat;

typedef int (*OSD_Frame_CALLBACK)(int group_index, IMPFrameInfo *frame);

#if defined(PLATFORM_T23)
#define IMP_OSD_RGN_ATTR_SIZE 428
#elif defined(PLATFORM_T32)
#define IMP_OSD_RGN_ATTR_SIZE 272
#elif defined(PLATFORM_T40)
#define IMP_OSD_RGN_ATTR_SIZE 1772
#else
#define IMP_OSD_RGN_ATTR_SIZE OPENIMP_T41_OSD_RGN_ATTR
#endif
#else /* T10/T20/T21/T30/T31/C100 */
typedef enum {
    OSD_BLACK = 0xff000000,
    OSD_WHITE = 0xffffffff,
    OSD_RED   = 0xffff0000,
    OSD_GREEN = 0xff00ff00,
    OSD_BLUE  = 0xff0000ff,
} IMPOsdColour;

typedef enum {
    OSD_REG_INV      = 0,
    OSD_REG_LINE     = 1,
    OSD_REG_RECT     = 2,
    OSD_REG_BITMAP   = 3,
    OSD_REG_COVER    = 4,
    OSD_REG_PIC      = 5,       /* logo / time stamp */
    OSD_REG_PIC_RMEM = 6,       /* the same from rmem (T31) */
} IMPOsdRgnType;
typedef IMPOsdRgnType IMPOSDRgnType;    /* OpenIMP name */

typedef struct {
    uint32_t color;             /* 0xAARRGGBB */
    uint32_t linewidth;
} lineRectData;

typedef union {
    void *bitmapData;
    lineRectData lineRectData;
    coverData coverData;
    picData picData;
} IMPOSDRgnAttrData;

typedef struct {
    IMPOsdRgnType type;
    IMPRect rect;               /* inclusive corners p0 / p1 */
    IMPPixelFormat fmt;
    IMPOSDRgnAttrData data;
} IMPOSDRgnAttr;

#define IMP_OSD_RGN_ATTR_SIZE 32
#endif

/* o32 only: host builds have 8-byte pointers */
_Static_assert(sizeof(IMPOSDRgnAttr) == IMP_OSD_RGN_ATTR_SIZE || sizeof(void *) != 4,
               "IMPOSDRgnAttr is not the size the library copies");

/**
 * OSD group region attributes
 */
typedef struct {
    int show;                           /**< Show flag */
    IMPPoint offPos;                    /**< Offset, added after the scale (T23: not for covers / pictures) */
    float scalex;                       /**< X scale, 0 = 1.0 (T23: lines only) */
    float scaley;                       /**< Y scale, 0 = 1.0 (T23: lines only) */
    int gAlphaEn;                       /**< Global alpha enable */
    int fgAlhpa;                        /**< Foreground alpha */
    int bgAlhpa;                        /**< Background alpha */
    int layer;                          /**< Layer */
} IMPOSDGrpRgnAttr;

/**
 * Set OSD pool size
 * 
 * Must be called before IMP_System_Init()
 * 
 * @param size Pool size in bytes
 * @return 0 on success, negative on error
 */
int IMP_OSD_SetPoolSize(int size);

/**
 * Create OSD group
 * 
 * @param grpNum Group number
 * @return 0 on success, negative on error
 */
int IMP_OSD_CreateGroup(int grpNum);

/**
 * Destroy OSD group
 * 
 * @param grpNum Group number
 * @return 0 on success, negative on error
 */
int IMP_OSD_DestroyGroup(int grpNum);

/**
 * Create OSD region
 *
 * @param prAttr Region attributes (can be NULL for empty region)
 * @return Allocated region handle on success, negative on error
 */
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *prAttr);

/**
 * Destroy OSD region
 * 
 * @param handle Region handle
 */
void IMP_OSD_DestroyRgn(IMPRgnHandle handle);

/**
 * Register region to group
 * 
 * @param handle Region handle
 * @param grpNum Group number
 * @param pgrAttr Group region attributes
 * @return 0 on success, negative on error
 */
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int grpNum, IMPOSDGrpRgnAttr *pgrAttr);

/**
 * Unregister region from group
 * 
 * @param handle Region handle
 * @param grpNum Group number
 * @return 0 on success, negative on error
 */
int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int grpNum);

/**
 * Set region attributes
 * 
 * @param handle Region handle
 * @param prAttr Region attributes
 * @return 0 on success, negative on error
 */
int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *prAttr);

/**
 * Get region attributes
 * 
 * @param handle Region handle
 * @param prAttr Pointer to region attributes
 * @return 0 on success, negative on error
 */
int IMP_OSD_GetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *prAttr);

/**
 * Set group region attributes
 * 
 * @param handle Region handle
 * @param grpNum Group number
 * @param pgrAttr Group region attributes
 * @return 0 on success, negative on error
 */
int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle handle, int grpNum, IMPOSDGrpRgnAttr *pgrAttr);

/**
 * Get group region attributes
 * 
 * @param handle Region handle
 * @param grpNum Group number
 * @param pgrAttr Pointer to group region attributes
 * @return 0 on success, negative on error
 */
int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle handle, int grpNum, IMPOSDGrpRgnAttr *pgrAttr);

/**
 * Update region attribute data
 * 
 * @param handle Region handle
 * @param prAttrData Region attribute data
 * @return 0 on success, negative on error
 */
int IMP_OSD_UpdateRgnAttrData(IMPRgnHandle handle, IMPOSDRgnAttrData *prAttrData);

/**
 * Show or hide region
 * 
 * @param handle Region handle
 * @param grpNum Group number
 * @param showFlag Show flag (1=show, 0=hide)
 * @return 0 on success, negative on error
 */
int IMP_OSD_ShowRgn(IMPRgnHandle handle, int grpNum, int showFlag);

/**
 * Start OSD group
 * 
 * @param grpNum Group number
 * @return 0 on success, negative on error
 */
int IMP_OSD_Start(int grpNum);

/**
 * Insert an OSD group cell into an existing bind: src->to becomes
 * src->from->to (rolled back on failure).  Exported by the vendor libimp
 * of T20/T21/T23/T31; attach before the encoder channel is started.
 *
 * @param from OSD cell to insert
 * @param to Cell that currently receives the bind (usually the encoder)
 * @return 0 on success, negative on error
 */
int IMP_OSD_AttachToGroup(IMPCell *from, IMPCell *to);

/**
 * Stop OSD group
 * 
 * @param grpNum Group number
 * @return 0 on success, negative on error
 */
int IMP_OSD_Stop(int grpNum);

#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
int IMP_OSD_Init_ISP(void);
void IMP_OSD_Exit_ISP(void);
int IMP_OSD_SetPoolSize_ISP(int size);
IMPRgnHandle IMP_OSD_CreateRgn_ISP(int chn, IMPIspOsdAttrAsm *attr);
int IMP_OSD_DestroyRgn_ISP(int chn, IMPRgnHandle handle);
int IMP_OSD_SetRgnAttr_PicISP(int chn, IMPRgnHandle handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_GetRgnAttr_ISPPic(int chn, IMPRgnHandle handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_ShowRgn_ISP(int chn, IMPRgnHandle handle, int showFlag);
#endif

/* the rest of the vendor interface of this SoC */
#define OPENIMP_ABI_PART_IMP_OSD
#include "openimp_abi.h"
#undef OPENIMP_ABI_PART_IMP_OSD

#ifdef __cplusplus
}
#endif

#endif /* __IMP_OSD_H__ */

