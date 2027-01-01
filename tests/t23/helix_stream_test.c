/* Host test of the native T23 Helix encoder (src/t30/t30_helix_encoder.c
 * built with PLATFORM_T23) end to end, against a fake /dev/soc_vpu.
 *
 * The fake VPU checks each submitted job the way the kernel and the core
 * would see it: the T23 channel_node size and ioctl numbers, the Helix
 * core id, a terminated command list in reserved memory, every DMA address
 * inside an allocation, every Helix-internal address in the T23 window.
 * It then produces real CABAC slice data for the picture the command list
 * describes - every macroblock I_PCM (a lossless copy of the input frame)
 * for an IDR, every macroblock skipped for a P picture - initialised from
 * the QP and slice type found in the command list.  The encoder wraps that
 * into SPS/PPS/slice NAL units exactly as it does on the camera, so a
 * stock H.264 decoder can check the bitstream assembly bit for bit:
 *
 *   helix_stream_test encode OUT.h264 OUT.ref   # writes the stream
 *   ffmpeg -i OUT.h264 -f rawvideo -pix_fmt nv12 OUT.nv12
 *   helix_stream_test verify OUT.nv12 OUT.ref   # compares the pictures
 *
 * The encode step also injects a failed job (bitstream-full status) and an
 * IDR request and checks GOP, IDR and rate-control behaviour. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "t30/t30_helix_encoder.h"
#include "t30/h264enc/common.h"
#include "dma_alloc.h"
#include "../fake_rmem.h"

#define WIDTH 640u
#define HEIGHT 360u
#define MBW ((WIDTH + 15u) / 16u)
#define MBH ((HEIGHT + 15u) / 16u)
#define LUMA (MBW * 16u * MBH * 16u)
#define FRAME_BYTES (LUMA * 3u / 2u)
#define FRAMES 16u
#define GOP 5u

#define FAKE_FD 4242
#define RMEM_PHYS 0x02a00000u
#define RMEM_SIZE (48u << 20)

/* ------------------------------------------------------------------ */
/* fake reserved memory                                                */

static uint8_t *rmem;
static uint32_t rmem_used;
static struct { uint32_t phys, size; } allocations[128];
static unsigned int allocation_count;

static uint32_t phys_of(const void *virt)
{
    return RMEM_PHYS + (uint32_t)((const uint8_t *)virt - rmem);
}

static void *virt_of(uint32_t phys)
{
    assert(phys >= RMEM_PHYS && phys - RMEM_PHYS < RMEM_SIZE);
    return rmem + (phys - RMEM_PHYS);
}

static int in_allocation(uint32_t phys, uint32_t length)
{
    unsigned int i;

    for (i = 0; i < allocation_count; i++)
        if (allocations[i].size && phys >= allocations[i].phys &&
            phys - allocations[i].phys + length <= allocations[i].size)
            return 1;
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    uint32_t aligned = ((uint32_t)size + 4095u) & ~4095u;

    (void)tag;
    if (rmem_used + aligned > RMEM_SIZE || allocation_count >= 128u)
        return -1;
    memset(info, 0, sizeof(*info));
    info->virt_addr = (uint32_t)(uintptr_t)(rmem + rmem_used);
    info->phys_addr = RMEM_PHYS + rmem_used;
    info->size = (uint32_t)size;
    allocations[allocation_count].phys = info->phys_addr;
    allocations[allocation_count++].size = (uint32_t)size;
    rmem_used += aligned;
    return 0;
}

/* Long-lived encoder buffers come from the top, downwards, as on the
 * camera (the bitstream window then lies below the second reference),
 * below the 2 MiB the tests keep their capture frames in. */
static uint32_t rmem_top = RMEM_SIZE - (2u << 20);

#include "../pool_stub.h"

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size,
                           const char *tag)
{
    uint32_t aligned = ((uint32_t)size + 4095u) & ~4095u;

    (void)tag;
    if (rmem_top < rmem_used + aligned || allocation_count >= 128u)
        return -1;
    rmem_top -= aligned;
    memset(info, 0, sizeof(*info));
    info->virt_addr = (uint32_t)(uintptr_t)(rmem + rmem_top);
    info->phys_addr = RMEM_PHYS + rmem_top;
    info->size = (uint32_t)size;
    allocations[allocation_count].phys = info->phys_addr;
    allocations[allocation_count++].size = (uint32_t)size;
    return 0;
}

int DMA_RmemStats(size_t *used, size_t *size, size_t *largest)
{
    if (used)
        *used = 0;
    if (size)
        *size = 0;
    if (largest)
        *largest = 0;
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    unsigned int i;

    unsigned int n = 0;
    uint32_t top = RMEM_SIZE - (2u << 20);

    for (i = 0; i < allocation_count; i++)
        if (allocations[i].phys == phys)
            allocations[i].size = 0;
    /* drop freed entries and give the top region back once nothing in
     * it is live: the tests create and destroy many encoders */
    for (i = 0; i < allocation_count; i++) {
        if (!allocations[i].size)
            continue;
        allocations[n++] = allocations[i];
        if (allocations[i].phys - RMEM_PHYS >= rmem_used &&
            allocations[i].phys - RMEM_PHYS < top)
            top = allocations[i].phys - RMEM_PHYS;
    }
    allocation_count = n;
    rmem_top = top;
    return 0;
}

uint32_t DMA_VirtToPhys(const void *virt)
{
    const uint8_t *p = virt;

    if (p >= rmem && p < rmem + RMEM_SIZE)
        return phys_of(p);
    return (uint32_t)(uintptr_t)virt;
}

static unsigned int input_writebacks;

int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{
    uint8_t *p = virt;

    assert(p >= rmem && p + size <= rmem + RMEM_SIZE);
    assert(dir == 1 || dir == 2);
    if (dir == 1 && !in_allocation(phys_of(p), 1))
        input_writebacks++;     /* the capture frame, not an encoder buffer */
    return 0;
}

/* ------------------------------------------------------------------ */
/* CABAC arithmetic encoder (H.264 9.3.4), only what I_PCM/P_Skip need  */

static const uint8_t range_lps[64][4] = {
    {128,176,208,240},{128,167,197,227},{128,158,187,216},{123,150,178,205},
    {116,142,169,195},{111,135,160,185},{105,128,152,175},{100,122,144,166},
    {95,116,137,158},{90,110,130,150},{85,104,123,142},{81,99,117,135},
    {77,94,111,128},{73,89,105,122},{69,85,100,116},{66,80,95,110},
    {62,76,90,104},{59,72,86,99},{56,69,81,94},{53,65,77,89},
    {51,62,73,85},{48,59,69,80},{46,56,66,76},{43,53,63,72},
    {41,50,59,69},{39,48,56,65},{37,45,54,62},{35,43,51,59},
    {33,41,48,56},{32,39,46,53},{30,37,43,50},{29,35,41,48},
    {27,33,39,45},{26,31,37,43},{24,30,35,41},{23,28,33,39},
    {22,27,32,37},{21,26,30,35},{20,24,29,33},{19,23,27,31},
    {18,22,26,30},{17,21,25,28},{16,20,23,27},{15,19,22,25},
    {14,18,21,24},{14,17,20,23},{13,16,19,22},{12,15,18,21},
    {12,14,17,20},{11,14,16,19},{11,13,15,18},{10,12,15,17},
    {10,12,14,16},{9,11,13,15},{9,11,12,14},{8,10,12,14},
    {8,9,11,13},{7,9,11,12},{7,9,10,12},{7,8,10,11},
    {6,8,9,11},{6,7,9,10},{6,7,8,9},{2,2,2,2},
};
static const uint8_t trans_lps[64] = {
    0,0,1,2,2,4,4,5,6,7,8,9,9,11,11,12,13,13,15,15,16,16,18,18,19,19,21,21,
    22,22,23,24,24,25,26,26,27,27,28,29,29,30,30,30,31,32,32,33,33,33,34,34,
    35,35,35,36,36,36,37,37,37,38,38,63,
};

typedef struct {
    uint8_t *out;
    uint32_t bits;
    uint32_t capacity;
    uint32_t low;
    uint32_t range;
    int outstanding;
    int first;
    uint8_t p_state[460];
    uint8_t mps[460];
} Cabac;

static void put(Cabac *c, unsigned int bit)
{
    assert(c->bits / 8u < c->capacity);
    if (bit)
        c->out[c->bits / 8u] |= (uint8_t)(0x80u >> (c->bits % 8u));
    c->bits++;
}

static void put_bit(Cabac *c, unsigned int bit)
{
    if (c->first)
        c->first = 0;
    else
        put(c, bit);
    while (c->outstanding > 0) {
        put(c, 1u - bit);
        c->outstanding--;
    }
}

static void renorm(Cabac *c)
{
    while (c->range < 256u) {
        if (c->low < 256u) {
            put_bit(c, 0);
        } else if (c->low >= 512u) {
            c->low -= 512u;
            put_bit(c, 1);
        } else {
            c->low -= 256u;
            c->outstanding++;
        }
        c->range <<= 1;
        c->low <<= 1;
    }
}

static void engine_init(Cabac *c)
{
    c->low = 0;
    c->range = 510;
    c->outstanding = 0;
    c->first = 1;
}

static void decision(Cabac *c, unsigned int ctx, unsigned int bin)
{
    unsigned int s = c->p_state[ctx];
    unsigned int lps = range_lps[s][(c->range >> 6) & 3u];

    c->range -= lps;
    if (bin != c->mps[ctx]) {
        c->low += c->range;
        c->range = lps;
        if (s == 0u)
            c->mps[ctx] = (uint8_t)(1u - c->mps[ctx]);
        c->p_state[ctx] = trans_lps[s];
    } else if (s < 62u) {
        c->p_state[ctx] = (uint8_t)(s + 1u);
    }
    renorm(c);
}

static void flush(Cabac *c)
{
    c->range = 2;
    renorm(c);
    put_bit(c, (c->low >> 9) & 1u);
    put(c, (c->low >> 8) & 1u);
    put(c, 1);
}

