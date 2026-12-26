/**
 * IMP Encoder Module
 * 
 * Video encoding (H264/H265/JPEG)
 */

#ifndef __IMP_ENCODER_H__
#define __IMP_ENCODER_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "imp_common.h"
#include <stdbool.h>
#include <stddef.h>

/**
 * Encoder type
 */
#if defined(PLATFORM_T32)
/* T32 (vendor 2.x API): the profile type byte is the IMPPayloadType
 * (PT_JPEG 0, PT_H264 1, PT_H265 2), not the T23/T31 numbering (#302). */
typedef enum {
    IMP_ENC_TYPE_JPEG     = PT_JPEG,
    IMP_ENC_TYPE_AVC      = PT_H264,
    IMP_ENC_TYPE_HEVC     = PT_H265,
} IMPEncoderEncType;
#else
typedef enum {
    IMP_ENC_TYPE_AVC      = 0,
    IMP_ENC_TYPE_HEVC     = 1,
    IMP_ENC_TYPE_JPEG     = 4,
} IMPEncoderEncType;
#endif

/**
 * Profile IDC values (match H.264/H.265 spec)
 */
#define IMP_ENC_AVC_PROFILE_IDC_BASELINE      66
#define IMP_ENC_AVC_PROFILE_IDC_MAIN          77
#define IMP_ENC_AVC_PROFILE_IDC_HIGH          100
#define IMP_ENC_HEVC_PROFILE_IDC_MAIN         1

/**
 * Encoder profile (matches vendor library format)
 */
typedef enum {
    IMP_ENC_PROFILE_AVC_BASELINE  = ((IMP_ENC_TYPE_AVC << 24) | (IMP_ENC_AVC_PROFILE_IDC_BASELINE)),   /**< H.264 Baseline = 0x00000042 = 66 */
    IMP_ENC_PROFILE_AVC_MAIN      = ((IMP_ENC_TYPE_AVC << 24) | (IMP_ENC_AVC_PROFILE_IDC_MAIN)),       /**< H.264 Main = 0x0000004D = 77 */
    IMP_ENC_PROFILE_AVC_HIGH      = ((IMP_ENC_TYPE_AVC << 24) | (IMP_ENC_AVC_PROFILE_IDC_HIGH)),       /**< H.264 High = 0x00000064 = 100 */
    IMP_ENC_PROFILE_HEVC_MAIN     = ((IMP_ENC_TYPE_HEVC << 24) | (IMP_ENC_HEVC_PROFILE_IDC_MAIN)),     /**< H.265 Main = 0x01000001 */
    IMP_ENC_PROFILE_JPEG          = (IMP_ENC_TYPE_JPEG << 24),                                          /**< JPEG = 0x04000000 (T32: 0) */
} IMPEncoderProfile;

#if defined(PLATFORM_T32)
_Static_assert(IMP_ENC_PROFILE_JPEG == 0x00000000, "T32 IMP_ENC_PROFILE_JPEG");
_Static_assert(IMP_ENC_PROFILE_AVC_MAIN == 0x0100004d, "T32 IMP_ENC_PROFILE_AVC_MAIN");
_Static_assert(IMP_ENC_PROFILE_HEVC_MAIN == 0x02000001, "T32 IMP_ENC_PROFILE_HEVC_MAIN");
#endif

/**
 * Rate control mode
 */
#if defined(PLATFORM_T32)
/* T32 (vendor 2.x API): T23-family modes plus CVBR/AVBR/QVBR; the
 * sentinel moves to 7 (QVBR is listed for PRJ009/PRJ010 only). */
typedef enum {
    ENC_RC_MODE_FIXQP = 0,
    ENC_RC_MODE_CBR = 1,
    ENC_RC_MODE_VBR = 2,
    ENC_RC_MODE_SMART = 3,
    ENC_RC_MODE_CVBR = 4,
    ENC_RC_MODE_AVBR = 5,
    ENC_RC_MODE_QVBR = 6,
    ENC_RC_MODE_INV = 7,
} IMPEncoderRcMode;

#define IMP_ENC_RC_MODE_FIXQP ENC_RC_MODE_FIXQP
#define IMP_ENC_RC_MODE_CBR ENC_RC_MODE_CBR
#define IMP_ENC_RC_MODE_VBR ENC_RC_MODE_VBR
#define IMP_ENC_RC_MODE_SMART ENC_RC_MODE_SMART
#define IMP_ENC_RC_MODE_CVBR ENC_RC_MODE_CVBR
#define IMP_ENC_RC_MODE_AVBR ENC_RC_MODE_AVBR
#define IMP_ENC_RC_MODE_QVBR ENC_RC_MODE_QVBR
#define IMP_ENC_RC_MODE_INV ENC_RC_MODE_INV
#elif defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
typedef enum {
    ENC_RC_MODE_FIXQP = 0,              /**< Fixed QP */
    ENC_RC_MODE_CBR = 1,                /**< Constant bitrate */
    ENC_RC_MODE_VBR = 2,                /**< Variable bitrate */
    ENC_RC_MODE_SMART = 3,              /**< Smart rate control */
    ENC_RC_MODE_INV = 4,                /**< Not a mode */
} IMPEncoderRcMode;

#define IMP_ENC_RC_MODE_FIXQP ENC_RC_MODE_FIXQP
#define IMP_ENC_RC_MODE_CBR ENC_RC_MODE_CBR
#define IMP_ENC_RC_MODE_VBR ENC_RC_MODE_VBR
#define IMP_ENC_RC_MODE_SMART ENC_RC_MODE_SMART
#define IMP_ENC_RC_MODE_INV ENC_RC_MODE_INV
#else
typedef enum {
    IMP_ENC_RC_MODE_FIXQP = 0,          /**< Fixed QP */
    IMP_ENC_RC_MODE_CBR = 1,            /**< Constant bitrate */
    IMP_ENC_RC_MODE_VBR = 2,            /**< Variable bitrate */
    IMP_ENC_RC_MODE_CAPPED_VBR = 4,     /**< Capped VBR */
    IMP_ENC_RC_MODE_CAPPED_QUALITY = 8, /**< Capped quality */
    IMP_ENC_RC_MODE_INVALID = 0xff      /**< Not a mode */
} IMPEncoderRcMode;
#endif /* PLATFORM_T32 */

/**
 * GOP mode
 */
typedef enum {
    IMP_ENC_GOP_MODE_NORMALP = 0,       /**< Normal P */
    IMP_ENC_GOP_MODE_SMARTP = 1         /**< Smart P */
} IMPEncoderGopMode;

/**
 * Entropy coding mode (T31 OEM naming)
 */
typedef enum {
    IMP_ENC_ENTROPY_MODE_CAVLC = 0x1,
    IMP_ENC_ENTROPY_MODE_CABAC = 0x2,
} IMPEncoderEntropyMode;

/**
 * Frame rate control
 */
typedef struct {
    uint32_t frmRateNum;                /**< Frame rate numerator */
    uint32_t frmRateDen;                /**< Frame rate denominator */
} IMPEncoderFrmRate;

#if defined(PLATFORM_T31) || defined(PLATFORM_C100) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* eRcOptions bits */
enum {
    IMP_ENC_RC_OPT_NONE = 0x00,
    IMP_ENC_RC_SCN_CHG_RES = 0x01,
    IMP_ENC_RC_DELAYED = 0x02,
    IMP_ENC_RC_STATIC_SCENE = 0x04,
    IMP_ENC_RC_ENABLE_SKIP = 0x08,
    IMP_ENC_RC_OPT_SC_PREVENTION = 0x10,
    IMP_ENC_RC_MAX_ENUM,
};
#endif

#if defined(PLATFORM_T41)
typedef uint32_t IMPEncoderRcOptions;

typedef struct {
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
} IMPEncoderAttrFixQp;

typedef struct {
    uint32_t uTargetBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
} IMPEncoderAttrCbr;

typedef struct {
    uint32_t uTargetBitRate;
    uint32_t uMaxBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
} IMPEncoderAttrVbr;

typedef struct {
    uint32_t uTargetBitRate;
    uint32_t uMaxBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
    uint16_t uMaxPSNR;
    uint16_t _reserved1;
} IMPEncoderAttrCappedVbr;

typedef IMPEncoderAttrCappedVbr IMPEncoderAttrCappedQuality;
typedef IMPEncoderAttrFixQp IMPEncoderAttrH264FixQp;
typedef IMPEncoderAttrCbr IMPEncoderAttrH264Cbr;
typedef IMPEncoderAttrVbr IMPEncoderAttrH264Vbr;
typedef IMPEncoderAttrVbr IMPEncoderAttrH264Smart;

typedef struct {
    IMPEncoderRcMode rcMode;
    union {
        IMPEncoderAttrFixQp attrFixQp;
        IMPEncoderAttrCbr attrCbr;
        IMPEncoderAttrVbr attrVbr;
        IMPEncoderAttrCappedVbr attrCappedVbr;
        IMPEncoderAttrCappedQuality attrCappedQuality;
        IMPEncoderAttrH264FixQp attrH264FixQp;
        IMPEncoderAttrH264Cbr attrH264Cbr;
        IMPEncoderAttrH264Vbr attrH264Vbr;
        IMPEncoderAttrH264Smart attrH264Smart;
    };
} IMPEncoderAttrRcMode;

typedef enum {
    IMP_ENC_GOP_CTRL_MODE_DEFAULT = 0x02,
    IMP_ENC_GOP_CTRL_MODE_PYRAMIDAL = 0x04,
    IMP_ENC_GOP_CTRL_MODE_SMARTP = 0xfe,
    IMP_ENC_GOP_CTRL_MAX_ENUM = 0xff,
} IMPEncoderGopCtrlMode;

typedef struct {
    union {
        uint32_t uGopCtrlMode;
        IMPEncoderGopCtrlMode gopMode;
    };
    union {
        uint16_t uGopLength;
        uint16_t gopLength;
    };
    uint8_t uNotifyUserLTInter;
    uint8_t _reserved0;
    uint32_t uMaxSameSenceCnt;
    uint8_t bEnableLT;
    uint8_t _reserved1[3];
    uint32_t uFreqLT;
    uint8_t bLTRC;
    uint8_t _reserved2[3];
} IMPEncoderGopAttr;

typedef enum {
    IMP_ENC_VPU_TYPE_AVPU = 1,
    IMP_ENC_VPU_TYPE_IVPU = 2,
    IMP_ENC_TPYE_AVPU = 1,              /* vendor spelling */
    IMP_ENC_TPYE_IVPU = 2,
} IMPEncoderVpuType;

typedef struct {
    bool enable;
    uint8_t _reserved0[3];
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} IMPEncoderCropCfg;

typedef struct {
    IMPEncoderVpuType encVputype;
    union {
        IMPEncoderProfile eProfile;
        IMPEncoderProfile profile;
    };
    union {
        uint8_t uLevel;
        uint8_t level;
    };
    union {
        uint8_t uTier;
        uint8_t tier;
    };
    union {
        uint16_t uWidth;
        uint16_t maxPicWidth;
    };
    union {
        uint16_t uHeight;
        uint16_t maxPicHeight;
    };
    uint16_t _reserved0;
    union {
        uint32_t ePicFormat;
        uint32_t picFormat;
    };
    union {
        uint32_t eEncOptions;
        uint32_t encOptions;
    };
    union {
        uint32_t eEncTools;
        uint32_t encTools;
    };
    IMPEncoderCropCfg crop;
    uint32_t bufSize;
} IMPEncoderAttr;

