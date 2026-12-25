/* Host test of the software JPEG decoder (src/t23/openimp_t23_jpegdec.c) under a guard-page
 * allocator: every decoder block ends at a PROT_NONE page, so a read past a plane is a SIGSEGV.
 * #2326: a SOF whose first component is sub-sampled against a later one (Y 1x1, Cb/Cr 2x2) made
 * the luma copy read w x h bytes from a ceil(w/16)*8 x ceil(h/16)*8 plane. Such files must be
 * refused; the normal 4:2:0 / 4:4:4 / grey layouts must still decode. */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "t23/openimp_t23_jpegdec.h"

void *guard_malloc(size_t n);
void *guard_calloc(size_t a, size_t b);
void guard_free(void *p);

void *guard_malloc(size_t n)
{
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), tot = ((n + pg - 1) / pg + 1) * pg;
    char *m = mmap(NULL, tot, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (m == MAP_FAILED)
        return NULL;
    if (mprotect(m + tot - pg, pg, PROT_NONE))
        return NULL;
    return m + tot - pg - n;
}

void *guard_calloc(size_t a, size_t b)
{
    return guard_malloc(a * b);     /* mmap pages are zero */
}

void guard_free(void *p)
{
    (void)p;                        /* test process: leak the mappings */
}

static void on_segv(int s, siginfo_t *i, void *c)
{
    static const char msg[] = "FAIL: SIGSEGV past a decoder allocation (heap over-read)\n";

    (void)s;
    (void)i;
    (void)c;
    if (write(1, msg, sizeof msg - 1) < 0)
        _exit(4);
    _exit(3);
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static size_t seg(uint8_t *o, uint8_t m, const uint8_t *b, size_t n)
{
    o[0] = 0xff;
    o[1] = m;
    o[2] = (uint8_t)((n + 2) >> 8);
    o[3] = (uint8_t)(n + 2);
    memcpy(o + 4, b, n);
    return n + 4;
}

/* baseline file, all blocks DC diff 0 + EOB (one 1-bit code per table) -> flat 128 picture */
static size_t mkjpeg(uint8_t *o, uint32_t w, uint32_t h, int ncomp, const uint8_t *samp)
{
    uint8_t b[64 + 1], sof[6 + 9], dht[1 + 16 + 1], sos[1 + 6 + 3];
    size_t n = 0;

    o[n++] = 0xff;
    o[n++] = 0xd8;
    b[0] = 0;
    memset(b + 1, 1, 64);
    n += seg(o + n, 0xdb, b, 65);
    sof[0] = 8;
    sof[1] = (uint8_t)(h >> 8);
    sof[2] = (uint8_t)h;
    sof[3] = (uint8_t)(w >> 8);
    sof[4] = (uint8_t)w;
    sof[5] = (uint8_t)ncomp;
    for (int i = 0; i < ncomp; i++) {
        sof[6 + 3 * i] = (uint8_t)(i + 1);
        sof[7 + 3 * i] = samp[i];
        sof[8 + 3 * i] = 0;
    }
    n += seg(o + n, 0xc0, sof, 6 + 3 * (size_t)ncomp);
    memset(dht, 0, sizeof dht);
    dht[1] = 1;
    n += seg(o + n, 0xc4, dht, sizeof dht);
    dht[0] = 0x10;
    n += seg(o + n, 0xc4, dht, sizeof dht);
    sos[0] = (uint8_t)ncomp;
    for (int i = 0; i < ncomp; i++) {
        sos[1 + 2 * i] = (uint8_t)(i + 1);
        sos[2 + 2 * i] = 0;
    }
    sos[1 + 2 * ncomp] = 0;
    sos[2 + 2 * ncomp] = 63;
    sos[3 + 2 * ncomp] = 0;
    n += seg(o + n, 0xda, sos, 1 + 2 * (size_t)ncomp + 3);
    memset(o + n, 0, 8192);
    n += 8192;
    o[n++] = 0xff;
    o[n++] = 0xd9;
    return n;
}

static int dec(uint32_t w, uint32_t h, int ncomp, const uint8_t *samp, uint8_t **pic)
{
    static uint8_t f[16384];
    size_t n = mkjpeg(f, w, h, ncomp, samp);
    uint32_t ow = 0, oh = 0;
    int r;

    *pic = NULL;
    r = t23_jpeg_decode(f, n, T23_JPEGDEC_NV12, 4096, 4096, pic, &ow, &oh);
    if (r == 0 && (ow != w || oh != h))
        return -100;
    return r;
}

int main(void)
{
    struct sigaction sa;
    static const uint8_t s420[3] = { 0x22, 0x11, 0x11 }, s444[3] = { 0x11, 0x11, 0x11 },
        s422[3] = { 0x21, 0x11, 0x11 }, grey[1] = { 0x22 },
        bad_sub[3] = { 0x11, 0x22, 0x22 }, bad_cr[3] = { 0x11, 0x11, 0x22 },
        bad_v[3] = { 0x21, 0x12, 0x11 };
    uint8_t *pic;

    setvbuf(stdout, NULL, _IONBF, 0);
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);

    CHECK(dec(250, 246, 3, s420, &pic) == 0 && pic[0] == 128 && pic[250 * 246 - 1] == 128,
          "4:2:0 250x246 decodes flat");
    CHECK(dec(256, 256, 3, s444, &pic) == 0 && pic[0] == 128, "4:4:4 decodes");
    CHECK(dec(254, 128, 3, s422, &pic) == 0 && pic[0] == 128, "4:2:2 decodes");
    CHECK(dec(120, 90, 1, grey, &pic) == 0 && pic[0] == 128, "grey 2x2 decodes");
    /* #2326: first component sub-sampled against a later one -> refused, no over-read */
    CHECK(dec(256, 256, 3, bad_sub, &pic) != 0 && !pic, "Y 1x1 / CbCr 2x2 refused");
    CHECK(dec(256, 256, 3, bad_cr, &pic) != 0 && !pic, "Y 1x1 / Cr 2x2 refused");
    CHECK(dec(256, 256, 3, bad_v, &pic) != 0 && !pic, "Y 2x1 / Cb 1x2 refused");

    if (fails) {
        printf("jpegdec_guard_test: %d FAIL\n", fails);
        return 1;
    }
    printf("jpegdec_guard_test: ok\n");
    return 0;
}
