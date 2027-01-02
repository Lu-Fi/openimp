/* #2765: a FrameSource picture scaled for a T32 / T33 encoder channel (t33_scale_frame) as enc_source hands it to the
 * engine: rows of ALIGN16(width), UV after ALIGN16(height) rows, all inside the buffer, also for widths that are not a
 * multiple of 16 on either side (stock 2.0.2.1 0xddef4..0xddf68, buffer 0xde6a8). */
#define _GNU_SOURCE
#include <sys/mman.h>
#include "../../src/t32/openimp_t32_encoder.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static uint32_t got_size;
static uint8_t *low(size_t n)
{
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    if (p == MAP_FAILED)
        exit(2);
    return p;
}
int OpenIMP_T32_VpuBufAlloc(T32VpuBuf *b, uint32_t size, const char *tag)
{
    return OpenIMP_T32_VpuBufAllocPool(b, size, tag, -1);
}
int OpenIMP_T32_VpuBufAllocPool(T32VpuBuf *b, uint32_t size, const char *tag, int pool)
{
    (void)tag; (void)pool;
    memset(b, 0, sizeof(*b));
    b->dma.virt_addr = b->dma.phys_addr = (uint32_t)(uintptr_t)low(size);
    got_size = size;
    return 0;
}
void OpenIMP_T32_VpuBufFree(T32VpuBuf *b) { memset(b, 0, sizeof(*b)); }
int OpenIMP_T32_VpuFlush(const void *va, uint32_t size, uint32_t dir) { (void)va; (void)size; (void)dir; return 0; }
int OpenIMP_T32_FsFrameLayout(uint32_t pa, uint32_t *stride, uint32_t *uv) { (void)pa; (void)stride; (void)uv; return 0; }
int IMP_Encoder_GetPool(int chn) { (void)chn; return -1; }

/* source: luma x / 8 + y / 8, U = 40 + x / 16, V = 200 - y / 8 (x, y in luma pixels) */
static void one(uint32_t fw, uint32_t fh, uint32_t pw, uint32_t ph, int cx, int cy, int cw, int ch)
{
    static struct t32_enc_chn e;
    IMPFrameInfo f, out;
    uint32_t st = ALIGN16(fw), rows = ALIGN16(fh), x, y, sy, suv, stride, bad = 0;
    uint8_t *s = low(st * rows * 3u / 2u);
    double zx = (double)(cw ? ((cw + 1) & ~1) : (int)st) / ALIGN16(pw), zy = (double)(cw ? ((ch + 1) & ~1) : (int)rows) / ALIGN16(ph);

    for (y = 0; y < rows; y++)
        for (x = 0; x < st; x++)
            s[y * st + x] = (uint8_t)(x / 8u + y / 8u);
    for (y = 0; y < rows / 2u; y++)
        for (x = 0; x < st; x += 2u) {
            s[(rows + y) * st + x] = (uint8_t)(40u + x / 16u);
            s[(rows + y) * st + x + 1u] = (uint8_t)(200u - y / 4u);
        }
    memset(&e, 0, sizeof(e));
    memset(&f, 0, sizeof(f));
    e.attr.encAttr.picWidth = pw;
    e.attr.encAttr.picHeight = ph;
    e.attr.encAttr.crop.enable = cw != 0;
    e.attr.encAttr.crop.x = (uint32_t)cx;
    e.attr.encAttr.crop.y = (uint32_t)cy;
    e.attr.encAttr.crop.w = (uint32_t)cw;
    e.attr.encAttr.crop.h = (uint32_t)ch;
    f.width = fw;
    f.height = fh;
    f.phyAddr = f.virAddr = (uint32_t)(uintptr_t)s;
    CHECK(t33_scale_frame(&e, &f, &out) == &out, "%ux%u -> %ux%u: no picture", fw, fh, pw, ph);
    e.scl_cur = 1;
    e.h264 = 1;
    enc_source(&e, &out, &sy, &suv, &stride);
    CHECK(out.width == pw && out.height == ph, "size of the picture");
    CHECK(suv + stride * ALIGN16(ph) / 2u <= sy + got_size, "%ux%u -> %ux%u: the engine reads %u bytes of %u", fw, fh, pw, ph,
          suv - sy + stride * ALIGN16(ph) / 2u, got_size);
    for (y = 0; y < ph && !bad && !fails; y++)
        for (x = 0; x < pw; x++) {
            int want = (int)((cx + x * zx) / 8.0 + (cy + y * zy) / 8.0) & 255;
            int got = ((uint8_t *)(uintptr_t)sy)[y * stride + x], d = (got - want) & 255;

            bad += d > 2 && d < 254 && want > 2 && want < 250;
            if (x % 2u == 0 && y % 2u == 0) {
                const uint8_t *c = (const uint8_t *)(uintptr_t)suv + y / 2u * stride + x;

                bad += abs((int)c[0] - (int)(40 + (cx + x * zx) / 16.0)) > 2;
                bad += abs((int)c[1] - (int)(200 - (cy + y * zy) / 8.0)) > 2;
            }
        }
    CHECK(!bad, "%ux%u -> %ux%u crop %d,%d %dx%d: %u wrong pixels in row %u", fw, fh, pw, ph, cx, cy, cw, ch, bad, y - 1u);
    munmap(s, st * rows * 3u / 2u);
}

int main(void)
{
    one(1280, 720, 640, 368, 0, 0, 0, 0);
    one(1280, 720, 856, 480, 0, 0, 0, 0);
    one(1280, 720, 856, 480, 160, 96, 900, 500);
    one(856, 480, 640, 360, 0, 0, 0, 0);
    one(1000, 600, 500, 300, 8, 32, 800, 400);
    one(856, 480, 426, 240, 0, 0, 0, 0);
    printf("t32-enc-scale: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