typedef IMPEncoderAttr IMPEncoderEncAttr;
typedef IMPEncoderAttr IMPEncoderAttrH264;
typedef IMPEncoderAttr IMPEncoderAttrH265;
typedef IMPEncoderAttr IMPEncoderAttrJpeg;

typedef struct {
    IMPEncoderAttrRcMode attrRcMode;
    IMPEncoderFrmRate outFrmRate;
} IMPEncoderRcAttr;

typedef struct {
    IMPEncoderAttr encAttr;
    IMPEncoderRcAttr rcAttr;
    IMPEncoderGopAttr gopAttr;
    uint8_t bEnableIvdc;
    uint8_t _reserved2[3];
} IMPEncoderChnAttr;

typedef IMPEncoderChnAttr IMPEncoderCHNAttr;

_Static_assert(sizeof(IMPEncoderAttrRcMode) == 0x24, "T41 IMPEncoderAttrRcMode ABI mismatch");
_Static_assert(sizeof(IMPEncoderGopAttr) == 0x18, "T41 IMPEncoderGopAttr ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttr) == 0x34, "T41 IMPEncoderAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, rcAttr) == 0x34, "T41 IMPEncoderChnAttr.rcAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, gopAttr) == 0x60, "T41 IMPEncoderChnAttr.gopAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, bEnableIvdc) == 0x78, "T41 IMPEncoderChnAttr.bEnableIvdc ABI mismatch");
_Static_assert(sizeof(IMPEncoderChnAttr) == 0x7c, "T41 IMPEncoderChnAttr ABI mismatch");
#elif defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T32)
#if !defined(PLATFORM_T32)
typedef struct {
    uint32_t qp;
} IMPEncoderAttrH264FixQP;

typedef struct {
    uint32_t maxQp;
    uint32_t minQp;
    uint32_t outBitRate;
    int iBiasLvl;
    uint32_t frmQPStep;
    uint32_t gopQPStep;
    bool adaptiveMode;
    bool gopRelation;
} IMPEncoderAttrH264CBR;

typedef struct {
    uint32_t maxQp;
    uint32_t minQp;
    uint32_t staticTime;
    uint32_t maxBitRate;
    int32_t iBiasLvl;
    uint32_t changePos;
    uint32_t qualityLvl;
    uint32_t frmQPStep;
    uint32_t gopQPStep;
    bool gopRelation;
} IMPEncoderAttrH264VBR;

typedef IMPEncoderAttrH264VBR IMPEncoderAttrH264Smart;

typedef struct {
    uint32_t qp;
} IMPEncoderAttrH265FixQP;

typedef struct {
    uint32_t maxQp;
    uint32_t minQp;
    uint32_t staticTime;
    uint32_t outBitRate;
    int iBiasLvl;
    uint32_t frmQPStep;
    uint32_t gopQPStep;
    uint32_t flucLvl;
} IMPEncoderAttrH265CBR;

typedef struct {
    uint32_t maxQp;
    uint32_t minQp;
    uint32_t staticTime;
    uint32_t maxBitRate;
    int32_t iBiasLvl;
    uint32_t changePos;
    uint32_t qualityLvl;
    uint32_t frmQPStep;
    uint32_t gopQPStep;
    uint32_t flucLvl;
} IMPEncoderAttrH265VBR;

typedef IMPEncoderAttrH265VBR IMPEncoderAttrH265Smart;
#endif /* !PLATFORM_T32 */

typedef struct {
    bool enable;
    int dnType;
    int dnIQp;
    int dnPQp;
} IMPEncoderAttrDenoise;

typedef enum {
    ENC_FRM_BYPASS = 0,
    ENC_FRM_REUSED = 1,
    ENC_FRM_SKIP = 2,
} EncFrmUsedMode;

typedef struct {
    bool enable;
    EncFrmUsedMode frmUsedMode;
    uint32_t frmUsedTimes;
} IMPEncoderAttrFrmUsed;

typedef enum {
    IMP_Encoder_STYPE_N1X = 0,
    IMP_Encoder_STYPE_N2X = 1,
    IMP_Encoder_STYPE_N4X = 2,
    IMP_Encoder_STYPE_HN1_FALSE = 3,
    IMP_Encoder_STYPE_HN1_TRUE = 4,
    IMP_Encoder_STYPE_H1M_FALSE = 5,
    IMP_Encoder_STYPE_H1M_TRUE = 6,
} IMPSkipType;

typedef enum {
    IMP_Encoder_FSTYPE_IDR = 0,
    IMP_Encoder_FSTYPE_LBASE = 1,
    IMP_Encoder_FSTYPE_SBASE = 2,
    IMP_Encoder_FSTYPE_ENHANCE = 3,
} IMPRefType;

typedef struct {
    IMPSkipType skipType;
    int m;
    int n;
    int maxSameSceneCnt;
    int bEnableScenecut;
    int bBlackEnhance;
} IMPEncoderAttrHSkip;

typedef struct {
    IMPEncoderAttrHSkip hSkipAttr;
    IMPSkipType maxHSkipType;
} IMPEncoderAttrInitHSkip;

#if defined(PLATFORM_T32)
/*
 * T32 rate-control attributes (vendor 2.x API, PRJ007).  Layout measured
 * with the mipsel compiler (sizes and offsets in the asserts below); QPs
 * are bytes, H.265 uses the same layouts as H.264.  The union is 60 bytes
 * (CVBR is the largest member), the mode attribute 64.
 */
typedef struct {
    uint32_t IQp;
    uint32_t PQp;
    uint32_t BQp;
    bool blkQpEn;
} IMPEncoderAttrH264FixQP;          /* 16 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    bool blkQpEn;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint32_t outBitRate;            /* 0x08 */
    int8_t iBiasLvl;                /* 0x0c */
    uint16_t IPfrmQPDelta;          /* 0x0e */
    uint16_t PPfrmQPDelta;          /* 0x10 */
    uint32_t staticTime;            /* 0x14 */
    uint8_t flucLvl;                /* 0x18 */
    uint32_t qualityLvl;            /* 0x1c */
    uint32_t maxIprop;
    uint32_t minIprop;
    uint32_t maxIPictureSize;
    uint32_t maxPPictureSize;       /* 0x2c */
} IMPEncoderAttrH264CBR;            /* 48 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    bool blkQpEn;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint32_t maxBitRate;            /* 0x08 */
    int8_t iBiasLvl;                /* 0x0c */
    uint32_t changePos;             /* 0x10 */
    uint32_t staticTime;
    uint32_t qualityLvl;
    uint32_t maxIprop;
    uint32_t minIprop;
    uint32_t maxIPictureSize;
    uint32_t maxPPictureSize;       /* 0x28 */
} IMPEncoderAttrH264VBR;            /* 44 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    bool blkQpEn;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint32_t maxBitRate;            /* 0x08 */
    int8_t iBiasLvl;                /* 0x0c */
    uint32_t changePos;             /* 0x10 */
    uint32_t staticTime;
    uint32_t qualityLvl;
    uint32_t maxIprop;
    uint32_t minIprop;              /* 0x20 */
    uint8_t minStillRate;           /* 0x24 */
    uint8_t maxStillQp;
    bool superSmartEn;
    uint8_t supSmtStillLvl;
    uint8_t supSmtStillRateLvl;     /* 0x28 */
    uint8_t maxSupSmtStillRate;
    uint32_t maxIPictureSize;       /* 0x2c */
    uint32_t maxPPictureSize;       /* 0x30 */
} IMPEncoderAttrH264Smart;          /* 52 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    bool blkQpEn;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint32_t maxBitRate;            /* 0x08 */
    uint32_t longMaxBitRate;
    uint32_t longMinBitRate;
    int8_t iBiasLvl;                /* 0x14 */
    uint32_t changePos;             /* 0x18 */
    uint32_t shortStatTime;
    uint32_t longStatTime;
    uint32_t qualityLvl;
    uint32_t maxIprop;
    uint32_t minIprop;              /* 0x2c */
    uint16_t extraBitRate;          /* 0x30 */
    uint32_t maxIPictureSize;       /* 0x34 */
    uint32_t maxPPictureSize;       /* 0x38 */
} IMPEncoderAttrH264CVBR;           /* 60 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    bool blkQpEn;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint32_t maxBitRate;            /* 0x08 */
    int8_t iBiasLvl;                /* 0x0c */
    uint32_t changePos;             /* 0x10 */
    uint32_t staticTime;
    uint32_t qualityLvl;
    uint32_t maxIprop;
    uint32_t minIprop;              /* 0x20 */
    uint8_t minStillRate;           /* 0x24 */
    uint8_t maxStillQp;
    uint32_t maxIPictureSize;       /* 0x28 */
    uint32_t maxPPictureSize;       /* 0x2c */
} IMPEncoderAttrH264AVBR;           /* 48 */

typedef struct {
    uint8_t maxQp;
    uint8_t minQp;
    uint8_t initialQp;
    uint8_t maxIQp;
    uint8_t minIQp;
    uint8_t maxReEncodeTimes;
    uint32_t targetBitrate;         /* 0x08 */
    int8_t iBiasLvl;                /* 0x0c */
    uint32_t staticTime;            /* 0x10 */
    uint32_t maxIPictureSize;
    uint32_t maxPPictureSize;       /* 0x18 */
    uint16_t maxbrPct;              /* 0x1c */
    uint16_t maxPsnr;
    uint16_t minPsnr;
    uint16_t targetPsnr;            /* 0x22 */
} IMPEncoderAttrH264QVBR;           /* 36 */

typedef IMPEncoderAttrH264FixQP IMPEncoderAttrH265FixQP;
typedef IMPEncoderAttrH264CBR IMPEncoderAttrH265CBR;
typedef IMPEncoderAttrH264VBR IMPEncoderAttrH265VBR;
typedef IMPEncoderAttrH264Smart IMPEncoderAttrH265Smart;
typedef IMPEncoderAttrH264CVBR IMPEncoderAttrH265CVBR;
typedef IMPEncoderAttrH264AVBR IMPEncoderAttrH265AVBR;
typedef IMPEncoderAttrH264QVBR IMPEncoderAttrH265QVBR;

typedef struct {
    uint32_t qp;
} IMPEncoderAttrJPEGFixQP;

typedef struct {
    IMPEncoderRcMode rcMode;
    union {
        IMPEncoderAttrH264FixQP attrH264FixQp;
        IMPEncoderAttrH264CBR attrH264Cbr;
        IMPEncoderAttrH264VBR attrH264Vbr;
        IMPEncoderAttrH264Smart attrH264Smart;
        IMPEncoderAttrH264CVBR attrH264CVbr;
        IMPEncoderAttrH264AVBR attrH264AVbr;
        IMPEncoderAttrH264QVBR attrH264QVbr;
        IMPEncoderAttrH265FixQP attrH265FixQp;
        IMPEncoderAttrH265CBR attrH265Cbr;
        IMPEncoderAttrH265VBR attrH265Vbr;
        IMPEncoderAttrH265Smart attrH265Smart;
        IMPEncoderAttrH265CVBR attrH265CVbr;
        IMPEncoderAttrH265AVBR attrH265AVbr;
        IMPEncoderAttrH265QVBR attrH265QVbr;
        IMPEncoderAttrJPEGFixQP attrJPEGFixQp;
    };
} IMPEncoderAttrRcMode;

