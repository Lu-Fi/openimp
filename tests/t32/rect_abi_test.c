/* #2222: library side.  The T32 / T33 OSD (src/t23/openimp_t23_osd_abi.h
 * T23OSDRect) and IVS move (src/t31/openimp_t31_ivs_abi.h) units read a
 * rectangle as two inclusive corners, as the vendor 2.x library does
 * (T33 2.0.2.1 osd.c.o IMP_OSD_SetRgnAttr 0x5618: width = p1.x - p0.x + 1;
 * ivs_move.c.o reset_param 0xc4..0x110: all four words clipped to the
 * frame as coordinates).  A caller built with our public header must hand
 * them the same words. */
#include <stdio.h>
#include <string.h>
#include "t23/openimp_t23_osd_abi.h"
#include "t31/openimp_t31_ivs_abi.h"

size_t rect_pub_size(void);
size_t move_pub_size(void);
void rect_pub_fill(void *out);
void move_pub_fill(void *out);

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    T23OSDRect o;
    IMP_IVS_MoveParam m;
    const T31IVSRect *r;

    CHECK(rect_pub_size() == sizeof(T23OSDRect));
    CHECK(rect_pub_size() == sizeof(T31IVSRect));
    rect_pub_fill(&o);
    CHECK(o.p0.x == 10 && o.p0.y == 20);
    CHECK(o.p1.x - o.p0.x + 1 == 100 && o.p1.y - o.p0.y + 1 == 200);

    /* IMP_IVS_MoveParam holds an IMPFrameInfo with a pointer: equal only
     * on the 32-bit target (the mipsel enc-abi probe compares that layout
     * with the vendor header); here only on 4-byte pointers */
    if (sizeof(void *) == 4) {
        CHECK(move_pub_size() == sizeof(m));
        move_pub_fill(&m);
        r = &m.roiRect[1];
        CHECK(m.roiRectCnt == 2);
        CHECK(r->p0.x == 32 && r->p0.y == 48 && r->p1.x == 351 && r->p1.y == 287);
    } else {
        (void)r;
        printf("t32 rect abi: IVS move part needs 4-byte pointers (covered by the mipsel probe)\n");
    }
    if (fails)
        return 1;
    printf("t32 rect abi: public IMPRect = library corner rect (OSD, IVS move) OK\n");
    return 0;
}
