/*
 * isp_gap_test - T20/T21 ISP vendor calls added in the gap work of
 * 2026-10-10: SetDPStrength (T20, T21), SetAntiFogAttr (T21), Set/GetWDRAttr
 * and Set/GetISPHVflip (T20/T10).  src/isp/isp_tseries.c against a fake
 * tuning device (--wrap=ioctl); the expected controls and the caching are
 * those of the vendor libimp (T20 3.12.0, T21 1.0.33).  T30 (1.0.5) also
 * SetISPLDC: the link ioctl sequence on the ISP device.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "imp/imp_isp.h"
#include "isp/isp_tseries_dev.h"

ISPDevice *gISP;
int IMP_ISP_Tuning_AE_SetROI(void *roi);   /* not declared in the OpenIMP header */
int IMP_ISP_Tuning_AE_GetROI(void *roi);
int IMP_ISP_Tuning_SetISPProcess(void *mode);
int IMP_ISP_Tuning_SetFWFreeze(int mode);
int IMP_ISP_Tuning_SetShading(void *mode);

/* stubs for the rest of libimp */
int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }
void *IMP_Alloc(void *info, int size, const char *owner) { (void)info; (void)size; (void)owner; return NULL; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
int IMP_Encoder_RequestIDR(int chn) { (void)chn; return 0; }  /* DisableMovestate */

#if defined(PLATFORM_T30)
#define WDR_CID 0x8000169      /* T30 1.0.5 */
#else
#define WDR_CID 0x98e912       /* T20/T10 3.12.0 */
#endif
#define TUNING_FD 77
#define G_CTRL 0xc008561bUL
#define S_CTRL 0xc008561cUL
#define TUNING 0xc00c56c6UL

typedef struct { int32_t id; int32_t value; } Ctrl;

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, \
    __LINE__, #c); failures++; } } while (0)

/* fake driver */
static int s_calls, g_calls, t_calls;
static int32_t last_id, last_val;
static int32_t ctrl_val[0x1000];          /* by id & 0xfff */
static int wdr_ret;                       /* errno for the WDR control */
static int32_t last_tuning_sub, last_tuning_val;
static int tbl_calls, tbl_set_table;
static uint16_t tbl_last[3][2];
#if defined(PLATFORM_T30)
static int temper_calls, temper_dir;
static int sinter_calls, sinter_dir, sinter_fail;
static unsigned char sinter_blk[112];
#define ISP_FD 78
static unsigned long link_req[8], link_fail;
static int32_t link_arg[8];
static int link_n;
#endif

int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
#if defined(PLATFORM_T30)
    if (fd == ISP_FD) {                 /* link ioctls of SetISPLDC */
        if (link_n < 8) {
            link_req[link_n] = request;
            link_arg[link_n] = arg ? *(int32_t *)arg : 0x7fffffff;
        }
        link_n++;
        if (link_fail && request == link_fail) {
            errno = EPERM;
            return -1;
        }
        return 0;
    }
#endif
    if (fd != TUNING_FD) {
        errno = EBADF;
        return -1;
    }
    if (request == S_CTRL || request == G_CTRL) {
        Ctrl *c = arg;

        if (request == S_CTRL) {
            s_calls++;
            last_id = c->id;
            last_val = c->value;
        } else {
            g_calls++;
        }
        if (c->id == WDR_CID && wdr_ret) {
            errno = wdr_ret;
            return -1;
        }
        if (request == S_CTRL)
            ctrl_val[c->id & 0xfff] = c->value;
        else
            c->value = ctrl_val[c->id & 0xfff];
        return 0;
    }
    if (request == TUNING) {
        int32_t *w = arg;               /* {dir, subcmd, value} */

        if (w[1] == 0x8000161) {
            /* calibration table ioctl: {table, rows, cols, elem, flag, buf};
             * two 16-bit columns, 3 rows, kept per table id */
            struct { uint32_t table, rows, cols, elem, flag; void *buf; } *r;
            void *pp;
            static uint16_t store[3][3][2];
            static int init[3];
            int k;
            int i;

            memcpy(&pp, (char *)arg + 8, sizeof(pp));   /* ptr after {dir, subcmd} */
            r = pp;
            k = r->table == 109 ? 0 : r->table == 132 ? 1 : r->table == 83 ? 2 : -1;
            if (k < 0) {
                errno = EPERM;
                return -1;
            }
            if (!init[k]) {
                for (i = 0; i < 3; i++) {
                    store[k][i][0] = 10 + i;
                    store[k][i][1] = 100 + 20 * i;
                }
                init[k] = 1;
            }
            tbl_calls++;
            if (w[0] == 1) {            /* get */
                r->rows = 3; r->cols = 2; r->elem = 2;
                if (r->flag && r->buf)
                    memcpy(r->buf, store[k], sizeof(store[k]));
            } else if (r->buf) {         /* set */
                memcpy(store[k], r->buf, sizeof(store[k]));
                tbl_set_table = (int)r->table;
                memcpy(tbl_last, r->buf, sizeof(tbl_last));
            }
            return 0;
        }
#if defined(PLATFORM_T30)
        if (w[1] == 0x800002c) {        /* SYSTEM_TAB: 112-byte sinter block by pointer (#2308) */
            void *pp;

            memcpy(&pp, (char *)arg + 8, sizeof(pp));
            sinter_calls++;
            sinter_dir = w[0];
            if (sinter_fail) {
                errno = EINVAL;
                return -1;
            }
            if (w[0] == 0)
                memcpy(sinter_blk, pp, sizeof(sinter_blk));
            else
                memcpy(pp, sinter_blk, sizeof(sinter_blk));
            return 0;
        }
        if (w[1] == 0x8000083) {        /* TEMPER_ATTR: 8-byte {mode, strength} by pointer */
            static unsigned char temper[8];
            void *pp;

            memcpy(&pp, (char *)arg + 8, sizeof(pp));
            temper_calls++;
            temper_dir = w[0];
            if (w[0] == 0)
                memcpy(temper, pp, sizeof(temper));
            else
                memcpy(pp, temper, sizeof(temper));
            return 0;
        }
#endif
        t_calls++;
        last_tuning_sub = w[1];
        last_tuning_val = w[2];
        return 0;
    }
    errno = EINVAL;
    return -1;
}

