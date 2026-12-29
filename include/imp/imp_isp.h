/**
 * IMP ISP (Image Signal Processor) Module
 *
 * ISP control, sensor management, and image tuning
 */

#ifndef __IMP_ISP_H__
#define __IMP_ISP_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "imp_common.h"
#include <stdbool.h>
#include <stddef.h>

/**
 * ISP running mode
 */
typedef enum {
    IMPISP_RUNNING_MODE_DAY = 0,        /**< Day mode */
    IMPISP_RUNNING_MODE_NIGHT = 1,      /**< Night mode */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    IMPISP_RUNNING_MODE_CUSTOM = 2,     /**< Custom mode */
#endif
    IMPISP_RUNNING_MODE_BUTT,           /**< Number of modes */
} IMPISPRunningMode;

/**
 * ISP tuning operation mode
 */
typedef enum {
    IMPISP_TUNING_OPS_MODE_DISABLE = 0, /**< Disable */
    IMPISP_TUNING_OPS_MODE_ENABLE = 1,  /**< Enable */
    IMPISP_TUNING_OPS_MODE_BUTT,        /**< Number of modes */
} IMPISPTuningOpsMode;

typedef enum {
    IMPISP_TUNING_OPS_TYPE_AUTO = 0,
    IMPISP_TUNING_OPS_TYPE_MANUAL = 1,
#if defined(PLATFORM_T20)
    IMPISP_TUNING_OPS_TYPE_RANGE,
#endif
    IMPISP_TUNING_OPS_TYPE_BUTT,
} IMPISPTuningOpsType;

typedef enum {
    IMPISP_DRC_MANUAL = 0,
    IMPISP_DRC_UNLIMIT,
    IMPISP_DRC_HIGH,
    IMPISP_DRC_MEDIUM,
    IMPISP_DRC_LOW,
    IMPISP_DRC_DISABLE,
#if defined(PLATFORM_T20)
    IMPISP_DRC_RANGE,
#endif
} IMPISPDrcMode;

typedef struct {
    IMPISPDrcMode mode;
    unsigned char drc_strength;
#if defined(PLATFORM_T20)
    /* T20 3.12.0 header: range members before slop_*, 16 bytes */
    unsigned char dval_max;
    unsigned char dval_min;
#endif
    unsigned char slop_max;
    unsigned char slop_min;
    unsigned short black_level;
    unsigned short white_level;
} IMPISPDrcAttr;

typedef struct {
    IMPISPTuningOpsMode enable;
    IMPISPTuningOpsType type;
    unsigned char sinter_strength;
#if defined(PLATFORM_T20)
    unsigned char sval_max;
    unsigned char sval_min;
#endif
} IMPISPSinterDenoiseAttr;

typedef enum {
    IMPISP_TEMPER_DISABLE = 0,
    IMPISP_TEMPER_AUTO,
    IMPISP_TEMPER_MANUAL,
#if defined(PLATFORM_T20)
    IMPISP_TEMPER_RANGE,
#endif
} IMPISPTemperMode;

typedef struct imp_isp_temper_denoise_attr {
    IMPISPTemperMode type;
    unsigned char temper_strength;
#if defined(PLATFORM_T20)
    unsigned char tval_max;
    unsigned char tval_min;
#endif
} IMPISPTemperDenoiseAttr;

#if defined(PLATFORM_T20)
_Static_assert(sizeof(IMPISPDrcAttr) == 16 &&
               offsetof(IMPISPDrcAttr, dval_max) == 5 &&
               offsetof(IMPISPDrcAttr, slop_max) == 7 &&
               offsetof(IMPISPDrcAttr, black_level) == 10 &&
               offsetof(IMPISPDrcAttr, white_level) == 12,
               "T20 IMPISPDrcAttr ABI mismatch");
_Static_assert(sizeof(IMPISPSinterDenoiseAttr) == 12 &&
               offsetof(IMPISPSinterDenoiseAttr, sval_min) == 10,
               "T20 IMPISPSinterDenoiseAttr ABI mismatch");
_Static_assert(sizeof(IMPISPTemperDenoiseAttr) == 8 &&
               offsetof(IMPISPTemperDenoiseAttr, tval_min) == 6,
               "T20 IMPISPTemperDenoiseAttr ABI mismatch");
#else
_Static_assert(sizeof(IMPISPDrcAttr) == 0xc,
               "T21 IMPISPDrcAttr ABI mismatch");
_Static_assert(sizeof(IMPISPSinterDenoiseAttr) == 0xc,
               "T21 IMPISPSinterDenoiseAttr ABI mismatch");
_Static_assert(sizeof(IMPISPTemperDenoiseAttr) == 0x8,
               "T21 IMPISPTemperDenoiseAttr ABI mismatch");

#endif

/**
 * Anti-flicker attribute: an enum passed by value on the T10..T31 SoCs, a
 * structure (mode, frequency in Hz) passed by pointer on T32/T33/T40/T41
 */
#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
typedef enum {
    IMPISP_ANTIFLICKER_DISABLE_MODE,    /**< Off */
    IMPISP_ANTIFLICKER_NORMAL_MODE,     /**< Never below one flicker period */
    IMPISP_ANTIFLICKER_AUTO_MODE,       /**< Shorter times allowed */
    IMPISP_ANTIFLICKER_BUTT,            /**< Number of modes */
} IMPISPAntiflickerMode;

#if defined(PLATFORM_T32)
typedef enum {
    IMPISP_ANTIFLICKER_FREQ_50HZ = 50,
    IMPISP_ANTIFLICKER_FREQ_60HZ = 60,
    IMPISP_ANTIFLICKER_FREQ_BUTT,
} IMPISPAntiflickerFreq;
#endif

typedef struct {
    IMPISPAntiflickerMode mode;
#if defined(PLATFORM_T32)
    IMPISPAntiflickerFreq freq;
#else
    uint8_t freq;                       /**< Hz */
#endif
} IMPISPAntiflickerAttr;
#else
typedef enum {
    IMPISP_ANTIFLICKER_DISABLE = 0,     /**< Disable anti-flicker */
    IMPISP_ANTIFLICKER_50HZ = 1,        /**< 50Hz */
    IMPISP_ANTIFLICKER_60HZ = 2,        /**< 60Hz */
    IMPISP_ANTIFLICKER_BUTT,            /**< Number of modes */
} IMPISPAntiflickerAttr;
#endif

#if !defined(PLATFORM_T32) && !defined(PLATFORM_T40) && !defined(PLATFORM_T41) /* they have IMPISPWBAttr, IMPISPAEExprInfo */
/**
 * White balance mode (vendor imp_isp.h). IMP_ISP_Tuning_SetWB passes the
 * mode to the ISP driver, which applies it: 2..8 are presets with fixed
 * R/B gains, MANUAL uses rgain/bgain, CUSTOM (T21/T23/T31, not T20/T30)
 * scales the automatic result by (gain + 64) / 64.
 */
