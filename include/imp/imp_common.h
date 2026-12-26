/**
 * IMP Common Definitions
 * 
 * Common types, enums, and structures used across IMP modules
 */

#ifndef __IMP_COMMON_H__
#define __IMP_COMMON_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/*
 * The caller selects the SoC with -DPLATFORM_<SOC>, as the library build does:
 * T20, T21, T23, T30, T31, C100, T32, T40, T41; T10: PLATFORM_T20; T33:
 * PLATFORM_T32 and PLATFORM_T33.  A single PLATFORM_T10 / PLATFORM_T33 would
 * pick another SoC's layout without a word, so it stops here.
 */
#if defined(PLATFORM_T10) && !defined(PLATFORM_T20)
#error "OpenIMP headers: T10 needs -DPLATFORM_T20 (the T10 library is the T20 one)"
#endif
#if defined(PLATFORM_T33) && !defined(PLATFORM_T32)
#error "OpenIMP headers: T33 needs -DPLATFORM_T32 -DPLATFORM_T33"
#endif

/* The layout asserts below also hold for C++11 callers. */
#if defined(__cplusplus) && !defined(_Static_assert)
#define _Static_assert static_assert
#endif

/* Library sources and tests (src/ in the include path) keep their own private types and definitions: they do not get
 * openimp_abi_<soc>.h, and OPENIMP_ABI_CONST, the const of the vendor prototypes, is empty for them (#2311, #2316). */
#if !defined(OPENIMP_NO_ABI_EXT) && defined(__has_include)
#if __has_include("openimp_in_tree.h")
#define OPENIMP_NO_ABI_EXT
#endif
#endif
#if defined(OPENIMP_NO_ABI_EXT)
#define OPENIMP_ABI_CONST
#else
#define OPENIMP_ABI_CONST const
#endif

/**
 * Return codes
 */
#define IMP_SUCCESS 0
#define IMP_FAILURE -1

/**
 * Blocking mode
 */
typedef enum {
    BLOCK = 0,      /**< Blocking mode */
    NOBLOCK = 1     /**< Non-blocking mode */
} IMPBlock;

/**
 * Device IDs for binding
 */
/* T32 2.2.0 / T33 2.0.2.1: an enum, same values as the defines below (#2222) */
typedef enum {
    DEV_ID_FS,
    DEV_ID_ENC,
    DEV_ID_DEC,
    DEV_ID_IVS,
    DEV_ID_OSD,
    DEV_ID_FG1DIRECT,
    DEV_ID_RESERVED_START,
    DEV_ID_RESERVED_END = 23,
    NR_MAX_DEVICES,
} IMPDeviceID;

/**
 * Video input interface (T40/T41)
 */
typedef enum {
    IMPVI_MAIN = 0,     /**< Main video input */
    IMPVI_SEC = 1,      /**< Secondary video input */
    IMPVI_THR = 2,      /**< Third video input */
#if defined(PLATFORM_T32)
    IMPVI_FOUR = 3,     /**< T32 2.x: fourth video input */
#endif
    IMPVI_BUTT,         /**< Number of video inputs */
} IMPVI_NUM;            /* vendor name */
typedef IMPVI_NUM IMPVI;

/**
 * Pixel format
 *
 * Ingenic vendor numbering: identical in the T20 3.12.0 / T21 1.0.33 /
 * T23 1.3.0 / T30 1.0.5 / T31 1.1.x / T40 / T41 headers.  These values are
 * ABI -- the vendor IMP_FrameSource_SetChnAttr compares attr->pixFmt against
 * PIX_FMT_RAW (34) in every libimp build and pixfmt_to_string() bounds the
 * value by PIX_FMT_NB (36).  The older table that OpenIMP used to carry
 * (PIX_FMT_YUVJ* at 7..9, BGRA/RGBA at 12/13, Bayer at 14..17, RAW at 18)
 * comes from an unrelated ffmpeg-derived imp_common.h in the buildroot
 * sysroot and matches no Ingenic SDK: consumers using it pass BGRA where
 * libimp expects RGB24, and 18 (= BGGR8 here) where libimp expects RAW.
 */