static void terminate(Cabac *c, unsigned int bin)
{
    c->range -= 2;
    if (bin) {
        c->low += c->range;
        flush(c);
    } else {
        renorm(c);
    }
}

/* ------------------------------------------------------------------ */
/* fake /dev/soc_vpu                                                    */

typedef struct {
    uint32_t clist, vlist, mdelay, channel_id;
    int32_t vpu_id;
    uint32_t codecdir, workphase, status, output_len, dma_addr;
    int32_t thread_id;
    uint32_t cmpx, n_flag, ncu_addr;
    uint32_t frame_type, overflow_cnt, ivdc_mem_line, data_threshold;
    uint32_t max_bs_act, reserved;
    uint64_t time;
} FakeNode;

enum { FAULT_NONE, FAULT_BSFULL, FAULT_TIMEOUT, FAULT_LATE, FAULT_ODD,
       FAULT_OVERSIZE, FAULT_SPILL };
static int next_fault;
static unsigned int jobs;
static unsigned int channels_open;
static unsigned int reg_reads;
static uint32_t last_qp_seen[2];
static uint32_t qp_log[8];
static unsigned int qp_log_n;
static uint32_t list_roi[10];   /* 0x40044..0x40068 of the last picture */

int __real_open(const char *path, int flags, ...);
int __real_close(int fd);

int __wrap_open(const char *path, int flags, ...)
{
    if (strcmp(path, "/dev/soc_vpu") == 0)
        return FAKE_FD;
    return __real_open(path, flags, 0644);
}

int __wrap_close(int fd)
{
    if (fd == FAKE_FD)
        return 0;
    return __real_close(fd);
}

static uint32_t reg_value(const uint32_t *list, size_t pairs, uint32_t reg)
{
    size_t i;

    for (i = 0; i < pairs; i++)
        if ((list[2 * i + 1] & 0xffffcu) == reg)
            return list[2 * i];
    fprintf(stderr, "fake VPU: register 0x%05x missing\n", reg);
    abort();
}

static void check_addresses(const uint32_t *list, size_t pairs, int p)
{
    static const uint32_t dma_registers[] = {
        0x40010, 0x40014, 0x10014, 0x10018, 0x60008, 0x6000c, 0x60014,
        0x60018, 0xb0008, 0xb000c, 0xb0014, 0xb0018, 0xb0030, 0xb0034,
        0x90024, 0x30004, 0x30018, 0x3004c, 0x30050, 0x30054, 0x30058,
    };
    int ring = (reg_value(list, pairs, 0x60004) & 0x40000000u) != 0;
    size_t i;
    unsigned int r;

    for (r = 0; r < sizeof(dma_registers) / sizeof(dma_registers[0]); r++) {
        uint32_t v = reg_value(list, pairs, dma_registers[r]);

        /* reference ring (T23 default): the vendor list leaves 0x10014/18
         * at 0 for the IDR, the ring start for P pictures */
        if (!p && v == 0 &&
            (dma_registers[r] == 0x10014 || dma_registers[r] == 0x10018))
            continue;
        /* no ring: the vendor writes 0 in 0x60014/18, and 0 as the
         * reference of an IDR (#2429, t23_noring_*.txt) */
        if (!ring &&
            (dma_registers[r] == 0x60014 || dma_registers[r] == 0x60018 ||
             (!p && (dma_registers[r] == 0x10014 ||
                     dma_registers[r] == 0x10018 ||
                     dma_registers[r] == 0xb0014 ||
                     dma_registers[r] == 0xb0018)))) {
            assert(v == 0);
            continue;
        }
        if (!in_allocation(v, 1) &&
            !(v >= reg_value(list, pairs, 0x40010) &&
              v < reg_value(list, pairs, 0x40010) + FRAME_BYTES)) {
            fprintf(stderr, "fake VPU: 0x%05x=0x%08x outside memory\n",
                    dma_registers[r], v);
            abort();
        }
    }
    if (p) {
        assert(in_allocation(reg_value(list, pairs, 0x5006c), 1));
        assert(in_allocation(reg_value(list, pairs, 0x50070), 1));
    }
    for (i = 0; i < pairs; i++) {
        uint32_t reg = list[2 * i + 1] & 0xffffcu;
        uint32_t v = list[2 * i];

        if ((reg >= 0x92000u && reg < 0x92800u) || reg == 0x80198u ||
            reg == 0x8002cu || reg == 0x80174u ||
            (reg >= 0x80800u && reg < 0x80980u) ||
            (reg >= 0x40040u && reg < 0x40100u))
            continue;
        if ((v >> 24) == 0x13u && (v >> 20) != 0x131u) {
            fprintf(stderr, "fake VPU: 0x%05x=0x%08x outside the T23 "
                    "Helix window\n", reg, v);
            abort();
        }
    }
}

/* intra refresh as the core sees it (#2260) */
static struct { uint32_t r80194, r50048, r400c0; uint16_t map[920]; }
    gdr_seen;

static uint32_t encode_picture(const uint32_t *list, size_t pairs, int p,
                               uint8_t *out, uint32_t capacity)
{
    uint32_t mbs = reg_value(list, pairs, 0x90008);
    uint32_t mbw = (mbs >> 16) & 0xffu;
    uint32_t mbh = mbs >> 24;
    uint32_t sde = reg_value(list, pairs, 0x90018);
    uint32_t qp = (sde >> 8) & 0x3fu;
    uint32_t strides = reg_value(list, pairs, 0x40038);
    uint32_t stride = strides >> 16;
    const uint8_t *luma = virt_of(reg_value(list, pairs, 0x40010));
    const uint8_t *chroma = virt_of(reg_value(list, pairs, 0x40014));
    h264_cabac_t contexts;
    Cabac c;

    gdr_seen.r80194 = reg_value(list, pairs, 0x80194);
    gdr_seen.r400c0 = reg_value(list, pairs, 0x400c0);
    gdr_seen.r50048 = p ? reg_value(list, pairs, 0x50048) : 0u;
    memcpy(gdr_seen.map, virt_of(reg_value(list, pairs, 0x30050)),
           sizeof(gdr_seen.map));
    uint32_t x, y, i, j;

    assert(mbw == MBW && mbh == MBH && stride == WIDTH);
    assert((sde & 0xffu) == (p ? 0x32u : 0x31u));
    last_qp_seen[p] = qp;
    if (qp_log_n < 8u)
        qp_log[qp_log_n] = qp;
    qp_log_n++;
    memset(&c, 0, sizeof(c));
    memset(out, 0, capacity);
    c.out = out;
    c.capacity = capacity;
    /* the encoder writes cabac_init_idc 0 */
    h264_cabac_context_init(&contexts, p ? SLICE_TYPE_P : SLICE_TYPE_I,
                            (int)qp, 0);
    for (i = 0; i < 460u; i++) {
        unsigned int m = contexts.state[i];

        c.p_state[i] = (uint8_t)(m <= 63u ? 63u - m : m - 64u);
        c.mps[i] = (uint8_t)(m > 63u);
    }
    engine_init(&c);
    for (y = 0; y < mbh; y++) {
        for (x = 0; x < mbw; x++) {
            int last = x + 1u == mbw && y + 1u == mbh;

            if (p) {
                decision(&c, 11, 1);            /* mb_skip_flag */
            } else {
                /* mb_type I_PCM: bin0 = 1, then the terminate bin */
                decision(&c, 3u + (x > 0u) + (y > 0u), 1);
                terminate(&c, 1);
                while (c.bits % 8u)
                    put(&c, 0);                 /* pcm_alignment_zero_bit */
                for (j = 0; j < 16u; j++)
                    for (i = 0; i < 16u; i++) {
                        assert(c.bits / 8u < capacity);
                        out[c.bits / 8u] =
                            luma[(y * 16u + j) * stride + x * 16u + i];
                        c.bits += 8;
                    }
                for (j = 0; j < 2u; j++)        /* Cb then Cr */
                    for (i = 0; i < 64u; i++) {
                        uint32_t row = y * 8u + i / 8u;
                        uint32_t col = x * 8u + i % 8u;

                        out[c.bits / 8u] =
                            chroma[row * stride + col * 2u + j];
                        c.bits += 8;
                    }
                engine_init(&c);
            }
            terminate(&c, last ? 1u : 0u);      /* end_of_slice_flag */
        }
    }
    return (c.bits + 7u) / 8u;
}

/* #2438: the three motion statistics registers of picture n (counts, sum0,
 * sum1), and 0x5007c of the last P list */
static int motion_regs_on;
static uint32_t list_5007c;
static uint32_t list_40000, list_ref, list_out, list_40120, list_rawc, list_800dc, list_40078;
static int pps_want;

static uint32_t motion_reg(uint32_t reg, uint32_t n)
{
    return reg == 0x500f0u ? 0x00200010u + n :
           reg == 0x500e8u ? 0x700u * n : 0x900u * n;
}