enum isp_core_wb_mode {
    ISP_CORE_WB_MODE_AUTO = 0,          /**< Auto */
    ISP_CORE_WB_MODE_MANUAL,            /**< Manual: rgain/bgain */
    ISP_CORE_WB_MODE_DAY_LIGHT,         /**< Daylight */
    ISP_CORE_WB_MODE_CLOUDY,            /**< Cloudy */
    ISP_CORE_WB_MODE_INCANDESCENT,      /**< Incandescent */
    ISP_CORE_WB_MODE_FLOURESCENT,       /**< Fluorescent */
    ISP_CORE_WB_MODE_TWILIGHT,          /**< Twilight */
    ISP_CORE_WB_MODE_SHADE,             /**< Shade */
    ISP_CORE_WB_MODE_WARM_FLOURESCENT,  /**< Warm fluorescent */
    ISP_CORE_WB_MODE_CUSTOM,            /**< Custom: relative to auto */
};

/**
 * White balance mode, OpenIMP names for the first two values; the field
 * takes every enum isp_core_wb_mode value.
 */
typedef enum isp_core_wb_mode IMPISPWBMode;
#define IMPISP_WB_MODE_AUTO ISP_CORE_WB_MODE_AUTO       /**< Auto white balance */
#define IMPISP_WB_MODE_MANUAL ISP_CORE_WB_MODE_MANUAL   /**< Manual white balance */

/**
 * White balance structure
 *
 * T10/T20: rgain/bgain are 16 bit here, as in the vendor header, but the ISP
 * kernel (vendor and open) stores them as 8-bit SYSTEM_AWB_RED/BLUE_GAIN
 * (Q7, 128 = 1.0, 0..255 = 0..2x): larger values keep only the low 8 bits
 * (300 -> 44).  Callers clamp to 255.  GetWB reports the same Q7 gains.
 */
typedef struct isp_core_wb_attr {
    IMPISPWBMode mode;                  /**< WB mode (enum isp_core_wb_mode) */
    uint16_t rgain;                     /**< Red gain */
    uint16_t bgain;                     /**< Blue gain */
} IMPISPWB;
#endif

/**
 * EV (Exposure Value) attributes
 */
typedef struct {
    uint32_t ev;                        /**< Exposure value */
    uint32_t expr_us;                   /**< Exposure time */
    uint32_t ev_log2;                   /**< Exposure value, log2 */
    uint32_t again;                     /**< Analog gain */
    uint32_t dgain;                     /**< Digital gain */
    uint32_t gain_log2;                 /**< Gain, log2 */
} IMPISPEVAttr;

#if !defined(PLATFORM_T32) && !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
enum isp_core_expr_mode {
    ISP_CORE_EXPR_MODE_AUTO = 0,
    ISP_CORE_EXPR_MODE_MANUAL = 1,
};

enum isp_core_expr_unit {
    ISP_CORE_EXPR_UNIT_LINE = 0,
    ISP_CORE_EXPR_UNIT_US = 1,
};

typedef union isp_core_expr_attr {
    struct {
        enum isp_core_expr_mode mode;
        enum isp_core_expr_unit unit;
        uint16_t time;
    } s_attr;
    struct {
        enum isp_core_expr_mode mode;
        uint16_t integration_time;
        uint16_t integration_time_min;
        uint16_t integration_time_max;
        uint16_t one_line_expr_in_us;
    } g_attr;
} IMPISPExpr;
#endif

typedef struct {
    unsigned int at_list[10];
} IMPISPAETargetList;

/**
 * Bypass bits of the ISP modules (IMP_ISP_Tuning_Set/GetModuleControl).  The
 * library hands the word to the driver, so the bit order is the one of the
 * SoC's ISP (vendor headers; T10/T20/T30 have none and use the T31 names).
 * T33: these names are the T32 order; the library converts to the T33 word, as
 * the vendor library does.  There bits 20 (DECMP) to 31 have no effect in Set.
 */
typedef union {
    unsigned int key;
    struct {
#if defined(PLATFORM_T32)
        unsigned int bitBypassDPC : 1;
        unsigned int bitBypassGIB : 1;
        unsigned int bitBypassLSC : 1;
        unsigned int bitBypassAWBG : 1;
        unsigned int bitBypassTMO : 1;
        unsigned int bitBypassDMSC : 1;
        unsigned int bitBypassCCM : 1;
        unsigned int bitBypassGAMMA : 1;
        unsigned int bitBypassDEFOG : 1;
        unsigned int bitBypassCSC : 1;
        unsigned int bitBypassLCE : 1;
        unsigned int bitBypassMDNS : 1;
        unsigned int bitBypassYDNS : 1;
        unsigned int bitBypassBCSH : 1;
        unsigned int bitBypassCLM : 1;
        unsigned int bitBypassYSP : 1;
        unsigned int bitBypassSDNS : 1;
        unsigned int bitBypassCDNS : 1;
        unsigned int bitBypassCSCCR : 1;
        unsigned int bitBypassRDNS : 1;
        unsigned int bitBypassDECMP : 1;
        unsigned int bitRsv0 : 1;
        unsigned int bitBypassWDR : 1;
        unsigned int bitRsv1 : 9;
#elif defined(PLATFORM_T40) || defined(PLATFORM_T41)
        unsigned int bitBypassBLC : 1;
        unsigned int bitBypassLSC : 1;
        unsigned int bitBypassAWB0 : 1;
        unsigned int bitBypassWDR : 1;
        unsigned int bitBypassDPC : 1;
        unsigned int bitBypassGIB : 1;
        unsigned int bitBypassAWB1 : 1;
        unsigned int bitBypassADR : 1;
        unsigned int bitBypassDMSC : 1;
        unsigned int bitBypassCCM : 1;
        unsigned int bitBypassGAMMA : 1;
        unsigned int bitBypassDEFOG : 1;
        unsigned int bitBypassCSC : 1;
        unsigned int bitBypassMDNS : 1;
        unsigned int bitBypassYDNS : 1;
        unsigned int bitBypassBCSH : 1;
        unsigned int bitBypassCLM : 1;
        unsigned int bitBypassYSP : 1;
        unsigned int bitBypassSDNS : 1;
        unsigned int bitBypassCDNS : 1;
        unsigned int bitBypassHLDC : 1;
        unsigned int bitBypassLCE : 1;
#if defined(PLATFORM_T41)
        unsigned int bitBypassTMO : 1;
        unsigned int bitBypassIRDPC : 1;
        unsigned int bitBypassIRGAMMA : 1;
        unsigned int bitRsv : 7;
#else
        unsigned int bitRsv : 10;
#endif
#elif defined(PLATFORM_T21) && !defined(PLATFORM_T20)
        unsigned int bitBypassDPC : 1;
        unsigned int bitBypassGIB : 1;
        unsigned int bitBypassLSC : 1;
        unsigned int bitBypassAWB : 1;
        unsigned int bitBypassADR : 1;
        unsigned int bitBypassDMSC : 1;
        unsigned int bitBypassCCM : 1;
        unsigned int bitBypassGAMMA : 1;
        unsigned int bitBypassDEFOG : 1;
        unsigned int bitBypassCLM : 1;
        unsigned int bitBypassYSHARPEN : 1;
        unsigned int bitBypassMDNS : 1;
        unsigned int bitBypassSDNS : 1;
        unsigned int bitBypassHLDC : 1;
        unsigned int bitBypassTP : 1;
        unsigned int bitBypassFONT : 1;
        unsigned int bitRsv : 15;
        unsigned int bitRsv2 : 1;
#else
        unsigned int bitBypassBLC : 1;
        unsigned int bitBypassGIB : 1;
        unsigned int bitBypassAG : 1;
#if defined(PLATFORM_T23)
        unsigned int bitBypassCSCR : 1;
#else
        unsigned int bitBypassWDR : 1;
#endif
        unsigned int bitBypassDPC : 1;
        unsigned int bitBypassRDNS : 1;
        unsigned int bitBypassLSC : 1;
        unsigned int bitBypassADR : 1;
        unsigned int bitBypassDMSC : 1;
        unsigned int bitBypassCCM : 1;
        unsigned int bitBypassGAMMA : 1;
        unsigned int bitBypassDEFOG : 1;
        unsigned int bitBypassCSC : 1;
        unsigned int bitBypassCLM : 1;
        unsigned int bitBypassSP : 1;
        unsigned int bitBypassYDNS : 1;
        unsigned int bitBypassBCSH : 1;
        unsigned int bitBypassSDNS : 1;
        unsigned int bitBypassHLDC : 1;
        unsigned int bitRsv : 12;
        unsigned int bitBypassMDNS : 1;
#endif
    };
} IMPISPModuleCtl;