typedef enum {
    PIX_FMT_YUV420P = 0,      /**< Planar YUV 4:2:0, 12 bpp */
    PIX_FMT_YUYV422 = 1,      /**< Packed YUV 4:2:2, Y0 Cb Y1 Cr */
    PIX_FMT_UYVY422 = 2,      /**< Packed YUV 4:2:2, Cb Y0 Cr Y1 */
    PIX_FMT_YUV422P = 3,      /**< Planar YUV 4:2:2, 16 bpp */
    PIX_FMT_YUV444P = 4,      /**< Planar YUV 4:4:4, 24 bpp */
    PIX_FMT_YUV410P = 5,      /**< Planar YUV 4:1:0, 9 bpp */
    PIX_FMT_YUV411P = 6,      /**< Planar YUV 4:1:1, 12 bpp */
    PIX_FMT_GRAY8 = 7,        /**< 8 bpp gray */
    PIX_FMT_MONOWHITE = 8,    /**< 1 bpp, 0 is white */
    PIX_FMT_MONOBLACK = 9,    /**< 1 bpp, 0 is black */
    PIX_FMT_NV12 = 10,        /**< Semi-planar YUV 4:2:0, U then V */
    PIX_FMT_NV21 = 11,        /**< Semi-planar YUV 4:2:0, V then U */
    PIX_FMT_RGB24 = 12,       /**< Packed RGB 8:8:8, 24 bpp */
    PIX_FMT_BGR24 = 13,       /**< Packed BGR 8:8:8, 24 bpp */
    PIX_FMT_ARGB = 14,        /**< Packed ARGB 8:8:8:8, 32 bpp */
    PIX_FMT_RGBA = 15,        /**< Packed RGBA 8:8:8:8, 32 bpp */
    PIX_FMT_ABGR = 16,        /**< Packed ABGR 8:8:8:8, 32 bpp */
    PIX_FMT_BGRA = 17,        /**< Packed BGRA 8:8:8:8, 32 bpp */
    PIX_FMT_RGB565BE = 18,    /**< Packed RGB 5:6:5, 16 bpp, big-endian */
    PIX_FMT_RGB565LE = 19,    /**< Packed RGB 5:6:5, 16 bpp, little-endian */
    PIX_FMT_RGB555BE = 20,    /**< Packed RGB 5:5:5, 16 bpp, big-endian */
    PIX_FMT_RGB555LE = 21,    /**< Packed RGB 5:5:5, 16 bpp, little-endian */
    PIX_FMT_BGR565BE = 22,    /**< Packed BGR 5:6:5, 16 bpp, big-endian */
    PIX_FMT_BGR565LE = 23,    /**< Packed BGR 5:6:5, 16 bpp, little-endian */
    PIX_FMT_BGR555BE = 24,    /**< Packed BGR 5:5:5, 16 bpp, big-endian */
    PIX_FMT_BGR555LE = 25,    /**< Packed BGR 5:5:5, 16 bpp, little-endian */
    PIX_FMT_0RGB = 26,        /**< Packed RGB 8:8:8 in the low 24 bits */
    PIX_FMT_RGB0 = 27,        /**< Packed RGB 8:8:8 in the high 24 bits */
    PIX_FMT_0BGR = 28,        /**< Packed BGR 8:8:8 in the low 24 bits */
    PIX_FMT_BGR0 = 29,        /**< Packed BGR 8:8:8 in the high 24 bits */
    PIX_FMT_BAYER_BGGR8 = 30, /**< Bayer BGGR, 8-bit samples */
    PIX_FMT_BAYER_RGGB8 = 31, /**< Bayer RGGB, 8-bit samples */
    PIX_FMT_BAYER_GBRG8 = 32, /**< Bayer GBRG, 8-bit samples */
    PIX_FMT_BAYER_GRBG8 = 33, /**< Bayer GRBG, 8-bit samples */
    PIX_FMT_RAW = 34,         /**< Raw data (ISP bypass / raw sensor) */
    PIX_FMT_HSV = 35,         /**< HSV */
    PIX_FMT_NB = 36,          /**< Number of pixel formats */
#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* T32 2.2.0 / T33 2.0.2.1 / T40 1.3.1 / T41 1.2.x: listed after PIX_FMT_NB (#2222, #2311) */
    PIX_FMT_YUV422 = 37,
    PIX_FMT_YVU422 = 38,
    PIX_FMT_UVY422 = 39,
    PIX_FMT_VUY422 = 40,
    PIX_FMT_RAW8 = 41,
    PIX_FMT_RAW16 = 42,
#if defined(PLATFORM_T32)
    PIX_FMT_2BIT = 43,
#endif
#endif
} IMPPixelFormat;