_Static_assert(sizeof(IMPEncoderAttrH264FixQP) == 16, "T32 IMPEncoderAttrH264FixQP ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264CBR) == 48 &&
               offsetof(IMPEncoderAttrH264CBR, outBitRate) == 0x08 &&
               offsetof(IMPEncoderAttrH264CBR, IPfrmQPDelta) == 0x0e &&
               offsetof(IMPEncoderAttrH264CBR, flucLvl) == 0x18 &&
               offsetof(IMPEncoderAttrH264CBR, maxPPictureSize) == 0x2c,
               "T32 IMPEncoderAttrH264CBR ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264VBR) == 44 &&
               offsetof(IMPEncoderAttrH264VBR, changePos) == 0x10,
               "T32 IMPEncoderAttrH264VBR ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264Smart) == 52 &&
               offsetof(IMPEncoderAttrH264Smart, maxIPictureSize) == 0x2c,
               "T32 IMPEncoderAttrH264Smart ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264CVBR) == 60 &&
               offsetof(IMPEncoderAttrH264CVBR, extraBitRate) == 0x30,
               "T32 IMPEncoderAttrH264CVBR ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264AVBR) == 48, "T32 IMPEncoderAttrH264AVBR ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrH264QVBR) == 36 &&
               offsetof(IMPEncoderAttrH264QVBR, maxbrPct) == 0x1c,
               "T32 IMPEncoderAttrH264QVBR ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttrRcMode) == 64, "T32 IMPEncoderAttrRcMode ABI mismatch");
#else
typedef struct {
    IMPEncoderRcMode rcMode;
    union {
        IMPEncoderAttrH264FixQP attrH264FixQp;
        IMPEncoderAttrH264CBR attrH264Cbr;
        IMPEncoderAttrH264VBR attrH264Vbr;
        IMPEncoderAttrH264Smart attrH264Smart;
        IMPEncoderAttrH265FixQP attrH265FixQp;
        IMPEncoderAttrH265CBR attrH265Cbr;
        IMPEncoderAttrH265VBR attrH265Vbr;
        IMPEncoderAttrH265Smart attrH265Smart;
    };
} IMPEncoderAttrRcMode;
#endif /* PLATFORM_T32 */

#if defined(PLATFORM_T20)
/* T20 3.12.0 header: a demask attribute sits between attrFrmUsed and
 * attrDenoise (RcAttr 124, CHNAttr 172 bytes; the stock IMP_Encoder_
 * GetChnAttr copies 172).  T21/T23/T30 have none (112 / 160). */
typedef struct {
    bool enable;
    bool isAutoMode;
    int demaskCnt;
    int demaskThresd;
} IMPEncoderAttrDemask;
#endif

typedef struct {
    IMPEncoderFrmRate outFrmRate;
    uint32_t maxGop;
    IMPEncoderAttrRcMode attrRcMode;
    IMPEncoderAttrFrmUsed attrFrmUsed;
#if defined(PLATFORM_T20)
    IMPEncoderAttrDemask attrDemask;
#endif
    IMPEncoderAttrDenoise attrDenoise;
    IMPEncoderAttrInitHSkip attrHSkip;
} IMPEncoderRcAttr;

typedef struct {
    bool enable;
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} IMPEncoderCropCfg;

typedef struct {
    uint32_t maxUserDataCnt;
    uint32_t maxUserDataSize;
} IMPEncoderUserDataCfg;

typedef struct {
    IMPPayloadType enType;
    uint32_t bufSize;
    uint32_t profile;
    uint32_t picWidth;
    uint32_t picHeight;
    IMPEncoderCropCfg crop;
    IMPEncoderUserDataCfg userData;
} IMPEncoderAttr;

typedef IMPEncoderAttr IMPEncoderAttrH264;
typedef IMPEncoderAttr IMPEncoderAttrH265;
typedef IMPEncoderAttr IMPEncoderAttrJpeg;

typedef struct {
    IMPEncoderAttr encAttr;
    IMPEncoderRcAttr rcAttr;
    /* T23 only: the T21 1.0.33 and T30 1.0.5 SDKs end the channel attribute
     * at rcAttr (0xa0 bytes; the OEM T30 IMP_Encoder_GetChnAttr copies
     * exactly 160 bytes), so a 0xa4-byte copy would overrun the caller. */
#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21) && !defined(PLATFORM_T30)
    bool bEnableIvdc;
#endif
} IMPEncoderCHNAttr;

typedef IMPEncoderCHNAttr IMPEncoderChnAttr;

/* Compatibility control type used internally by the shared AVPU backend. */
typedef struct {
    uint32_t gopLength;
    uint32_t ipQpDelta;
    IMPEncoderGopMode gopMode;
} IMPEncoderGopAttr;

typedef struct {
    int gopsize;
} IMPEncoderGOPSizeCfg;

typedef struct {
    bool enable;
} IMPEncoderColor2GreyCfg;

typedef struct {
    uint32_t u32Index;
    bool bEnable;
    bool bRelatedQp;
    int s32Qp;
    IMPRect rect;
} IMPEncoderROICfg;

typedef enum {
    IMP_RC_SUPERFRM_NONE = 0,
    IMP_RC_SUPERFRM_DISCARD = 1,
    IMP_RC_SUPERFRM_REENCODE = 2,
    IMP_RC_SUPERFRM_BUTT = 3,
} IMPEncoderSuperFrmMode;

typedef enum {
    IMP_RC_PRIORITY_RDO = 0,
    IMP_RC_PRIORITY_BITRATE_FIRST = 1,
    IMP_RC_PRIORITY_FRAMEBITS_FIRST = 2,
    IMP_RC_PRIORITY_BUTT = 3,
} IMPEncoderRcPriority;

typedef struct {
    IMPEncoderSuperFrmMode superFrmMode;
    uint32_t superIFrmBitsThr;
    uint32_t superPFrmBitsThr;
    uint32_t superBFrmBitsThr;
    IMPEncoderRcPriority rcPriority;
#if defined(PLATFORM_T32)
    /* T32 2.2.0 / T33 2.0.2.1: re-encode limit (REENCODE mode, 1..3) */
    uint8_t maxReEncodeTimes;
#endif
} IMPEncoderSuperFrmCfg;

#if defined(PLATFORM_T20)
/* T20 3.12.0 libimp: 144 bytes, the offset at byte 140 (its
 * IMP_Encoder_SetH264TransCfg reads 140(a1), Get clears 144 bytes) */
typedef struct {
    uint32_t intraTransMode;
    uint32_t interTransMode;
    bool bScalingListValid;
    uint8_t interScalingList8X8[64];
    uint8_t intraScalingList8X8[64];
    int chroma_qp_index_offset;
} IMPEncoderH264TransCfg;
_Static_assert(sizeof(IMPEncoderH264TransCfg) == 144 &&
               offsetof(IMPEncoderH264TransCfg, chroma_qp_index_offset) == 140,
               "IMPEncoderH264TransCfg T20 ABI mismatch");
#else
typedef struct {
    int chroma_qp_index_offset;
} IMPEncoderH264TransCfg;
#endif

typedef struct {
    int chroma_cr_qp_offset;
    int chroma_cb_qp_offset;
} IMPEncoderH265TransCfg;

#if defined(PLATFORM_T32)
/* T32 2.2.0 / T33 2.0.2.1: macroblock QP control modes */
typedef enum {
    ENC_MBQP_AUTO = 0,
    ENC_MBQP_MAD = 1,
    ENC_MBQP_TEXT = 2,
    ENC_MBQP_ROWRC = 3,
    ENC_MBQP_MAD_ROWRC = 4,
    ENC_MBQP_TEXT_ROWRC = 5,
} IMPEncoderQpgMode;
#else
typedef enum {
    ENC_QPG_CLOSE = 0,
    ENC_QPG_CRP = 1,
    ENC_QPG_SAS = 2,
    ENC_QPG_SASM = 3,
    ENC_QPG_MBRC = 4,
    ENC_QPG_CRP_TAB = 5,
    ENC_QPG_SAS_TAB = 6,
    ENC_QPG_SASM_TAB = 7,
} IMPEncoderQpgMode;
#endif

_Static_assert(sizeof(IMPEncoderROICfg) == 0x1c,
               "legacy IMPEncoderROICfg ABI mismatch");
#if defined(PLATFORM_T32)
_Static_assert(sizeof(IMPEncoderSuperFrmCfg) == 0x18 &&
               offsetof(IMPEncoderSuperFrmCfg, maxReEncodeTimes) == 0x14,
               "T32 IMPEncoderSuperFrmCfg ABI mismatch (vendor 2.x: 24 bytes)");
#else
_Static_assert(sizeof(IMPEncoderSuperFrmCfg) == 0x14,
               "legacy IMPEncoderSuperFrmCfg ABI mismatch");
#endif

#if !defined(PLATFORM_T32)
_Static_assert(sizeof(IMPEncoderAttrRcMode) == 0x2c,
               "legacy IMPEncoderAttrRcMode ABI mismatch");
#endif
#if defined(PLATFORM_T20)
_Static_assert(sizeof(IMPEncoderRcAttr) == 124 &&
               offsetof(IMPEncoderRcAttr, attrDemask) == 68 &&
               offsetof(IMPEncoderRcAttr, attrDenoise) == 80 &&
               offsetof(IMPEncoderRcAttr, attrHSkip) == 96,
               "T20 IMPEncoderRcAttr ABI mismatch");
#elif defined(PLATFORM_T32)
_Static_assert(sizeof(IMPEncoderRcAttr) == 132 &&
               offsetof(IMPEncoderRcAttr, attrRcMode) == 12 &&
               offsetof(IMPEncoderRcAttr, attrFrmUsed) == 76 &&
               offsetof(IMPEncoderRcAttr, attrDenoise) == 88 &&
               offsetof(IMPEncoderRcAttr, attrHSkip) == 104,
               "T32 IMPEncoderRcAttr ABI mismatch (vendor 2.x: 132 bytes)");
#else
_Static_assert(sizeof(IMPEncoderRcAttr) == 0x70,
               "legacy IMPEncoderRcAttr ABI mismatch");
#endif
_Static_assert(sizeof(IMPEncoderAttr) == 0x30,
               "legacy IMPEncoderAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderCHNAttr, rcAttr) == 0x30,
               "legacy IMPEncoderCHNAttr.rcAttr ABI mismatch");
#if defined(PLATFORM_T20)
_Static_assert(sizeof(IMPEncoderCHNAttr) == 172,
               "T20 IMPEncoderCHNAttr ABI mismatch");
#elif defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30)
_Static_assert(sizeof(IMPEncoderCHNAttr) == 0xa0,
               "T21/T30 IMPEncoderCHNAttr ABI mismatch");
#elif defined(PLATFORM_T32)
_Static_assert(offsetof(IMPEncoderCHNAttr, bEnableIvdc) == 180,
               "T32 IMPEncoderCHNAttr.bEnableIvdc ABI mismatch");
_Static_assert(sizeof(IMPEncoderCHNAttr) == 184,
               "T32 IMPEncoderCHNAttr ABI mismatch (vendor 2.x: 184 bytes)");