typedef struct {
    bool fcrop_enable;
    unsigned int fcrop_top;
    unsigned int fcrop_left;
    unsigned int fcrop_width;
    unsigned int fcrop_height;
} IMPISPFrontCrop;

typedef enum {
    IMPISP_FLIP_NORMAL_MODE = 0,
    IMPISP_FLIP_H_MODE = 1,
    IMPISP_FLIP_V_MODE = 2,
    IMPISP_FLIP_HV_MODE = 3,
#if defined(PLATFORM_T40)
    IMPISP_FLIP_SENSOR_H_MODE,          /**< T40: flip in the sensor */
    IMPISP_FLIP_SENSOR_V_MODE,
    IMPISP_FLIP_SENSOR_HV_MODE,
    IMPISP_FLIP_IHSV_MODE,              /**< T40: ISP H, sensor V */
    IMPISP_FLIP_SHIV_MODE,              /**< T40: sensor H, ISP V */
#endif
    IMPISP_FLIP_MODE_BUTT,
} IMPISPHVFLIP;

#if defined(PLATFORM_T32) || defined(PLATFORM_T41)
typedef struct {
    IMPISPHVFLIP sensor_mode;           /**< Flip in the sensor */
    IMPISPHVFLIP isp_mode[3];           /**< Flip per ISP output channel */
} IMPISPHVFLIPAttr;
#endif

/* Vendor layout (T23, T31, T32, T33, T40, T41, C100 SDKs): 20 bytes. */
typedef struct {
    unsigned int hts;
    unsigned int vts;
    unsigned int fps;
    unsigned int width;
    unsigned int height;
} IMPISPSENSORAttr;

/* IMP_ISP_Tuning_WaitFrame (T32/T33/T40/T41: WaitFrameDone) parameters */
#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
typedef enum {
    IMPISP_IRQ_FD = 0,  /* frame done */
    IMPISP_IRQ_FS = 1,  /* frame start */
} IMPISPIrqType;
#endif
typedef struct {
    uint32_t timeout;   /* ms; T32 / T33: kernel ticks (10 ms at HZ 100), passed on as in the vendor module */
    uint64_t cnt;       /* frame-done count */
#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    IMPISPIrqType irqtype;
#endif
} IMPISPWaitFrameAttr;

/**
 * Open ISP module
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_Open(void);

/**
 * Close ISP module
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_Close(void);

#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/*
 * T32/T33/T40/T41 sensor lifecycle: every call takes the VI number;
 * IMP_ISP_AddSensor writes it into info->sensor_id.
 */
int IMP_ISP_AddSensor(IMPVI_NUM num, IMPSensorInfo *info);
int IMP_ISP_DelSensor(IMPVI_NUM num, IMPSensorInfo *info);
int IMP_ISP_EnableSensor(IMPVI_NUM num, IMPSensorInfo *info);
int IMP_ISP_DisableSensor(IMPVI_NUM num);
#else
/**
 * Add sensor to ISP
 *
 * @param pinfo Sensor information
 * @return 0 on success, negative on error
 */
int IMP_ISP_AddSensor(IMPSensorInfo *pinfo);

/**
 * Delete sensor from ISP
 *
 * @param pinfo Sensor information
 * @return 0 on success, negative on error
 */
int IMP_ISP_DelSensor(IMPSensorInfo *pinfo);

/**
 * Enable sensor
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_EnableSensor(void);

/**
 * Disable sensor
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_DisableSensor(void);
#endif

#if defined(PLATFORM_T32)
/*
 * T32 2.x IQ bin (#289): libimp loads <sensor>-PRJ007-<mode>.bin itself and
 * hands it to the driver (SET_TIZIANO_PAR).  Layouts of the vendor 2.x API.
 */
typedef enum {
    IMPISP_BIN_MODE_DAY,
    IMPISP_BIN_MODE_NIGHT,
    IMPISP_BIN_MODE_DAY_WDR,
    IMPISP_BIN_MODE_NIGHT_WDR,
    IMPISP_BIN_MODE_BUTT,
} IMPISPBinMode;

typedef struct {
    IMPISPBinMode mode;         /* bin slot, < IMPISP_BIN_MODE_BUTT */
    char bname[128];            /* absolute path of the bin file */
} IMPISPDefaultBinAttr;

typedef struct {
    int enable;                 /* IMPISPTuningOpsMode: 1 load bname, 0 back to the default */
    IMPISPBinMode mode;
    char bname[128];
} IMPISPBinAttr;

/* before IMP_ISP_AddSensor: default bin of one mode (file is checked) */
int IMP_ISP_SetDefaultBinPath(IMPVI_NUM num, IMPISPDefaultBinAttr *attr);
/* before IMP_ISP_AddSensor: start with the night (or night WDR) bin */
int IMP_ISP_StartNightMode(IMPVI_NUM num);
/* load another bin into one mode slot (enable 0: back to the default bin) */
int IMP_ISP_Tuning_SwitchBin(IMPVI_NUM num, IMPISPBinAttr *attr);

#endif /* PLATFORM_T32 */