_Static_assert(PIX_FMT_NV12 == 10, "PIX_FMT_NV12 ABI mismatch");
_Static_assert(PIX_FMT_NV21 == 11, "PIX_FMT_NV21 ABI mismatch");
_Static_assert(PIX_FMT_RAW == 34, "PIX_FMT_RAW ABI mismatch");
_Static_assert(PIX_FMT_NB == 36, "PIX_FMT_NB ABI mismatch");

/**
 * Cell structure for binding modules
 */
typedef struct {
    int deviceID;       /**< Device ID */
    int groupID;        /**< Group ID */
    int outputID;       /**< Output ID */
} IMPCell;

/**
 * Version information
 */
typedef struct {
    char aVersion[64];  /**< Version string */
} IMPVersion;

/** Legacy T23 frame descriptor with direct-mode timestamps. */
#if defined(PLATFORM_T23)
typedef struct {
    int index;
    int pool_idx;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t size;
    uint32_t phyAddr;
    uint32_t virAddr;
    uint32_t direct_phyAddr;
    int64_t timeStamp;
    int64_t timeStamp_ivdc;
    uint32_t priv[0];
} IMPFrameInfo;

_Static_assert(offsetof(IMPFrameInfo, direct_phyAddr) == 0x20,
               "legacy IMPFrameInfo.direct_phyAddr ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x28,
               "legacy IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x38,
               "legacy IMPFrameInfo ABI mismatch");
#elif defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30)
typedef struct {
    int index;
    int pool_idx;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t size;
    uint32_t phyAddr;
    uint32_t virAddr;
    int64_t timeStamp;
    uint32_t priv[0];
} IMPFrameInfo;

_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x20,
               "legacy IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x28,
               "legacy IMPFrameInfo ABI mismatch");
#elif defined(PLATFORM_T31)
/** Vendor T31 1.1.6 imp_common.h: 0x30 bytes, rotate_osdflag at 0x28. */
typedef struct {
    int index;
    int pool_idx;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t size;
    uint32_t phyAddr;
    uint32_t virAddr;
    int64_t timeStamp;
    uint32_t rotate_osdflag;
    uint32_t priv[0];
} IMPFrameInfo;

_Static_assert(offsetof(IMPFrameInfo, width) == 0x08,
               "T31 IMPFrameInfo.width ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, virAddr) == 0x1c,
               "T31 IMPFrameInfo.virAddr ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x20,
               "T31 IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, rotate_osdflag) == 0x28,
               "T31 IMPFrameInfo.rotate_osdflag ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x30,
               "T31 IMPFrameInfo ABI mismatch");
#elif defined(PLATFORM_T40)
/**
 * Vendor T40 1.3.1 imp_common.h: 0x30 bytes, pool at 0x20.
 * Same layout as the private copy in src/t40/openimp_p1.c.
 */
typedef struct {
    int index;
    int pool_idx;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t size;
    uint32_t phyAddr;
    uint32_t virAddr;
    void *pool;
    int64_t timeStamp;
    uint32_t priv[0];
} IMPFrameInfo;

_Static_assert(offsetof(IMPFrameInfo, width) == 0x08,
               "T40 IMPFrameInfo.width ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, virAddr) == 0x1c,
               "T40 IMPFrameInfo.virAddr ABI mismatch");
/* The vendor ABI is 32-bit (MIPS o32). The offsets below depend on
 * sizeof(void *), so they are only asserted for 32-bit targets; host test
 * builds with 8-byte pointers must not fail on this correct header. */
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
_Static_assert(offsetof(IMPFrameInfo, pool) == 0x20,
               "T40 IMPFrameInfo.pool ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x28,
               "T40 IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x30,
               "T40 IMPFrameInfo ABI mismatch");
