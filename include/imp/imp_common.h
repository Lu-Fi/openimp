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
#if defined(PLATFORM_T32)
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
#else
#define DEV_ID_FS       0   /**< Frame Source */
#define DEV_ID_ENC      1   /**< Encoder */
#define DEV_ID_IVS      3   /**< IVS */
#define DEV_ID_OSD      4   /**< OSD */
#endif

/**
 * Video input interface (T40/T41)
 */
typedef enum {
    IMPVI_MAIN = 0,     /**< Main video input */
    IMPVI_SEC = 1       /**< Secondary video input */
#if defined(PLATFORM_T32)
    ,
    IMPVI_THR = 2,      /**< T32 2.x: third video input */
    IMPVI_FOUR = 3,     /**< T32 2.x: fourth video input */
    IMPVI_BUTT,         /**< T32 2.x: number of video inputs */
#endif
} IMPVI;

#if defined(PLATFORM_T32)
/* T32 2.x names the sensor/VI number type IMPVI_NUM */
typedef IMPVI IMPVI_NUM;
#endif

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
#if defined(PLATFORM_T32)
    /* T32 2.2.0 / T33 2.0.2.1: listed after PIX_FMT_NB (#2222) */
    PIX_FMT_YUV422 = 37,
    PIX_FMT_YVU422 = 38,
    PIX_FMT_UVY422 = 39,
    PIX_FMT_VUY422 = 40,
    PIX_FMT_RAW8 = 41,
    PIX_FMT_RAW16 = 42,
    PIX_FMT_2BIT = 43,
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

typedef struct {
    uint64_t ts;
    uint64_t minus;
    uint64_t plus;
} IMPFrameTimestamp;

_Static_assert(offsetof(IMPFrameInfo, direct_phyAddr) == 0x20,
               "legacy IMPFrameInfo.direct_phyAddr ABI mismatch");
_Static_assert(offsetof(IMPFrameInfo, timeStamp) == 0x28,
               "legacy IMPFrameInfo.timeStamp ABI mismatch");
_Static_assert(sizeof(IMPFrameInfo) == 0x38,
               "legacy IMPFrameInfo ABI mismatch");
#elif defined(PLATFORM_T21) || defined(PLATFORM_T30)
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

typedef struct {
    uint64_t ts;
    uint64_t minus;
    uint64_t plus;
} IMPFrameTimestamp;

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

#if defined(PLATFORM_T32)
typedef struct {
    uint64_t ts;
    uint64_t minus;
    uint64_t plus;
} IMPFrameTimestamp;
#endif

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

/** T23 encoder payload identifiers (SDK 1.3.0). */
typedef enum {
    PT_JPEG = 0,
    PT_H264 = 1,
    PT_H265 = 2,
} IMPPayloadType;

#if !defined(PLATFORM_T32)
/**
 * Rectangle structure
 */
typedef struct {
    int x;              /**< X coordinate */
    int y;              /**< Y coordinate */
    int width;          /**< Width */
    int height;         /**< Height */
} IMPRect;

#endif
/**
 * Point structure
 */
typedef struct {
    int x;              /**< X coordinate */
    int y;              /**< Y coordinate */
} IMPPoint;
#if defined(PLATFORM_T32)

/**
 * Rectangle, T32 2.2.0 / T33 2.0.2.1: two inclusive corners (width =
 * p1.x - p0.x + 1), as the vendor library reads it in OSD SetRgnAttr,
 * IVS move and encoder ROI (#2222)
 */
typedef struct {
    IMPPoint p0;        /**< Upper left corner */
    IMPPoint p1;        /**< Lower right corner (inclusive) */
} IMPRect;
#endif

#if defined(PLATFORM_T32)
/* T32 2.2.0 / T33 2.0.2.1 (#2222) */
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
} TXSensorControlBusType;

/**
 * I2C configuration
 * NOTE: Platform-specific layout! T23 has different field order than T31.
 */
#if defined(PLATFORM_T23)
typedef struct {
    char type[20];      /**< Sensor type string */
    int addr;           /**< I2C address */
} TXSNSI2CConfig;
#else
typedef struct {
    char type[20];      /**< Sensor type string */
    int addr;           /**< I2C address */
    int i2c_adapter;    /**< I2C adapter number */
} TXSNSI2CConfig;
#endif

/**
 * Sensor information (platform-specific layout)
 *
 * Structure size varies by platform to match kernel driver expectations:
 * - T31/T21/C100: 80 bytes (0x50) - no private_data field
 * - T23: 84 bytes (0x54) - cbus_type at offset 0x24 (36), i2c_adapter at offset 0x40 (64)
 * - T40/T41: Extended structure with additional fields
 *
 * T23 kernel reads:
 *   *(arg3 + 0x24) = cbus_type (offset 36)
 *   *(arg3 + 0x40) = i2c_adapter (offset 64)
 */
#if defined(PLATFORM_T23)
typedef struct {
    char name[32];                          /**< Sensor name (0-31) */
    int reserved1;                          /**< Reserved/padding (32-35) */
    TXSensorControlBusType cbus_type;       /**< Control bus type at offset 0x24 (36-39) */
    TXSNSI2CConfig i2c;                     /**< I2C: type[20] + addr[4] = 24 bytes (40-63) */
    int i2c_adapter;                        /**< I2C adapter at offset 0x40 (64-67) */
    int rst_gpio;                           /**< Reset GPIO (68-71) */
    int pwdn_gpio;                          /**< Power down GPIO (72-75) */
    int power_gpio;                         /**< Power GPIO (76-79) */
    int sensor_id;                          /**< Sensor ID (80-83) */
    /* Total: 32+4+4+24+4+4+4+4+4 = 84 bytes */
} IMPSensorInfo;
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
    uint32_t num;                       /**< fps numerator (16 bits used) */
    uint32_t den;                       /**< fps denominator (16 bits used) */
} IMPISPSensorFps;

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
    char name[32];                          /**< Sensor name */
    TXSensorControlBusType cbus_type;       /**< Control bus type */
    TXSNSI2CConfig i2c;                     /**< I2C configuration */
    int rst_gpio;                           /**< Reset GPIO */
    int pwdn_gpio;                          /**< Power down GPIO */
    int power_gpio;                         /**< Power GPIO */
    int sensor_id;                          /**< Sensor ID */
    /* Note: T31/T21/C100 have no field here, keeping struct at 80 bytes */
} IMPSensorInfo;
#endif

/**
 * Region handle type
 */
typedef int IMPRgnHandle;

#ifdef __cplusplus
}
#endif

#endif /* __IMP_COMMON_H__ */