static uint32_t motion_word(uint32_t n)
{
    return (0x900u * n / 0x20u) << 16 | (0x700u * n / (0x10u + n));
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    FakeNode *node;
    const uint32_t *list;
    size_t pairs = 0;
    int p;
    uint32_t bitstream;

    va_start(args, request);
    node = va_arg(args, FakeNode *);
    va_end(args);
    assert(fd == FAKE_FD);
    switch (request) {
    case 0xc0586300u:                       /* REQUEST */
        assert(node->mdelay >= 100u && node->mdelay <= 20000u);
        node->clist = 0x8000u + channels_open;
        node->channel_id = channels_open++;
        return 0;
    case 0xc0586301u:                       /* RELEASE */
        assert(node->workphase == 2u);
        channels_open--;
        return 0;
    case 0xc0586302u:                       /* RUN */
        break;
    case 0xc0586307u:                       /* WOR_VPU_REG: read */
        /* struct reg_info { paddr, value, dir } at the node start */
        assert(node->clist >= 0x13100000u && node->clist < 0x13200000u);
        assert((node->clist & 3u) == 0u && node->mdelay == 0u);
        node->vlist = (node->clist * 2654435761u) >> (node->clist & 15u);
        if (motion_regs_on && node->clist >= 0x131500e8u &&
            node->clist <= 0x131500f0u)
            node->vlist = motion_reg(node->clist & 0xfffffu, jobs);
        reg_reads++;
        return 0;
    default:
        fprintf(stderr, "fake VPU: unexpected ioctl 0x%lx\n", request);
        abort();
    }
    jobs++;
    assert(node->vpu_id == 0x02000001 && node->codecdir == 0u);
    assert(node->thread_id == -1 && node->frame_type == 0u);
    assert((node->dma_addr & 0x7fu) == 0u);
    assert(in_allocation(node->dma_addr, 8));
    list = virt_of(node->dma_addr);
    while (1) {
        uint32_t command = list[2 * pairs + 1];

        assert(command & 0x80000000u);
        assert(in_allocation(node->dma_addr, (uint32_t)(pairs + 1u) * 8u));
        pairs++;
        if (command & 0x40000000u)
            break;
    }
    p = (reg_value(list, pairs, 0x40000) >> 4) & 1;
    assert(pairs == (p ? 1034u : 1015u));
    check_addresses(list, pairs, p);
    list_40000 = reg_value(list, pairs, 0x40000);
    list_40120 = reg_value(list, pairs, 0x40120);
    list_800dc = reg_value(list, pairs, 0x800dc);
    list_40078 = reg_value(list, pairs, 0x40078);
    list_rawc = reg_value(list, pairs, 0x40014);
    list_out = reg_value(list, pairs, 0x60008);
    list_ref = p ? reg_value(list, pairs, 0x5006c) : 0u;
    if (p)
        list_5007c = reg_value(list, pairs, 0x5007c);

    if (next_fault == FAULT_TIMEOUT) {
        next_fault = FAULT_NONE;
        errno = EIO;
        return -1;
    }
    bitstream = reg_value(list, pairs, 0x90024);
    {
        /* the EMC window (0x30040 KiB from 0x30004) must lie inside the
         * bitstream allocation */
        uint32_t window = reg_value(list, pairs, 0x30040) << 10;
        uint32_t start = reg_value(list, pairs, 0x30004);

        assert(window >= (256u << 10) && window <= (2u << 20));
        assert(start == (bitstream & ~0x7fu));
        assert(in_allocation(start, window));
        {
            unsigned int r;

            for (r = 0; r < 10u; r++)
                list_roi[r] = reg_value(list, pairs, 0x40044u + 4u * r);
        }
        node->output_len = encode_picture(list, pairs, p,
                                          virt_of(bitstream),
                                          window - (bitstream - start));
        if (next_fault == FAULT_OVERSIZE) {
            /* a finished picture larger than the window (status 0x301,
             * length past the window end, as seen on the camera) */
            next_fault = FAULT_NONE;
            node->output_len = window + 19119u;
        }
        if (next_fault == FAULT_SPILL) {
            /* the camera's core writes on past the window: overwrite
             * the rest of the bitstream allocation and report BSFULL
             * (length not trusted) */
            unsigned int a;

            next_fault = FAULT_NONE;
            for (a = 0; a < allocation_count; a++)
                if (start >= allocations[a].phys &&
                    start < allocations[a].phys + allocations[a].size)
                    memset(virt_of(start + window), 0xa5,
                           allocations[a].phys + allocations[a].size -
                               (start + window));
            node->status = 0x301u | (1u << 20);
            return 0;
        }
    }
    node->status = 0x301u;
    if (next_fault == FAULT_BSFULL) {
        next_fault = FAULT_NONE;
        node->status |= 1u << 20;
    } else if (next_fault == FAULT_LATE) {
        /* second interrupt after completion: residue status, length read
         * back from the bitstream engine */
        next_fault = FAULT_NONE;
        node->status = 0x100u;
    } else if (next_fault == FAULT_ODD) {
        /* neither ENDFLAG nor the done residue: retried once */
        next_fault = FAULT_NONE;
        node->status = 0u;
    }
    return 0;
}

/* ------------------------------------------------------------------ */

static uint8_t pattern(uint32_t frame, uint32_t plane, uint32_t x,
                       uint32_t y)
{
    return (uint8_t)(plane == 0u ? x * 3u + y * 5u + frame * 29u
                                 : (plane == 1u ? x * 7u + frame * 13u + 64u
                                                : y * 11u + frame * 3u));
}

static void make_frame(uint8_t *mem, uint32_t frame)
{
    uint32_t x, y;

    for (y = 0; y < MBH * 16u; y++)
        for (x = 0; x < WIDTH; x++)
            mem[y * WIDTH + x] = pattern(frame, 0, x, y);
    for (y = 0; y < MBH * 8u; y++)
        for (x = 0; x < WIDTH / 2u; x++) {
            mem[LUMA + y * WIDTH + 2u * x] = pattern(frame, 1, x, y);
            mem[LUMA + y * WIDTH + 2u * x + 1u] = pattern(frame, 2, x, y);
        }
}

/* NAL unit types of an access unit, in order */
static unsigned int nal_types(const uint8_t *d, uint32_t n, int *types)
{
    unsigned int count = 0;
    uint32_t i;

    for (i = 0; i + 4u < n; i++)
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 && d[i + 3] == 1) {
            types[count++] = d[i + 4] & 0x1f;
            i += 3;
        }
    return count;
}

static int encode(const char *stream_path, const char *ref_path)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    FILE *stream = fopen(stream_path, "wb");
    FILE *ref = fopen(ref_path, "wb");
    uint8_t *frame_mem;
    uint32_t frame;
    uint32_t last_idr = 0;
    unsigned int written = 0;
    unsigned int idrs = 0;

    assert(stream && ref);
    /* job/bitstream path with the GOP controller: the fake core's pictures
     * do not shrink with the QP, so the OEM controller (the default, #986;
     * eprc_test) would code oversized pictures again */
    setenv("OPENIMP_T23_EPRC", "0", 1);
    memset(&params, 0, sizeof(params));
    params.width = WIDTH;
    params.height = HEIGHT;
    params.fps_num = 15;
    params.fps_den = 1;
    params.gop_length = GOP;
    params.rc_mode = HW_RC_MODE_CBR;
    params.bitrate = 500000;
    params.qp = 30;
    params.min_qp = 20;
    params.max_qp = 45;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    assert(channels_open == 1u);

    /* the capture frame lives in reserved memory, outside the encoder's
     * allocations, like an OpenIMP FrameSource buffer */
    frame_mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    for (frame = 0; frame < FRAMES; frame++) {
        IMPFrameInfo info;
        HWStreamBuffer *out = NULL;
        int types[8];
        unsigned int n;
        int expect_idr;

        make_frame(frame_mem, frame);
        memset(&info, 0, sizeof(info));
        info.width = WIDTH;
        info.height = HEIGHT;
        info.pixfmt = 0x3231564eu;
        info.size = FRAME_BYTES;
        info.virAddr = (uint32_t)(uintptr_t)frame_mem;
        info.phyAddr = phys_of(frame_mem);
        info.timeStamp = (int64_t)frame * 66666;

        if (frame == 7u)
            assert(OpenIMP_T30_HelixRequestIDR(encoder) == 0);
        if (frame == 9u) {
            /* runtime bitrate change goes through the rate controller */
            HWEncoderParams change = params;

            change.bitrate = 250000;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &change) == 0);
        }
        if (frame == 12u) {
            /* a frame-rate change re-sends SPS/PPS with an IDR */
            HWEncoderParams change = params;

            change.bitrate = 250000;
            change.fps_num = 10;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &change) == 0);
        }
        if (frame == 13u) {
            /* a bitrate above level 3.1's MaxBR raises the SPS level:
             * new parameter sets with an IDR */
            HWEncoderParams change = params;

            change.bitrate = 20000000;
            change.fps_num = 10;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &change) == 0);
        }
        if (frame == 3u)
            next_fault = FAULT_LATE;    /* accepted, GOP continues */
        if (frame == 8u)
            next_fault = FAULT_ODD;     /* retried, GOP continues */
        if (frame == 10u)
            next_fault = FAULT_BSFULL;
        if (frame == 14u)
            next_fault = FAULT_TIMEOUT;
        if (frame == 10u || frame == 14u) {
            assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == -1);
            /* an overflow drops the picture without counting toward the
             * channel's failure limit */
            assert(OpenIMP_T30_HelixFailures(encoder) ==
                   (frame == 14u ? 1u : 0u));
            continue;
        }
        assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
        assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
        n = nal_types((const uint8_t *)(uintptr_t)out->virt_addr,
                      out->length, types);
        /* GOP 5; 7 requested; 15 follows a failed picture (10 only
         * overflowed: a dropped P keeps the reference chain); 12
         * follows a frame-rate change, 13 a level change */
        expect_idr = frame == 0u || frame == 5u || frame == 7u ||
                     frame == 12u || frame == 13u ||
                     frame == 15u;
        if (expect_idr) {
            assert(n == 3u && types[0] == 7 && types[1] == 8 &&
                   types[2] == 5);
            assert(out->frame_type == HW_FRAME_TYPE_I);
            last_idr = frame;
            idrs++;
        } else {
            assert(n == 1u && types[0] == 1);
            assert(out->frame_type == HW_FRAME_TYPE_P);
        }
        assert(out->timestamp == (uint64_t)info.timeStamp);
        assert(fwrite((const void *)(uintptr_t)out->virt_addr, 1,
                      out->length, stream) == out->length);
        /* what the decoder must show: the last IDR's input */
        assert(fwrite(&last_idr, sizeof(last_idr), 1, ref) == 1u);
        written++;
        free((void *)(uintptr_t)out->virt_addr);
        free(out);
    }
    /* one VPU job per frame plus the single retry of frame 8 */
    assert(jobs == FRAMES + 1u);
    /* a frame outside reserved memory or too small never reaches the VPU */
    {
        IMPFrameInfo bad;
        HWStreamBuffer *out = NULL;
        static uint8_t not_rmem[16];
        unsigned int before = jobs;

        memset(&bad, 0, sizeof(bad));
        bad.virAddr = (uint32_t)(uintptr_t)not_rmem;
        bad.phyAddr = 0x02000000u;
        bad.size = FRAME_BYTES;
        assert(OpenIMP_T30_HelixEncode(encoder, &bad, &out) == -1);
        bad.virAddr = (uint32_t)(uintptr_t)frame_mem;
        bad.phyAddr = phys_of(frame_mem);
        bad.size = FRAME_BYTES - 1u;
        assert(OpenIMP_T30_HelixEncode(encoder, &bad, &out) == -1);
        assert(jobs == before);
    }
    assert(input_writebacks >= written);
    OpenIMP_T30_HelixDestroy(encoder);
    assert(channels_open == 0u);
    fclose(stream);
    fclose(ref);
    printf("encoded %u access units (%u IDR) in %u VPU jobs, "
           "last QP I=%u P=%u\n", written, idrs, jobs, last_qp_seen[0],
           last_qp_seen[1]);
    return 0;
}