#else
_Static_assert(offsetof(IMPEncoderCHNAttr, bEnableIvdc) == 0xa0,
               "T23 IMPEncoderCHNAttr.bEnableIvdc ABI mismatch");
_Static_assert(sizeof(IMPEncoderCHNAttr) == 0xa4,
               "T23 IMPEncoderCHNAttr ABI mismatch");
#endif
#elif defined(PLATFORM_T31) || defined(PLATFORM_T40)
typedef uint32_t IMPEncoderRcOptions;

typedef struct {
    union {
        int16_t iInitialQP;
        int16_t qp;
    };
    int16_t _reserved0;
} IMPEncoderAttrFixQp;

typedef struct {
    uint32_t uTargetBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
} IMPEncoderAttrCbr;

typedef struct {
    uint32_t uTargetBitRate;
    uint32_t uMaxBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
} IMPEncoderAttrVbr;

typedef struct {
    uint32_t uTargetBitRate;
    uint32_t uMaxBitRate;
    int16_t iInitialQP;
    int16_t iMinQP;
    int16_t iMaxQP;
    int16_t iIPDelta;
    int16_t iPBDelta;
    uint16_t _reserved0;
    IMPEncoderRcOptions eRcOptions;
    uint32_t uMaxPictureSize;
    uint16_t uMaxPSNR;
    uint16_t _reserved1;
} IMPEncoderAttrCappedVbr;

typedef IMPEncoderAttrCappedVbr IMPEncoderAttrCappedQuality;
typedef IMPEncoderAttrFixQp IMPEncoderAttrH264FixQp;
typedef IMPEncoderAttrCbr IMPEncoderAttrH264Cbr;
typedef IMPEncoderAttrVbr IMPEncoderAttrH264Vbr;
typedef IMPEncoderAttrVbr IMPEncoderAttrH264Smart;

typedef struct {
    IMPEncoderRcMode rcMode;
    union {
        IMPEncoderAttrFixQp attrFixQp;
        IMPEncoderAttrCbr attrCbr;
        IMPEncoderAttrVbr attrVbr;
        IMPEncoderAttrCappedVbr attrCappedVbr;
        IMPEncoderAttrCappedQuality attrCappedQuality;
        IMPEncoderAttrH264FixQp attrH264FixQp;
        IMPEncoderAttrH264Cbr attrH264Cbr;
        IMPEncoderAttrH264Vbr attrH264Vbr;
        IMPEncoderAttrH264Smart attrH264Smart;
    };
} IMPEncoderAttrRcMode;

/*
 * Vendor values: 0x02/0xfe/0x04 (T31 1.1.5.2 and 1.1.6, T40 1.3.1, T41
 * 1.2.0/1.2.5/1.2.6 - the T41 branch above already uses them). OpenIMP does
 * not translate the field, so the value that leaves the library is the value
 * that was stored. The default is written here:
 *
 *   - `codec-t40.c` sets `gop_cache.gopMode = IMP_ENC_GOP_CTRL_MODE_DEFAULT`
 *     for T31, T40 and T41 (`AL_Codec_Encode_Create` defaults).
 *
 * With the old numbers the library reported 0, which is not a value that
 * exists in the vendor enum, and a caller comparing against the vendor
 * constants saw a mode it could not name. With 0x02 the reported default is
 * the vendor `DEFAULT`. raptor-hal compiles against the vendor headers, so
 * its `switch (gopAttr.uGopCtrlMode)` in `hal_encoder.c:2259` was never
 * comparing against OpenIMP's numbers - it is the OpenIMP-side default that
 * changed.
 */
typedef enum {
    IMP_ENC_GOP_CTRL_MODE_DEFAULT = 0x02,
    IMP_ENC_GOP_CTRL_MODE_SMARTP = 0xfe,
    IMP_ENC_GOP_CTRL_MODE_PYRAMIDAL = 0x04,
    IMP_ENC_GOP_CTRL_MAX_ENUM = 0xff,
} IMPEncoderGopCtrlMode;

typedef struct {
    union {
        uint32_t uGopCtrlMode;
        IMPEncoderGopCtrlMode gopMode;
    };
    union {
        uint16_t uGopLength;
        uint16_t gopLength;
    };
    uint8_t uNotifyUserLTInter;
    uint8_t _reserved0;
    uint32_t uMaxSameSenceCnt;
    uint8_t bEnableLT;
    uint8_t _reserved1[3];
    uint32_t uFreqLT;
    uint8_t bLTRC;
    uint8_t _reserved2[3];
} IMPEncoderGopAttr;

typedef struct {
    union {
        IMPEncoderProfile eProfile;
        IMPEncoderProfile profile;
    };
    union {
        uint8_t uLevel;
        uint8_t level;
    };
    union {
        uint8_t uTier;
        uint8_t tier;
    };
    union {
        uint16_t uWidth;
        uint16_t maxPicWidth;
    };
    union {
        uint16_t uHeight;
        uint16_t maxPicHeight;
    };
    uint16_t _reserved0;
    union {
        uint32_t ePicFormat;
        uint32_t picFormat;
    };
    union {
        uint32_t eEncOptions;
        uint32_t encOptions;
    };
    union {
        uint32_t eEncTools;
        uint32_t encTools;
    };
    uint8_t _reserved1[0x14];
} IMPEncoderAttr;

typedef IMPEncoderAttr IMPEncoderAttrH264;
typedef IMPEncoderAttr IMPEncoderAttrH265;
typedef IMPEncoderAttr IMPEncoderAttrJpeg;

typedef struct {
    IMPEncoderAttrRcMode attrRcMode;
    IMPEncoderFrmRate outFrmRate;
} IMPEncoderRcAttr;

typedef struct {
    IMPEncoderAttr encAttr;
    IMPEncoderRcAttr rcAttr;
    IMPEncoderGopAttr gopAttr;
} IMPEncoderChnAttr;

typedef IMPEncoderChnAttr IMPEncoderCHNAttr;

_Static_assert(sizeof(IMPEncoderAttrRcMode) == 0x24, "IMPEncoderAttrRcMode ABI mismatch");
_Static_assert(sizeof(IMPEncoderGopAttr) == 0x18, "IMPEncoderGopAttr ABI mismatch");
_Static_assert(sizeof(IMPEncoderAttr) == 0x2c, "IMPEncoderAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, encAttr) == 0x00, "IMPEncoderChnAttr.encAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, rcAttr) == 0x2c, "IMPEncoderChnAttr.rcAttr ABI mismatch");
_Static_assert(offsetof(IMPEncoderChnAttr, gopAttr) == 0x58, "IMPEncoderChnAttr.gopAttr ABI mismatch");
/* Neither vendor header of this branch has a member after gopAttr: T31 1.1.6
 * and T40 1.3.1 both end at 112 bytes (encAttr 0x00, rcAttr 0x2c, gopAttr
 * 0x58).  The trailing bEnableIvdc word made IMP_Encoder_GetChnAttr copy 116
 * bytes and IMP_Encoder_SetDefaultParam clear 116 bytes into a caller's
 * vendor-sized struct.  bEnableIvdc exists in the T41 1.2.5/1.2.6 header only
 * (its own branch above, offset 0x78). */
_Static_assert(sizeof(IMPEncoderChnAttr) == 0x70,
               "T31/T40 IMPEncoderChnAttr ABI mismatch (vendor: 112 bytes)");
#else
/**
 * H264 CBR attributes
 */
typedef struct {
    uint32_t outFrmRate;                /**< Output frame rate */
    uint32_t maxGop;                    /**< Maximum GOP */
    uint32_t maxQp;                     /**< Maximum QP */
    uint32_t minQp;                     /**< Minimum QP */
    uint32_t iBiasLvl;                  /**< I frame bias level */
    uint32_t frmQPStep;                 /**< Frame QP step */
    uint32_t gopQPStep;                 /**< GOP QP step */
    int adaptiveMode;                   /**< Adaptive mode */
    int gopRelation;                    /**< GOP relation */
} IMPEncoderAttrH264Cbr;

/**
 * H264 VBR attributes
 */
typedef struct {
    uint32_t outFrmRate;                /**< Output frame rate */
    uint32_t maxGop;                    /**< Maximum GOP */
    uint32_t maxQp;                     /**< Maximum QP */
    uint32_t minQp;                     /**< Minimum QP */
    int staticTime;                     /**< Static time */
} IMPEncoderAttrH264Vbr;

/**
 * H264 FixQP attributes
 */
typedef struct {
    uint32_t outFrmRate;                /**< Output frame rate */
    uint32_t maxGop;                    /**< Maximum GOP */
    uint32_t qp;                        /**< QP value */
} IMPEncoderAttrH264FixQp;

/**
 * H264 rate control attributes
 */
typedef struct {
    IMPEncoderRcMode rcMode;            /**< RC mode */
    union {
        IMPEncoderAttrH264Cbr attrH264Cbr;
        IMPEncoderAttrH264Vbr attrH264Vbr;
        IMPEncoderAttrH264FixQp attrH264FixQp;
    };
} IMPEncoderAttrRcMode;

/**
 * H264 GOP attributes
 */
typedef struct {
    uint32_t gopLength;                 /**< GOP length */
    uint32_t ipQpDelta;                 /**< IP QP delta */
    IMPEncoderGopMode gopMode;          /**< GOP mode */
} IMPEncoderGopAttr;

/**
 * H264 attributes
 */
typedef struct {
    uint32_t maxPicWidth;               /**< Maximum picture width */
    uint32_t maxPicHeight;              /**< Maximum picture height */
    uint32_t bufSize;                   /**< Buffer size */
    uint32_t profile;                   /**< Profile */
} IMPEncoderAttrH264;

/**
 * H265 attributes (similar to H264)
 */
typedef IMPEncoderAttrH264 IMPEncoderAttrH265;

/**
 * JPEG attributes
 */
typedef struct {
    uint32_t maxPicWidth;               /**< Maximum picture width */
    uint32_t maxPicHeight;              /**< Maximum picture height */
    uint32_t bufSize;                   /**< Buffer size */
} IMPEncoderAttrJpeg;

/**
 * Encoder attributes
 */
typedef struct {
    IMPEncoderProfile profile;          /**< Encoder profile */
    union {
        IMPEncoderAttrH264 attrH264;
        IMPEncoderAttrH265 attrH265;
        IMPEncoderAttrJpeg attrJpeg;
    };
} IMPEncoderAttr;

/**
 * Rate control attributes
 */
typedef struct {
    IMPEncoderAttrRcMode attrRcMode;    /**< RC mode attributes */
    IMPEncoderGopAttr attrGop;          /**< GOP attributes */
    IMPEncoderFrmRate outFrmRate;       /**< Output frame rate */
} IMPEncoderRcAttr;

/**
 * Encoder channel attributes (T20/T21/T23)
 */
typedef struct {
    IMPEncoderAttr encAttr;             /**< Encoder attributes */
    IMPEncoderRcAttr rcAttr;            /**< RC attributes */
} IMPEncoderCHNAttr;

/**
 * Encoder channel attributes (T31/C100/T40/T41)
 */
typedef struct {
    IMPEncoderAttr encAttr;             /**< Encoder attributes */
    IMPEncoderRcAttr rcAttr;            /**< RC attributes */
} IMPEncoderChnAttr;
#endif