#endif
#elif defined(PLATFORM_T41) || defined(PLATFORM_T32)
/**
 * Vendor T41 1.2.5/1.2.6 imp_common.h: 0x30 bytes (T32 2.x: the same 48 bytes), direct_phyAddr at 0x20,
 * pool at 0x24. Same layout as the private copy in src/t40/openimp_p1.c.
 */
typedef struct {
    int index;
    int pool_idx;
    uint32_t width;
    uint32_t height;
    uint32_t pixfmt;
    uint32_t size;
    uint32_t phyAddr;
    uint32_t virAddr;
    uint32_t direct_phyAddr;
    void *pool;
    int64_t timeStamp;
    uint32_t priv[0];
} IMPFrameInfo;

_Static_assert(offsetof(IMPFrameInfo, width) == 0x08,
               "T41 IMPFrameInfo.width ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, virAddr) == 0x1c,
               "T41 IMPFrameInfo.virAddr ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, direct_phyAddr) == 0x20,
               "T41 IMPFrameInfo.direct_phyAddr ABI mismatch");
/* The vendor ABI is 32-bit (MIPS o32). pool and timeStamp follow the
 * pointer, so their offsets only hold for 4-byte pointers and are asserted
 * for 32-bit targets only (host test builds use 8-byte pointers). */
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
_Static_assert(offsetof(IMPFrameInfo, pool) == 0x24,
               "T41 IMPFrameInfo.pool ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x28,
               "T41 IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x30,
               "T41 IMPFrameInfo ABI mismatch");
#endif
#else
typedef struct {
    int width;
    int height;
} IMPFrameInfo;
#endif

/** Time stamp window of IMP_FrameSource_GetTimedFrame() */
typedef struct {
    uint64_t ts;            /**< Time stamp */
    uint64_t minus;         /**< Lower limit */
    uint64_t plus;          /**< Upper limit */
} IMPFrameTimestamp;

/** T23 encoder payload identifiers (SDK 1.3.0). */
typedef enum {
    PT_JPEG = 0,
    PT_H264 = 1,
    PT_H265 = 2,
} IMPPayloadType;

/**
 * Point structure
 */
typedef struct {
    int x;              /**< X coordinate */
    int y;              /**< Y coordinate */
} IMPPoint;

/**
 * Rectangle: two inclusive corners (width = p1.x - p0.x + 1) in every vendor
 * SDK, and what the library reads in OSD SetRgnAttr, IVS move and encoder ROI
 * (#2222, #2311).  Up to #2311 the SoCs other than T32/T33 had {x, y, width,
 * height} here: the same 16 bytes, but the library took width / height as the
 * lower right corner.
 */
typedef struct {
    IMPPoint p0;        /**< Upper left corner */
    IMPPoint p1;        /**< Lower right corner (inclusive) */
} IMPRect;

#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/** Start point of a line OSD region (#2222, #2311) */
typedef struct {
    IMPPoint p0;
} IMPLine;
#endif

/**
 * Sensor control interface type
 */
typedef enum {
    TX_SENSOR_CONTROL_INTERFACE_I2C = 1,    /**< I2C interface */
    TX_SENSOR_CONTROL_INTERFACE_SPI = 2     /**< SPI interface */
} IMPSensorControlBusType;                  /* vendor name */
typedef IMPSensorControlBusType TXSensorControlBusType;

/**
 * I2C bus information (vendor IMPI2CInfo, 28 bytes)
 */
typedef struct {
    char type[20];              /**< Sensor type string */
    int addr;                   /**< I2C address */
    union {
        int i2c_adapter_id;     /**< I2C adapter number (vendor name) */
        int i2c_adapter;        /**< the same, OpenIMP name */
    };
} IMPI2CInfo;
typedef IMPI2CInfo TXSNSI2CConfig;

/**
 * SPI bus information (vendor IMPSPIInfo, 36 bytes)
 */
typedef struct {
    char modalias[32];          /**< Sensor type string */
    int bus_num;                /**< SPI bus number */
} IMPSPIInfo;

#if defined(PLATFORM_T32) || defined(PLATFORM_T41)
/** Sensor frame rate */
typedef struct {
    uint32_t num;                       /**< fps numerator (16 bits used) */
    uint32_t den;                       /**< fps denominator (16 bits used) */
} IMPISPSensorFps;
#endif