static int verify(const char *decoded_path, const char *ref_path)
{
    FILE *decoded = fopen(decoded_path, "rb");
    FILE *ref = fopen(ref_path, "rb");
    static uint8_t picture[WIDTH * HEIGHT * 3u / 2u];
    uint32_t source;
    unsigned int count = 0;

    assert(decoded && ref);
    while (fread(&source, sizeof(source), 1, ref) == 1u) {
        uint32_t x, y;

        if (fread(picture, 1, sizeof(picture), decoded) != sizeof(picture)) {
            fprintf(stderr, "decoded stream ends after %u pictures\n",
                    count);
            return 1;
        }
        for (y = 0; y < HEIGHT; y++)
            for (x = 0; x < WIDTH; x++)
                if (picture[y * WIDTH + x] != pattern(source, 0, x, y)) {
                    fprintf(stderr, "picture %u luma (%u,%u) = %u, want "
                            "%u\n", count, x, y, picture[y * WIDTH + x],
                            pattern(source, 0, x, y));
                    return 1;
                }
        for (y = 0; y < HEIGHT / 2u; y++)
            for (x = 0; x < WIDTH / 2u; x++) {
                const uint8_t *uv = picture + WIDTH * HEIGHT +
                                    y * WIDTH + 2u * x;

                if (uv[0] != pattern(source, 1, x, y) ||
                    uv[1] != pattern(source, 2, x, y)) {
                    fprintf(stderr, "picture %u chroma (%u,%u) wrong\n",
                            count, x, y);
                    return 1;
                }
            }
        count++;
    }
    if (fread(picture, 1, 1, decoded) != 0u) {
        fprintf(stderr, "decoder produced extra pictures\n");
        return 1;
    }
    printf("decoded %u pictures, all identical to the expected input\n",
           count);
    return 0;
}

/* ---- rate-control extras (HW_RC_FLAG_APP) ---------------------------- */

static uint32_t rc_frame(T30HelixEncoder *encoder, uint8_t *mem,
                         uint32_t frame, int *idr)
{
    IMPFrameInfo info;
    HWStreamBuffer *out = NULL;

    make_frame(mem, frame);
    memset(&info, 0, sizeof(info));
    info.width = WIDTH;
    info.height = HEIGHT;
    info.pixfmt = 0x3231564eu;
    info.size = FRAME_BYTES;
    info.virAddr = (uint32_t)(uintptr_t)mem;
    info.phyAddr = phys_of(mem);
    info.timeStamp = (int64_t)frame * 66666;
    assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
    *idr = out->frame_type == HW_FRAME_TYPE_I;
    free((void *)(uintptr_t)out->virt_addr);
    free(out);
    return last_qp_seen[*idr ? 0 : 1];
}

static void rc_params(HWEncoderParams *params, uint32_t mode)
{
    memset(params, 0, sizeof(*params));
    params->width = WIDTH;
    params->height = HEIGHT;
    params->fps_num = 15;
    params->fps_den = 1;
    params->gop_length = GOP;
    params->rc_mode = mode;
    params->bitrate = 500000;
    params->qp = 30;
    params->min_qp = 20;
    params->max_qp = 45;
}

static uint32_t rc_run(const HWEncoderParams *params,
                       uint32_t frm_step, uint32_t gop_step,
                       uint32_t *first_idr_qp);

/* The OEM picture rate control (src/eprc) in the encoder: the default
 * runs it for every mode like the OEM (#986), OPENIMP_T23_EPRC=0 keeps the
 * GOP controller; the encoder
 * reads the 25 Helix statistics registers after every picture and codes
 * with the controller's QPs (same sequence as the module on its own). */
static void eprc_test(void)
{
    HWEncoderParams params;
    uint32_t first, reads;
    static const uint32_t modes[3] = { HW_RC_MODE_CBR, HW_RC_MODE_VBR,
                                       HW_RC_MODE_VBR };
    unsigned int k, jobs_before;

    setenv("OPENIMP_T23_EPRC", "0", 1);
    rc_params(&params, HW_RC_MODE_VBR);
    params.rc_flags = HW_RC_FLAG_APP;
    reads = reg_reads;
    (void)rc_run(&params, 3, 15, &first);
    assert(reg_reads == reads);              /* =0: GOP controller */

    /* SMART: OEM controller.  The fake core's pictures do not shrink with
     * the QP and exceed the OEM limit (VBV size from the picture size), so
     * the first IDR starts at the OEM first-IDR QP 36 and is coded again
     * with the QP raised (OEM FRAME_REPEATE_JUDGE, up to QP 51, at most
     * fps/2 times). */
    setenv("OPENIMP_T23_EPRC", "", 1);
    for (k = 0; k < 4u; k++) {
        rc_params(&params, k < 3u ? modes[k] : HW_RC_MODE_VBR);
        params.max_qp = 51;
        params.rc_flags = HW_RC_FLAG_APP |
                          (k >= 2u ? HW_RC_FLAG_SMART : 0u);
        params.static_time = 2;
        params.change_pos = 80;
        params.quality_level = 4;
        if (k == 3u)
            setenv("OPENIMP_T23_EPRC", "0", 1);
        else if (k == 1u)
            setenv("OPENIMP_T23_EPRC", "1", 1);
        else
            unsetenv("OPENIMP_T23_EPRC");   /* default: CBR and SMART */
        reads = reg_reads;
        jobs_before = jobs;
        qp_log_n = 0;
        (void)rc_run(&params, 0, 0, &first);
        if (k == 3u) {
            assert(reg_reads == reads);      /* OPENIMP_T23_EPRC=0 */
            continue;
        }
        assert(reg_reads - reads >= 40u * 25u);
        assert(qp_log[0] == 36u);
        assert(qp_log[1] > 36u && qp_log[2] > qp_log[1]);
        assert(first == 51u);
        assert(jobs - jobs_before > 40u);
    }
    unsetenv("OPENIMP_T23_EPRC");
    printf("eprc: OEM picture rate control in the encoder (%u register "
           "reads)\n", reg_reads);
}

/* 0x40000 bit 7 lets the VPU repeat line 7 of the last macroblock row over its
 * lines 8..15.  At height % 16 = 9..15 these are visible lines: there the
 * encoder fills the lines below the picture and clears the bit; at 360 (and
 * 1080) lines the VPU pads and the source stays untouched (#2439). */