int main(void)
{
    static ISPDevice isp;
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
    IMPISPTuningOpsMode h, v;
#endif

    gISP = &isp;
    isp.tuning_fd = TUNING_FD;
    isp.tuning = &isp;
    isp.tuning_state = 2;

#if defined(PLATFORM_T30)
    /* T30 1.0.5 SetDPStrength (0xdb1c8): isp_table_tuning_ratio(0x53, min(ratio, 200)),
     * percent of the tuning table 83 (element 1 of every row); no 0x8000062 */
    tbl_calls = 0; tbl_set_table = 0;
    CHECK(IMP_ISP_Tuning_SetDPStrength(100) == 0 && tbl_set_table == 83);
    CHECK(tbl_last[0][1] == 100 && tbl_last[1][1] == 120 && tbl_last[2][1] == 140);
    CHECK(IMP_ISP_Tuning_SetDPStrength(1000) == 0 && tbl_last[0][1] == 200 && tbl_last[2][1] == 280); /* cap 200 % */
    CHECK(IMP_ISP_Tuning_SetDPStrength(50) == 0 && tbl_last[0][1] == 50 && tbl_last[2][0] == 12);   /* from the baseline */
    CHECK(IMP_ISP_Tuning_SetDPStrength(0) == 0 && tbl_last[1][1] == 0);
    CHECK(last_tuning_sub != 0x8000062);
    tbl_calls = 0; tbl_set_table = 0;
#else
    /* SetDPStrength: capped at 200 %, 100 % = driver DPC ratio 128 */
    CHECK(IMP_ISP_Tuning_SetDPStrength(100) == 0);
    CHECK(t_calls == 1 && last_tuning_sub == 0x8000062 && last_tuning_val == 128);
    CHECK(IMP_ISP_Tuning_SetDPStrength(1000) == 0);
    CHECK(last_tuning_val == 255);                       /* 200 % */
    CHECK(IMP_ISP_Tuning_SetDPStrength(0) == 0 && last_tuning_val == 0);
#endif
    isp.tuning_state = 1;
    CHECK(IMP_ISP_Tuning_SetDPStrength(100) == -1);      /* tuning not running */
    isp.tuning_state = 2;

#if defined(PLATFORM_T20)
    /* T10/T20 SetAntiFogAttr: V4L2 control 0x98e903 (CUSTOM_ANTI_FOG), the
     * driver judges the level; without tuning -1 */
    CHECK(IMP_ISP_Tuning_SetAntiFogAttr(3) == 0);
    CHECK(last_id == 0x98e903 && last_val == 3);
    isp.tuning_state = 1;
    CHECK(IMP_ISP_Tuning_SetAntiFogAttr(1) == -1);
    isp.tuning_state = 2;
    /* SetMeshShadingScale: the open driver's lens-shading scale control */
    CHECK(IMP_ISP_Tuning_SetMeshShadingScale(IMPISP_SHAD_SCALE_U) == 0);
    CHECK(last_tuning_sub == 0x80000a3 && last_tuning_val == 3);
    isp.tuning_state = 1;
    CHECK(IMP_ISP_Tuning_SetMeshShadingScale(IMPISP_SHAD_SCALE_L) == -1);
    isp.tuning_state = 2;
#endif
#if !defined(PLATFORM_T20)
    /* T21/T30 SetAntiFogAttr: the enum travels as control 0x8000163 */
    CHECK(IMP_ISP_Tuning_SetAntiFogAttr(2) == 0);
    CHECK(last_id == 0x8000163 && last_val == 2);
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
    /* ISPHVflip = the two flip controls, hflip first; T10/T20 (vendor
     * 3.12.0 0x5d684, #944) also switch an AUTO Temper to MANUAL and back
     * around them (CUSTOM_TEMPER 0x98e90c twice) */
    s_calls = 0;
    CHECK(IMP_ISP_Tuning_SetISPHVflip(IMPISP_TUNING_OPS_MODE_ENABLE,
                                      IMPISP_TUNING_OPS_MODE_DISABLE) == 0);
#if defined(PLATFORM_T20)
    CHECK(s_calls == 4);
#else
    CHECK(s_calls == 2);
#endif
    CHECK(ctrl_val[0x914] == 1 && ctrl_val[0x915] == 0);
    CHECK(IMP_ISP_Tuning_SetISPHVflip(IMPISP_TUNING_OPS_MODE_DISABLE,
                                      IMPISP_TUNING_OPS_MODE_ENABLE) == 0);
    CHECK(ctrl_val[0x914] == 0 && ctrl_val[0x915] == 1);
    CHECK(IMP_ISP_Tuning_GetISPHVflip(&h, &v) == 0);
    CHECK(h == IMPISP_TUNING_OPS_MODE_DISABLE && v == IMPISP_TUNING_OPS_MODE_ENABLE);
    CHECK(IMP_ISP_Tuning_GetISPHVflip(NULL, &v) == -1);
    CHECK(IMP_ISP_Tuning_GetISPHVflip(&h, NULL) == -1);

    /* WDR: V4L2 control (T20 0x98e912, T30 0x8000169), unchanged mode
     * answers without the driver */
    s_calls = 0;
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_DISABLE) == 0);
    CHECK(s_calls == 0);                                 /* cached 0 */
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0);
    CHECK(s_calls == 1 && last_id == WDR_CID && last_val == 1);
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0);
    CHECK(s_calls == 1);
    CHECK(IMP_ISP_Tuning_GetWDRAttr(&h) == 0 && h == IMPISP_TUNING_OPS_MODE_ENABLE);
    wdr_ret = EPERM;                                     /* no WDR buffer */
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_DISABLE) == -1);
    h = IMPISP_TUNING_OPS_MODE_DISABLE;
    CHECK(IMP_ISP_Tuning_GetWDRAttr(&h) == -1);          /* error + cached mode */
    CHECK(h == IMPISP_TUNING_OPS_MODE_ENABLE);
    CHECK(IMP_ISP_Tuning_GetWDRAttr(NULL) == -1);
    isp.tuning_state = 1;
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_DISABLE) == -1);
    CHECK(IMP_ISP_Tuning_GetWDRAttr(&h) == -1);
    isp.tuning_state = 2;