#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/*
 * ISP draw / picture / mask blocks (#2235, #2311): layouts of the vendor
 * imp_isp.h of each SoC (T23 1.3.0, T32 2.2.0 / T33 2.0.2.1, T40 1.3.1,
 * T41 1.2.x), members of IMPOSDIspDraw in imp_osd.h.  They differ per SoC in
 * the colour (T23: a union), the block type numbers, the mosaic members and
 * on T40 in the names and the per-channel arrays.  Checked by tests/abi.
 */
typedef enum {
    IMPISP_MASK_TYPE_RGB = 0,
    IMPISP_MASK_TYPE_YUV = 1,
} IMPISP_MASK_TYPE;

#if defined(PLATFORM_T23)
typedef union color_value {
#else
typedef struct color_value {
#endif
    struct {
        unsigned char r_value;
        unsigned char g_value;
        unsigned char b_value;
#if defined(PLATFORM_T40)
    } mask_argb;
#else
    } argb;
#endif
    struct {
        unsigned char y_value;
        unsigned char u_value;
        unsigned char v_value;
#if defined(PLATFORM_T40)
    } mask_ayuv;
#else
    } ayuv;
#endif
} IMP_ISP_COLOR_VALUE;

typedef enum {
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    IMP_ISP_DRAW_LINE,
    IMP_ISP_DRAW_RANGE,
    IMP_ISP_DRAW_WIND,
#else
    IMP_ISP_DRAW_WIND,
    IMP_ISP_DRAW_RANGE,
    IMP_ISP_DRAW_LINE,
#if defined(PLATFORM_T32) && !defined(PLATFORM_T33)
    IMP_ISP_DRAW_COVER,
#endif
#endif
} IMPISPDrawType;

typedef enum {
    IMP_ISP_PIC_ARGB_8888,
    IMP_ISP_PIC_ARGB_1555,
#if defined(PLATFORM_T23) || defined(PLATFORM_T32)
    IMP_ISP_PIC_ARGB_1100,
#endif
} IMPISPPICTYPE;

typedef enum {
#if defined(PLATFORM_T41)
    IMP_ISP_ARGB_TYPE_ARGB = 0,
    IMP_ISP_ARGB_TYPE_ARBG,
    IMP_ISP_ARGB_TYPE_AGRB,
    IMP_ISP_ARGB_TYPE_AGBR,
    IMP_ISP_ARGB_TYPE_ABRG,
    IMP_ISP_ARGB_TYPE_ABGR,
    IMP_ISP_ARGB_TYPE_RGBA = 8,
    IMP_ISP_ARGB_TYPE_RBGA,
    IMP_ISP_ARGB_TYPE_GRBA,
    IMP_ISP_ARGB_TYPE_GBRA,
    IMP_ISP_ARGB_TYPE_BRGA,
    IMP_ISP_ARGB_TYPE_BGRA,
#else
    IMP_ISP_ARGB_TYPE_BGRA = 0,
    IMP_ISP_ARGB_TYPE_GBRA,
    IMP_ISP_ARGB_TYPE_BRGA,
    IMP_ISP_ARGB_TYPE_RBGA,
    IMP_ISP_ARGB_TYPE_GRBA,
    IMP_ISP_ARGB_TYPE_RGBA,
    IMP_ISP_ARGB_TYPE_ABGR = 8,
    IMP_ISP_ARGB_TYPE_AGBR,
    IMP_ISP_ARGB_TYPE_ABRG,
    IMP_ISP_ARGB_TYPE_AGRB,
    IMP_ISP_ARGB_TYPE_ARBG,
    IMP_ISP_ARGB_TYPE_ARGB,
#endif
} IMPISPARGBType;

typedef enum {
    ISP_OSD_REG_INV = 0,
    ISP_OSD_REG_PIC = 1,
} IMPISPOSDType;

#if defined(PLATFORM_T40)
typedef struct {
    uint8_t wind_enable;
    uint16_t wind_left;
    uint16_t wind_top;
    uint16_t wind_width;
    uint16_t wind_height;
    IMP_ISP_COLOR_VALUE wind_color;
    uint8_t wind_line_width;
    uint8_t wind_alpha;         /* 3 bit */
} IMPISPDrawWindAttr;

typedef struct {
    uint8_t rang_enable;
    uint16_t rang_left;
    uint16_t rang_top;
    uint16_t rang_width;
    uint16_t rang_height;
    IMP_ISP_COLOR_VALUE rang_color;
    uint8_t rang_line_width;
    uint8_t rang_alpha;         /* 3 bit */
    uint16_t rang_extend;
} IMPISPDrawRangAttr;

typedef struct {
    uint8_t line_enable;
    uint16_t line_startx;
    uint16_t line_starty;
    uint16_t line_endx;
    uint16_t line_endy;
    IMP_ISP_COLOR_VALUE line_color;
    uint8_t line_width;
    uint8_t line_alpha;
} IMPISPDrawLineAttr;

typedef struct {
    IMPISPDrawType type;
    IMPISP_MASK_TYPE color_type;
    union {
        IMPISPDrawWindAttr wind;
        IMPISPDrawRangAttr rang;
        IMPISPDrawLineAttr line;
    } draw_cfg;
} IMPISPDrawUnitAttr;

typedef struct {
    IMPISPDrawUnitAttr draw_chx[2][16];     /* channel, block */
} IMPISPDrawAttr;

typedef enum {
    IMP_ISP_OSD_PIC_FILE,
    IMP_ISP_OSD_PIC_ARRAY,
    IMP_ISP_OSD_PIC_BUTT,
} IMPISPOSDPicType;

typedef struct {
    uint8_t osd_enable;
    uint16_t osd_left;
    uint16_t osd_top;
    uint16_t osd_width;
    uint16_t osd_height;
    char *osd_image;
    IMPISPOSDPicType osd_image_type;
    uint16_t osd_stride;        /* bytes per line */
} IMPISPOSDPicAttr;

typedef struct {
    IMPISPPICTYPE osd_type;
    IMPISPARGBType osd_argb_type;
    IMPISPTuningOpsMode osd_pixel_alpha_disable;
    IMPISPOSDPicAttr pic[8];
} IMPISPOSDChxAttr;

typedef struct {
    IMPISPOSDChxAttr osd_chx[2];
} IMPISPOSDAttr;

typedef struct isp_mask_block_par {
    unsigned char mask_en;
    unsigned short mask_pos_top;
    unsigned short mask_pos_left;
    unsigned short mask_width;
    unsigned short mask_height;
    IMPISP_MASK_TYPE mask_type;
    IMP_ISP_COLOR_VALUE mask_value;
} IMPISP_MASK_BLOCK_PAR;

typedef struct {
    IMPISP_MASK_BLOCK_PAR mask_chx[3][4];   /* channel, block */
} IMPISPMASKAttr;

/* IMP_OSD_*_ISP: one picture of one channel */
typedef struct {
    int chx;
    int pic_num;
    IMPISPPICTYPE osd_type;
    IMPISPARGBType osd_argb_type;
    IMPISPTuningOpsMode osd_pixel_alpha_disable;
    IMPISPOSDPicAttr pic;
} IMPISPSingleOSDAttr;