static void bottom_lines_test(void)
{
    static const struct { uint32_t height, flag, padded; } v[] = {
        { 366, 0, 1 }, { 353, 0x80u, 1 }, { 356, 0x80u, 1 }, { 360, 0x80u, 0 },
        { 361, 0, 1 }, { 368, 0, 0 },
    };
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int k, n;

    setenv("OPENIMP_T23_EPRC", "0", 1);
    for (k = 0; k < sizeof(v) / sizeof(v[0]); k++) {
        T30HelixEncoder *encoder = NULL;
        HWEncoderParams params;
        uint32_t h = v[k].height, ch = (h + 1u) / 2u, y;

        rc_params(&params, HW_RC_MODE_FIXQP);
        params.height = h;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (n = 0; n < 3u; n++) {
            IMPFrameInfo info;
            HWStreamBuffer *out = NULL;

            for (y = 0; y < 368u * 3u / 2u; y++)
                memset(mem + y * WIDTH, (int)(y % 251u) + 1, WIDTH);
            memset(&info, 0, sizeof(info));
            info.width = WIDTH;
            info.height = h;
            info.pixfmt = 0x3231564eu;
            info.size = FRAME_BYTES;
            info.virAddr = (uint32_t)(uintptr_t)mem;
            info.phyAddr = phys_of(mem);
            info.timeStamp = (int64_t)n * 66666;
            assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
            free((void *)(uintptr_t)out->virt_addr);
            free(out);
            assert((list_40000 & 0x80u) == v[k].flag);
            for (y = 0; y < 368u; y++)
                assert(mem[y * WIDTH] ==
                       (v[k].padded && y >= h ? h - 1u : y) % 251u + 1u);
            for (y = 0; y < 184u; y++)
                assert(mem[(368u + y) * WIDTH + 5u] ==
                       (368u + (v[k].padded && y >= ch ? ch - 1u : y)) %
                           251u + 1u);
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T23_EPRC");
}

/* A P picture carries the mean motion of the picture before it (IDR or P) in
 * 0x5007c, the GOP controller (no statistics) 0 (#2438). */
static void mean_motion_test(void)
{
    HWEncoderParams params;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int k;

    for (k = 0; k < 2u; k++) {
        T30HelixEncoder *encoder = NULL;
        uint32_t frame, checked = 0;
        int idr;

        setenv("OPENIMP_T23_EPRC", k ? "0" : "1", 1);
        rc_params(&params, HW_RC_MODE_FIXQP);
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        motion_regs_on = 1;
        jobs = 0;
        for (frame = 0; frame < GOP + 4u; frame++) {
            (void)rc_frame(encoder, mem, frame, &idr);
            assert(jobs == frame + 1u);         /* nothing coded again */
            if (idr)
                continue;
            assert(list_5007c == (k ? 0u : motion_word(frame)));
            checked++;
        }
        assert(checked >= 5u);
        motion_regs_on = 0;
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T23_EPRC");
}

/* Runs 40 pictures with a bitrate drop at picture 7 and returns the
 * largest QP change between consecutive P pictures; checks the I bias and
 * the I-to-P limit on the way. */
static uint32_t rc_run(const HWEncoderParams *params,
                       uint32_t frm_step, uint32_t gop_step,
                       uint32_t *first_idr_qp)
{
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    uint32_t frame, qp, last_p = 0, max_pp = 0;
    int have_p = 0, idr;

    assert(OpenIMP_T30_HelixCreate(&encoder, params) == 0);
    for (frame = 0; frame < 40u; frame++) {
        if (frame == 7u) {
            HWEncoderParams change = *params;

            change.bitrate = 20000;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &change) == 0);
        }
        qp = rc_frame(encoder, mem, frame, &idr);
        /* FIXQP IDR pictures sit 3 below the QP, outside the range (#986) */
        if (params->rc_mode == HW_RC_MODE_FIXQP && idr)
            assert(qp + 3u == params->qp);
        else
            assert(qp >= params->min_qp && qp <= params->max_qp);
        if (frame == 0u) {
            assert(idr);
            *first_idr_qp = qp;
        }
        if (have_p) {
            uint32_t delta = qp > last_p ? qp - last_p : last_p - qp;

            if (idr && gop_step)
                assert(delta <= gop_step);
            if (!idr) {
                if (frm_step)
                    assert(delta <= frm_step);
                if (delta > max_pp)
                    max_pp = delta;
            }
        }
        if (!idr) {
            last_p = qp;
            have_p = 1;
        }
    }
    OpenIMP_T30_HelixDestroy(encoder);
    return max_pp;
}

static int encode_one(T30HelixEncoder *encoder, uint8_t *mem,
                      uint32_t frame, int fault)
{
    IMPFrameInfo info;
    HWStreamBuffer *out = NULL;
    int idr;

    make_frame(mem, frame);
    memset(&info, 0, sizeof(info));
    info.width = WIDTH;
    info.height = HEIGHT;
    info.pixfmt = 0x3231564eu;
    info.size = FRAME_BYTES;
    info.virAddr = (uint32_t)(uintptr_t)mem;
    info.phyAddr = phys_of(mem);
    next_fault = fault;
    if (OpenIMP_T30_HelixEncode(encoder, &info, &out) != 0)
        return -1;
    idr = out->frame_type == HW_FRAME_TYPE_I;
    free((void *)(uintptr_t)out->virt_addr);
    free(out);
    return idr;
}

/* Bitstream-window overflow (fixed QP 30, GOP 5): the picture is dropped
 * without a retry and without counting as a channel failure, the next
 * picture of the same type gets QP +4, a dropped P keeps the GOP going
 * (no IDR), a dropped IDR stays due, and the boost steps back down once
 * pictures are small again. */
static void overflow_test(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int before;
    uint32_t frame = 0, i;

    rc_params(&params, HW_RC_MODE_FIXQP);
    params.gop_length = 100;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);

    /* IDR overflow (finished, length past the window): one job, dropped */
    before = jobs;
    assert(encode_one(encoder, mem, frame++, FAULT_OVERSIZE) == -1);
    assert(jobs == before + 1u);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    assert(last_qp_seen[0] == 27u);
    /* the IDR is still due, now at 31 (FIXQP IDRs are QP - 3); the boost then steps back down */
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 1);
    assert(last_qp_seen[0] == 31u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 30u);

    /* P overflow reported as BSFULL (length not trusted): dropped, the
     * next picture is a P at 34, not an IDR */
    before = jobs;
    assert(encode_one(encoder, mem, frame++, FAULT_BSFULL) == -1);
    assert(jobs == before + 1u);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 34u);
    /* twice more: 38, then 42 */
    assert(encode_one(encoder, mem, frame++, FAULT_OVERSIZE) == -1);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 38u);
    /* one step down per 8 small P pictures (the first came above) */
    for (i = 0; i < 7u; i++)
        assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 38u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 37u);
    /* a spill past the allocation with an unknown length may have hit
     * the reference: the GOP restarts with an IDR, at least at the P
     * boost (+4 more for the P overflow itself: 37 + 4, less the FIXQP IDR offset of 3) */
    assert(encode_one(encoder, mem, frame++, FAULT_SPILL) == -1);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 1);
    assert(last_qp_seen[0] == 38u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 0);
    assert(last_qp_seen[1] == 41u);
    /* a failure that is not an overflow still counts (and restarts the
     * GOP) */
    assert(encode_one(encoder, mem, frame++, FAULT_TIMEOUT) == -1);
    assert(OpenIMP_T30_HelixFailures(encoder) == 1u);
    assert(encode_one(encoder, mem, frame++, FAULT_NONE) == 1);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    /* repeated overflows climb to QP 51; there an overflow can no longer
     * be recovered and counts toward the failure limit */
    {
        static const uint32_t qps[] = { 41u, 45u, 49u, 51u };

        for (i = 0; i < 4u; i++) {
            assert(encode_one(encoder, mem, frame++, FAULT_OVERSIZE) == -1);
            assert(last_qp_seen[1] == qps[i]);
            assert(OpenIMP_T30_HelixFailures(encoder) == (i == 3u ? 1u : 0u));
        }
    }
    OpenIMP_T30_HelixDestroy(encoder);
    printf("overflow recovery ok (%u pictures)\n", frame);
}

/* IMP_Encoder_SetFisheyeEnableStatus on T23 (src/fisheye, OEM 1.3.0
 * i264e_icodec_enc 0x42a2c): with the flag the application's ROI is gone
 * and region 0 (macroblocks x 0..3, y 0..1) is programmed at QP min(slice
 * QP, 15) on IDR pictures and at whole seconds of the frame rate; the T23
 * hardware has the table (unlike T21).  Without the flag the
 * application's window is programmed. */
static void fisheye_test(void)
{
    static const uint8_t roi[8][7] = { {1, 1, (uint8_t)-4, 0, 39, 0, 22},
                                       {0}, {0}, {0}, {0}, {0}, {0}, {0} };
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int n, flag, regions = 0, late;
    int idr;

    unsetenv("OPENIMP_T23_ROI");
    for (late = 0; late < 2u; late++)
    for (flag = 0; flag < 2u; flag++) {
        rc_params(&params, HW_RC_MODE_FIXQP);
        params.fps_num = 15;
        params.gop_length = 20;
        params.fisheye = late ? 0u : flag;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        if (late) {
            /* CreateChn hands the flag over before the first picture */
            params.fisheye = flag;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &params) == 0);
        }
        assert(OpenIMP_T30_HelixSetRoi(encoder, roi) == 0);
        for (n = 0; n < 45u; n++) {
            uint32_t qp = rc_frame(encoder, mem, n, &idr);

            if (!flag) {
                assert(list_roi[0] != 0u);      /* the application's window */
                continue;
            }
            if (idr || n % 15u == 0u) {
                uint32_t want = (uint32_t)(qp < 15u ? qp : 15u) << 2 | 1u;

                /* the H.264 limit of 25 between macroblock QPs
                 * (Helix_H264_RoiSanitize) lifts region 0 to slice QP - 12
                 * on these lists, as on T20/T21 */
                if ((int)qp - 12 > 15)
                    want = (qp - 12u) << 2 | 1u;
                assert(list_roi[0] == want);
                assert(list_roi[2] == 0x01000300u);
                assert(list_roi[1] == 0u && list_roi[3] == 0u &&
                       list_roi[9] == 0u);
                regions++;
            } else {
                unsigned int i;

                for (i = 0; i < 10u; i++)
                    assert(list_roi[i] == 0u);
            }
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    /* IDRs at 0, 20, 40; whole seconds at 0, 15, 30: 5 per run */
    assert(regions == 10u);
    printf("fisheye: region 0 on IDR and whole-second pictures, no "
           "application ROI with the flag\n");
}

/* Settings changed on a running channel reach the stream (#2711): read from the PPS of the access unit and from the
 * command list of the picture, not from the stored value.  Through OpenIMP_T30_HelixReconfigure, the call the T23
 * codec makes for every picture; the first test set the values before the encoder was made and missed the fault. */
static uint32_t pps_bits(const uint8_t *d, unsigned *at, unsigned n)
{
    uint32_t v = 0;

    while (n--) {
        v = v << 1 | (d[*at / 8u] >> (7u - *at % 8u) & 1u);
        (*at)++;
    }
    return v;
}
static int pps_se(const uint8_t *d, unsigned *at)
{
    unsigned z = 0;
    uint32_t v;

    while (!pps_bits(d, at, 1))
        z++;
    v = (1u << z) - 1u + (z ? pps_bits(d, at, z) : 0u);
    return v & 1u ? (int)(v / 2u + 1u) : -(int)(v / 2u);
}
/* chroma_qp_index_offset of the PPS in the access unit; 99: no PPS */
static int pps_chroma(const uint8_t *d, uint32_t n)
{
    uint8_t r[32];
    unsigned at = 0, i, k, z = 0;

    for (i = 0; i + 5u < n; i++)
        if (!d[i] && !d[i + 1u] && d[i + 2u] == 1u && (d[i + 3u] & 31u) == 8u)
            break;
    if (i + 5u >= n)
        return 99;
    for (i += 4u, k = 0; k < sizeof(r) && i < n; i++) {     /* without the emulation prevention bytes */
        if (z >= 2u && d[i] == 3u) {
            z = 0;
            continue;
        }
        z = d[i] ? 0u : z + 1u;
        r[k++] = d[i];
    }
    (void)pps_se(r, &at);           /* pps, sps id */
    (void)pps_se(r, &at);
    (void)pps_bits(r, &at, 2);
    (void)pps_se(r, &at);           /* slice groups, l0, l1 */
    (void)pps_se(r, &at);
    (void)pps_se(r, &at);
    (void)pps_bits(r, &at, 3);
    (void)pps_se(r, &at);           /* init qp, qs */
    (void)pps_se(r, &at);
    return pps_se(r, &at);
}

