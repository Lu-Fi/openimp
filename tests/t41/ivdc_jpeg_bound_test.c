/* T41 JPEG over IVDC (#2667): the core ignores its bitstream limit, so no
 * picture may need more than the buffer holds.  The library code runs
 * against a fake core that writes the longest output its tables allow; the
 * bytes behind the buffer must stay as they are.  The worst case is
 * computed here, apart from the table in the library.
 *
 * The bound: 8-bit samples give a block at most 64 * 128^2 = 2^20 of
 * energy, the DCT keeps it, and a level n of step q needs (n - 1/2) * q of
 * it (1 % and 1 off for the reciprocals and the rounding of the core).  For
 * every l >= 0, max(bits - l * energy) + l * 2^20 is a limit for the bits;
 * the best l is searched.  The maximum runs over the zigzag order with the
 * position in the byte and "only ones so far", so stuffed bytes count. */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

static int fake_open(const char *path, int flags, ...);
static int fake_ioctl(int fd, unsigned long request, ...);
#define open fake_open
#define ioctl fake_ioctl
#include "../../src/t30/helix_jpeg.c"
#undef open
#undef ioctl

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %d: ", __LINE__); \
    printf(__VA_ARGS__); puts(""); failures++; } } while (0)
static int failures;

/* ---- rmem: one arena below 4 GiB, phys = virt, a canary behind each ---- */
#define CANARY 4096u
static uint8_t *arena;
static uint32_t arena_used, rmem_limit, alloc_calls;

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    alloc_calls++;
    if ((uint32_t)size > rmem_limit)
        return -1;
    memset(info, 0, sizeof(*info));
    info->virt_addr = info->phys_addr = (uint32_t)(uintptr_t)(arena + arena_used);
    info->size = (uint32_t)size;
    memset(arena + arena_used + size, 0x5a, CANARY);
    arena_used += ((uint32_t)size + CANARY + 0xfffu) & ~0xfffu;
    return 0;
}
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int DMA_RmemFlushCache(void *p, uint32_t n, int dir)
{
    (void)p; (void)n; (void)dir;
    return 0;
}
int OpenIMP_T41_IvdcJpegBroken(void) { return 0; }

/* ---- the core ---- */
static uint32_t core_bytes;     /* what the next picture takes */
static uint32_t core_runs;

static int fake_open(const char *path, int flags, ...)
{
    (void)flags;
    return strcmp(path, "/dev/soc_vpu") ? -1 : 100;
}
static int fake_ioctl(int fd, unsigned long request, ...)
{
    HelixJpegChannel *node;
    va_list ap;

    va_start(ap, request);
    node = va_arg(ap, HelixJpegChannel *);
    va_end(ap);
    if (fd != 100)
        return -1;
    if (request == HELIX_CHANNEL_RUN) {
        /* no limit: like the core, past the end if the picture needs it */
        memset((uint8_t *)(uintptr_t)node->dma_addr + HELIX_DESCRIPTOR_AREA,
               0x11, core_bytes);
        node->status = HELIX_STAT_DONE;
        node->output_len = core_bytes;
        core_runs++;
    }
    return 0;
}

