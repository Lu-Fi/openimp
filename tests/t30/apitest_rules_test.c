/* openimp #2645: verdict rules of tools/apitest (at_rules.h). */
#include <stdio.h>
#include "../../tools/apitest/at_rules.h"
static int bad;
#define CK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad = 1; } } while (0)
int main(void)
{
    struct at_sreg s;

    /* scene: T30 stock keeps 0; a driver that stores the mode is not stock there */
    CK(at_scene_rb_ok(1, 2, 0, 0));
    CK(!at_scene_rb_ok(1, 2, 0, 2));
    CK(!at_scene_rb_ok(1, 2, 0, -1));       /* get wrote nothing */
    /* every other SoC: the mode that was set, nothing else */
    CK(at_scene_rb_ok(0, 2, 0, 2));
    CK(!at_scene_rb_ok(0, 2, 0, 0));
    CK(!at_scene_rb_ok(0, 2, 0, 5));
    /* sc4236: exactly its id */
    CK(at_t30_sreg("sc4236", &s) && s.hi == 0x3107 && s.lo == 0x3108 && s.wb == 0x3e03);
    CK(at_t30_sreg_ok(&s, 0x32, 0x35));
    CK(!at_t30_sreg_ok(&s, 0x32, 0x36));
    CK(!at_t30_sreg_ok(&s, 0, 0));
    /* another SmartSens: some id, not an empty or floating bus */
    CK(at_t30_sreg("sc2335", &s) && at_t30_sreg_ok(&s, 0xcb, 0x14) && !at_t30_sreg_ok(&s, 0, 0) && !at_t30_sreg_ok(&s, 0xff, 0xff));
    /* imx307: VMAX 1125 (30 fps), 1350 (25 fps), 2250 (15 fps); a read that returns nothing fails */
    CK(at_t30_sreg("imx307", &s) && s.hi == 0x3019 && s.lo == 0x3018 && s.wb == 0x3018);
    CK(at_t30_sreg_ok(&s, 0x04, 0x65) && at_t30_sreg_ok(&s, 0x05, 0x46) && at_t30_sreg_ok(&s, 0x08, 0xca));
    CK(!at_t30_sreg_ok(&s, 0, 0) && !at_t30_sreg_ok(&s, 0xff, 0xff) && !at_t30_sreg_ok(&s, 0, 0x65));
    /* unknown sensor: no register is touched */
    CK(!at_t30_sreg("ov2735", &s));
    puts(bad ? "apitest_rules_test: FAIL" : "apitest_rules_test: ok");
    return bad;
}
