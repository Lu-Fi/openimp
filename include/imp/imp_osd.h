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

typedef struct IMPIspOsdAttrAsm IMPIspOsdAttrAsm;

#if defined(PLATFORM_T32)
/*
 * T32 / T33 (#2235): region types in the layout of the vendor T32 2.2.0 /
 * T33 2.0.2.1 imp_osd.h, the layout the library reads (src/t23/
 * openimp_t23_osd_abi.h: IMPOSDRgnAttr 272 bytes).  Checked by
 * tests/t32/enc_abi_probe.py (make -C tests/t32 enc-abi).
 */
#include "imp_isp.h"

#define INVHANDLE (-1)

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
typedef IMPOsdRgnType IMPOSDRgnType;    /* name of the other SoCs */

typedef struct {
    uint32_t color;             /* 0xAARRGGBB */
    uint32_t linewidth;
    uint32_t linelength;
    uint32_t rectlinelength;    /* half border line length */
} lineRectData;

typedef struct {
    uint32_t color;             /* BGRA */
} coverData;

typedef struct {
    void *pData;
} picData;

typedef union {
    void *bitmapData;
    lineRectData lineRectData;
    coverData coverData;
    picData picData;
} IMPOSDRgnAttrData;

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
    unsigned int colType[20];           /* per-character inversion mark */
} IMPOSDFontAttrData;

typedef struct {
    IMPISPDrawBlockAttr stDrawAttr;     /* ISP lines and boxes */
    IMPISPOSDBlockAttr stpicAttr;       /* ISP picture */
    IMPISPMaskBlockAttr stCoverAttr;    /* ISP cover */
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

typedef struct twoBitAttr {
    uint32_t twobit_mask;
    uint32_t twobit_bit0_fmt;   /* 0xAARRGGBB for pixel value 1 */
    uint32_t twobit_bit1_fmt;   /* 0xAARRGGBB for pixel value 2 */
} IMPOSD2BitAttr;

typedef struct {
    IMPOsdRgnType type;
    IMPRect rect;               /* inclusive corners p0 / p1 */
    IMPLine line;
    IMPPixelFormat fmt;
    IMPOSDRgnAttrData data;
    IMPOSDIspDraw osdispdraw;
    IMPOSDFontAttrData fontData;
    IMPOSDMosaicAttr mosaicAttr;
    IMPOSD2BitAttr bitAttr;
} IMPOSDRgnAttr;

typedef struct {
    uint64_t ts;
    uint64_t minus;             /* lower limit */
    uint64_t plus;              /* upper limit */
} IMPOSDRgnTimestamp;

typedef struct stRgnCreateStat {
    int status;
} IMPOSDRgnCreateStat;

typedef struct stRgnRigsterStat {
    int status;
} IMPOSDRgnRegisterStat;

typedef int (*OSD_Frame_CALLBACK)(int group_index, IMPFrameInfo *frame);

#if !defined(__cplusplus)
_Static_assert(sizeof(IMPOSDRgnAttr) == 272 || sizeof(void *) != 4,
               "T32 IMPOSDRgnAttr (vendor 2.x: 272 bytes)");
#endif
#else /* !PLATFORM_T32 */
/**
 * OSD region type
 */
typedef enum {
    OSD_REG_INV = 0,                    /**< Invalid */
    OSD_REG_LINE = 1,                   /**< Line */
    OSD_REG_RECT = 2,                   /**< Rectangle */
    OSD_REG_BITMAP = 3,                 /**< Bitmap */
    OSD_REG_COVER = 4,                  /**< Cover */
    OSD_REG_PIC = 5                     /**< Picture */
} IMPOSDRgnType;

/**
 * OSD pixel format
 */
typedef enum {
    OSD_PIX_FMT_MONOWHITE = 0,          /**< Monochrome white */
    OSD_PIX_FMT_MONOBLACK = 1,          /**< Monochrome black */
    OSD_PIX_FMT_BGRA = 2                /**< BGRA */
} IMPOSDPixelFormat;

/**
 * Line rectangle data
 */
typedef struct {
    uint32_t color;                     /**< Line color */
    uint32_t linewidth;                 /**< Line width */
    IMPRect rect;                       /**< Rectangle */
} IMPOSDRgnAttrLineRectData;

/**
 * Cover data
 */
typedef struct {
    uint32_t color;                     /**< Cover color */
    IMPRect rect;                       /**< Rectangle */
} IMPOSDRgnAttrCoverData;

/**
 * Picture data
 */
typedef struct {
    void *pData;                        /**< Picture data */
    IMPPixelFormat pixelFormat;         /**< Pixel format */
    IMPRect rect;                       /**< Rectangle */
} IMPOSDRgnAttrPicData;

/**
 * OSD region attribute data
 */
typedef struct {
    IMPOSDRgnType type;                 /**< Region type */
    IMPRect rect;                       /**< Rectangle */
    IMPPixelFormat fmt;                 /**< Pixel format */
    union {
        void *bitmapData;               /**< Bitmap data */
        IMPOSDRgnAttrLineRectData lineRectData;  /**< Line/rect data */
        IMPOSDRgnAttrCoverData coverData;        /**< Cover data */
        IMPOSDRgnAttrPicData picData;            /**< Picture data */
    } data;
} IMPOSDRgnAttrData;

/**
 * OSD region attributes
 */
typedef struct {
    IMPOSDRgnType type;                 /**< Region type */
    IMPRect rect;                       /**< Rectangle */
    IMPPixelFormat fmt;                 /**< Pixel format */
    IMPOSDRgnAttrData data;             /**< Region data */
} IMPOSDRgnAttr;

#endif /* PLATFORM_T32 */

/**
 * OSD group region attributes
 */
typedef struct {
    int show;                           /**< Show flag */
    IMPPoint offPos;                    /**< Offset position */
    float scalex;                       /**< X scale */
    float scaley;                       /**< Y scale */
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
 * @return 0 on success, negative on error
 */
int IMP_OSD_DestroyRgn(IMPRgnHandle handle);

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

int IMP_OSD_Init_ISP(void);
void IMP_OSD_Exit_ISP(void);
int IMP_OSD_SetPoolSize_ISP(int size);
IMPRgnHandle IMP_OSD_CreateRgn_ISP(int chn, IMPIspOsdAttrAsm *attr);
int IMP_OSD_DestroyRgn_ISP(int chn, IMPRgnHandle handle);
int IMP_OSD_SetRgnAttr_PicISP(int chn, IMPRgnHandle handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_GetRgnAttr_ISPPic(int chn, IMPRgnHandle handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_ShowRgn_ISP(int chn, IMPRgnHandle handle, int showFlag);

#ifdef __cplusplus
}
#endif

#endif /* __IMP_OSD_H__ */