/* NAL unit types (match vendor headers) */
typedef enum {
    IMP_H264_NAL_UNKNOWN   = 0,
    IMP_H264_NAL_SLICE     = 1,
    IMP_H264_NAL_SLICE_DPA = 2,
    IMP_H264_NAL_SLICE_DPB = 3,
    IMP_H264_NAL_SLICE_DPC = 4,
    IMP_H264_NAL_SLICE_IDR = 5,
    IMP_H264_NAL_SEI       = 6,
    IMP_H264_NAL_SPS       = 7,
    IMP_H264_NAL_PPS       = 8,
    IMP_H264_NAL_AUD       = 9,
    IMP_H264_NAL_FILLER    = 12,
} IMPEncoderH264NaluType;

typedef enum {
    IMP_H265_NAL_SLICE_TRAIL_N = 0,
    IMP_H265_NAL_SLICE_TRAIL_R = 1,
    IMP_H265_NAL_SLICE_TSA_N   = 2,
    IMP_H265_NAL_SLICE_TSA_R   = 3,
    IMP_H265_NAL_SLICE_STSA_N  = 4,
    IMP_H265_NAL_SLICE_STSA_R  = 5,
    IMP_H265_NAL_SLICE_RADL_N  = 6,
    IMP_H265_NAL_SLICE_RADL_R  = 7,
    IMP_H265_NAL_SLICE_RASL_N  = 8,
    IMP_H265_NAL_SLICE_RASL_R  = 9,
    IMP_H265_NAL_SLICE_BLA_W_LP= 16,
    IMP_H265_NAL_SLICE_BLA_W_RADL=17,
    IMP_H265_NAL_SLICE_BLA_N_LP= 18,
    IMP_H265_NAL_SLICE_IDR_W_RADL=19,
    IMP_H265_NAL_SLICE_IDR_N_LP=20,
    IMP_H265_NAL_SLICE_CRA     = 21,
    IMP_H265_NAL_VPS           = 32,
    IMP_H265_NAL_SPS           = 33,
    IMP_H265_NAL_PPS           = 34,
    IMP_H265_NAL_AUD           = 35,
    IMP_H265_NAL_EOS           = 36,
    IMP_H265_NAL_EOB           = 37,
    IMP_H265_NAL_FILLER_DATA   = 38,
    IMP_H265_NAL_PREFIX_SEI    = 39,
    IMP_H265_NAL_SUFFIX_SEI    = 40,
    IMP_H265_NAL_INVALID       = 64,
} IMPEncoderH265NaluType;

/* Vendor ABI: nalType is a union of enums (int-sized) */
typedef union {
    IMPEncoderH264NaluType h264NalType;
    IMPEncoderH265NaluType h265NalType;
} IMPEncoderNalType;

typedef enum {
    IMP_ENC_SLICE_SI = 4,
    IMP_ENC_SLICE_SP = 3,
    IMP_ENC_SLICE_GOLDEN = 3,
    IMP_ENC_SLICE_I = 2,
    IMP_ENC_SLICE_P = 1,
    IMP_ENC_SLICE_B = 0,
    IMP_ENC_SLICE_CONCEAL = 6,
    IMP_ENC_SLICE_SKIP = 7,
    IMP_ENC_SLICE_REPEAT = 8,
    IMP_ENC_SLICE_MAX_ENUM,
} IMPEncoderSliceType;

#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T32)
typedef union {
    IMPEncoderH264NaluType h264Type;
    IMPEncoderH265NaluType h265Type;
} IMPEncoderDataType;

typedef struct {
    uint32_t phyAddr;
    uint32_t virAddr;
    uint32_t length;
    int64_t timestamp;
    bool frameEnd;
    IMPEncoderDataType dataType;
} IMPEncoderPack;

typedef struct {
    IMPEncoderPack *pack;
    uint32_t packCount;
    uint32_t seq;
    IMPRefType refType;
} IMPEncoderStream;

_Static_assert(offsetof(IMPEncoderPack, timestamp) == 0x10,
               "T23 IMPEncoderPack.timestamp ABI mismatch");
_Static_assert(offsetof(IMPEncoderPack, dataType) == 0x1c,
               "T23 IMPEncoderPack.dataType ABI mismatch");
_Static_assert(sizeof(IMPEncoderPack) == 0x20,
               "T23 IMPEncoderPack ABI mismatch");
_Static_assert(sizeof(IMPEncoderStream) == 0x10,
               "T23 IMPEncoderStream ABI mismatch");
#else
/* Stream pack (match newer vendor layout). */
typedef struct {
    uint32_t    offset;
    uint32_t    length;
    int64_t     timestamp;
    bool        frameEnd;
    IMPEncoderNalType   nalType;
    IMPEncoderSliceType sliceType;
} IMPEncoderPack;

typedef struct {
    int32_t  iNumBytes;
    int16_t  iQPfactor;
} IMPEncoderJpegInfo;

typedef struct {
    int32_t  iNumBytes;
    uint32_t uNumIntra;
    uint32_t uNumSkip;
    uint32_t uNumCU8x8;
    uint32_t uNumCU16x16;
    uint32_t uNumCU32x32;
    uint32_t uNumCU64x64;
    int16_t  iSliceQP;
    int16_t  iMinQP;
    int16_t  iMaxQP;
} IMPEncoderStreamInfo;

/* Encoder stream (match vendor layout) */
typedef struct {
    uint32_t        phyAddr;
    uint32_t        virAddr;
    uint32_t        streamSize;
    IMPEncoderPack *pack;
    uint32_t        packCount;
    uint32_t        seq;
    bool            isVI;
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
    union {
        IMPEncoderStreamInfo streamInfo;
        IMPEncoderJpegInfo   jpegInfo;
    };
#endif
} IMPEncoderStream;

/*
 * T40 1.3.1 and T41 1.2.6 end this structure after isVI and pad it to 28
 * bytes; only T31 1.1.6 appends the streamInfo/jpegInfo union (64 bytes).
 * OpenIMP's own T40/T41 backend writes exactly the 28-byte prefix
 * (P2_ENCODER_STREAM_ABI_SIZE in src/t40/openimp_p2_encoder.c), so the
 * public type must be 28 bytes there too -- a caller compiled against the
 * 64-byte form would hand the library 36 bytes it never touches, and would
 * read streamInfo/jpegInfo that the library never writes.
 */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
_Static_assert(sizeof(IMPEncoderStream) == 0x1c,
               "T40/T41 IMPEncoderStream ABI mismatch (vendor: 28 bytes)");
#endif
#endif

/**
 * Encoder channel statistics.  Every vendor SDK (T20/T21/T23 IMPEncoderCHNStat,
 * T31/T40/T41 IMPEncoderChnStat) uses this 6-word layout; T31 1.1.6
 * IMP_Encoder_Query stores six words (HLIL 0x84b68).
 */
typedef struct {
    bool registered;                    /**< Registered to a group */
    uint32_t leftPics;                  /**< Pictures waiting to be encoded */
    uint32_t leftStreamBytes;           /**< Bytes left in the stream buffer */
    uint32_t leftStreamFrames;          /**< Frames left in the stream buffer */
    uint32_t curPacks;                  /**< Packs of the current frame */
    uint32_t work_done;                 /**< 0: running, 1: not running */
} IMPEncoderCHNStat;                    /* vendor T10..T30, T32/T33 name */
typedef IMPEncoderCHNStat IMPEncoderChnStat;    /* vendor T31/T40/T41 name */

_Static_assert(sizeof(IMPEncoderCHNStat) == 0x18,
               "IMPEncoderCHNStat ABI mismatch");

typedef IMPEncoderCHNStat IMPEncoderChnStat;

/**
 * JPEG quality level
 */
#if defined(PLATFORM_T20)
/* T20 3.12.0 libimp: 257 bytes (Set copies and Get clears 257); the
 * table is the first 128 bytes, the other 128 are zero */
typedef struct {
    bool user_ql_en;
    uint8_t qmem_table[256];
} IMPEncoderJpegeQl;
_Static_assert(sizeof(IMPEncoderJpegeQl) == 257,
               "IMPEncoderJpegeQl T20 ABI mismatch");
#elif defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30) || \
    defined(PLATFORM_T32) || defined(PLATFORM_T41)
/* T21 1.0.33 / T23 / T30 libimp: 129 bytes; T41 1.2.x has the same form */
typedef struct {
    bool user_ql_en;
    uint8_t qmem_table[128];
} IMPEncoderJpegeQl;

_Static_assert(sizeof(IMPEncoderJpegeQl) == 129,
               "IMPEncoderJpegeQl ABI mismatch");
#else
typedef struct {
    uint32_t qmaxI;                     /**< Maximum I frame quality */
    uint32_t qminI;                     /**< Minimum I frame quality */
    uint32_t qmaxP;                     /**< Maximum P frame quality */
    uint32_t qminP;                     /**< Minimum P frame quality */
} IMPEncoderJpegeQl;
#endif

/**
 * Quantization Parameter (QP) structure
 */
typedef struct {
    uint32_t qp_i;                      /**< I frame QP */
    uint32_t qp_p;                      /**< P frame QP */
    uint32_t qp_b;                      /**< B frame QP */
} IMPEncoderQp;

/**
 * Create encoder group
 * 
 * @param encGroup Encoder group number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_CreateGroup(int encGroup);

/**
 * Destroy encoder group
 * 
 * @param encGroup Encoder group number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_DestroyGroup(int encGroup);

/**
 * Create encoder channel (T20/T21/T23)
 * 
 * @param encChn Encoder channel number
 * @param attr Channel attributes
 * @return 0 on success, negative on error
 */
int IMP_Encoder_CreateChn(int encChn, OPENIMP_ABI_CONST IMPEncoderCHNAttr *attr);

/**
 * Destroy encoder channel
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_DestroyChn(int encChn);

/**
 * Register channel to group
 * 
 * @param encGroup Encoder group number
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_RegisterChn(int encGroup, int encChn);

/**
 * Unregister channel from group
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_UnRegisterChn(int encChn);

/**
 * Start receiving pictures
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_StartRecvPic(int encChn);

/**
 * Stop receiving pictures
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_StopRecvPic(int encChn);

/**
 * Get encoded stream
 * 
 * @param encChn Encoder channel number
 * @param stream Pointer to stream structure
 * @param block Blocking mode
 * @return 0 on success, negative on error
 */
int IMP_Encoder_GetStream(int encChn, IMPEncoderStream *stream, int block);

/**
 * Release encoded stream
 * 
 * @param encChn Encoder channel number
 * @param stream Pointer to stream structure
 * @return 0 on success, negative on error
 */
int IMP_Encoder_ReleaseStream(int encChn, IMPEncoderStream *stream);

/**
 * Poll for stream availability
 * 
 * @param encChn Encoder channel number
 * @param timeoutMsec Timeout in milliseconds
 * @return 0 on success, negative on error
 */
int IMP_Encoder_PollingStream(int encChn, uint32_t timeoutMsec);

/**
 * Query channel status (T20/T21/T23)
 * 
 * @param encChn Encoder channel number
 * @param stat Pointer to status structure
 * @return 0 on success, negative on error
 */
int IMP_Encoder_Query(int encChn, IMPEncoderCHNStat *stat);

/**
 * Request IDR frame
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_RequestIDR(int encChn);

/**
 * Flush stream
 * 
 * @param encChn Encoder channel number
 * @return 0 on success, negative on error
 */