typedef struct {
    IMPISPOSDType type;
    union {
        IMPISPSingleOSDAttr stsinglepicAttr;
    };
} IMPIspOsdAttrAsm;
#else
typedef struct isp_mask_block_par {
    uint8_t chx;                /* channel 0..2 */
    uint8_t pinum;              /* block 0..3 */
    uint8_t mask_en;
    uint16_t mask_pos_top;
    uint16_t mask_pos_left;
    uint16_t mask_width;
    uint16_t mask_height;
    IMPISP_MASK_TYPE mask_type;
    IMP_ISP_COLOR_VALUE mask_value;
} IMPISPMaskBlockAttr;

typedef struct {
    uint8_t pinum;              /* block 0..7 */
    uint8_t osd_enable;
    uint16_t osd_left;
    uint16_t osd_top;
    uint16_t osd_width;
    uint16_t osd_height;
    char *osd_image;
    uint16_t osd_stride;        /* bytes per line */
} IMPISPOSDBlockAttr;

typedef struct {
    uint8_t enable;
    uint16_t left;
    uint16_t top;
    uint16_t width;
    uint16_t height;
    IMP_ISP_COLOR_VALUE color;
    uint8_t line_width;
    uint8_t alpha;              /* 3 bit */
#if defined(PLATFORM_T32)
    uint8_t msk_en;             /* mosaic */
#endif
} IMPISPDrawWindAttr;

typedef struct {
    uint8_t enable;
    uint16_t left;
    uint16_t top;
    uint16_t width;
    uint16_t height;
    IMP_ISP_COLOR_VALUE color;
    uint8_t line_width;
    uint8_t alpha;              /* 3 bit */
    uint16_t extend;
#if defined(PLATFORM_T32)
    uint8_t msk_en;             /* mosaic */
#endif
} IMPISPDrawRangAttr;

typedef struct {
    uint8_t enable;
    uint16_t startx;
    uint16_t starty;
    uint16_t endx;
    uint16_t endy;
    IMP_ISP_COLOR_VALUE color;
    uint8_t width;
    uint8_t alpha;
} IMPISPDrawLineAttr;

#if defined(PLATFORM_T32) && !defined(PLATFORM_T33)
/* T32 2.2.0 only: the T33 2.0.2.1 header has no cover draw */
typedef struct {
    uint8_t enable;
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    IMP_ISP_COLOR_VALUE color;
    uint8_t line_width;
    uint8_t alpha;
    uint8_t msk_en;             /* mosaic */
} IMPISPDrawCoverAttr;
#endif

typedef struct {
    uint8_t pinum;              /* block 0..19 */
#if defined(PLATFORM_T32)
    uint8_t msk_size;           /* 8..64 */
#endif
    IMPISPDrawType type;
    IMPISP_MASK_TYPE color_type;
    union {
        IMPISPDrawWindAttr wind;
        IMPISPDrawRangAttr rang;
        IMPISPDrawLineAttr line;
#if defined(PLATFORM_T32) && !defined(PLATFORM_T33)
        IMPISPDrawCoverAttr cover;
#endif
    } cfg;
} IMPISPDrawBlockAttr;

#if defined(PLATFORM_T32)
typedef struct {
    uint8_t osd_value_r[4];     /* per 2-bit pixel value */
    uint8_t osd_value_g[4];
    uint8_t osd_value_b[4];
    uint8_t osd_value_alpha[4];
} tisp_osd_2bit_value;
#endif

typedef struct {
    IMPISPPICTYPE osd_type;
    IMPISPARGBType osd_argb_type;
    IMPISPTuningOpsMode osd_pixel_alpha_disable;
#if defined(PLATFORM_T32)
    tisp_osd_2bit_value osd_rgb_value;
    uint8_t osd_overlap;
    uint8_t osd_group;          /* 0 or 1 */
#endif
} IMPISPOSDAttr;

/* IMP_OSD_*_ISP: one picture */
typedef struct {
#if defined(PLATFORM_T23)
    int chx;
    int sensornum;
#endif
    IMPISPOSDAttr chnOSDAttr;
    IMPISPOSDBlockAttr pic;
} IMPISPOSDSingleAttr;

typedef struct {
    IMPISPOSDType type;
    union {
        IMPISPOSDSingleAttr stsinglepicAttr;
    };
} IMPIspOsdAttrAsm;
#endif /* PLATFORM_T40 */
#endif /* ISP draw blocks */

/**
 * Enable ISP tuning
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_EnableTuning(void);

/**
 * Disable ISP tuning
 *
 * @return 0 on success, negative on error
 */
int IMP_ISP_DisableTuning(void);

#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/*
 * T32/T33/T40/T41 tuning calls: the VI number first, every value by pointer
 * (vendor T32 2.2.0, T33 2.0.2.1, T40 1.3.1, T41 1.2.x imp_isp.h).  The
 * single-argument calls of the other SoCs (below) do not exist here.  The
 * library exports more calls than are declared here: tests/abi/known/.
 */
