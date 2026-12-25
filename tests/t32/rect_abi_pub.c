/* #2222: caller side, built with OUR public headers (PLATFORM_T32): fills
 * IMPRect / IMP_IVS_MoveParam with inclusive corners as the vendor 2.x
 * header documents them. */
#include <string.h>
#include <imp/imp_common.h>
#include <imp/imp_ivs.h>
#include <imp/imp_ivs_move.h>

size_t rect_pub_size(void) { return sizeof(IMPRect); }
size_t move_pub_size(void) { return sizeof(IMP_IVS_MoveParam); }

void rect_pub_fill(void *out)
{
    IMPRect r;

    r.p0.x = 10;
    r.p0.y = 20;
    r.p1.x = 109;      /* 100 wide */
    r.p1.y = 219;      /* 200 high */
    memcpy(out, &r, sizeof(r));
}

void move_pub_fill(void *out)
{
    IMP_IVS_MoveParam p;

    memset(&p, 0, sizeof(p));
    p.roiRect[1].p0.x = 32;
    p.roiRect[1].p0.y = 48;
    p.roiRect[1].p1.x = 351;
    p.roiRect[1].p1.y = 287;
    p.roiRectCnt = 2;
    memcpy(out, &p, sizeof(p));
}