static void runtime_settings_test(void)
{
    static const int offset[] = { 0, 6, -6, 12, 0 };
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint32_t plain = 0;
    unsigned k, frame = 0;

    rc_params(&params, HW_RC_MODE_CBR);
    params.max_qp = 51;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (k = 0; k < sizeof(offset) / sizeof(offset[0]); k++) {
        int old = pps_want, idr = 0;

        params.chroma_qp_offset = offset[k];
        params.color2grey = k & 1u;
        assert(OpenIMP_T30_HelixReconfigure(encoder, &params) == 0);
        do {
            IMPFrameInfo info;
            HWStreamBuffer *out = NULL;
            int c;

            make_frame(mem, frame);
            memset(&info, 0, sizeof(info));
            info.width = WIDTH;
            info.height = HEIGHT;
            info.pixfmt = 0x3231564eu;
            info.size = FRAME_BYTES;
            info.virAddr = (uint32_t)(uintptr_t)mem;
            info.phyAddr = phys_of(mem);
            info.timeStamp = (int64_t)frame++ * 66666;
            assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
            c = pps_chroma((const uint8_t *)(uintptr_t)out->virt_addr, out->length);
            idr = c != 99;
            if (idr) {
                printf("runtime: offset %d -> PPS %d, 0x40120 %#x, 0x800dc %#x, chroma plane %s\n", offset[k], c,
                       list_40120, list_800dc, list_rawc == plain || !plain ? "frame" : "grey");
                assert(c == offset[k]);
                pps_want = offset[k];
            }
            /* the picture is coded with the offset of the last PPS */
            assert(list_40120 == ((uint32_t)(idr ? offset[k] : old) & 0x1fu));
            assert((list_800dc >> 24 & 0x1fu) == list_40120);
            if (!k)
                plain = list_rawc;
            else if (idr)
                assert((list_rawc != plain) == (k & 1u));
            if (idr && (k & 1u))
                assert(*(const uint8_t *)virt_of(list_rawc) == 127u);
            free((void *)(uintptr_t)out->virt_addr);
            free(out);
        } while (!idr);
    }
    /* IMP_Encoder_SetMbRC on the running channel: the macroblock registers of the P pictures */
    for (k = 0; k < 2u; k++) {
        uint32_t any = 0;
        unsigned n;
        int idr;

        params.mb_rc = k ? HW_MBRC_ON : HW_MBRC_OFF;
        assert(OpenIMP_T30_HelixReconfigure(encoder, &params) == 0);
        (void)rc_frame(encoder, mem, frame++, &idr);    /* the controller still had the old value */
        for (n = 0; n < 8u; n++) {
            (void)rc_frame(encoder, mem, frame++, &idr);
            any |= list_40078;
        }
        printf("runtime: MbRC %u -> 0x40078 %#x\n", k, any);
        assert((any != 0u) == (k == 1u));
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

/* IMP_Encoder_SetSuperFrameCfg (#2719): a limit above the pictures ends the re-encodes of eprc_test at the next IDR
 * picture, a limit below brings them back (IDR pictures only, shared reference ring), NONE codes nothing again */
static void superframe_test(void)
{
    static const struct { uint32_t mode, bits; int again; } v[] = {
        { HW_SUPERFRM_DEFAULT, 0u, 1 }, { HW_SUPERFRM_NONE, 0u, 0 }, { HW_SUPERFRM_REENCODE, 1u, 1 },
    };
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int k, before, n = 0;
    int idr;

    unsetenv("OPENIMP_T23_EPRC");
    rc_params(&params, HW_RC_MODE_CBR);
    params.max_qp = 51;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (k = 0; k < sizeof(v) / sizeof(v[0]); k++) {
        params.super_mode = v[k].mode;
        params.super_i_bits = params.super_p_bits = v[k].bits;
        assert(OpenIMP_T30_HelixReconfigure(encoder, &params) == 0);
        do {
            before = jobs;
            (void)rc_frame(encoder, mem, n++, &idr);
        } while (!idr);
        printf("superframe: mode %u limit %u: %u passes\n", v[k].mode, v[k].bits, jobs - before);
        assert((jobs - before > 1u) == v[k].again);
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

/* IMP_Encoder_Setframelossthd: the IDR the codec requests after a dropped
 * picture is coded at the given QP (OEM picture +0x1a4), with the GOP
 * controller and with the OEM controller (eprc E+1828, within its QP
 * window); an IDR request without a QP keeps the controller's QP. */
static void forced_idr_qp_test(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned int k, n;
    uint32_t q;
    int idr;

    for (k = 0; k < 2u; k++) {
        rc_params(&params, HW_RC_MODE_CBR);
        params.max_qp = 51;
        if (k)
            setenv("OPENIMP_T23_EPRC", "1", 1);
        else
            setenv("OPENIMP_T23_EPRC", "0", 1);
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (n = 0; n < 5u; n++)
            (void)rc_frame(encoder, mem, n, &idr);
        assert((uint32_t)OpenIMP_T30_HelixLastQp(encoder) ==
               last_qp_seen[1]);
        /* the first coding try of the IDR is at the forced QP (the OEM
         * controller may code it again higher: the fake core's pictures
         * are too large, see eprc_test) */
        qp_log_n = 0;
        assert(OpenIMP_T30_HelixRequestIDRQp(encoder, 44) == 0);
        q = rc_frame(encoder, mem, n++, &idr);
        assert(idr && qp_log[0] == 44u);
        assert(OpenIMP_T30_HelixLastQp(encoder) == (int)q);
        (void)rc_frame(encoder, mem, n++, &idr);
        assert(!idr);
        /* clamped to 51 like i264e_update_fenc */
        qp_log_n = 0;
        assert(OpenIMP_T30_HelixRequestIDRQp(encoder, 70) == 0);
        (void)rc_frame(encoder, mem, n++, &idr);
        assert(idr && qp_log[0] == 51u);
        /* the forced QP is used once: a plain request is coded at the
         * controller's QP */
        (void)rc_frame(encoder, mem, n++, &idr);
        qp_log_n = 0;
        assert(OpenIMP_T30_HelixRequestIDRQp(encoder, 21) == 0);
        (void)rc_frame(encoder, mem, n++, &idr);
        assert(idr && qp_log[0] == 21u);
        qp_log_n = 0;
        assert(OpenIMP_T30_HelixRequestIDR(encoder) == 0);
        (void)rc_frame(encoder, mem, n++, &idr);
        assert(idr && qp_log[0] != 21u);
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T23_EPRC");
    printf("frameloss: forced IDR QP with the GOP and the OEM controller\n");
}

/* SetChnInitQP, SetGDRCfg, RequestGDR on the native encoder: the QP of the
 * first IDR, then the refresh bands in the command list and the map */
static void frame_ctl_test(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    uint32_t gdr[4] = { 0, 1, 0, 3 }, n, i, plain;
    int idr;

    rc_params(&params, HW_RC_MODE_CBR);
    params.gop_length = 50;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    gdr[1] = 0;
    OpenIMP_T30_HelixSetFrameCtl(encoder, 27, gdr);
    qp_log_n = 0;
    (void)rc_frame(encoder, mem, 0, &idr);
    assert(idr && qp_log[0] == 27u);
    (void)rc_frame(encoder, mem, 1, &idr);
    assert(!idr && gdr_seen.r80194 == 0x23000000u &&
           !(gdr_seen.r400c0 & 0x4000u) && gdr_seen.r50048 >> 18);
    plain = gdr_seen.r50048;
    gdr[1] = 1;
    OpenIMP_T30_HelixSetFrameCtl(encoder, 27, gdr);
    for (n = 0; n < 3u; n++) {          /* 23 rows: bands of 7, 7, 9 */
        uint32_t first = n * 7u * 40u, end = n == 2u ? 920u : first + 280u;

        (void)rc_frame(encoder, mem, 2u + n, &idr);
        assert(!idr && gdr_seen.r80194 >> 31 &&
               (gdr_seen.r400c0 & 0x4001u) == 0x4000u &&
               gdr_seen.r50048 == (plain & 0x3ffffu));
        for (i = 0; i < 920u; i++)
            assert(gdr_seen.map[i] ==
                   (i >= first && i < end ? 0x9000u : 0x8000u));
    }
    for (n = 5; n < 8u; n++)            /* the request was for one round */
        (void)rc_frame(encoder, mem, n, &idr);
    assert(!idr && gdr_seen.r80194 == 0x23000000u &&
           gdr_seen.r50048 == plain && gdr_seen.r400c0 & 1u);
    OpenIMP_T30_HelixDestroy(encoder);
    printf("start QP and intra refresh of the native encoder: ok\n");
}

static int rc_test(void)
{
    HWEncoderParams params;
    uint32_t first, plain_pp, limited_pp;

    /* the checks below are for the GOP controller with the band mapping
     * (OPENIMP_T23_EPRC=0); the OEM controller follows */
    setenv("OPENIMP_T23_EPRC", "0", 1);

    /* no extras: the historic controller, I and P at the same QP; the
     * bitrate drop moves the P QP by more than one step at once */
    rc_params(&params, HW_RC_MODE_CBR);
    plain_pp = rc_run(&params, 0, 0, &first);
    assert(first == 30u);
    assert(plain_pp > 1u);

    /* run time (SetChnAttrRcMode, OEM i264e_reconfig_rc_set): frmQPStep
     * 1, gopQPStep 2 as given, iBiasLvl -2 */
    rc_params(&params, HW_RC_MODE_CBR);
    params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_RUNTIME;
    params.frm_qp_step = 1;
    params.gop_qp_step = 2;
    params.bias_level = -2;
    limited_pp = rc_run(&params, 1, 2, &first);
    assert(first == 28u);
    assert(limited_pp == 1u);

    /* CreateChn (OEM i264e_validate_parameters): QP steps 2..51, so 1 -> 2
     * and 0 -> 2 (not unlimited, not the i264e defaults 3/15) */
    params.rc_flags = HW_RC_FLAG_APP;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 28u);
    rc_params(&params, HW_RC_MODE_CBR);
    params.rc_flags = HW_RC_FLAG_APP;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 30u);
    /* run time: 0 stays 0, no limit */
    params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_RUNTIME;
    assert(rc_run(&params, 0, 0, &first) > 1u);

    /* VBR without extras (timps' vbr/smart): staticTime 1, changePos 50,
     * qualityLvl 0, steps 2/2; out-of-range values are clamped
     * (changePos 7 -> 50, qualityLvl 9 -> 6) */
    rc_params(&params, HW_RC_MODE_VBR);
    params.rc_flags = HW_RC_FLAG_APP;
    params.change_pos = 7;
    params.quality_level = 9;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 30u);
    rc_params(&params, HW_RC_MODE_VBR);
    params.rc_flags = HW_RC_FLAG_APP;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 30u);
    /* run time: changePos 0 is kept (a 1 % target, no division by 0) */
    params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_RUNTIME;
    (void)rc_run(&params, 0, 0, &first);

    /* iBiasLvl is clamped to -10..10 for every mode, VBR included */
    rc_params(&params, HW_RC_MODE_VBR);
    params.rc_flags = HW_RC_FLAG_APP;
    params.bias_level = 5;
    params.change_pos = 80;
    params.quality_level = 0;
    params.static_time = 2;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 35u);
    params.bias_level = 12;
    (void)rc_run(&params, 2, 2, &first);
    assert(first == 40u);

    /* SMART accepts -10..10; the I QP stays inside [min_qp, max_qp] */
    rc_params(&params, HW_RC_MODE_VBR);
    params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_SMART;
    params.bias_level = 10;
    params.change_pos = 50;
    params.quality_level = 6;
    params.static_time = 60;
    params.frm_qp_step = 3;
    params.gop_qp_step = 15;
    (void)rc_run(&params, 3, 15, &first);
    assert(first == 40u);
    params.bias_level = -10;
    params.min_qp = 25;
    (void)rc_run(&params, 3, 15, &first);
    assert(first == 25u);

    /* FIXQP ignores the extras; the IDR is 3 below the QP, as the stock
     * encoder's, also below the channel's QP range (OEM T23 1.3.0: no
     * range at FIXQP; #986) */
    rc_params(&params, HW_RC_MODE_FIXQP);
    params.rc_flags = HW_RC_FLAG_APP;
    params.bias_level = -3;
    params.frm_qp_step = 1;
    (void)rc_run(&params, 0, 0, &first);
    assert(first == 27u);
    rc_params(&params, HW_RC_MODE_FIXQP);
    params.min_qp = 29;
    (void)rc_run(&params, 0, 0, &first);
    assert(first == 27u);

    printf("rate-control extras: P-to-P QP change %u without, %u with "
           "frmQPStep 1\n", plain_pp, limited_pp);
    eprc_test();
    runtime_settings_test();
    superframe_test();
    mean_motion_test();
    bottom_lines_test();
    overflow_test();
    fisheye_test();
    forced_idr_qp_test();
    frame_ctl_test();
    return 0;
}