/**
 * Sensor information (platform-specific layout, the vendor header of each SoC)
 *
 * The library hands the caller's object unchanged to the REGISTER_SENSOR
 * ioctl, so the public and the kernel layout are the same object:
 * - T10/T20/T21/T30/T31/C100: 80 bytes, 16-bit GPIO numbers at 0x48
 * - T23: 84 bytes, sensor_id at 0x20 before cbus_type, GPIOs at 0x4c
 * - T40/T41, T32/T33: extended structures (below)
 */
#if defined(PLATFORM_T23)
typedef struct {
    char name[32];                      /**< Sensor name (0x00) */
    unsigned short sensor_id;           /**< Sensor index (0x20) */
    TXSensorControlBusType cbus_type;   /**< Control bus type (0x24) */
    union {
        IMPI2CInfo i2c;                 /**< I2C bus information (0x28) */
        IMPSPIInfo spi;                 /**< SPI bus information (0x28) */
    };
    unsigned short rst_gpio;            /**< Reset GPIO (0x4c) */
    unsigned short pwdn_gpio;           /**< Power down GPIO (0x4e) */
    unsigned short power_gpio;          /**< Power GPIO (0x50) */
} IMPSensorInfo;

_Static_assert(offsetof(IMPSensorInfo, cbus_type) == 0x24,
               "T23 IMPSensorInfo.cbus_type ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, i2c) == 0x28,
               "T23 IMPSensorInfo.i2c ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, rst_gpio) == 0x4c,
               "T23 IMPSensorInfo.rst_gpio ABI mismatch");
_Static_assert(sizeof(IMPSensorInfo) == 0x54,
               "T23 IMPSensorInfo ABI mismatch (vendor: 84 bytes)");
#elif defined(PLATFORM_T32)
/**
 * T32 (vendor 2.x API, PRJ007): 116 bytes (0x74).  The T41 layout plus
 * the MIPI switch GPIO pair after power_gpio and the initial sensor frame
 * rate at the end.  Vendor libimp 2.2.0 IMP_ISP_AddSensor(vinum, info)
 * writes vinum into sensor_id (sh at 0x5c), keeps a 116-byte copy and
 * hands the caller's object unchanged to REGISTER_SENSOR (0x80745405,
 * size field 0x74), so public and kernel layouts are the same object.
 */
typedef struct {
    char name[32];                      /**< Sensor name (0x00-0x1f) */
    TXSensorControlBusType cbus_type;   /**< Control bus type (0x20) */
    union {
        TXSNSI2CConfig i2c;             /**< I2C bus information */
        struct {
            char modalias[32];          /**< SPI modalias */
            int bus_num;                /**< SPI bus number */
        } spi;
    };                                  /**< 0x24-0x47 */
    int rst_gpio;                       /**< Reset GPIO (0x48) */
    int pwdn_gpio;                      /**< Power down GPIO (0x4c) */
    int power_gpio;                     /**< Power GPIO (0x50) */
    int switch_gpio;                    /**< MIPI switch GPIO, multi-sensor (0x54) */
    int switch_gpio_state;              /**< MIPI switch level for this sensor (0x58) */
    unsigned short sensor_id;           /**< Sensor ID = VI number (0x5c) */
    short _reserved_pad;                /**< padding to 0x60 */
    int video_interface;                /**< IMPSensorVinType (0x60) */
    int mclk;                           /**< IMPSensorMclk (0x64) */
    int default_boot;                   /**< Default boot setting (0x68) */
    IMPISPSensorFps fps;                /**< Initial frame rate (0x6c) */
} IMPSensorInfo;

_Static_assert(offsetof(IMPSensorInfo, cbus_type) == 0x20,
               "T32 IMPSensorInfo.cbus_type ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, rst_gpio) == 0x48,
               "T32 IMPSensorInfo.rst_gpio ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, switch_gpio) == 0x54,
               "T32 IMPSensorInfo.switch_gpio ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, sensor_id) == 0x5c,
               "T32 IMPSensorInfo.sensor_id ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, video_interface) == 0x60,
               "T32 IMPSensorInfo.video_interface ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, default_boot) == 0x68,
               "T32 IMPSensorInfo.default_boot ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, fps) == 0x6c,
               "T32 IMPSensorInfo.fps ABI mismatch");
