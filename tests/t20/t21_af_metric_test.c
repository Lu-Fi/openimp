/*
 * Host test of IMP_ISP_Tuning_GetAFMetrices on T21 (openimp #1972): the driver
 * answers control 0x8000043 with the metric in the control value, as vendor
 * libimp 1.0.33 reads it; the pointer form (T31) left the result unwritten.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "core/globals.h"
#include "imp/imp_isp.h"
#include "isp/isp_tseries_dev.h"

extern int IMP_ISP_Tuning_GetAFMetrices(void *metrices);
static int fail_next;

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    int32_t *p;
    __builtin_va_list ap;

    (void)fd; (void)req;
    __builtin_va_start(ap, req);
    p = __builtin_va_arg(ap, int32_t *);
    __builtin_va_end(ap);
    if (fail_next) {
        errno = EINVAL;
        return -1;
    }
    if (p[0] == 1 && p[1] == 0x8000043)      /* {class, subcmd, value} */
        p[2] = 2732992;
    return 0;
}

ISPDevice *gISP;

int main(void)
{
    static ISPDevice dev;
    static uint8_t tuning_obj[16];
    uint32_t m[2] = { 7, 9 };
    int bad = 0;

    if (IMP_ISP_Tuning_GetAFMetrices(m) != -1)
        bad = printf("FAIL: no ISP device\n");
    gISP = &dev;
    dev.tuning = tuning_obj;
    dev.tuning_fd = 55;
    dev.tuning_state = 2;
    if (IMP_ISP_Tuning_GetAFMetrices(NULL) != -1)
        bad = printf("FAIL: NULL\n");
    if (IMP_ISP_Tuning_GetAFMetrices(m) != 0 || m[0] != 2732992 || m[1] != 9)
        bad = printf("FAIL: metric %u / %u\n", m[0], m[1]);
    fail_next = 1;
    m[0] = 7;
    if (IMP_ISP_Tuning_GetAFMetrices(m) != -1 || m[0] != 7)
        bad = printf("FAIL: failed ioctl\n");
    if (!bad)
        printf("t21_af_metric_test: ok\n");
    return bad != 0;
}