/* ---- the worst case ---- */
static double block_limit(const uint8_t *q, const uint8_t *dc_counts,
                          const uint8_t *ac_counts, const uint8_t *ac_values,
                          double l)
{
    static double best[65][8][2];
    static struct { uint8_t stuffed, p, o; } step[256][8][2];
    uint16_t code[256];
    uint8_t len[256];
    double top = 0, dc = 0;
    int k, phase, ones, i, j;

    memset(len, 0, sizeof(len));
    helix_huffman_codes(ac_counts, ac_values, 162u, code, len);
    memset(best, 0, sizeof(best));
    /* every symbol from every place in a byte, its magnitude bits all ones */
    for (i = 0; i < 256; i++)
        for (phase = 0; phase < 8; phase++)
            for (ones = 0; ones < 2; ones++) {
                int size = i & 15, p = phase, o = phase ? ones : 1;
                uint32_t word = ((uint32_t)code[i] << size) |
                                ((1u << size) - 1u);

                step[i][phase][ones].stuffed = 0;
                for (j = len[i] + size - 1; len[i] && j >= 0; j--) {
                    if (!((word >> j) & 1u))
                        o = 0;
                    if (++p == 8) {
                        step[i][phase][ones].stuffed += o ? 8 : 0;
                        p = 0;
                        o = 1;
                    }
                }
                step[i][phase][ones].p = (uint8_t)p;
                step[i][phase][ones].o = (uint8_t)o;
            }
    for (k = 63; k >= 1; k--)
        for (phase = 0; phase < 8; phase++)
            for (ones = 0; ones < 2; ones++) {
                double most = -1e18;

                for (i = 0; i < 256; i++) {
                    int size = i & 15, next = k + (i >> 4) + 1;
                    double v = len[i] + size, e = 0;

                    if (!len[i] || (!size && i && i != 0xf0))
                        continue;
                    if (!i)
                        next = 64;
                    if (next > 64)
                        continue;
                    if (size) {
                        double c = ((1 << (size - 1)) - 0.5) * q[next - 1] *
                                   0.99 - 1.0;

                        e = c > 0 ? c * c : 0;
                    }
                    v += step[i][phase][ones].stuffed - l * e +
                         best[next][step[i][phase][ones].p]
                             [step[i][phase][ones].o];
                    if (v > most)
                        most = v;
                }
                best[k][phase][ones] = most;
            }
    for (phase = 0; phase < 8; phase++)
        for (ones = 0; ones < 2; ones++)
            if (best[1][phase][ones] > top)
                top = best[1][phase][ones];
    memset(len, 0, sizeof(len));
    helix_huffman_codes(dc_counts, helix_dc_values, 12u, code, len);
    for (i = 0; i < 12; i++)
        if (len[i] + i > dc)
            dc = len[i] + i;
    return top + dc + 16 + l * 1048576.0;   /* DC: two stuffed bytes */
}

static double block_bits(const uint8_t *q, const uint8_t *dc_counts,
                         const uint8_t *ac_counts, const uint8_t *ac_values)
{
    double lo = log(1e-7), hi = 0, a, b;
    int i;

    for (i = 0; i < 13; i++) {      /* convex in l */
        a = lo + (hi - lo) / 3;
        b = hi - (hi - lo) / 3;
        if (block_limit(q, dc_counts, ac_counts, ac_values, exp(a)) <
            block_limit(q, dc_counts, ac_counts, ac_values, exp(b)))
            hi = b;
        else
            lo = a;
    }
    return block_limit(q, dc_counts, ac_counts, ac_values,
                       exp((lo + hi) / 2));
}

static uint32_t mcu_worst(const uint8_t qt[128])
{
    return (uint32_t)ceil((4 * block_bits(qt, helix_dc_luma_counts,
                                          helix_ac_luma_counts,
                                          helix_ac_luma_values) +
                           2 * block_bits(qt + 64, helix_dc_chroma_counts,
                                          helix_ac_chroma_counts,
                                          helix_ac_chroma_values)) / 8);
}

/* ---- pictures ---- */
static int encode(uint32_t w, uint32_t h, const uint8_t qt[128],
                  uint8_t used[128])
{
    HelixJpegFrame frame;
    HWStreamBuffer stream;
    uint8_t *file;
    int ret;

    memset(&frame, 0, sizeof(frame));
    frame.phys_addr = 0x80000000u;
    frame.width = w;
    frame.height = h;
    frame.size = w * h * 3 / 2;
    frame.pixfmt = PIX_FMT_NV12;
    memset(&stream, 0, sizeof(stream));
    ret = OpenIMP_HelixJpeg_Encode(&frame, qt, &stream);
    if (ret != 0)
        return ret;
    /* the header must name the tables the core used */
    file = (uint8_t *)(uintptr_t)stream.virt_addr;
    CHECK(file[20] == 0xff && file[21] == 0xdb, "no DQT at 20");
    memcpy(used, file + 25, 64);
    memcpy(used + 64, file + (file[89] == 0xff ? 94 : 90), 64);
    free(file);
    return 0;
}

static void restart(uint32_t rmem, const char *kb)
{
    if (kb)
        setenv("OPENIMP_HELIX_JPEG_BS_KB", kb, 1);
    else
        unsetenv("OPENIMP_HELIX_JPEG_BS_KB");
    OpenIMP_HelixJpeg_Release();
    OpenIMP_HelixJpeg_Exit();
    memset(&helix_jpeg.job, 0, sizeof(helix_jpeg.job));
    helix_jpeg.state = 0;
    arena_used = 0;
    rmem_limit = rmem;
}