/* IMP_Encoder_YuvSetCrop on the native encoder: SPS frame cropping.  Writes
 * four pictures (full, cropped 320x200 at 16,8, cleared, cropped 96x40 at
 * 528,8) to OUT.h264;
 * every change is followed by an IDR carrying the new SPS. */
static int crop_test(const char *path)
{
    T30HelixEncoder *encoder = NULL;
    HWEncoderParams params;
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    IMPFrameInfo info;
    HWStreamBuffer *out = NULL;
    FILE *f = fopen(path, "wb");
    uint32_t x, y, w, h;
    int en, frame, idr;

    assert(f);
    rc_params(&params, HW_RC_MODE_CBR);
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 15, 8, 320, 200) != 0);
    assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 16, 8, 640, 200) != 0);
    /* wrapped windows: x + w and y + h overflow uint32 (#2276) */
    assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 0xfffffff0u, 0, 0x20, 16) != 0);
    assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 0, 0xfffffff0u, 16, 0x20) != 0);
    assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 0, 0, 0xfffffffeu, 16) != 0);
    assert(OpenIMP_T30_HelixGetCrop(encoder, &en, &x, &y, &w, &h) == 0);
    assert(!en);
    for (frame = 0; frame < 12; frame++) {
        if (frame == 3) {
            assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 16, 8, 320, 200) == 0);
            assert(OpenIMP_T30_HelixGetCrop(encoder, &en, &x, &y, &w, &h) == 0);
            assert(en && x == 16 && y == 8 && w == 320 && h == 200);
        }
        if (frame == 6) {
            assert(OpenIMP_T30_HelixSetCrop(encoder, 0, 0, 0, 0, 0) == 0);
            assert(OpenIMP_T30_HelixGetCrop(encoder, &en, &x, &y, &w, &h) == 0);
            assert(!en && w == WIDTH && h == HEIGHT);
        }
        if (frame == 9) {
            /* SPS crop offsets >= 255 (left 528 -> 264, bottom 320 -> 160):
             * long ue codes (#2275) */
            assert(OpenIMP_T30_HelixSetCrop(encoder, 1, 528, 8, 96, 40) == 0);
        }
        make_frame(mem, (uint32_t)frame);
        memset(&info, 0, sizeof(info));
        info.width = WIDTH;
        info.height = HEIGHT;
        info.pixfmt = 0x3231564eu;
        info.size = FRAME_BYTES;
        info.virAddr = (uint32_t)(uintptr_t)mem;
        info.phyAddr = phys_of(mem);
        next_fault = 0;
        assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
        idr = out->frame_type == HW_FRAME_TYPE_I;
        if (frame % 3 == 0)
            assert(idr);
        fwrite((void *)(uintptr_t)out->virt_addr, 1, out->length, f);
        free((void *)(uintptr_t)out->virt_addr);
        free(out);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    fclose(f);
    return 0;
}

/* ---- IMP_Encoder_SetChnHSkip (#2296) ---------------------------------- */

/* T23 1.3.0 runs the T21 1.0.33 skip code: tools/hskip_oracle.py with the
 * T23 library prints tests/hskip/hskip_vectors_t21.txt byte for byte.  Per
 * picture: frame_num, IDR, frame type (3 ENHANCE), long-term flag, list
 * modification, MMCO (2) of scenario gop 8, type t, m 7, n 1, same 0. */
typedef struct { unsigned cnt, idr, ft, ltr, reo, mm; } HsVec;

static int hs_vectors(const char *path, unsigned type, HsVec *v, unsigned n)
{
    FILE *f = fopen(path, "r");
    char line[256];
    unsigned gop, t, m, nn, same, i;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "S %u %u %u %u %u", &gop, &t, &m, &nn, &same) == 5 &&
            gop == 8u && t == type && m == 7u && nn == 1u && same == 0u) {
            for (i = 0; i < n && fgets(line, sizeof(line), f); i++) {
                int ref, rec, idc;

                if (sscanf(line, "%u %u %u %d %d %u %u %d %u", &v[i].cnt, &v[i].idr, &v[i].ft, &ref, &rec,
                           &v[i].ltr, &v[i].reo, &idc, &v[i].mm) != 9)
                    break;
            }
            fclose(f);
            return i == n ? 0 : -1;
        }
    }
    fclose(f);
    return -1;
}

typedef struct { const uint8_t *d; uint32_t n, pos; } HsBits;

static uint32_t hs_u(HsBits *b, unsigned k)
{
    uint32_t v = 0;

    while (k--) {
        assert(b->pos < b->n * 8u);
        v = (v << 1) | ((b->d[b->pos >> 3] >> (7u - (b->pos & 7u))) & 1u);
        b->pos++;
    }
    return v;
}

static uint32_t hs_ue(HsBits *b)
{
    unsigned z = 0;

    while (hs_u(b, 1) == 0u)
        z++;
    return ((1u << z) - 1u) + hs_u(b, z);
}

/* the RBSP of the NAL unit of type `type` in an access unit */
static uint32_t hs_rbsp(const uint8_t *d, uint32_t n, unsigned type, uint8_t *out, uint32_t cap, unsigned *ref_idc)
{
    uint32_t i, j, o = 0, zeros = 0;

    for (i = 0; i + 4u < n; i++) {
        if (!(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 0 && d[i + 3] == 1) || (d[i + 4] & 0x1fu) != type)
            continue;
        if (ref_idc)
            *ref_idc = (d[i + 4] >> 5) & 3u;
        for (j = i + 5u; j < n && o < cap; j++) {
            if (j + 3u < n && d[j] == 0 && d[j + 1] == 0 && d[j + 2] == 0 && d[j + 3] == 1)
                break;
            if (zeros >= 2u && d[j] == 3u) {
                zeros = 0;
                continue;
            }
            zeros = d[j] == 0 ? zeros + 1u : 0u;
            out[o++] = d[j];
        }
        return o;
    }
    return 0;
}

typedef struct { int idr, ltr, reorder, mmco; unsigned frame_num, bytes; } HsPic;

static unsigned hs_log2_fn = 4;

static void hs_parse(const uint8_t *d, uint32_t n, HsPic *p)
{
    static uint8_t r[1u << 16];
    unsigned ref_idc = 0, type;
    uint32_t len;
    HsBits b;

    memset(p, 0, sizeof(*p));
    len = hs_rbsp(d, n, 7, r, sizeof(r), NULL);
    if (len) {
        b.d = r; b.n = len; b.pos = 24;
        (void)hs_ue(&b);                                /* seq_parameter_set_id */
        if (r[0] == 100u) {
            assert(hs_ue(&b) == 1u);                    /* chroma_format_idc */
            (void)hs_ue(&b);
            (void)hs_ue(&b);
            (void)hs_u(&b, 1);
            assert(hs_u(&b, 1) == 0u);
        }
        hs_log2_fn = hs_ue(&b) + 4u;
        assert(hs_ue(&b) == 2u);                        /* pic_order_cnt_type 2 */
    }
    p->idr = (len = hs_rbsp(d, n, 5, r, sizeof(r), &ref_idc)) != 0;
    if (!p->idr)
        len = hs_rbsp(d, n, 1, r, sizeof(r), &ref_idc);
    assert(len);
    p->bytes = len;
    b.d = r; b.n = len; b.pos = 0;
    assert(hs_ue(&b) == 0u);                            /* first_mb_in_slice */
    type = hs_ue(&b) % 5u;
    assert(type == (p->idr ? 2u : 0u));
    (void)hs_ue(&b);                                    /* pps id */
    p->frame_num = hs_u(&b, hs_log2_fn);
    if (p->idr) {
        (void)hs_ue(&b);                                /* idr_pic_id */
    } else {
        if (hs_u(&b, 1))                                /* num_ref_idx override */
            (void)hs_ue(&b);
        p->reorder = (int)hs_u(&b, 1);
        if (p->reorder) {
            uint32_t idc;

            while ((idc = hs_ue(&b)) != 3u)
                (void)hs_ue(&b);
        }
    }
    assert(ref_idc != 0u);
    if (p->idr) {
        (void)hs_u(&b, 1);                              /* no_output_of_prior_pics */
        p->ltr = (int)hs_u(&b, 1);
    } else {
        p->mmco = (int)hs_u(&b, 1);
    }
}