int IMP_Encoder_FlushStream(int encChn);

#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21) && !defined(PLATFORM_T23) && !defined(PLATFORM_T30)
/**
 * Set default parameters
 * 
 * @param attr Channel attributes
 * @param profile Encoder profile
 * @param rcMode Rate control mode
 * @param width Picture width
 * @param height Picture height
 * @param fpsNum FPS numerator
 * @param fpsDen FPS denominator
 * @param gopLen GOP length
 * @param maxSameSceneCnt T31/T40/T41 max-same-scene count (vendor API name)
 * @param quality Initial QP for video, or JPEG quality for JPEG profile
 * @param bitrate Target bitrate
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetDefaultParam(IMPEncoderChnAttr *attr, IMPEncoderProfile profile,
                                 IMPEncoderRcMode rcMode, int width, int height,
                                 int fpsNum, int fpsDen, int gopLen, int maxSameSceneCnt,
                                 int quality, int bitrate);
#endif

/**
 * Get channel attributes
 * 
 * @param encChn Encoder channel number
 * @param attr Pointer to channel attributes
 * @return 0 on success, negative on error
 */
int IMP_Encoder_GetChnAttr(int encChn, OPENIMP_ABI_CONST IMPEncoderChnAttr *attr);

#if !defined(PLATFORM_T32)
/**
 * Set JPEG quality
 * 
 * @param encChn Encoder channel number
 * @param attr JPEG quality attributes
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetJpegeQl(int encChn, OPENIMP_ABI_CONST IMPEncoderJpegeQl *attr);
int IMP_Encoder_GetJpegeQl(int encChn, IMPEncoderJpegeQl *attr);

/**
 * Set buffer sharing between channels (T31/C100/T40/T41)
 * 
 * @param encChn JPEG channel being configured
 * @param shareChn Shared H264/H265 channel
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetbufshareChn(int encChn, int shareChn);
#endif

#if defined(PLATFORM_T41)
/**
 * Shared AVPU bitstream buffer (T41 only)
 *
 * @param enAvpuBs 1: one bitstream buffer shared by all video channels created
 *                 afterwards (call before IMP_Encoder_CreateChn); 0: free it
 *                 (call after IMP_Encoder_DestroyChn)
 * @param avpuBsSize size of the shared buffer, 0 = default (0x23b700)
 * @return 0 on success (also when nothing changes), 0x80040100 if the buffer
 *         cannot be allocated
 */
int IMP_Encoder_SetAvpuBsShare(bool enAvpuBs, uint32_t avpuBsSize);
#endif

#if !defined(PLATFORM_T41)
/**
 * Enable/disable fisheye (T31)
 * 
 * @param encChn Encoder channel number
 * @param enable Enable flag
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetFisheyeEnableStatus(int encChn, int enable);
#endif

/**
 * Get encoder file descriptor
 *
 * @param encChn Encoder channel number
 * @return File descriptor, or negative on error
 */
int IMP_Encoder_GetFd(int encChn);

#if !defined(PLATFORM_T32)
/**
 * Set channel QP (Quantization Parameter)
 *
 * @param encChn Encoder channel number
 * @param iQP Fixed QP value
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetChnQp(int encChn, int iQP);

/**
 * Set channel GOP length
 *
 * @param encChn Encoder channel number
 * @param gopLength GOP length
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetChnGopLength(int encChn, int gopLength);

/**
 * Set channel entropy mode
 *
 * @param encChn Encoder channel number
 * @param mode Entropy mode
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetChnEntropyMode(int encChn, IMPEncoderEntropyMode mode);
#endif

/**
 * Set maximum stream count
 *
 * @param encChn Encoder channel number
 * @param cnt Maximum stream count
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetMaxStreamCnt(int encChn, int cnt);

#if !defined(PLATFORM_T32)
/**
 * Set stream buffer size
 *
 * @param encChn Encoder channel number
 * @param size Stream buffer size
 * @return 0 on success, negative on error
 */
int IMP_Encoder_SetStreamBufSize(int encChn, uint32_t size);

int IMP_Encoder_PollingModuleStream(uint32_t *encChnBitmap, uint32_t timeoutMsec);
#endif
int IMP_Encoder_SetChnResizeMode(int encChn, int en);
#if !defined(PLATFORM_T32)
int IMP_Encoder_GetChnEvalInfo(int encChn, void *info);
#endif

#if defined(PLATFORM_T32)
/* T32 2.2.0 / T33 2.0.2.1 types and calls of the vendor header that the
 * library exports (#2222): same layouts and prototypes as the vendor
 * header, checked by tests/abi (abi_probe.py) */
#define IMP_ENC_ROI_WIN_COUNT 16

typedef struct {
    bool enable;
} IMPEncoderEnIDRCfg;

typedef enum {
    IMP_ROI_QPMODE_DISABLE = 0,
    IMP_ROI_QPMODE_FIXED_QP = 1,
    IMP_ROI_QPMODE_DELTA = 2,
    IMP_ROI_QPMODE_MAX_ENUM,
} IMPEncoderQPMode;

typedef struct {
    IMPEncoderROICfg roi[IMP_ENC_ROI_WIN_COUNT];
} IMPEncoderROIAttr;

typedef struct {
    uint8_t *mapdata;
    uint32_t length;
} IMPEncoderMappingList;

typedef enum {
    IMP_MAPPINGTYPE_DIRECT,
    IMP_MAPPINGTYPE_DEVIOUS,
    IMP_MAPPINGTYPE_BUTT,
} IMPEncoderMappingType;

typedef struct {
    uint8_t *map;
    uint32_t mapSize;
    IMPEncoderMappingType type;
    int32_t reserved;
} IMPEncoderMapRoiCfg;

typedef struct {
    uint8_t *map;
    uint32_t width;
    uint32_t height;
    uint8_t foreBackMode;           /**< 0 default, 1 save bits, 2 quality */
    uint8_t markLvl;                /**< 0..3, AVBR / SMART only */
    int32_t reserved;
} IMPEncoderQpgAICfg;

typedef struct {
    bool enable;
    uint8_t level;                  /**< 0..3 */
} IMPEncoderSrdCfg;

typedef struct {
    void *outAddr;
    uint32_t outLen;
} IMPEncoderYuvOut;

typedef struct {
    IMPPayloadType type;
    IMPEncoderAttrRcMode mode;
    IMPEncoderFrmRate outFrmRate;
    uint32_t maxGop;
} IMPEncoderYuvIn;

typedef struct {
    IMPPayloadType type;
    uint32_t bufAddr;
    uint32_t bufLen;
    uint32_t strmCnt;
    uint32_t index;
    uint32_t strmAddr;
    uint32_t strmLen;
    int64_t timestamp;              /**< us */
    IMPRefType refType;
#if !defined(PLATFORM_T33)
    IMPEncoderPack *pack;           /**< T32 2.2.0 only */
    uint32_t packCount;
#endif
} IMPEncoderKernEncOut;

typedef struct {
    uint8_t aspect_ratio_info_present_flag;
    uint8_t aspect_ratio_idc;
    uint8_t overscan_info_present_flag;
    uint8_t overscan_appropriate_flag;
    uint16_t sar_width;
    uint16_t sar_height;
} IMPEncoderVuiAspectRatio;

typedef struct {
    uint8_t video_signal_type_present_flag;
    uint8_t video_format;
    uint8_t video_full_range_flag;
    uint8_t colour_description_present_flag;
    uint8_t colour_primaries;
    uint8_t transfer_characteristics;
    uint8_t matrix_coefficients;
} IMPEncoderVuiVideoSignal;

typedef struct {
    uint8_t bitstream_restriction_flag;
} IMPEncoderVuiBitstreamRestric;

typedef struct {
    uint8_t timing_info_present_flag;
    uint8_t fixed_frame_rate_flag;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
} IMPEncoderH264VuiTimeInfo;

typedef struct {
    uint32_t timing_info_present_flag;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint32_t num_ticks_poc_diff_one_minus1;
} IMPEncoderH265VuiTimeInfo;

typedef struct {
    IMPEncoderVuiAspectRatio vuiAspectRatio;
    IMPEncoderH264VuiTimeInfo vuiTimeInfo;
    IMPEncoderVuiVideoSignal vuiVideoSignal;
    IMPEncoderVuiBitstreamRestric vuiBitstreamRestric;
} IMPEncoderH264Vui;

typedef struct {
    IMPEncoderVuiAspectRatio vuiAspectRatio;
    IMPEncoderH265VuiTimeInfo vuiTimeInfo;
    IMPEncoderVuiVideoSignal vuiVideoSignal;
    IMPEncoderVuiBitstreamRestric vuiBitstreamRestric;
} IMPEncoderH265Vui;

typedef struct {
    bool enable;
    int gdrCycle;                   /**< 3..65535 */
    int gdrFrames;                  /**< 2..10 */
} IMPEncoderGDRCfg;

typedef struct {
    bool enable;
    int pskipMaxFrames;
    int pskipThr;                   /**< percent of the target bitrate */
} IMPEncoderPskipCfg;

typedef struct {
    bool enable;
    int level;                      /**< 0..3 */
} IMPEncoderMotionQuality;

_Static_assert(sizeof(IMPEncoderROIAttr) == 448, "T32 IMPEncoderROIAttr ABI mismatch");
_Static_assert(sizeof(IMPEncoderYuvIn) == 80, "T32 IMPEncoderYuvIn ABI mismatch");
#if defined(PLATFORM_T33)
_Static_assert(sizeof(IMPEncoderKernEncOut) == 48, "T33 IMPEncoderKernEncOut ABI mismatch");
#else
_Static_assert(sizeof(IMPEncoderKernEncOut) == 56, "T32 IMPEncoderKernEncOut ABI mismatch");
#endif
_Static_assert(sizeof(IMPEncoderH264Vui) == 28 && sizeof(IMPEncoderH265Vui) == 32,
               "T32 IMPEncoderH264Vui / H265Vui ABI mismatch");

int IMP_Encoder_SetChnCrop(int encChn, const IMPEncoderCropCfg *pstCropCfg);
int IMP_Encoder_GetChnCrop(int encChn, IMPEncoderCropCfg *pstCropCfg);
int IMP_Encoder_SetChnMapRoi(int encChn, IMPEncoderMapRoiCfg *pstVencMapRoiCfg,
                             IMPEncoderMappingList *list);
int IMP_Encoder_SetChnQpgAIEnable(int encChn, int enable);
int IMP_Encoder_SetChnQpgAI(int encChn, IMPEncoderQpgAICfg *pstVencQpgAICfg);
int IMP_Encoder_SetChnFrmUsedMode(int encChn,
                                  const IMPEncoderAttrFrmUsed *pfrmUsedAttr);
int IMP_Encoder_GetChnFrmUsedMode(int encChn,
                                  IMPEncoderAttrFrmUsed *pfrmUsedAttr);