#if defined(PLATFORM_T40)
int IMP_ISP_Tuning_SetSensorFPS(IMPVI_NUM num, uint32_t *fps_num, uint32_t *fps_den);
int IMP_ISP_Tuning_GetSensorFPS(IMPVI_NUM num, uint32_t *fps_num, uint32_t *fps_den);
int IMP_ISP_Tuning_SetHVFLIP(IMPVI_NUM num, IMPISPHVFLIP *hvflip);
int IMP_ISP_Tuning_GetHVFlip(IMPVI_NUM num, IMPISPHVFLIP *hvflip);
int IMP_ISP_Tuning_SetISPBypass(IMPVI_NUM num, IMPISPTuningOpsMode *enable);
int IMP_ISP_Tuning_GetISPBypass(IMPVI_NUM num, IMPISPTuningOpsMode *enable);
#else
int IMP_ISP_Tuning_SetSensorFPS(IMPVI_NUM num, IMPISPSensorFps *fps);
int IMP_ISP_Tuning_GetSensorFPS(IMPVI_NUM num, IMPISPSensorFps *fps);
int IMP_ISP_Tuning_SetHVFLIP(IMPVI_NUM num, IMPISPHVFLIPAttr *attr);
int IMP_ISP_Tuning_GetHVFLIP(IMPVI_NUM num, IMPISPHVFLIPAttr *attr);
#endif
#if defined(PLATFORM_T41)
int IMP_ISP_Tuning_GetHVFlip(IMPVI_NUM num, IMPISPHVFLIPAttr *attr);    /* OpenIMP alias */
int IMP_ISP_SetISPBypass(IMPVI_NUM num, IMPISPTuningOpsMode *enable);
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* not in the vendor header; 0..255, 128 = default */
int IMP_ISP_Tuning_SetDefog_Strength(uint8_t *ratio);
int IMP_ISP_Tuning_GetDefog_Strength(uint8_t *ratio);
#endif
/** Day / night; loads the ISP parameters of the new mode */
int IMP_ISP_Tuning_SetISPRunningMode(IMPVI_NUM num, IMPISPRunningMode *mode);
int IMP_ISP_Tuning_GetISPRunningMode(IMPVI_NUM num, IMPISPRunningMode *pmode);
int IMP_ISP_Tuning_SetAntiFlickerAttr(IMPVI_NUM num, IMPISPAntiflickerAttr *pattr);
int IMP_ISP_Tuning_GetAntiFlickerAttr(IMPVI_NUM num, IMPISPAntiflickerAttr *pattr);
/* 0..255, 128 = default */
int IMP_ISP_Tuning_SetBrightness(IMPVI_NUM num, unsigned char *bright);
int IMP_ISP_Tuning_GetBrightness(IMPVI_NUM num, unsigned char *pbright);
int IMP_ISP_Tuning_SetContrast(IMPVI_NUM num, unsigned char *contrast);
int IMP_ISP_Tuning_GetContrast(IMPVI_NUM num, unsigned char *pcontrast);
int IMP_ISP_Tuning_SetSharpness(IMPVI_NUM num, unsigned char *sharpness);
int IMP_ISP_Tuning_GetSharpness(IMPVI_NUM num, unsigned char *psharpness);
int IMP_ISP_Tuning_SetSaturation(IMPVI_NUM num, unsigned char *saturation);
int IMP_ISP_Tuning_GetSaturation(IMPVI_NUM num, unsigned char *psaturation);
int IMP_ISP_Tuning_SetBcshHue(IMPVI_NUM num, unsigned char *hue);
int IMP_ISP_Tuning_GetBcshHue(IMPVI_NUM num, unsigned char *hue);
int IMP_ISP_Tuning_SetModuleControl(IMPVI_NUM num, IMPISPModuleCtl *ispmodule);
int IMP_ISP_Tuning_GetModuleControl(IMPVI_NUM num, IMPISPModuleCtl *ispmodule);
int IMP_ISP_Tuning_GetSensorAttr(IMPVI_NUM num, IMPISPSENSORAttr *attr);
/** Waits for the next frame-done interrupt (attr->timeout in ms, on T32 / T33 in kernel ticks of 10 ms) */
int IMP_ISP_Tuning_WaitFrameDone(IMPVI_NUM num, IMPISPWaitFrameAttr *attr);
#else /* T10..T31 */
/**
 * Set sensor frame rate
 *
 * @param fps_num FPS numerator
 * @param fps_den FPS denominator
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetSensorFPS(uint32_t fps_num, uint32_t fps_den);

/**
 * Get sensor frame rate
 *
 * @param fps_num Pointer to FPS numerator
 * @param fps_den Pointer to FPS denominator
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetSensorFPS(uint32_t *fps_num, uint32_t *fps_den);

/**
 * Set anti-flicker attribute
 *
 * @param attr Anti-flicker attribute
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetAntiFlickerAttr(IMPISPAntiflickerAttr attr);

/**
 * Set ISP running mode (day/night)
 *
 * @param mode Running mode
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetISPRunningMode(IMPISPRunningMode mode);

/**
 * Get ISP running mode
 *
 * @param pmode Pointer to running mode
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetISPRunningMode(IMPISPRunningMode *pmode);

/**
 * Set ISP bypass mode
 *
 * @param enable Enable/disable bypass
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetISPBypass(IMPISPTuningOpsMode enable);
#if defined(PLATFORM_T30)
/* T30 only (vendor 1.0.5): lens distortion correction on/off by rebuilding the
 * ISP link graph (link 2 with the LDC block, link 0 without it). */
int IMP_ISP_Tuning_SetISPLDC(IMPISPTuningOpsMode enable);
#endif

#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30)
/* T10/T20/T21/T30 SDK (3.12.0 / 1.0.33 / 1.0.5): integration time control. */
typedef enum {
	IMPISP_TUNING_MODE_AUTO,	/**< automatic */
	IMPISP_TUNING_MODE_MANUAL,	/**< manual */
	IMPISP_TUNING_MODE_RANGE,	/**< range */
	IMPISP_TUNING_MODE_BUTT,	/**< number of modes */
} IMPISPTuningMode;

typedef struct {
	IMPISPTuningMode mode;		/**< auto, manual or range */
	uint16_t integration_time;	/**< sensor lines, manual mode */
	uint16_t max_integration_time;	/**< sensor lines, range mode */
} IMPISPITAttr;

/**
 * Set the integration time (auto, manual or maximum in range mode).
 *
 * @param itattr Mode and time in sensor lines
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetIntegrationTime(IMPISPITAttr *itattr);

/**
 * Get the integration time attributes.
 *
 * @param itattr Filled with mode and times in sensor lines
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetIntegrationTime(IMPISPITAttr *itattr);
#endif

/**
 * Set horizontal flip
 *
 * @param mode Enable/disable
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetISPHflip(IMPISPTuningOpsMode mode);

/**
 * Set vertical flip
 *
 * @param mode Enable/disable
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetISPVflip(IMPISPTuningOpsMode mode);

#if (!defined(PLATFORM_T21) || defined(PLATFORM_T20)) && !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
/* Vendor calls of the T10/T20/T21 libimp (not in the T31-style header set):
 * both ISP flips at once and the WDR switch (T10/T20), the data-pixel
 * correction strength in percent, capped at 200 (T20/T21), and the anti-fog
 * level 0 disable, 1 strong, 2 medium, 3 weak (T10/T20/T21). */
int IMP_ISP_Tuning_SetISPHVflip(IMPISPTuningOpsMode hmode, IMPISPTuningOpsMode vmode);
int IMP_ISP_Tuning_GetISPHVflip(IMPISPTuningOpsMode *phmode, IMPISPTuningOpsMode *pvmode);
int IMP_ISP_Tuning_SetWDRAttr(IMPISPTuningOpsMode mode);
int IMP_ISP_Tuning_GetWDRAttr(IMPISPTuningOpsMode *pmode);
#endif
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
int IMP_ISP_Tuning_SetDPStrength(uint32_t ratio);
#endif
typedef enum {
    ANTIFOG_DISABLE,
    ANTIFOG_STRONG,
    ANTIFOG_MEDIUM,
    ANTIFOG_WEAK,
} IMPISPAntiFogAttr;
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
int IMP_ISP_Tuning_SetAntiFogAttr(IMPISPAntiFogAttr attr);
#endif

/* Lens-shading scale (T10/T20 3.12.0): the 3-bit mesh scale field of the
 * lens-shading block. */
typedef enum {
    IMPISP_SHAD_SCALE_L,
    IMPISP_SHAD_SCALE_M,
    IMPISP_SHAD_SCALE_H,
    IMPISP_SHAD_SCALE_U,
} IMPISPMeshShadingScale;
#if (!defined(PLATFORM_T21) || defined(PLATFORM_T20)) && !defined(PLATFORM_T23) && !defined(PLATFORM_T30) && !defined(PLATFORM_T31)
int IMP_ISP_Tuning_SetMeshShadingScale(IMPISPMeshShadingScale scale);
#endif