_Static_assert(sizeof(IMPSensorInfo) == 0x74,
               "T32 IMPSensorInfo ABI mismatch (vendor 2.x: 116 bytes)");
#elif defined(PLATFORM_T40) || defined(PLATFORM_T41)
/**
 * Vendor T40 1.3.1 / T41 1.2.5 imp_isp.h: 100 bytes (0x64).
 *
 * The kernel's sensor registration reads the whole object (the T40/T41
 * drivers expect the vendor layout up to default_boot at 0x60), so the
 * public type must stay at the vendor size.  A caller built against an
 * 84-byte object would otherwise let the kernel read 16 bytes past its
 * own variable.  There is no `private_data` member in the vendor header.
 */
typedef struct {
    char name[32];                      /**< Sensor name (0x00-0x1f) */
    TXSensorControlBusType cbus_type;   /**< Control bus type (0x20) */
    union {
        TXSNSI2CConfig i2c;             /**< I2C bus information */
        struct {
            char modalias[32];          /**< SPI modalias */
            int bus_num;                /**< SPI bus number */
        } spi;                          /**< 36 bytes, as in the vendor union */
    };                                  /**< 0x24-0x47 */
    int rst_gpio;                       /**< Reset GPIO (0x48) */
    int pwdn_gpio;                      /**< Power down GPIO (0x4c) */
    int power_gpio;                     /**< Power GPIO (0x50) */
    unsigned short sensor_id;           /**< Sensor ID (0x54) */
    short _reserved_pad;                /**< padding to 0x58 */
    int video_interface;                /**< IMPSensorVinType (0x58) */
    int mclk;                           /**< IMPSensorMclk (0x5c) */
    int default_boot;                   /**< Default boot setting (0x60) */
    /* Total: 0x64 = 100 bytes, as in the vendor header */
} IMPSensorInfo;

_Static_assert(offsetof(IMPSensorInfo, cbus_type) == 0x20,
               "T40/T41 IMPSensorInfo.cbus_type ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, rst_gpio) == 0x48,
               "T40/T41 IMPSensorInfo.rst_gpio ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, sensor_id) == 0x54,
               "T40/T41 IMPSensorInfo.sensor_id ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, video_interface) == 0x58,
               "T40/T41 IMPSensorInfo.video_interface ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, default_boot) == 0x60,
               "T40/T41 IMPSensorInfo.default_boot ABI mismatch");
_Static_assert(sizeof(IMPSensorInfo) == 0x64,
               "T40/T41 IMPSensorInfo ABI mismatch (vendor: 100 bytes)");
#else
typedef struct {
    char name[32];                      /**< Sensor name (0x00) */
    TXSensorControlBusType cbus_type;   /**< Control bus type (0x20) */
    union {
        IMPI2CInfo i2c;                 /**< I2C bus information (0x24) */
        IMPSPIInfo spi;                 /**< SPI bus information (0x24) */
    };
    unsigned short rst_gpio;            /**< Reset GPIO (0x48) */
    unsigned short pwdn_gpio;           /**< Power down GPIO (0x4a) */
    unsigned short power_gpio;          /**< Power GPIO (0x4c) */
} IMPSensorInfo;

_Static_assert(offsetof(IMPSensorInfo, i2c) == 0x24,
               "IMPSensorInfo.i2c ABI mismatch");
_Static_assert(offsetof(IMPSensorInfo, rst_gpio) == 0x48,
               "IMPSensorInfo.rst_gpio ABI mismatch");
_Static_assert(sizeof(IMPSensorInfo) == 0x50,
               "IMPSensorInfo ABI mismatch (vendor: 80 bytes)");
#endif

/**
 * Region handle type
 */
typedef int IMPRgnHandle;

/* the rest of the vendor interface of this SoC */
#define OPENIMP_ABI_PART_IMP_COMMON
#include "openimp_abi.h"
#undef OPENIMP_ABI_PART_IMP_COMMON

#ifdef __cplusplus
}
#endif

#endif /* __IMP_COMMON_H__ */
