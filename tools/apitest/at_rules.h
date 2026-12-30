/* Verdict rules of the API test program that differ per SoC or sensor (openimp #2645); host test tests/t30/apitest_rules_test.c */
#ifndef AT_RULES_H
#define AT_RULES_H
#include <stdint.h>
#include <string.h>

/* Scene mode read back after a set.  The stock T30 driver never stores it: apical_isp_core_ops_s_ctrl (tx-isp-t30.ko 0x6128) has no
 * write to tuning + 0x40a0, the word apical_isp_core_ops_g_ctrl returns (0x8b08), so there the mode must NOT change. */
static inline int at_scene_rb_ok(int t30, int set, int orig, int cur)
{
    return cur == (t30 ? orig : set);
}

/* Sensor registers of t30pass_sensorreg: two registers that prove a real read and one to write back unchanged */
struct at_sreg {
    uint16_t hi, lo, wb;
    int id;             /* the exact 16-bit value of hi:lo, -1 = only min..max */
    int min, max;
};

/* 0 = no register of this sensor is known to be safe */
static inline int at_t30_sreg(const char *sensor, struct at_sreg *s)
{
    if (!strncmp(sensor, "sc", 2)) {            /* chip id, gain mode */
        *s = (struct at_sreg){ 0x3107, 0x3108, 0x3e03, strncmp(sensor, "sc4236", 6) ? -1 : 0x3235, 0x0100, 0xfefe };
        return 1;
    }
    if (!strncmp(sensor, "imx307", 6) || !strncmp(sensor, "imx327", 6)) {   /* VMAX: at least the 1080 lines of the picture */
        *s = (struct at_sreg){ 0x3019, 0x3018, 0x3018, -1, 1080, 0xfefe };
        return 1;
    }
    return 0;
}

static inline int at_t30_sreg_ok(const struct at_sreg *s, uint32_t hi, uint32_t lo)
{
    int v = (int)((hi & 0xff) << 8 | (lo & 0xff));

    return s->id >= 0 ? v == s->id : v >= s->min && v <= s->max;
}
#endif