/* The picture twice: small to learn the tables, then with their worst case */
static void picture(const char *name, uint32_t w, uint32_t h,
                    const uint8_t qt[128], int same)
{
    uint32_t mcus = (w / 16u) * ((h + 15u) / 16u), room, i, calls;
    uint8_t used[128], again[128];
    const uint8_t *end;

    core_bytes = 4096;
    if (encode(w, h, qt, used) != 0) {
        CHECK(0, "%s: refused", name);
        return;
    }
    for (i = 0; i < 128; i++)
        CHECK(used[i] >= qt[i], "%s: step %u finer than asked", name, i);
    CHECK((memcmp(used, qt, 128) == 0) == same, "%s: tables %s", name,
          same ? "changed" : "not coarser");
    core_bytes = mcus * mcu_worst(used);
    room = helix_jpeg.job.size - HELIX_DESCRIPTOR_AREA;
    CHECK(core_bytes + 128u <= room, "%s: worst case %u, buffer %u", name,
          core_bytes, room);
    calls = alloc_calls;
    if (core_bytes > room)
        core_bytes = room + CANARY;
    CHECK(encode(w, h, qt, again) == 0, "%s: the worst case failed", name);
    CHECK(alloc_calls == calls, "%s: allocates per picture", name);
    end = (const uint8_t *)(uintptr_t)helix_jpeg.job.virt_addr +
          helix_jpeg.job.size;
    for (i = 0; i < CANARY && end[i] == 0x5a; i++)
        ;
    CHECK(i == CANARY, "%s: written past the buffer", name);
    printf("%s: %ux%u worst %u of %u\n", name, w, h, core_bytes, room);
}

/* the library log goes to stderr: number of lines with text since log_start() */
static FILE *log_file;
static int log_fd;

static void log_start(void)
{
    fflush(stderr);
    log_file = tmpfile();
    log_fd = dup(2);
    dup2(fileno(log_file), 2);
}

static int log_end(const char *text)
{
    char line[512];
    int n = 0;

    fflush(stderr);
    dup2(log_fd, 2);
    close(log_fd);
    rewind(log_file);
    while (fgets(line, sizeof(line), log_file))
        n += strstr(line, text) != NULL;
    fclose(log_file);
    return n;
}

int main(void)
{
    uint8_t q75[128], q99[128], own[128], used[128];
    unsigned int i;

    arena = mmap(NULL, 64u << 20, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (arena == MAP_FAILED) {
        perror("mmap");
        return 1;
    }
    mallopt(M_MMAP_MAX, 0);     /* the stream address has 32 bits */
    HelixJpeg_QualityTables(75, q75);
    HelixJpeg_QualityTables(99, q99);
    for (i = 0; i < HELIX_T41_BOUNDS; i++) {
        uint8_t t[128];
        uint32_t worst;

        HelixJpeg_QualityTables(helix_t41_bound[i].quality, t);
        worst = mcu_worst(t);
        CHECK(helix_t41_bound[i].bytes >= worst &&
              helix_t41_bound[i].bytes <= worst + 8u,
              "quality %u: table %u, worst case %u", helix_t41_bound[i].quality,
              helix_t41_bound[i].bytes, worst);
    }
    restart(40u << 20, NULL);
    picture("quality 75", 1920, 1080, q75, 1);
    picture("quality 99", 1920, 1080, q99, 1);
    picture("full sensor", 2880, 1620, q75, 1);
    /* tables of the application between two qualities */
    memcpy(own, q75, 128);
    own[5] = 1;
    restart(40u << 20, NULL);
    picture("own tables", 1920, 1080, own, 1);
    /* rmem gives the stock size only, or the user caps it */
    restart(HELIX_DESCRIPTOR_AREA + 0x1fb000u, NULL);
    picture("stock size", 1920, 1080, q75, 0);
    restart(3u << 20, NULL);
    picture("3 MiB of rmem", 1920, 1080, q75, 0);
    CHECK(helix_jpeg.job.size > (5u << 19), "not the finest quality that fits");
    restart(40u << 20, "2048");
    picture("2 MiB cap", 1920, 1080, q75, 0);
    restart(40u << 20, "1024");
    core_runs = 0;
    core_bytes = 4096;
    log_start();
    CHECK(encode(2880, 1620, q75, used) != 0 && core_runs == 0,
          "a picture without a safe quality must be refused");
    encode(2880, 1620, q75, used);
    CHECK(log_end("refused") == 1, "a refusal is logged once");
    restart(0, NULL);
    CHECK(encode(1920, 1080, q75, used) != 0 && core_runs == 0,
          "no rmem: refused");
    if (failures)
        return 1;
    puts("ivdc_jpeg_bound_test: OK");
    return 0;
}