/**
 * Set brightness
 *
 * @param bright Brightness value (0-255)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetBrightness(unsigned char bright);

/**
 * Set contrast
 *
 * @param contrast Contrast value (0-255)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetContrast(unsigned char contrast);

/**
 * Set sharpness
 *
 * @param sharpness Sharpness value (0-255)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetSharpness(unsigned char sharpness);

/**
 * Set saturation
 *
 * @param sat Saturation value (0-255)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetSaturation(unsigned char sat);

/**
 * Set AE compensation
 *
 * @param comp Compensation value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetAeComp(int comp);

/**
 * Set maximum analog gain
 *
 * @param gain Maximum analog gain
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetMaxAgain(uint32_t gain);

/**
 * Set maximum digital gain
 *
 * @param gain Maximum digital gain
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetMaxDgain(uint32_t gain);

/**
 * Set backlight compensation
 *
 * @param strength Backlight compensation strength
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetBacklightComp(uint32_t strength);

/**
 * Set DPC (Defect Pixel Correction) strength
 *
 * @param ratio DPC strength ratio
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetDPC_Strength(uint32_t ratio);

/**
 * Set DRC (Dynamic Range Compression) strength
 *
 * @param ratio DRC strength ratio
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetDRC_Strength(uint32_t ratio);
int IMP_ISP_Tuning_GetDRC_Strength(uint32_t *ratio);
/**
 * Scene mode (T20/T21, vendor imp_isp.h; V4L2_CID_SCENE_MODE)
 */
typedef enum {
    IMPISP_SCENE_MODE_AUTO = 0,
    IMPISP_SCENE_MODE_BEACH_SNOW = 2,
    IMPISP_SCENE_MODE_CANDLE_LIGHT = 3,
    IMPISP_SCENE_MODE_DAWN_DUSK = 4,
    IMPISP_SCENE_MODE_FALL_COLORS = 5,
    IMPISP_SCENE_MODE_FIREWORKS = 6,
    IMPISP_SCENE_MODE_LANDSCAPE = 7,
    IMPISP_SCENE_MODE_NIGHT = 8,
    IMPISP_SCENE_MODE_PARTY_INDOOR = 9,
    IMPISP_SCENE_MODE_SPORTS = 11,
    IMPISP_SCENE_MODE_SUNSET = 12,
    IMPISP_SCENE_MODE_TEXT = 13,
    IMPISP_SCENE_MODE_NIGHT_PORTRAIT = 14,
} IMPISPSceneMode;

/**
 * Colour effect (T20/T21, vendor imp_isp.h; V4L2_CID_COLORFX)
 */
typedef enum {
    IMPISP_COLORFX_MODE_AUTO = 0,
    IMPISP_COLORFX_MODE_BW = 1,
    IMPISP_COLORFX_MODE_SEPIA = 2,
    IMPISP_COLORFX_MODE_NEGATIVE = 3,
    IMPISP_COLORFX_MODE_VIVID = 9,
} IMPISPColorfxMode;

int IMP_ISP_Tuning_SetSceneMode(IMPISPSceneMode mode);
int IMP_ISP_Tuning_GetSceneMode(IMPISPSceneMode *pmode);
int IMP_ISP_Tuning_SetColorfxMode(IMPISPColorfxMode mode);
int IMP_ISP_Tuning_GetColorfxMode(IMPISPColorfxMode *pmode);
int IMP_ISP_Tuning_SetRawDRC(IMPISPDrcAttr *attribute);
int IMP_ISP_Tuning_GetRawDRC(IMPISPDrcAttr *attribute);
int IMP_ISP_Tuning_SetSinterDnsAttr(IMPISPSinterDenoiseAttr *attribute);
int IMP_ISP_Tuning_GetSinterDnsAttr(IMPISPSinterDenoiseAttr *attribute);
int IMP_ISP_Tuning_SetTemperDnsAttr(IMPISPTemperDenoiseAttr *attribute);
int IMP_ISP_Tuning_GetTemperDnsAttr(IMPISPTemperDenoiseAttr *attribute);
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
/* T21 */
int IMP_ISP_Tuning_SetTemperDnsCtl(IMPISPTemperDenoiseAttr *attribute);
#endif

/* T20/T21 AE strategy (IMP_ISP_Tuning_Set/GetAeStrategy) */
typedef enum {
    IMPISP_AE_STRATEGY_SPLIT_BALANCED = 0,
    IMPISP_AE_STRATEGY_SPLIT_INTEGRATION_PRIORITY = 1,
    IMPISP_AE_STRATEGY_BUTT,
} IMPISPAeStrategy;
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
int IMP_ISP_Tuning_SetAeStrategy(IMPISPAeStrategy strategy);
int IMP_ISP_Tuning_GetAeStrategy(IMPISPAeStrategy *strategy);
#endif
#if (!defined(PLATFORM_T21) || defined(PLATFORM_T20)) && !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
/* T20: the CWF light source of the AWB (rgain/bgain) */
int IMP_ISP_Tuning_Awb_SetCwfShift(IMPISPWB *isp_wb_attr);
int IMP_ISP_Tuning_Awb_GetCwfShift(IMPISPWB *isp_wb_attr);
#endif
#if defined(PLATFORM_T30)
/* T30 1.0.5 (not in the vendor header): AF threshold of the AF thread */
int IMP_ISP_Tuning_SetAFThreshold(uint32_t threshold);
#endif

/**
 * Set highlight depress
 *
 * @param strength Highlight depress strength
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetHiLightDepress(uint32_t strength);

/**
 * Set temporal denoise strength
 *
 * @param ratio Temporal denoise ratio
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetTemperStrength(uint32_t ratio);
int IMP_ISP_Tuning_GetTemperStrength(uint32_t *ratio);

/**
 * Set spatial denoise strength
 *
 * @param ratio Spatial denoise ratio
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetSinterStrength(uint32_t ratio);
int IMP_ISP_Tuning_GetSinterStrength(uint32_t *ratio);

/**
 * Set hue
 *
 * @param hue Hue value (0-255)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetBcshHue(unsigned char hue);

/**
 * Set defog strength
 *
 * @param strength Defog strength
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetDefog_Strength(uint8_t *ratio);

/**
 * Set white balance
 *
 * @param wb White balance structure
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetWB(IMPISPWB *wb);

/**
 * Get white balance
 *
 * @param wb Pointer to white balance structure
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetWB(IMPISPWB *wb);

/**
 * Get brightness
 *
 * @param pbright Pointer to brightness value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetBrightness(unsigned char *pbright);

/**
 * Get contrast
 *
 * @param pcontrast Pointer to contrast value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetContrast(unsigned char *pcontrast);

#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/**
 * Register a callback for video-drop notifications (OpenIMP extension)
 *
 * @param cb Function called when repeated frame-drop is detected (may be NULL to clear)
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_SetVideoDropCallback(void (*cb)(void));
#endif

/**
 * Get sharpness
 *
 * @param psharpness Pointer to sharpness value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetSharpness(unsigned char *psharpness);

/**
 * Get saturation
 *
 * @param psat Pointer to saturation value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetSaturation(unsigned char *psat);

/**
 * Get AE compensation
 *
 * @param pcomp Pointer to compensation value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetAeComp(int *pcomp);

/**
 * Get backlight compensation
 *
 * @param pstrength Pointer to backlight compensation strength
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetBacklightComp(uint32_t *pstrength);

/**
 * Get highlight depress
 *
 * @param pstrength Pointer to highlight depress strength
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetHiLightDepress(uint32_t *pstrength);

/**
 * Get hue
 *
 * @param phue Pointer to hue value
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetBcshHue(unsigned char *phue);

/**
 * Get EV attributes
 *
 * @param attr Pointer to EV attributes structure
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetEVAttr(IMPISPEVAttr *attr);
int IMP_ISP_Tuning_SetExpr(IMPISPExpr *expr);
int IMP_ISP_Tuning_GetExpr(IMPISPExpr *expr);

/**
 * Get white balance statistics
 *
 * @param wb Pointer to white balance structure
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetWB_Statis(IMPISPWB *wb);

/**
 * Get white balance GOL statistics
 *
 * @param wb Pointer to white balance structure
 * @return 0 on success, negative on error
 */
