/*
 * osd_bands_test - cache work of the T33 CPU OSD (src/t23/openimp_t23_osd.c
 * osd_apply_draw_t33) for line regions (#2342 O-16): every row that changes
 * must be invalidated before and written back after the drawing, also when a
 * horizontal / vertical line lies outside the region rectangle.  And the
 * groups end with IMP_System_Exit (O-18): the FrameSource sink is given back.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"
#include "t32/openimp_t32_fs.h"
#include "../fake_rmem.h"

int IMP_OSD_CreateGroup(int group);
int IMP_OSD_DestroyGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
void IMP_OSD_DestroyRgn(IMPRgnHandle handle);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_Start(int group);

#define W 320
#define H 256
#define SIZE (W * H * 3 / 2)

static uint8_t *frame;
static uint8_t inval[H * 3 / 2], wback[H * 3 / 2];
static int sinks, failures;
static T23OSDPoint off;            /* group attributes of the line region (#2441) */
static float scale;

int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    size_t off = (size_t)((uint8_t *)addr - frame), y;

    if (off % W || size % W || off + size > SIZE) {
        fprintf(stderr, "FAIL flush %zu + %u\n", off, size);
        failures++;
        return -1;
    }
    for (y = off / W; y < (off + size) / W; y++)
        (dir == 2 ? inval : wback)[y] = 1;
    return 0;
}

uint32_t DMA_VirtToPhys(const void *p) { (void)p; return 0; }
void *DMA_PhysToVirt(uint32_t phys) { (void)phys; return NULL; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }

int OpenIMP_FrameSource_RegisterSink(int dev, int grp, OpenIMP_T32_FrameSink sink, void *ctx)
{
    (void)dev; (void)grp; (void)ctx;
    sinks += sink ? 1 : -1;
    return 0;
}

/* a RECT at the top and one line region below, both shown */
static void line_case(const char *name, int type, int y, int len, int lw, int rows)
{
    IMPOSDRgnAttr top, a;
    IMPOSDGrpRgnAttr g;
    uint32_t fi[16];
    int h0, h1, r, changed = 0, bad = 0;

    memset(&g, 0, sizeof(g));
    g.show = 1;
    memset(&top, 0, sizeof(top));
    top.type = OSD_REG_RECT;
    top.rect.p1.x = 31;
    top.rect.p1.y = 7;
    top.data.lineRectData.color = 0xffffffffu;
    top.data.lineRectData.linewidth = 2;
    a = top;
    a.type = type;
    /* the rectangle says where (#2448), line.p0 is not read */
    a.rect.p0.x = a.rect.p1.x = 40;
    a.rect.p0.y = a.rect.p1.y = y;
    if (type == OSD_REG_HORIZONTAL_LINE)
        a.rect.p1.x += len - 1;
    else
        a.rect.p1.y += len - 1;
    a.line.p0.x = 1;
    a.line.p0.y = 220;
    a.data.lineRectData.linewidth = (uint32_t)lw;
    a.data.lineRectData.linelength = (uint32_t)len;
    h0 = IMP_OSD_CreateRgn(&top);
    h1 = IMP_OSD_CreateRgn(&a);
    IMP_OSD_RegisterRgn(h0, 0, &g);
    g.offPos = off;
    g.scalex = g.scaley = scale;
    IMP_OSD_RegisterRgn(h1, 0, &g);
    memset(frame, 0x10, SIZE);
    memset(inval, 0, sizeof(inval));
    memset(wback, 0, sizeof(wback));
    memset(fi, 0, sizeof(fi));
    fi[2] = W;
    fi[3] = H;
    fi[6] = 0x02000000u;
    fi[7] = (uint32_t)(uintptr_t)frame;
    openimp_t23_osd_apply(0, fi);
    for (r = 0; r < H * 3 / 2; r++) {
        int x, diff = 0;

        for (x = 0; x < W; x++)
            diff |= frame[r * W + x] != 0x10;
        changed += diff && r < H && r >= 8;
        bad += diff && !(inval[r] && wback[r]);
    }
    if (bad || changed != rows) {
        fprintf(stderr, "FAIL %s: %d line rows (expect %d), %d rows without cache work\n", name, changed, rows, bad);
        failures++;
    }
    IMP_OSD_DestroyRgn(h0);
    IMP_OSD_DestroyRgn(h1);
}

int main(void)
{
    frame = fake_rmem_map(SIZE);
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    line_case("horizontal", OSD_REG_HORIZONTAL_LINE, 100, 64, 4, 4);
    line_case("horizontal, width 0", OSD_REG_HORIZONTAL_LINE, 101, 64, 0, 1);
    line_case("vertical", OSD_REG_VERTICAL_LINE, 60, 90, 2, 90);
    line_case("vertical, past the bottom", OSD_REG_VERTICAL_LINE, 200, 90, 2, 56);
    /* offPos and scale move the rows (#2441) */
    off.x = 3;
    off.y = 70;
    scale = 0.5f;
    line_case("horizontal, moved", OSD_REG_HORIZONTAL_LINE, 100, 64, 4, 4);
    line_case("vertical, moved", OSD_REG_VERTICAL_LINE, 60, 90, 2, 45);
    off.y = 200;
    line_case("vertical, moved past the bottom", OSD_REG_VERTICAL_LINE, 60, 90, 2, 26);
    if (sinks != 1) {
        fprintf(stderr, "FAIL sinks %d\n", sinks);
        failures++;
    }
    openimp_t23_osd_exit();
    if (sinks != 0 || IMP_OSD_DestroyGroup(0) != T23_OSD_ERR_UNEXIST) {
        fprintf(stderr, "FAIL group or sink left after the exit (%d)\n", sinks);
        failures++;
    }
    if (failures)
        return 1;
    printf("t33 osd bands: line rows invalidated and written back, exit drops the groups\n");
    return 0;
}