#endif
#if defined(PLATFORM_T30)
    {
        IMPISPWB wb = { .rgain = 0x123, .bgain = 0x2ab }, got;
        IMPISPAeStrategy st = IMPISP_AE_STRATEGY_BUTT;
        IMPISPTemperDenoiseAttr tn = { .type = IMPISP_TEMPER_MANUAL,
                                       .temper_strength = 77 }, tg;

        /* AE strategy: tuning control 0x8000022 (value) */
        t_calls = 0;
        CHECK(IMP_ISP_Tuning_SetAeStrategy((IMPISPAeStrategy)1) == 0);
        CHECK(last_tuning_sub == 0x8000022 && last_tuning_val == 1);
        CHECK(IMP_ISP_Tuning_GetAeStrategy(&st) == 0);
        CHECK(IMP_ISP_Tuning_GetAeStrategy(NULL) == -1);
        /* CWF shift: tuning control 0x8000001, rgain << 16 | bgain */
        CHECK(IMP_ISP_Tuning_Awb_SetCwfShift(&wb) == 0);
        CHECK(last_tuning_sub == 0x8000001 &&
              (uint32_t)last_tuning_val == ((0x123u << 16) | 0x2ab));
        CHECK(IMP_ISP_Tuning_Awb_SetCwfShift(NULL) == -1);
        CHECK(IMP_ISP_Tuning_Awb_GetCwfShift(NULL) == -1);
        memset(&got, 0, sizeof(got));
        CHECK(IMP_ISP_Tuning_Awb_GetCwfShift(&got) == 0);
        /* AF threshold: needs a tuning block, no driver call */
        t_calls = 0;
        CHECK(IMP_ISP_Tuning_SetAFThreshold(0x1234) == 0 && t_calls == 0);
        isp.tuning = NULL;
        CHECK(IMP_ISP_Tuning_SetAFThreshold(1) == -1);
        isp.tuning = &isp;
        /* Temper attr (vendor 1.0.5 0xd6520 / 0xd66f8): tuning SET/GET 0x8000083 with the
         * 8-byte attribute; SetTemperDnsCtl goes through the same control (#202) */
        temper_calls = 0;
        CHECK(IMP_ISP_Tuning_SetTemperDnsAttr(&tn) == 0 && temper_calls == 1 && temper_dir == 0);
        tn.temper_strength = 99;
        CHECK(IMP_ISP_Tuning_SetTemperDnsCtl(&tn) == 0 && temper_calls == 2 && temper_dir == 0);
        memset(&tg, 0, sizeof(tg));
        CHECK(IMP_ISP_Tuning_GetTemperDnsAttr(&tg) == 0 && temper_calls == 3 && temper_dir == 1 &&
              tg.type == IMPISP_TEMPER_MANUAL && tg.temper_strength == 99);
        CHECK(IMP_ISP_Tuning_SetTemperDnsCtl(NULL) == -1);
        CHECK(IMP_ISP_Tuning_GetTemperDnsAttr(NULL) == -1);
        isp.tuning_state = 1;
        CHECK(IMP_ISP_Tuning_SetTemperDnsAttr(&tn) == -1 && temper_calls == 3);
        isp.tuning_state = 2;
        {
            /* Sinter attr (vendor 1.0.5 0xc6860 / 0xc6b80, #2308): tuning SET/GET
             * 0x800002c with the 112-byte system-table block; [70] = 1, MANUAL also
             * [10] = [98] = 1 and [43] = strength; unknown type: empty block. */
            IMPISPSinterDenoiseAttr sa = { .enable = IMPISP_TUNING_OPS_MODE_ENABLE,
                                           .type = IMPISP_TUNING_OPS_TYPE_MANUAL,
                                           .sinter_strength = 77 };
            IMPISPSinterDenoiseAttr sg;
            unsigned char z[112];

            memset(z, 0, sizeof(z));
            sinter_calls = 0;
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == 0 && sinter_calls == 1 && sinter_dir == 0);
            CHECK(sinter_blk[70] == 1 && sinter_blk[10] == 1 && sinter_blk[98] == 1 &&
                  sinter_blk[43] == 77);
            memset(&sg, 0xff, sizeof(sg));
            CHECK(IMP_ISP_Tuning_GetSinterDnsAttr(&sg) == 0 && sinter_calls == 2 && sinter_dir == 1 &&
                  sg.enable == IMPISP_TUNING_OPS_MODE_ENABLE &&
                  sg.type == IMPISP_TUNING_OPS_TYPE_MANUAL && sg.sinter_strength == 77);
            sa.type = IMPISP_TUNING_OPS_TYPE_AUTO;
            sa.enable = IMPISP_TUNING_OPS_MODE_DISABLE; /* ignored by the vendor */
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == 0 && sinter_calls == 3);
            CHECK(sinter_blk[70] == 1 && sinter_blk[10] == 0 && sinter_blk[98] == 0 &&
                  sinter_blk[43] == 0);
            CHECK(IMP_ISP_Tuning_GetSinterDnsAttr(&sg) == 0 &&
                  sg.type == IMPISP_TUNING_OPS_TYPE_AUTO && sg.sinter_strength == 0);
            sa.type = (IMPISPTuningOpsType)7;      /* unknown: sent as an empty block */
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == 0 && sinter_calls == 5 &&
                  memcmp(sinter_blk, z, sizeof(z)) == 0);
            sinter_fail = 1;                      /* ioctl result passes through */
            sa.type = IMPISP_TUNING_OPS_TYPE_MANUAL;
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == -1 && sinter_calls == 6);
            memset(&sg, 0, sizeof(sg));
            CHECK(IMP_ISP_Tuning_GetSinterDnsAttr(&sg) == -1 && sinter_calls == 7 &&
                  sg.enable == IMPISP_TUNING_OPS_MODE_ENABLE); /* filled anyway */
            sinter_fail = 0;
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(NULL) == -1);
            CHECK(IMP_ISP_Tuning_GetSinterDnsAttr(NULL) == -1 && sinter_calls == 7);
            isp.tuning_state = 1;
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == -1);
            CHECK(IMP_ISP_Tuning_GetSinterDnsAttr(&sg) == -1 && sinter_calls == 7);
            isp.tuning_state = 2;
            isp.tuning = NULL;
            CHECK(IMP_ISP_Tuning_SetSinterDnsAttr(&sa) == -1 && sinter_calls == 7);
            isp.tuning = &isp;
        }
    }
    {
        /* Sinter/Temper strength (T30 1.0.5 0xdb0dc / 0xdaff0): the stock libimp
         * scales driver table 109 / 132 (element 1 of every row) by the value in
         * percent, capped at 200; OpenIMP takes it the same way (#1030), so 100
         * leaves the table as read and 200 doubles it.  The table is rescaled
         * from the first read, so repeated calls do not compound. */
        uint32_t sv = 0, tv = 0;
#ifdef PLATFORM_T30
/* T30 takes the vendor percentage (#700): 100 = table, 200 cap */
#define SINTER_NEUTRAL 100
#define SINTER_DOUBLE 200
#define SINTER_CAPPED_GET 200
#define TEMPER_HALF 50
#else
#define SINTER_NEUTRAL 128
#define SINTER_DOUBLE 256
#define SINTER_CAPPED_GET 1000
#define TEMPER_HALF 64
#endif

        tbl_calls = 0; tbl_set_table = 0;
        CHECK(IMP_ISP_Tuning_SetSinterStrength(SINTER_NEUTRAL) == 0 && tbl_set_table == 109);
        CHECK(tbl_last[0][1] == 100 && tbl_last[1][1] == 120 && tbl_last[2][1] == 140);
        CHECK(IMP_ISP_Tuning_SetSinterStrength(SINTER_DOUBLE) == 0);
        CHECK(tbl_last[0][1] == 200 && tbl_last[1][1] == 240 && tbl_last[2][1] == 280);
        CHECK(tbl_last[0][0] == 10 && tbl_last[2][0] == 12);      /* column 0 untouched */
        CHECK(IMP_ISP_Tuning_SetSinterStrength(SINTER_DOUBLE) == 0 && tbl_last[0][1] == 200);
        CHECK(IMP_ISP_Tuning_SetSinterStrength(1000) == 0 && tbl_last[0][1] == 200); /* cap 200 % */
        CHECK(IMP_ISP_Tuning_GetSinterStrength(&sv) == 0 && sv == SINTER_CAPPED_GET);
        CHECK(IMP_ISP_Tuning_GetSinterStrength(NULL) == -1);
        CHECK(IMP_ISP_Tuning_SetTemperStrength(TEMPER_HALF) == 0 && tbl_set_table == 132);
        CHECK(tbl_last[0][1] == 50 && tbl_last[1][1] == 60 && tbl_last[2][1] == 70);
        CHECK(IMP_ISP_Tuning_GetTemperStrength(&tv) == 0 && tv == TEMPER_HALF);
        CHECK(IMP_ISP_Tuning_GetTemperStrength(NULL) == -1);
        isp.tuning_state = 1;
        CHECK(IMP_ISP_Tuning_SetSinterStrength(SINTER_NEUTRAL) == -1);
        isp.tuning_state = 2;

        /* scene mode and colour effect: V4L2 controls 0x9a091a / 0x98091f, value by value */
        {
            IMPISPSceneMode sm = (IMPISPSceneMode)0;
            IMPISPColorfxMode cm = (IMPISPColorfxMode)0;

            CHECK(IMP_ISP_Tuning_SetSceneMode((IMPISPSceneMode)5) == 0 &&
                  last_id == 0x9a091a && last_val == 5);
            CHECK(IMP_ISP_Tuning_GetSceneMode(&sm) == 0 && (int)sm == 5);
            CHECK(IMP_ISP_Tuning_SetColorfxMode((IMPISPColorfxMode)9) == 0 &&
                  last_id == 0x98091f && last_val == 9);
            CHECK(IMP_ISP_Tuning_GetColorfxMode(&cm) == 0 && (int)cm == 9);
            CHECK(IMP_ISP_Tuning_GetSceneMode(NULL) == -1);
            CHECK(IMP_ISP_Tuning_GetColorfxMode(NULL) == -1);
        }
    }
    {
        /* AE ROI (T30 1.0.5 0xd978c / 0xd9688): tuning control 0x8000024
         * with the four ROI bytes by value (the T31 control 0x8000035 is
         * refused by the T30 driver); Set refuses a box that does not
         * satisfy b[3] < b[1] && b[2] < b[0] without a driver call. */
        uint8_t roi[4] = { 10, 20, 3, 4 };
        uint8_t bad[4] = { 1, 2, 5, 6 };
        uint8_t got[4] = { 0 };
        int32_t packed;

        t_calls = 0;
        CHECK(IMP_ISP_Tuning_AE_SetROI(roi) == 0);
        memcpy(&packed, roi, sizeof(packed));
        CHECK(t_calls == 1 && last_tuning_sub == 0x8000024 && last_tuning_val == packed);
        CHECK(IMP_ISP_Tuning_AE_SetROI(bad) == -1 && t_calls == 1);
        CHECK(IMP_ISP_Tuning_AE_SetROI(NULL) == -1 && t_calls == 1);
        CHECK(IMP_ISP_Tuning_AE_GetROI(got) == 0 && t_calls == 2 && last_tuning_sub == 0x8000024);
        CHECK(IMP_ISP_Tuning_AE_GetROI(NULL) == -1);
        isp.tuning_state = 1;
        CHECK(IMP_ISP_Tuning_AE_SetROI(roi) == -1);
        isp.tuning_state = 2;
    }
    {
        /* SetISPProcess / SetFWFreeze (T30 1.0.5 0xdb8f8 / 0xdba84): the mode
         * is the S_CTRL value of 0x8000164 / 0x8000165; a mode equal to the
         * cached one (0 after EnableTuning) is answered without a driver
         * call.  SetShading (0xdb9b0): S_CTRL 0x8000166, no cache. */
        int before = s_calls;

        CHECK(IMP_ISP_Tuning_SetISPProcess((void *)(intptr_t)0) == 0 && s_calls == before);
        CHECK(IMP_ISP_Tuning_SetISPProcess((void *)(intptr_t)1) == 0 &&
              s_calls == before + 1 && last_id == 0x8000164 && last_val == 1);
        CHECK(IMP_ISP_Tuning_SetISPProcess((void *)(intptr_t)1) == 0 && s_calls == before + 1);
        CHECK(IMP_ISP_Tuning_SetISPProcess((void *)(intptr_t)0) == 0 &&
              s_calls == before + 2 && last_id == 0x8000164 && last_val == 0);
        CHECK(IMP_ISP_Tuning_SetFWFreeze(0) == 0 && s_calls == before + 2);
        CHECK(IMP_ISP_Tuning_SetFWFreeze(1) == 0 &&
              s_calls == before + 3 && last_id == 0x8000165 && last_val == 1);
        CHECK(IMP_ISP_Tuning_SetShading((void *)(intptr_t)3) == 0 &&
              s_calls == before + 4 && last_id == 0x8000166 && last_val == 3);
        isp.tuning_state = 1;
        CHECK(IMP_ISP_Tuning_SetISPProcess((void *)(intptr_t)1) == -1);
        CHECK(IMP_ISP_Tuning_SetFWFreeze(1) == -1);
        CHECK(IMP_ISP_Tuning_SetFWFreeze(0) == -1);
        CHECK(IMP_ISP_Tuning_SetShading((void *)(intptr_t)1) == -1);
        isp.tuning_state = 2;
    }
    {
        /* SetISPLDC (T30 1.0.5 0xd56f0): link stream off, destroy (&-1), create
         * link 2 (on) / 0 (off), link stream on, on the ISP device; the sensor
         * is started first while the library has not done it yet */
        isp.fd = ISP_FD;
        link_n = 0;
        CHECK(IMP_ISP_Tuning_SetISPLDC(IMPISP_TUNING_OPS_MODE_ENABLE) == 0 && link_n == 5);
        CHECK(link_req[0] == 0x80045612 && link_req[1] == 0x800456d3 &&
              link_req[2] == 0x800456d1 && link_arg[2] == -1 &&
              link_req[3] == 0x800456d0 && link_arg[3] == 2 && link_req[4] == 0x800456d2);
        link_n = 0;
        CHECK(IMP_ISP_Tuning_SetISPLDC(IMPISP_TUNING_OPS_MODE_DISABLE) == 0 && link_n == 4);
        CHECK(link_req[0] == 0x800456d3 && link_req[2] == 0x800456d0 && link_arg[2] == 0 &&
              link_req[3] == 0x800456d2);
        link_n = 0;
        CHECK(IMP_ISP_Tuning_SetISPLDC((IMPISPTuningOpsMode)7) == 0 && link_arg[2] == 2);
        link_fail = 0x800456d1;           /* a failing step: -1, nothing after it */
        link_n = 0;
        CHECK(IMP_ISP_Tuning_SetISPLDC(IMPISP_TUNING_OPS_MODE_ENABLE) == -1 && link_n == 2);
        link_fail = 0;
        gISP = NULL;
        CHECK(IMP_ISP_Tuning_SetISPLDC(IMPISP_TUNING_OPS_MODE_ENABLE) == -1);
        gISP = &isp;
    }
#endif
    if (failures) {
        fprintf(stderr, "isp_gap_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("isp_gap_test: PASS");
    return 0;
}