int IMP_ISP_Tuning_GetWB_GOL_Statis(IMPISPWB *wb);

/**
 * Per-zone AWB statistics (IMP_ISP_Tuning_GetAwbZone).
 *
 * T23/T31 (vendor 1.1.x header): 15x15 zone means of the R, G and B channel,
 * one byte each, 675 bytes.  The driver fills the block from the AWB
 * statistics of the current frame; OpenIMP returns 0 only with fresh data
 * (a statistics frame of the running stream within the last second),
 * otherwise -1 and the caller's block is left as it was.  The libimp builds
 * with a correct GetAwbZone export the constant `OpenIMP_Cap_AwbZone` (1).
 *
 * T20 (vendor 3.12.0 header): 15x15 {u16 red_green, u16 blue_green, u32 sum}.
 */
#ifndef IMPISPAWBZONE_DEFINED
#define IMPISPAWBZONE_DEFINED
#if defined(PLATFORM_T20)
struct isp_core_wb_zone_info {
    uint16_t red_green;                 /**< R/G ratio (Q8) */
    uint16_t blue_green;                /**< B/G ratio (Q8) */
    uint32_t sum;                       /**< pixels counted in the zone */
};

typedef struct {
    struct isp_core_wb_zone_info awb_sta_zone[15][15];
} IMPISPAWBZone;
#else
typedef struct {
    unsigned char zone_r[225];          /**< 15x15 zone means, R channel */
    unsigned char zone_g[225];          /**< 15x15 zone means, G channel */
    unsigned char zone_b[225];          /**< 15x15 zone means, B channel */
} IMPISPAWBZone;
#endif
#endif /* IMPISPAWBZONE_DEFINED */

/**
 * Get the per-zone AWB statistics of the current frame
 *
 * @param awb_zone Pointer to the caller's IMPISPAWBZone
 * @return 0 with fresh statistics in *awb_zone, -1 otherwise (no tuning,
 *         NULL, no statistics frame of the running stream yet or for a second)
 */
int IMP_ISP_Tuning_GetAwbZone(IMPISPAWBZone *awb_zone);

#if defined(PLATFORM_T23) || defined(PLATFORM_T31) || defined(PLATFORM_C100)
/** Manual exposure (T23: 9 words, T31: 18 words) */
typedef struct {
    IMPISPTuningOpsMode AeFreezenEn;                /**< Hold the current exposure */
    IMPISPTuningOpsMode AeItManualEn;
    unsigned int AeIt;                              /**< Integration time, lines */
    IMPISPTuningOpsMode AeAGainManualEn;
    unsigned int AeAGain;                           /**< Sensor analog gain */
    IMPISPTuningOpsMode AeDGainManualEn;
    unsigned int AeDGain;                           /**< Sensor digital gain */
    IMPISPTuningOpsMode AeIspDGainManualEn;
    unsigned int AeIspDGain;                        /**< ISP digital gain */
#if !defined(PLATFORM_T23)
    /* short WDR frame */
    IMPISPTuningOpsMode AeWdrShortFreezenEn;
    IMPISPTuningOpsMode AeWdrShortItManualEn;
    unsigned int AeWdrShortIt;
    IMPISPTuningOpsMode AeWdrShortAGainManualEn;
    unsigned int AeWdrShortAGain;
    IMPISPTuningOpsMode AeWdrShortDGainManualEn;
    unsigned int AeWdrShortDGain;
    IMPISPTuningOpsMode AeWdrShortIspDGainManualEn;
    unsigned int AeWdrShortIspDGain;
#endif
} IMPISPAEAttr;
#else
typedef void IMPISPAEAttr;      /* no vendor type on T10/T20/T21/T30 */
#endif
int IMP_ISP_Tuning_GetAeAttr(IMPISPAEAttr *ae_attr);
int IMP_ISP_Tuning_SetAeAttr(IMPISPAEAttr *ae_attr);
int IMP_ISP_Tuning_GetAntiFlickerAttr(IMPISPAntiflickerAttr *pattr);
int IMP_ISP_Tuning_SetHVFLIP(IMPISPHVFLIP hvflip);
int IMP_ISP_Tuning_GetHVFlip(IMPISPHVFLIP *hvflip);
int IMP_ISP_Tuning_GetHVFLIP(IMPISPHVFLIP *hvflip);
int IMP_ISP_Tuning_GetSensorAttr(IMPISPSENSORAttr *attr);
int IMP_ISP_Tuning_WaitFrame(IMPISPWaitFrameAttr *attr);
int IMP_ISP_Tuning_SetAeTargetList(IMPISPAETargetList *at_list);
int IMP_ISP_Tuning_GetAeTargetList(IMPISPAETargetList *at_list);
int IMP_ISP_Tuning_SetModuleControl(IMPISPModuleCtl *ispmodule);
int IMP_ISP_Tuning_GetModuleControl(IMPISPModuleCtl *ispmodule);
int IMP_ISP_Tuning_SetFrontCrop(IMPISPFrontCrop *ispfrontcrop);
int IMP_ISP_Tuning_GetFrontCrop(IMPISPFrontCrop *ispfrontcrop);
int IMP_ISP_Tuning_SetISPCustomMode(IMPISPTuningOpsMode mode);
int IMP_ISP_Tuning_GetISPCustomMode(IMPISPTuningOpsMode *mode);
int IMP_ISP_Tuning_EnableDRC(IMPISPTuningOpsMode mode);
int IMP_ISP_Tuning_GetAeLuma(int *luma);
#endif /* T10..T31 */

/* the rest of the vendor interface of this SoC */
#define OPENIMP_ABI_PART_IMP_ISP
#include "openimp_abi.h"
#undef OPENIMP_ABI_PART_IMP_ISP

#ifdef __cplusplus
}
#endif

#endif /* __IMP_ISP_H__ */