int IMP_Encoder_SetChnHSkip(int encChn, const IMPEncoderAttrHSkip *phSkipAttr);
int IMP_Encoder_GetChnHSkip(int encChn, IMPEncoderAttrHSkip *phSkipAttr);
int IMP_Encoder_SetChnHSkipBlackEnhance(int encChn, const int bBlackEnhance);
int IMP_Encoder_SetIvpuBsSize(uint32_t ivpuBsSize);
int IMP_Encoder_SetSrdCfg(int encChn, const IMPEncoderSrdCfg *pstSrdCfg);
int IMP_Encoder_GetSrdCfg(int encChn, IMPEncoderSrdCfg *pstSrdCfg);
int IMP_Encoder_SetRdBufShare(int encChn, int bEnable);
int IMP_Encoder_SetMultiSectionMode(int mode, int size, int cnt);
void *IMP_Encoder_VbmAlloc(uint32_t size, uint32_t align);
void IMP_Encoder_VbmFree(void *vaddr);
intptr_t IMP_Encoder_VbmV2P(intptr_t vaddr);
intptr_t IMP_Encoder_VbmP2V(intptr_t paddr);
int IMP_Encoder_YuvInit(void **h, int inWidth, int inHeight,
                        IMPEncoderYuvIn *encIn);
int IMP_Encoder_YuvEncode(void *h, IMPFrameInfo frame,
                          IMPEncoderYuvOut *encOut);
int IMP_Encoder_YuvExit(void *h);
int IMP_Encoder_InputJpege(uint8_t *src, uint8_t *dst, int src_w, int src_h,
                           int q, int *stream_length);
int IMP_Encoder_MultiProcessInit(void);
void IMP_Encoder_MultiProcessExit(void);
void *IMP_Encoder_VbmAlloc_Ex(uint32_t size, uint32_t align);
void IMP_Encoder_VbmFree_Ex(void *vaddr);
int IMP_Encoder_YuvInit_Ex(int *h, int inWidth, int inHeight,
                           IMPEncoderYuvIn *encIn);
int IMP_Encoder_YuvEncode_Ex(int h, IMPFrameInfo frame,
                             IMPEncoderYuvOut *encOut);
int IMP_Encoder_YuvExit_Ex(int h);
int IMP_Encoder_InputJpege_Ex(uint8_t *src, uint8_t *dst, int src_w, int src_h,
                              int q, int *stream_length);
int IMP_Encoder_KernEnc_Stop(void);
int IMP_Encoder_KernEnc_GetStream(int encChn, IMPEncoderKernEncOut *encOut);
int IMP_Encoder_KernEnc_Release(int encChn);
int IMP_Encoder_KernEnc_GetStatus(int encChn, int *enable);
int IMP_Encoder_SetH264Vui(int encChn, const IMPEncoderH264Vui *pstH264Vui);
int IMP_Encoder_GetH264Vui(int encChn, IMPEncoderH264Vui *pstH264Vui);
int IMP_Encoder_SetH265Vui(int encChn, const IMPEncoderH265Vui *pstH265Vui);
int IMP_Encoder_GetH265Vui(int encChn, IMPEncoderH265Vui *pstH265Vui);
#if !defined(PLATFORM_T33)
/* T32 2.2.0 only (not in the T33 2.0.2.1 header) */
int IMP_Encoder_SetAutoVui(int encChn, int bEnable);
#endif
int IMP_Encoder_SetGDRCfg(int encChn, const IMPEncoderGDRCfg *pstGDRCfg);
int IMP_Encoder_GetGDRCfg(int encChn, IMPEncoderGDRCfg *pstGDRCfg);
int IMP_Encoder_RequestGDR(int encChn, int gdrFrames);
int IMP_Encoder_SetPskipCfg(int encChn, const IMPEncoderPskipCfg *pstPskipCfg);
int IMP_Encoder_GetPskipCfg(int encChn, IMPEncoderPskipCfg *pstPskipCfg);
int IMP_Encoder_RequestPskip(int encChn);
int IMP_Encoder_SetJpegMultiSectionMode(int mode, int size, int cnt);
int IMP_Encoder_SetMotionQualityEnable(int encChn, int enable);
int IMP_Encoder_SetMotionQuality(int encChn,
                                 const IMPEncoderMotionQuality *pstMotionQuality);
int IMP_Encoder_GetMotionQuality(int encChn,
                                 IMPEncoderMotionQuality *pstMotionQuality);
#endif /* PLATFORM_T32 */

#if !defined(PLATFORM_T32)
/* Additional encoder functions (raptor-hal parity) */
int IMP_Encoder_GetStreamBufSize(int encChn, uint32_t *size);
#endif
int IMP_Encoder_GetMaxStreamCnt(int encChn, int *cnt);
int IMP_Encoder_SetChnFrmRate(int encChn, const IMPEncoderFrmRate *rate);
int IMP_Encoder_GetChnFrmRate(int encChn, IMPEncoderFrmRate *rate);
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T32)
int IMP_Encoder_SetGOPSize(int encChn, const IMPEncoderGOPSizeCfg *gop);
#if defined(PLATFORM_T32)
int IMP_Encoder_GetGOPSize(int encChn, IMPEncoderGOPSizeCfg *cfg);
#endif
int IMP_Encoder_SetChnColor2Grey(int encChn,
                                const IMPEncoderColor2GreyCfg *config);
int IMP_Encoder_GetChnColor2Grey(int encChn,
                                IMPEncoderColor2GreyCfg *config);
#if defined(PLATFORM_T32)
/* vendor 2.x: all IMP_ENC_ROI_WIN_COUNT (16) regions in one call */
int IMP_Encoder_SetChnROI(int encChn, const IMPEncoderROIAttr *pstVencRoiAttr);
int IMP_Encoder_GetChnROI(int encChn, IMPEncoderROIAttr *pstVencRoiAttr);
#else
int IMP_Encoder_SetChnROI(int encChn, const IMPEncoderROICfg *config);
int IMP_Encoder_GetChnROI(int encChn, IMPEncoderROICfg *config);
#endif
int IMP_Encoder_SetChnDenoise(int encChn,
                             const IMPEncoderAttrDenoise *config);
int IMP_Encoder_GetChnDenoise(int encChn,
                             IMPEncoderAttrDenoise *config);
int IMP_Encoder_InsertUserData(int encChn, void *data, uint32_t size);
int IMP_Encoder_SetMbRC(int encChn, int enable);
int IMP_Encoder_GetMbRC(int encChn, int *enable);
int IMP_Encoder_SetSuperFrameCfg(int encChn,
                                const IMPEncoderSuperFrmCfg *config);
int IMP_Encoder_GetSuperFrameCfg(int encChn,
                                IMPEncoderSuperFrmCfg *config);
int IMP_Encoder_SetH264TransCfg(int encChn,
                               const IMPEncoderH264TransCfg *config);
int IMP_Encoder_GetH264TransCfg(int encChn,
                               IMPEncoderH264TransCfg *config);
int IMP_Encoder_SetH265TransCfg(int encChn,
                               const IMPEncoderH265TransCfg *config);
int IMP_Encoder_GetH265TransCfg(int encChn,
                               IMPEncoderH265TransCfg *config);
int IMP_Encoder_SetQpgMode(int encChn, const IMPEncoderQpgMode *mode);
int IMP_Encoder_GetQpgMode(int encChn, IMPEncoderQpgMode *mode);
#endif
int IMP_Encoder_SetChnAttrRcMode(int encChn, OPENIMP_ABI_CONST IMPEncoderAttrRcMode *rcMode);
int IMP_Encoder_GetChnAttrRcMode(int encChn, IMPEncoderAttrRcMode *rcMode);
#if !defined(PLATFORM_T32)
int IMP_Encoder_GetChnGopAttr(int encChn, IMPEncoderGopAttr *gopAttr);
int IMP_Encoder_SetChnGopAttr(int encChn, OPENIMP_ABI_CONST IMPEncoderGopAttr *gopAttr);
#endif
int IMP_Encoder_SetChnBitRate(int encChn, int bitrate, int bitrateMax);
int IMP_Encoder_SetPool(int encChn, int poolId);
int IMP_Encoder_GetPool(int encChn);
#if defined(PLATFORM_T31) || defined(PLATFORM_T32)
int IMP_Encoder_ClearPoolId(int encChn);
#endif
int IMP_Encoder_SetChnQpBounds(int encChn, int minQp, int maxQp);
int IMP_Encoder_SetChnQpBoundsPerFrame(int encChn, int minQpI, int maxQpI,
                                      int minQpP, int maxQpP);
int IMP_Encoder_SetChnMaxPictureSize(int encChn, uint32_t maxPictureSizeI,
                                    uint32_t maxPictureSizeP);
#if !defined(PLATFORM_T32)
int IMP_Encoder_SetChnQpIPDelta(int encChn, int delta);
#endif
#if defined(PLATFORM_T32)
/* T32 (vendor 2.x): JPEG quality as jpegQp 0..98 (higher = better),
 * stream buffer size for JPEG channels created afterwards */
int IMP_Encoder_SetJpegQp(int encChn, int jpegQp);
int IMP_Encoder_GetJpegQp(int encChn, int *jpegQp);
int IMP_Encoder_SetJpegBsSize(uint32_t jpegBsSize);
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T32)
int IMP_Encoder_GetChnEncType(int encChn, IMPPayloadType *encType);
#else
int IMP_Encoder_GetChnEncType(int encChn, IMPEncoderEncType *encType);
#endif
#if defined(PLATFORM_T31)
#if !defined(PLATFORM_T32)
int IMP_Encoder_GetChnAveBitrate(int encChn, IMPEncoderStream *stream,
                                 int frames, double *bitrate);
#endif
#else
#if !defined(PLATFORM_T32)
int IMP_Encoder_GetChnAveBitrate(int encChn, IMPEncoderStream *stream,
                                 int frames, int *bitrate);
#endif
#endif

#if defined(PLATFORM_T23)
/* T23 1.3.0 unbound ("input YUV") encoder and its buffer helpers. */
typedef struct {
    IMPPayloadType type;            /**< Encoding type (H264 only) */
    IMPEncoderAttrRcMode mode;      /**< Rate control */
    IMPEncoderFrmRate outFrmRate;   /**< Frame rate */
    uint32_t maxGop;                /**< GOP length */
} IMPEncoderYuvIn;

typedef struct {
    void *outAddr;                  /**< Caller's output buffer */
    uint32_t outLen;                /**< In: capacity, out: AU length */
} IMPEncoderYuvOut;

int IMP_Encoder_YuvInit(void **h, int inWidth, int inHeight,
                        IMPEncoderYuvIn *encIn);
int IMP_Encoder_YuvEncode(void *h, IMPFrameInfo frame,
                          IMPEncoderYuvOut *encOut);
int IMP_Encoder_YuvExit(void *h);
int IMP_Encoder_YuvRequestIDR(void *h);
void *IMP_Encoder_VbmAlloc(uint32_t size, uint32_t align);
void IMP_Encoder_VbmFree(void *vaddr);
intptr_t IMP_Encoder_VbmV2P(intptr_t vaddr);
intptr_t IMP_Encoder_VbmP2V(intptr_t paddr);
int IMP_Encoder_InputJpege(uint8_t *src, uint8_t *dst, int src_w, int src_h,
                           int q, int *stream_length);

/* T23 1.3.0 channel extras. */
typedef struct {
    bool enable;                    /**< Gradual decoder refresh on/off */
    int gdrCycle;                   /**< GDR period in frames (>= 3) */
    int gdrFrames;                  /**< Frames one refresh spans (2..10) */
} IMPEncoderGDRCfg;