/* #2296: maxSameSceneCnt 3 with the OEM controller: an IDR every 3 GOPs in SMART only; T23 1.3.0
 * i264e_validate_parameters (as T21) sets it to 1 in every other mode, so CBR has one IDR per GOP */
static int same_scene_test(void)
{
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned smart, frame;

    unsetenv("OPENIMP_T23_EPRC");
    for (smart = 0; smart < 2u; smart++) {
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;

        rc_params(&params, smart ? HW_RC_MODE_VBR : HW_RC_MODE_CBR);
        params.gop_length = 5;
        params.rc_flags = HW_RC_FLAG_APP | (smart ? HW_RC_FLAG_SMART : 0u);
        params.same_scene_gops = 3;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (frame = 0; frame < 30u; frame++) {
            IMPFrameInfo info;
            HWStreamBuffer *out = NULL;
            HsPic p;

            make_frame(mem, 0);         /* one scene: no scene-cut IDR */
            memset(&info, 0, sizeof(info));
            info.width = WIDTH;
            info.height = HEIGHT;
            info.pixfmt = 0x3231564eu;
            info.size = FRAME_BYTES;
            info.virAddr = (uint32_t)(uintptr_t)mem;
            info.phyAddr = phys_of(mem);
            info.timeStamp = (int64_t)frame * 66666;
            assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
            hs_parse((const uint8_t *)(uintptr_t)out->virt_addr, out->length, &p);
            if (p.idr != (frame % (smart ? 15u : 5u) == 0u)) {
                fprintf(stderr, "same scene FAIL smart %u frame %u: idr %d\n", smart, frame, p.idr);
                return 1;
            }
            free((void *)(uintptr_t)out->virt_addr);
            free(out);
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    return 0;
}

/* Black (all-skip) pictures do not reach the VPU and reconstruct nothing: when BlackEnhance is switched off in the
 * middle of a GOP the next picture must be predicted from the last buffer the VPU wrote (#2711).  The chroma QP
 * offset of IMP_Encoder_SetH264TransCfg and the grey
 * chroma plane of IMP_Encoder_SetChnColor2Grey reach the command list (#2711). */
static void black_off_test(void)
{
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    uint32_t written = 0;
    unsigned frame;

    rc_params(&params, HW_RC_MODE_VBR);
    params.gop_length = 12;
    params.max_qp = 51;
    params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_SMART;
    params.hskip_type = 6;
    params.hskip_m = 11;
    params.hskip_n = 1;
    params.hskip_flags = HW_HSKIP_SET | HW_HSKIP_BLACK;
    params.chroma_qp_offset = -3;
    params.color2grey = 1;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (frame = 0; frame < 8u; frame++) {
        IMPFrameInfo info;
        HWStreamBuffer *out = NULL;
        unsigned before = jobs;

        if (frame == 4u) {
            params.hskip_flags = HW_HSKIP_SET;
            assert(OpenIMP_T30_HelixReconfigure(encoder, &params) == 0);
        }
        make_frame(mem, frame);
        memset(&info, 0, sizeof(info));
        info.width = WIDTH;
        info.height = HEIGHT;
        info.pixfmt = 0x3231564eu;
        info.size = FRAME_BYTES;
        info.virAddr = (uint32_t)(uintptr_t)mem;
        info.phyAddr = phys_of(mem);
        info.timeStamp = (int64_t)frame * 66666;
        assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
        assert((jobs != before) == (frame == 0u || frame >= 4u));
        if (jobs != before) {
            const uint8_t *grey = virt_of(list_rawc);

            assert(list_40120 == 0x1du);
            assert(grey[0] == 127u && grey[WIDTH * HEIGHT / 2u - 1u] == 127u);
            if (frame)
                assert(list_ref == written);
            written = list_out;
        }
        free((void *)(uintptr_t)out->virt_addr);
        free(out);
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

static int hskip_test(const char *vectors)
{
    static const unsigned types[4] = { 1u, 2u, 5u, 6u };
    uint8_t *mem = rmem + RMEM_SIZE - FRAME_BYTES - 4096u;
    unsigned k, smart, black, frame, blacks_total = 0, checked = 0;

    /* the fake core's pictures do not shrink with the QP: without the OEM controller's re-encodes one VPU job is
     * one coded picture */
    setenv("OPENIMP_T23_EPRC", "0", 1);
    for (k = 0; k < 4u; k++) {
        HsVec v[24];

        if (hs_vectors(vectors, types[k], v, 24u) != 0) {
            fprintf(stderr, "hskip: no vectors for type %u in %s\n", types[k], vectors);
            return 1;
        }
        for (smart = 0; smart < 2u; smart++) {
            for (black = 0; black < 2u; black++) {
                HWEncoderParams params;
                T30HelixEncoder *encoder = NULL;
                unsigned jobs0, blacks = 0;

                rc_params(&params, smart ? HW_RC_MODE_VBR : HW_RC_MODE_CBR);
                params.gop_length = 8;
                params.max_qp = 51;
                params.rc_flags = HW_RC_FLAG_APP | (smart ? HW_RC_FLAG_SMART : 0u);
                params.hskip_type = types[k];
                params.hskip_m = 4;
                params.hskip_n = 1;
                params.hskip_flags = HW_HSKIP_SET | (black ? HW_HSKIP_BLACK : 0u);
                assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
                jobs0 = jobs;
                for (frame = 0; frame < 24u; frame++) {
                    IMPFrameInfo info;
                    HWStreamBuffer *out = NULL;
                    HsPic p;
                    int ok;

                    make_frame(mem, frame);
                    memset(&info, 0, sizeof(info));
                    info.width = WIDTH;
                    info.height = HEIGHT;
                    info.pixfmt = 0x3231564eu;
                    info.size = FRAME_BYTES;
                    info.virAddr = (uint32_t)(uintptr_t)mem;
                    info.phyAddr = phys_of(mem);
                    info.timeStamp = (int64_t)frame * 66666;
                    assert(OpenIMP_T30_HelixEncode(encoder, &info, &out) == 0);
                    hs_parse((const uint8_t *)(uintptr_t)out->virt_addr, out->length, &p);
                    if (smart)
                        ok = p.idr == (int)v[frame].idr && p.frame_num == v[frame].cnt &&
                             p.ltr == (int)v[frame].ltr && p.reorder == (int)v[frame].reo &&
                             p.mmco == (v[frame].mm == 2u);
                    else    /* i264e_validate_parameters: SMART only, else the plain GOP */
                        ok = p.idr == (frame % 8u == 0u) && p.frame_num == frame % 8u && !p.reorder && !p.mmco &&
                             !p.ltr;
                    if (smart && black && v[frame].ft == 3u && !v[frame].idr) {
                        ok = ok && p.bytes < 60u;       /* the all-skip slice */
                        blacks++;
                    }
                    if (!ok) {
                        fprintf(stderr, "hskip FAIL type %u smart %u black %u frame %u: idr %d/%u fn %u/%u ltr %d/%u "
                                "reorder %d/%u mmco %d/%u bytes %u\n", types[k], smart, black, frame, p.idr,
                                v[frame].idr, p.frame_num, v[frame].cnt, p.ltr, v[frame].ltr, p.reorder, v[frame].reo,
                                p.mmco, v[frame].mm, p.bytes);
                        return 1;
                    }
                    checked++;
                    free((void *)(uintptr_t)out->virt_addr);
                    free(out);
                }
                /* a black picture does not reach the VPU */
                if (jobs - jobs0 != 24u - blacks) {
                    fprintf(stderr, "hskip FAIL type %u: %u black pictures, %u VPU jobs for 24 pictures\n", types[k], blacks, jobs - jobs0);
                    return 1;
                }
                blacks_total += blacks;
                OpenIMP_T30_HelixDestroy(encoder);
            }
        }
    }
    black_off_test();
    printf("hskip: %u pictures as tests/hskip vectors (T23 = T21 1.0.33), %u black pictures\n", checked,
           blacks_total);
    return blacks_total ? same_scene_test() : 1;
}

int main(int argc, char **argv)
{
    if (argc != 4 && !(argc == 3 && strcmp(argv[1], "crop") == 0) &&
        !(argc == 2 && strcmp(argv[1], "rc") == 0) &&
        !(argc == 3 && strcmp(argv[1], "hskip") == 0))
        return 2;
    /* the encoder keeps addresses in 32-bit words, as on MIPS */
    mallopt(M_MMAP_MAX, 0);
    rmem = fake_rmem_map(RMEM_SIZE);
    if (strcmp(argv[1], "crop") == 0)
        return crop_test(argv[2]);
    if (strcmp(argv[1], "encode") == 0)
        return encode(argv[2], argv[3]);
    if (strcmp(argv[1], "verify") == 0)
        return verify(argv[2], argv[3]);
    if (strcmp(argv[1], "rc") == 0)
        return rc_test();
    if (strcmp(argv[1], "hskip") == 0)
        return hskip_test(argv[2]);
    return 2;
}