int IMP_Encoder_SetChnCrop(int encChn, const IMPEncoderCropCfg *cfg);
int IMP_Encoder_GetChnCrop(int encChn, IMPEncoderCropCfg *cfg);
int IMP_Encoder_YuvSetCrop(void *h, IMPEncoderCropCfg *cfg);
int IMP_Encoder_YuvGetCrop(void *h, IMPEncoderCropCfg *cfg);
int IMP_Encoder_SetChnHSkip(int encChn, const IMPEncoderAttrHSkip *attr);
int IMP_Encoder_GetChnHSkip(int encChn, IMPEncoderAttrHSkip *attr);
int IMP_Encoder_SetChnHSkipBlackEnhance(int encChn, const int bBlackEnhance);
int IMP_Encoder_SetChnFrmUsedMode(int encChn, const IMPEncoderAttrFrmUsed *attr);
int IMP_Encoder_GetChnFrmUsedMode(int encChn, IMPEncoderAttrFrmUsed *attr);
int IMP_Encoder_GetGOPSize(int encChn, IMPEncoderGOPSizeCfg *cfg);
int IMP_Encoder_SetChangeRef(int encChn, int bEnable);
int IMP_Encoder_GetChangeRef(int encChn, int *bEnable);
#if !defined(PLATFORM_T41)
int IMP_Encoder_SetFisheyeEnableStatus(int encChn, int enable);
#endif
int IMP_Encoder_GetFisheyeEnableStatus(int encChn, int *enable);
int IMP_Encoder_Setframelossthd(int encChn, uint32_t framelossthd);
int IMP_Encoder_Getframelossthd(int encChn, uint32_t *framelossthd);
int IMP_Encoder_GetChnMaxPictureSize(int encChn, uint32_t *maxPictureSizeI,
                                    uint32_t *maxPictureSizeP);
int IMP_Encoder_SetMultiSectionMode(int mode, int size, int cnt);
int IMP_Encoder_SetGDRCfg(int encChn, const IMPEncoderGDRCfg *cfg);
int IMP_Encoder_GetGDRCfg(int encChn, IMPEncoderGDRCfg *cfg);
int IMP_Encoder_RequestGDR(int encChn, int gdrFrames);
int IMP_Encoder_SetChnInitQP(int encChn, uint32_t initQP);
int IMP_Encoder_SetPoolSize(int size);
int IMP_Encoder_SetRdBufShare(int encChn, int enable);
int IMP_Encoder_EnableAllNCUDenoise(void);
int IMP_Encoder_DisableAllNCUDenoise(void);
#elif defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* T40 1.3.1 / T41 1.2.6 unbound ("input YUV") encoder: frames the caller
 * produced (NV12 in rmem, e.g. from IMP_Encoder_VbmAlloc) are encoded
 * synchronously into the caller's buffer outAddr; outLen returns the
 * access-unit length. */
typedef struct {
    void *outAddr;                  /**< Caller's output buffer */
    uint32_t outLen;                /**< Out: AU length (in: capacity, OpenIMP) */
} IMPEncoderYuvOut;

typedef struct {
    IMPEncoderEncType type;         /**< AVC, HEVC or JPEG */
    IMPEncoderRcMode mode;          /**< Rate-control mode */
    uint16_t frameRate;             /**< Frames per second */
    uint16_t gopLength;             /**< GOP length */
    uint32_t targetBitrate;         /**< kbit/s */
    uint32_t maxBitrate;            /**< kbit/s */
    int16_t initQp;                 /**< Initial QP (JPEG: the QP) */
    uint16_t minQp;
    uint16_t maxQp;
    uint32_t maxPictureSize;        /**< kbit */
#if defined(PLATFORM_T41)
    bool useUserBuf;                /**< Stream buffer from userBuf_vaddr */
    uint32_t userBuf_vaddr;         /**< rmem (VbmAlloc) address */
#endif
} IMPEncoderYuvIn;

int IMP_Encoder_YuvInit(void **h, int inWidth, int inHeight,
                        IMPEncoderYuvIn *encIn);
int IMP_Encoder_YuvEncode(void *h, IMPFrameInfo frame,
                          IMPEncoderYuvOut *encOut);
int IMP_Encoder_YuvExit(void *h);
void *IMP_Encoder_VbmAlloc(uint32_t size, uint32_t align);
void IMP_Encoder_VbmFree(void *vaddr);
intptr_t IMP_Encoder_VbmV2P(intptr_t vaddr);
intptr_t IMP_Encoder_VbmP2V(intptr_t paddr);
#if defined(PLATFORM_T41)
int IMP_Encoder_YuvInit_Ex(int *h, int inWidth, int inHeight,
                           IMPEncoderYuvIn *encIn);
int IMP_Encoder_YuvEncode_Ex(int h, IMPFrameInfo frame,
                             IMPEncoderYuvOut *encOut);
int IMP_Encoder_YuvExit_Ex(int h);
void *IMP_Encoder_VbmAlloc_Ex(uint32_t size, uint32_t align);
void IMP_Encoder_VbmFree_Ex(void *vaddr);
int IMP_Encoder_InputJpege(uint8_t *src, uint8_t *dst, int src_w, int src_h,
                           int q, int *stream_length);
int IMP_Encoder_InputJpege_Ex(uint8_t *src, uint8_t *dst, int src_w,
                              int src_h, int q, int *stream_length);
int IMP_Encoder_SetIvpuBsSize(uint32_t ivpuBsSize);
int IMP_Encoder_SetAvpuJpegQp(int encChn, int jpegQp);
#endif
#endif

#if defined(PLATFORM_T20)
/* T10/T20 3.12.0 (the 3.9.0 library: IMP_Encoder_Set/GetChnH264Demask, same functions) */
int IMP_Encoder_SetChnDemask(int encChn, const IMPEncoderAttrDemask *attr);
int IMP_Encoder_GetChnDemask(int encChn, IMPEncoderAttrDemask *attr);
int IMP_Encoder_SetChnH264Demask(int encChn, const IMPEncoderAttrDemask *attr);
int IMP_Encoder_GetChnH264Demask(int encChn, IMPEncoderAttrDemask *attr);
#endif

#if (defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30)) && !defined(PLATFORM_T23)
/* T20 3.12.0 / T21 1.0.33 / T30 1.0.5: run-time HSkip attribute (T21: IDR period maxSameSceneCnt) */
int IMP_Encoder_SetChnHSkip(int encChn, const IMPEncoderAttrHSkip *attr);
int IMP_Encoder_GetChnHSkip(int encChn, IMPEncoderAttrHSkip *attr);
#endif

#if defined(PLATFORM_T20)
/* T20 3.12.0 (T10 too): trigger level and new max QP of the rate control */
int IMP_Encoder_SetChnRcTrigLevel(int encChn, float level, int mode);
#endif

#if defined(PLATFORM_T30) && !defined(PLATFORM_T21) && !defined(PLATFORM_T23)
/* T30 1.0.5 channel bookkeeping calls (same code as T21 1.0.33) */
int IMP_Encoder_SetChnHSkipBlackEnhance(int encChn, const int bBlackEnhance);
int IMP_Encoder_SetChnFrmUsedMode(int encChn, const IMPEncoderAttrFrmUsed *attr);
int IMP_Encoder_GetChnFrmUsedMode(int encChn, IMPEncoderAttrFrmUsed *attr);
int IMP_Encoder_GetGOPSize(int encChn, IMPEncoderGOPSizeCfg *cfg);
int IMP_Encoder_SetChangeRef(int encChn, int bEnable);
int IMP_Encoder_GetChangeRef(int encChn, int *bEnable);
#if !defined(PLATFORM_T41)
int IMP_Encoder_SetFisheyeEnableStatus(int encChn, int enable);
#endif
int IMP_Encoder_GetFisheyeEnableStatus(int encChn, int *enable);
int IMP_Encoder_SetPoolSize(int size);
int IMP_Encoder_SetChnRcTrigLevel(int encChn, float level, int mode);
#endif

#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* Encoder ROI, vendor T40/T41 API (T41 1.2.6 imp_encoder.h): up to 10
 * windows in pixels.  T41: a relative QP per window (-26..25); absolute QP
 * is "not supported" in the vendor header and is refused.  T31 has no ROI
 * in the vendor library: there it is an OpenIMP-only extension
 * (docs/OPENIMP_BEYOND_VENDOR.md, docs/ROI.md) that also takes absolute QP
 * (0..51) and relative QP -32..31. */
#define IMP_ENC_ROI_WIN_COUNT 10

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} IMPEncoderRoiRect;

typedef enum {
    IMP_ROI_QPMODE_DELTA = 0,
    IMP_ROI_QPMODE_FIXED_QP = 1,
    IMP_ROI_QPMODE_MAX_ENUM,
} IMPEncoderQPMode;

typedef struct {
    bool enable;
    IMPEncoderRoiRect rect;
    IMPEncoderQPMode mode;
    int8_t qp;
} IMPEncoderRoiWin;

typedef struct {
    IMPEncoderRoiWin st_roi[IMP_ENC_ROI_WIN_COUNT];
} IMPEncoderRoiAttr;

int IMP_Encoder_SetChnRoiAttr(int encChn, IMPEncoderRoiAttr *roiAttr);
int IMP_Encoder_GetChnRoiAttr(int encChn, IMPEncoderRoiAttr *roiAttr);
#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* T41 1.2.6 / T40 1.3.1 map ROI: one byte per 16x16 block (AVC), low 2 bits the mode
 * (0 none, 1 `Quality`, 2 relative with a 6-bit two's complement delta in
 * the high bits).  Like SetChnRoiAttr it is on by default (OPENIMP_T41_ROI=0 or OPENIMP_T40_ROI=0 turn it off). */
typedef struct {
    uint8_t *map;
    int mapSize;
    IMPEncoderQPMode mode;
    int8_t Quality;
    int32_t reserved;
} IMPEncoderMapRoiAttr;

int IMP_Encoder_SetChnMapRoi(int encChn, IMPEncoderMapRoiAttr *pstMapRoi);
#endif

#if defined(PLATFORM_T40)
/* T40 1.3.1: user_data_unregistered SEI per channel (src/t40/t40_sei.h) */
typedef enum {
    IMP_ENC_SEI_MODE_NONE = 0x00,   /* no SEI */
    IMP_ENC_SEI_MODE_INTRA = 0x01,  /* SEI in front of intra pictures */
    IMP_ENC_SEI_MODE_ALL = 0x02,    /* SEI in front of every picture */
} IMPEncoderSEIMode;

typedef struct {
    IMPEncoderSEIMode SeiMode;
    uint8_t *uuid;                  /* 16 bytes */
    uint8_t *userData;
    uint8_t userDataSize;           /* at most 128 */
} IMPEncoderSeiAttr;

int IMP_Encoder_SetChnSeiAttr(int encChn, IMPEncoderSeiAttr *SeiAttr);
int IMP_Encoder_GetChnSeiAttr(int encChn, IMPEncoderSeiAttr *SeiAttr);
int IMP_Encoder_SetFrameRelease(int encChn, int num, int den);
#endif

/* the rest of the vendor interface of this SoC */
#define OPENIMP_ABI_PART_IMP_ENCODER
#include "openimp_abi.h"
#undef OPENIMP_ABI_PART_IMP_ENCODER

#ifdef __cplusplus
}
#endif

#endif /* __IMP_ENCODER_H__ */
