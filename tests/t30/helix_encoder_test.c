/*
 * Host test for the native T30 Helix encoder wrapper.
 *
 * /dev/soc_vpu and the rmem allocator are replaced by fakes: RUN writes a
 * synthetic CABAC payload into the bitstream window, so the test checks
 * what the wrapper itself owns -- access-unit layout, emulation prevention
 * across the header/payload seam, IDR and frame_num bookkeeping, failure
 * handling and runtime parameter changes.  The encoder's ABI keeps
 * addresses in 32-bit fields, so the fakes hand out memory from one fixed
 * low window (fake_rmem_map) and the binary is linked without PIE.
 *
 * Not MAP_32BIT: with ASLR the kernel places MAP_32BIT mappings bottom-up
 * from about 1 GiB, and the brk heap of a non-PIE binary anywhere in the
 * first GiB above its data.  When a mapping landed directly above the heap
 * top, the next heap growth failed, glibc fell back to mmap above 4 GiB
 * and the truncated stream buffer address crashed the test (about 2 % of
 * runs).  The window sits at 1.5 GiB, above the heap's reach.
 */

#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "t30/t30_helix_encoder.h"
#include "t30/t30_start_qp.h"
#include "t30/t30_black_start.h"
#include "t30/t2x_enc_rate.h"
#include "t30/h264enc/common.h"
#if defined(PLATFORM_T20)
#include "rc_t20/rc_t20.h"
#include "rc_t10/rc_t10.h"
#include "t30/helix_bitstream.h"

int IMP_Encoder_SetPoolSize(int size);
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
#include "t21/t21_h264_descriptor.h"
#include "t30/helix_bitstream.h"
int IMP_Encoder_SetPoolSize(int size);
#endif

#define FAKE_FD 77
#define T30_CHANNEL_REQUEST 0xc0386300u
#define T30_CHANNEL_RELEASE 0xc0386301u
#define T30_CHANNEL_RUN     0xc0386302u

typedef struct {
    uint32_t clist;
    uint32_t vlist;
    uint32_t mdelay;
    uint32_t channel_id;
    int32_t vpu_id;
    uint32_t codecdir;
    uint32_t workphase;
    uint32_t status;
    uint32_t output_len;
    uint32_t dma_addr;
    int32_t thread_id;
    uint32_t cmpx;
    uint32_t n_flag;
    uint32_t ncu_addr;
} FakeChannel;

typedef struct {
    void *mapping;
    uint32_t size;
    char tag[32];
} FakeAllocation;

static FakeAllocation allocations[16];
#if defined(PLATFORM_T20)
static uint32_t run_40040, run_50040, run_50060, run_70064, run_5004c;   /* T20: the last command list's QP cap and ME words */
#endif
static uint32_t run_raw_c;          /* chroma input address of the last RUN */
static uint8_t payload[2u << 20];   /* #2297: T20 pictures above 1 MiB */
static uint32_t payload_length;
static int run_result;
static int run_sets_length = 1;
static uint32_t run_length_override;
static unsigned int runs;
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
static unsigned int reg_reads;
#endif
#if defined(PLATFORM_T30)
static uint32_t run_50060;   /* #400: ME window of the last command list */
#include "eprc/eprc.h"
static unsigned int reg_reads;
#endif
/* the frame mapping: T20 macroblock rate control, T30 black start */
static uint32_t frame_virt;
#if defined(PLATFORM_T30)
/* run_pcm (T30 black start, #702): RUN codes the input it is given as a
 * real CABAC I slice of I_PCM macroblocks (pcm_w x pcm_h16), so the stream
 * decodes and the decoded picture is the VPU input */
static int run_pcm;
static uint32_t pcm_w, pcm_h16;
static void pcm_slice(uint32_t luma, uint32_t chroma, uint32_t qp);
#endif
#if defined(PLATFORM_T20)
static unsigned int reg_reads;
/* the command list of the last RUN: 0x4006c, the QP table writes, 0x80034 */
static uint32_t run_qptab_ctrl, run_qptab_words, run_80034;
static uint32_t run_qptab[4096];

/* 0x800e4 (two moving-macroblock counts) after RUN number n: a moving
 * scene every third picture */
static uint32_t t20_moving(unsigned int n)
{
    return n % 3u == 0u ? 0x02000200u : 0x00400040u;
}
#endif
static uint64_t flushed_before_run;
static uint64_t flushed_after_run;
static int in_run_window;

/* ---- fake rmem: one fixed window below the heap, first fit ---- */

#define FAKE_RMEM_BASE 0x60000000u
#define FAKE_RMEM_SIZE (256u << 20)
#define FAKE_RMEM_PAGE 4096u

static uint8_t *fake_rmem;
static struct { uintptr_t start, end; } fake_rmem_live[32];

static void *fake_rmem_map(size_t size)
{
    uintptr_t start, end;
    unsigned int i;
    int moved;

    if (!fake_rmem) {
        uintptr_t base;

        /* the next free 256 MiB window below 4 GiB, normally the first */
        for (base = FAKE_RMEM_BASE; base + FAKE_RMEM_SIZE <= 0xffffffffu;
             base += FAKE_RMEM_SIZE) {
            fake_rmem = mmap((void *)base, FAKE_RMEM_SIZE, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE |
                             MAP_FIXED_NOREPLACE, -1, 0);
            if (fake_rmem == (uint8_t *)base)
                break;
            if (fake_rmem != MAP_FAILED) /* old kernel: a hint only */
                munmap(fake_rmem, FAKE_RMEM_SIZE);
            fake_rmem = NULL;
        }
        assert(fake_rmem);
    }
    size = (size + FAKE_RMEM_PAGE - 1u) & ~(size_t)(FAKE_RMEM_PAGE - 1u);
    start = (uintptr_t)fake_rmem;
    do {
        moved = 0;
        end = start + size;
        for (i = 0; i < 32u; i++) {
            if (fake_rmem_live[i].end && start < fake_rmem_live[i].end &&
                fake_rmem_live[i].start < end) {
                start = fake_rmem_live[i].end;
                moved = 1;
                break;
            }
        }
    } while (moved);
    assert(end <= (uintptr_t)fake_rmem + FAKE_RMEM_SIZE);
    for (i = 0; i < 32u && fake_rmem_live[i].end; i++)
        ;
    assert(i < 32u);
    fake_rmem_live[i].start = start;
    fake_rmem_live[i].end = end;
    assert(mprotect((void *)start, size, PROT_READ | PROT_WRITE) == 0);
    return (void *)start;
}

/* freed memory faults again, as after munmap, and comes back zeroed */
static void fake_rmem_unmap(void *mapping, size_t size)
{
    uintptr_t start = (uintptr_t)mapping;
    unsigned int i;

    size = (size + FAKE_RMEM_PAGE - 1u) & ~(size_t)(FAKE_RMEM_PAGE - 1u);
    for (i = 0; i < 32u; i++)
        if (fake_rmem_live[i].start == start && fake_rmem_live[i].end)
            break;
    assert(i < 32u && fake_rmem_live[i].end == start + size);
    assert(madvise(mapping, size, MADV_DONTNEED) == 0);
    assert(mprotect(mapping, size, PROT_NONE) == 0);
    fake_rmem_live[i].start = fake_rmem_live[i].end = 0;
}

/* ---- fakes for the rmem allocator ---- */

/* #1215: refuse a third live reconstruction picture (the HSkip structures
 * with three buffers) to test the fallback; counts the refusals */
static int fail_third_ref;
static unsigned int third_ref_refusals;
/* #1265: fresh buffers hold this byte instead of zeros (what rmem really
 * holds is whatever the last owner left there) */
static int poison_allocations;
/* #2297: refuse shared bitstream buffers above this size (0 = off) */
static uint32_t fail_bs_above;
#define POISON_BYTE 0xa5
/* cache operations that covered a whole reference picture, by direction */
static unsigned int ref_flushes[3];
/* #1265 / #1275: buffers only the VPU writes before anything reads them */
static int vpu_only_tag(const char *tag)
{
    static const char *const tags[] = {
        "t30-helix-ref", "t21-helix-ref", "t23-helix-ref", "t10-nvpu-ref",
        "t30-helix-emc", "t23-helix-emc", "t23-helix-bs",
    };
    unsigned int i;

    for (i = 0; i < sizeof(tags) / sizeof(tags[0]); i++)
        if (!strcmp(tag, tags[i]))
            return 1;
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    unsigned int i;
    void *mapping;

    if (fail_third_ref && (!strcmp(tag, "t30-helix-ref") || !strcmp(tag, "t10-nvpu-ref"))) {
        unsigned int refs = 0;

        for (i = 0; i < 16u; i++)
            if (allocations[i].mapping && !strcmp(allocations[i].tag, tag))
                refs++;
        if (refs >= 2u) {
            third_ref_refusals++;
            return -1;
        }
    }
    if (fail_bs_above && !strcmp(tag, "helix-bs") && (uint32_t)size > fail_bs_above)
        return -1;
    mapping = fake_rmem_map((size_t)size);
    for (i = 0; i < 16u; i++) {
        if (!allocations[i].mapping) {
            allocations[i].mapping = mapping;
            allocations[i].size = (uint32_t)size;
            snprintf(allocations[i].tag, sizeof(allocations[i].tag), "%s",
                     tag);
            break;
        }
    }
    assert(i < 16u);
    if (poison_allocations)
        memset(mapping, POISON_BYTE, (size_t)size);
    memset(info, 0, sizeof(*info));
    info->virt_addr = (uint32_t)(uintptr_t)mapping;
    info->phys_addr = (uint32_t)(uintptr_t)mapping;
    info->size = (uint32_t)size;
    return 0;
}

/* The encoder keeps its buffers for the channel's lifetime: they must come
 * from the top of rmem, clear of the FrameSource pools. */
static unsigned int top_allocations;

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size, const char *tag)
{
    top_allocations++;
    return DMA_AllocDescriptor(info, size, tag);
}

int DMA_FreePhys(uint32_t phys_addr)
{
    unsigned int i;

    for (i = 0; i < 16u; i++) {
        if ((uint32_t)(uintptr_t)allocations[i].mapping == phys_addr) {
            fake_rmem_unmap(allocations[i].mapping, allocations[i].size);
            memset(&allocations[i], 0, sizeof(allocations[i]));
            return 0;
        }
    }
    assert(!"freeing unknown DMA buffer");
    return -1;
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

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    unsigned int i;

    for (i = 0; i < 16u; i++)
        if (allocations[i].mapping == virt_addr &&
            allocations[i].size == size && dir >= 0 && dir <= 2 &&
            vpu_only_tag(allocations[i].tag))
            ref_flushes[dir]++;
    if (in_run_window)
        flushed_after_run += size;
    else
        flushed_before_run += size;
    return 0;
}

#if defined(PLATFORM_T21) || defined(PLATFORM_T30)
/* T21, T20/T10, T30: one bitstream buffer shared by every channel (stock
 * "vpuBs") */
#define BS_TAG "helix-bs"
#else
#define BS_TAG "t30-helix-bs"
#endif

static FakeAllocation *allocation(const char *tag)
{
    unsigned int i;

    for (i = 0; i < 16u; i++)
        if (allocations[i].mapping && !strcmp(allocations[i].tag, tag))
            return &allocations[i];
    return NULL;
}

/* ---- fakes for /dev/soc_vpu (linked with --wrap) ---- */

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/soc_vpu"))
        return FAKE_FD;
    return __real_open(path, flags, 0);
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    return fd == FAKE_FD ? 0 : __real_close(fd);
}

/* EFE ROI (0x40044..0x40068) and chroma QP offset (0x40120) words of the
 * last command list; list_chroma_seen: 0x40120 was programmed */
static uint32_t list_roi[10];
static uint32_t list_chroma;
static int list_chroma_seen;

#if defined(PLATFORM_T30)
/* the T30 macroblock rate-control words of the last command list (#217):
 * 0x40074, EPRC30_MbRcRegAddr[], the basic-unit targets 0x80800.. and the
 * basic-unit registers 0x80100..0x80158 */
static uint32_t t30_list_40074;
static uint32_t t30_list_mbrc[EPRC30_MBRC_REGS];
static unsigned int t30_list_bu_tgt, t30_list_bu_regs;
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* 0x40074 and 0x40078..0x40090 of the last command list */
static uint32_t list_mbrc[8];
static uint32_t list_ctrl[2];       /* 0x400c0, 0x400c4 */
#endif

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* #2438: the three motion statistics registers of picture n (counts, sum0,
 * sum1), and 0x5007c of the last P list */
static int motion_regs_on;
static uint32_t list_5007c;
static unsigned int motion_runs;
static uint32_t list_40000;

static uint32_t motion_reg(uint32_t reg, uint32_t n)
{
    return reg == 0x500f0u ? 0x00200010u + n :
           reg == 0x500e8u ? 0x700u * n : 0x900u * n;
}

static uint32_t motion_word(uint32_t n)
{
    return (0x900u * n / 0x20u) << 16 | (0x700u * n / (0x10u + n));
}
#endif

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    FakeChannel *channel;
    va_list ap;

    va_start(ap, request);
    channel = va_arg(ap, FakeChannel *);
    va_end(ap);
    assert(fd == FAKE_FD);
    if (request == T30_CHANNEL_REQUEST) {
        channel->clist = 1;
        channel->channel_id = 3;
        return 0;
    }
    if (request == T30_CHANNEL_RELEASE)
        return 0;
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    if (request == 0xc0386307u) {
        /* IOCTL_CHANNEL_WOR_VPU_REG: struct reg_info { paddr, value,
         * dir } read of a Helix statistics register (OEM T21 base) */
        uint32_t *reg = (uint32_t *)channel;

        assert(reg[0] >= 0x13200000u && reg[0] < 0x13300000u &&
               !(reg[0] & 3u) && reg[2] == 0u);
        reg[1] = reg[0] * 2654435761u >> 7;
        if (motion_regs_on && reg[0] >= 0x132500e8u && reg[0] <= 0x132500f0u)
            reg[1] = motion_reg(reg[0] & 0xfffffu, runs - motion_runs);
        reg_reads++;
        return 0;
    }
#endif
#if defined(PLATFORM_T20)
    if (request == 0xc0386307u) {
        /* register read of the T20 rate control: node word 0 the
         * address, word 1 the value */
        uint32_t *node = (uint32_t *)channel;

        assert(node[0] == 0x132800e4u || node[0] == 0x132800e8u ||
               node[0] == 0x132800ecu);
        node[1] = node[0] == 0x132800e4u ? t20_moving(runs) : 0x1000u;
        reg_reads++;
        return 0;
    }
#endif
#if defined(PLATFORM_T30)
    if (request == 0xc0386307u) {
        /* register read of the T30 eprc statistics: node word 0 the
         * address, word 1 the value */
        uint32_t *node = (uint32_t *)channel;

        assert(node[0] >= 0x13240000u && node[0] < 0x13290000u && !(node[0] & 3u));
        node[1] = (node[0] * 2654435761u) >> 9;
        reg_reads++;
        return 0;
    }
#endif
    assert(request == T30_CHANNEL_RUN);
    runs++;
#if defined(PLATFORM_T30)
    {
        const FakeAllocation *list = allocation("t30-helix-desc");
        const uint32_t *w = (const uint32_t *)list->mapping;
        size_t i, k;

        t30_list_40074 = 0;
        memset(t30_list_mbrc, 0xa5, sizeof(t30_list_mbrc));
        t30_list_bu_tgt = t30_list_bu_regs = 0;
        for (i = 0; i + 1u < list->size / 4u; i += 2u) {
            uint32_t reg = w[i + 1u] & 0xffffcu;

            if (reg == 0x50060u)
                run_50060 = w[i];
            if (reg == 0x40074u)
                t30_list_40074 = w[i];
            for (k = 0; k < EPRC30_MBRC_REGS; k++)
                if (reg == (EPRC30_MbRcRegAddr[k] & 0xffffcu))
                    t30_list_mbrc[k] = w[i];
            if (reg >= 0x80800u && reg < 0x80a00u)
                t30_list_bu_tgt++;
            if (reg == 0x80158u || (reg >= 0x80100u && reg <= 0x8010cu))
                t30_list_bu_regs++;
            if (w[i + 1u] & 0x40000000u)
                break;
        }
    }
#endif
#if defined(PLATFORM_T20)
    {
        const uint32_t *d =
            (const uint32_t *)allocation("t30-helix-desc")->mapping;
        uint32_t i;

        run_qptab_words = 0;
        for (i = 0; i + 1u < allocation("t30-helix-desc")->size / 4u; i += 2u) {
            uint32_t reg = d[i + 1] & 0x3fffffffu;

            if (reg == 0x4006cu)
                run_qptab_ctrl = d[i];
            else if (reg == 0x80034u)
                run_80034 = d[i];
            else if (reg == 0x40040u)
                run_40040 = d[i];
            else if (reg == 0x50040u)
                run_50040 = d[i];
            else if (reg == 0x50060u)
                run_50060 = d[i];
            else if (reg == 0x5004cu)
                run_5004c = d[i];
            else if (reg == 0x70064u)
                run_70064 = d[i];
            else if (reg >= 0xc5800u && reg < 0xc5800u + 4u * 4096u &&
                     run_qptab_words < 4096u)
                run_qptab[run_qptab_words++] = d[i];
            if (d[i + 1] & 0x40000000u)     /* terminal command */
                break;
        }
    }
#endif
    in_run_window = 1;
    {
        /* the chroma input address (0x40014) of the command list */
        const FakeAllocation *list = allocation("t30-helix-desc");
        const uint32_t *w = list ? (const uint32_t *)list->mapping : NULL;
        size_t i;

        run_raw_c = 0;
        memset(list_roi, 0xa5, sizeof(list_roi));
        list_chroma = 0;
        list_chroma_seen = 0;
        for (i = 0; w && i + 1u < list->size / 4u; i += 2u) {
            uint32_t reg = w[i + 1u] & 0xffffcu;

            if (reg == 0x40014u && !run_raw_c)
                run_raw_c = w[i];
            else if (reg >= 0x40044u && reg <= 0x40068u)
                list_roi[(reg - 0x40044u) / 4u] = w[i];
            else if (reg == 0x40120u) {
                list_chroma = w[i];
                list_chroma_seen = 1;
            }
            if (w[i + 1u] & 0x40000000u)
                break;          /* terminal command */
        }
    }
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    {
        /* the macroblock rate-control registers of the command list
         * (value, register pairs) */
        const FakeAllocation *list = allocation("t30-helix-desc");
        const uint32_t *w = list ? (const uint32_t *)list->mapping : NULL;
        size_t i;

        memset(list_mbrc, 0, sizeof(list_mbrc));
        for (i = 0; w && i + 1u < 4096u; i += 2u) {
            uint32_t reg = w[i + 1u] & 0xffffcu;

            if (reg == 0x40074u)
                list_mbrc[0] = w[i];
            else if (reg == 0x400c0u || reg == 0x400c4u)
                list_ctrl[(reg - 0x400c0u) / 4u] = w[i];
            else if (reg == 0x40000u)
                list_40000 = w[i];
            else if (reg == 0x5007cu)
                list_5007c = w[i];
            else if (reg >= 0x40078u && reg <= 0x40090u)
                list_mbrc[1u + (reg - 0x40078u) / 4u] = w[i];
        }
    }
#endif
    if (run_result) {
        errno = EIO;
        return -1;
    }
#if defined(PLATFORM_T30)
    if (run_pcm) {
        const FakeAllocation *list = allocation("t30-helix-desc");
        const uint32_t *w = (const uint32_t *)list->mapping;
        uint32_t raw_y = 0, i;

        for (i = 0; i + 1u < list->size / 4u; i += 2u) {
            if ((w[i + 1u] & 0xffffcu) == 0x40010u && !raw_y)
                raw_y = w[i];
            if (w[i + 1u] & 0x40000000u)
                break;
        }
        pcm_slice(raw_y, run_raw_c, (t30_list_40074 >> 8) & 0xffu);
    }
#endif
    memcpy((uint8_t *)allocation(BS_TAG)->mapping + 256u, payload,
           payload_length);
    if (run_sets_length)
        channel->output_len = run_length_override ? run_length_override
                                                  : payload_length;
    channel->status = 0x1;
    channel->cmpx = payload_length * 37u;
    return 0;
}

/* ---- bitstream inspection ---- */

typedef struct {
    int types[8];
    uint8_t rbsp[8][1u << 21];
    uint32_t rbsp_length[8];
    unsigned int count;
} AccessUnit;

static AccessUnit au;

static void split_access_unit(const uint8_t *data, uint32_t length)
{
    uint32_t offset = 0;

    au.count = 0;
    while (offset < length) {
        uint32_t end;
        uint32_t zeros = 0;
        uint32_t out = 0;
        uint32_t i;

        assert(offset + 5u <= length);
        assert(!memcmp(data + offset, "\0\0\0\1", 4));
        for (end = offset + 4u; end + 4u <= length; end++)
            if (!memcmp(data + end, "\0\0\0\1", 4))
                break;
        if (end + 4u > length)
            end = length;
        assert(au.count < 8u);
        au.types[au.count] = data[offset + 4u] & 0x1f;
        for (i = offset + 5u; i < end; i++) {
            if (zeros >= 2u && data[i] == 3u) {
                /* An escape byte is always followed by 0..3. */
                assert(i + 1u < end && data[i + 1u] <= 3u);
                zeros = 0;
                continue;
            }
            assert(!(zeros >= 2u && data[i] <= 2u));
            au.rbsp[au.count][out++] = data[i];
            zeros = data[i] ? 0u : zeros + 1u;
        }
        au.rbsp_length[au.count] = out;
        au.count++;
        offset = end;
    }
}

typedef struct {
    const uint8_t *data;
    uint32_t offset;
} Bits;

static uint32_t bits_read(Bits *bits, unsigned int count)
{
    uint32_t value = 0;

    while (count--) {
        value = (value << 1) |
                ((bits->data[bits->offset / 8u] >> (7u - bits->offset % 8u)) &
                 1u);
        bits->offset++;
    }
    return value;
}

static uint32_t bits_ue(Bits *bits)
{
    unsigned int zeros = 0;

    while (!bits_read(bits, 1))
        zeros++;
    return (1u << zeros) - 1u + bits_read(bits, zeros);
}

static int32_t bits_se(Bits *bits)
{
    uint32_t v = bits_ue(bits);

    return (v & 1u) ? (int32_t)((v + 1u) / 2u) : -(int32_t)(v / 2u);
}

typedef struct {
    int idr;
    uint32_t frame_num;
    uint32_t idr_pic_id;
    uint32_t level;
    uint32_t qp;                /* 26 (pic_init_qp) + slice_qp_delta */
    uint32_t slice_bytes;       /* slice header and payload (RBSP) */
    int reorder, mmco, ltr;     /* hs_parse: list modification, MMCO, long_term_reference_flag */
    uint32_t sps_refs, sps_gaps; /* IDR: max_num_ref_frames, gaps_in_frame_num_value_allowed_flag */
} PictureInfo;

/* 1: the pictures may carry the HSkip commands (reference list modification, MMCO, long-term flag) and a payload of
 * their own (BlackEnhance): parsed into PictureInfo instead of asserted away */
static int hs_parse;

/* Encode one picture and check its layout.  Returns 0 on success. */
/* #940: T10/T20 pictures are recycled blocks (descriptor + payload) */
static void test_release_stream(HWStreamBuffer *stream)
{
#if defined(PLATFORM_T20)
    if (OpenIMP_T30_HelixStreamRelease(stream))
        return;
#endif
    free((void *)(uintptr_t)stream->virt_addr);
    free(stream);
}

static int encode(T30HelixEncoder *encoder, PictureInfo *info)
{
    static IMPFrameInfo frame;
    HWStreamBuffer *stream = NULL;
    const uint8_t *slice;
    uint32_t slice_length;
    unsigned int slice_index;
    Bits bits;
    uint32_t slice_type;

    frame.phyAddr = 0x10000000u;
    frame.virAddr = frame_virt;     /* T20 macroblock RC, T30 black start */
    frame.timeStamp++;
    in_run_window = 0;
    if (OpenIMP_T30_HelixEncode(encoder, &frame, &stream) != 0) {
        assert(!stream);
        return -1;
    }
    assert(stream && stream->virt_addr && !stream->phys_addr);
    {
        /* HELIX_TEST_DUMP=file: append the access units (parameter sets
         * can be checked with ffmpeg -bsf:v trace_headers) */
        const char *dump = getenv("HELIX_TEST_DUMP");
        FILE *f = dump ? fopen(dump, "ab") : NULL;

        if (f) {
            (void)fwrite((const void *)(uintptr_t)stream->virt_addr, 1,
                         stream->length, f);
            fclose(f);
        }
    }
    split_access_unit((const uint8_t *)(uintptr_t)stream->virt_addr,
                      stream->length);
    info->idr = stream->frame_type == HW_FRAME_TYPE_I;
    info->reorder = info->mmco = info->ltr = 0;
    if (info->idr) {
        assert(au.count == 3u && au.types[0] == 7 && au.types[1] == 8 &&
               au.types[2] == 5);
        info->level = au.rbsp[0][2];
        {
            Bits sb;
            uint32_t profile = au.rbsp[0][0];

            sb.data = au.rbsp[0];
            sb.offset = 24;
            (void)bits_ue(&sb);                     /* seq_parameter_set_id */
            if (profile == 100u) {
                (void)bits_ue(&sb);                 /* chroma_format_idc */
                (void)bits_ue(&sb);
                (void)bits_ue(&sb);
                (void)bits_read(&sb, 1);
                assert(bits_read(&sb, 1) == 0u);    /* no scaling matrix */
            }
            (void)bits_ue(&sb);                     /* log2_max_frame_num_minus4 */
            assert(bits_ue(&sb) == 2u);             /* pic_order_cnt_type 2 */
            info->sps_refs = bits_ue(&sb);
            info->sps_gaps = bits_read(&sb, 1);
        }
    } else {
        assert(au.count == 1u && au.types[0] == 1);
    }
    slice_index = au.count - 1u;
    slice = au.rbsp[slice_index];
    slice_length = au.rbsp_length[slice_index];

    /* The VPU payload must follow the escaped header unchanged. */
    assert(hs_parse || slice_length > payload_length);
    assert(hs_parse || !memcmp(slice + slice_length - payload_length, payload,
                               payload_length));

    bits.data = slice;
    bits.offset = 0;
    assert(bits_ue(&bits) == 0u);                   /* first_mb_in_slice */
    slice_type = bits_ue(&bits);
#if defined(PLATFORM_T21)
    assert(slice_type == (info->idr ? 2u : 0u));
#else
    assert(slice_type == (info->idr ? 7u : 5u));
#endif
    assert(bits_ue(&bits) == 0u);                   /* pps id */
    info->frame_num = bits_read(&bits, 10);
    info->idr_pic_id = info->idr ? bits_ue(&bits) : 0u;
    if (!info->idr) {
        if (bits_read(&bits, 1))                    /* num_ref_idx override */
            (void)bits_ue(&bits);
        info->reorder = (int)bits_read(&bits, 1);   /* list reordering */
        if (info->reorder) {
            uint32_t idc;

            assert(hs_parse);
            while ((idc = bits_ue(&bits)) != 3u) {
                assert(idc == 2u);                  /* long_term_pic_num */
                assert(bits_ue(&bits) == 0u);
            }
        }
        info->mmco = (int)bits_read(&bits, 1);      /* MMCO */
        if (info->mmco) {
            uint32_t op;

            assert(hs_parse);
            while ((op = bits_ue(&bits)) != 0u) {
                assert(op == 1u || op == 6u);
                (void)bits_ue(&bits);               /* difference_of_pic_nums / long_term_frame_idx */
            }
        }
        (void)bits_ue(&bits);                       /* cabac_init_idc */
    } else {
        (void)bits_read(&bits, 1);                  /* no_output_of_prior_pics */
        info->ltr = (int)bits_read(&bits, 1);       /* long_term_reference_flag */
    }
    info->qp = (uint32_t)(26 + bits_se(&bits));
    info->slice_bytes = slice_length;
    assert(hs_parse || bits.offset <= (slice_length - payload_length) * 8u);
    assert(stream->timestamp == (uint64_t)frame.timeStamp);

    test_release_stream(stream);
    return 0;
}

static void fill_payload(uint32_t length, unsigned int zero_percent)
{
    static uint32_t state = 7u;
    uint32_t i;

    for (i = 0; i < length; i++) {
        state = state * 1103515245u + 12345u;
        payload[i] = (state >> 8) % 100u < zero_percent
            ? 0u : (uint8_t)(1u + (state >> 16) % 4u);
    }
    /* RBSP payloads end with a stop bit. */
    payload[length - 1u] = 0x80;
    payload_length = length;
}

/* a short GOP (CreateChn rounds up to a multiple of the rate, #367) keeps its
 * length on a rate dividing it; only T30 has the rounding in this branch */
#if defined(PLATFORM_T30)
#define T30_FPS(n) (n)
#else
#define T30_FPS(n) 25
#endif

static T30HelixEncoder *create(uint32_t width, uint32_t height,
                               uint32_t fps, uint32_t gop)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;

    memset(&params, 0, sizeof(params));
    params.width = width;
    params.height = height;
    /* CreateChn rounds the GOP up to a multiple of the rate (#367): a short
     * GOP of these tests keeps its length on the largest rate dividing it */
#if defined(PLATFORM_T30)
    while (gop < fps && fps > 1u && gop % fps)
        fps--;
#endif
    params.fps_num = fps;
    params.fps_den = 1;
    params.gop_length = gop;
    params.rc_mode = HW_RC_MODE_CBR;
    params.bitrate = 2000000;
    params.qp = 30;
    params.min_qp = 20;
    params.max_qp = 45;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    return encoder;
}

/* IMP_Encoder_SetChnColor2Grey (HWEncoderParams.color2grey): from the next
 * IDR on the VPU reads a grey (127) chroma plane instead of the frame's;
 * off frees it again at the following IDR */
static void test_color2grey(void)
{
    const uint32_t chroma = 0x10000000u + 640u * 368u;
    T30HelixEncoder *encoder = create(640, 360, 25, 4);
    HWEncoderParams p;
    PictureInfo info;
    FakeAllocation *grey;
    unsigned int i;
    uint32_t k;

    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 360;
    p.fps_num = T30_FPS(4);
    p.fps_den = 1;
    p.gop_length = 4;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(run_raw_c == chroma);
    p.color2grey = 1;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 1; i < 4u; i++) {          /* the rest of the GOP keeps colour */
        assert(encode(encoder, &info) == 0 && !info.idr);
        assert(run_raw_c == chroma && !allocation("t30-helix-grey"));
    }
    assert(encode(encoder, &info) == 0 && info.idr);
    grey = allocation("t30-helix-grey");
    assert(grey && grey->size == 640u * 368u / 2u);
    for (k = 0; k < grey->size; k++)
        assert(((const uint8_t *)grey->mapping)[k] == 127u);
    assert(run_raw_c == (uint32_t)(uintptr_t)grey->mapping);
    p.color2grey = 0;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    assert(encode(encoder, &info) == 0 && !info.idr);
    assert(run_raw_c == (uint32_t)(uintptr_t)grey->mapping);
    for (i = 2; i < 4u; i++)
        assert(encode(encoder, &info) == 0 && !info.idr);
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(run_raw_c == chroma && !allocation("t30-helix-grey"));
    /* on again, then destroyed while on: nothing leaks (main checks) */
    p.color2grey = 1;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 1; i < 5u; i++)
        assert(encode(encoder, &info) == 0);
    assert(info.idr && allocation("t30-helix-grey"));
    OpenIMP_T30_HelixDestroy(encoder);
    assert(!allocation("t30-helix-grey"));
}

#if defined(PLATFORM_T20)
/* IMP_Encoder_SetSuperFrameCfg on T20: the OEM controller codes a picture
 * again (raised QP, up to three times) when it is above the threshold;
 * NONE never does */
static void test_t20_superframe(void)
{
    T30HelixEncoder *encoder;
    HWEncoderParams p;
    PictureInfo info;
    unsigned int i, before;

    unsetenv("OPENIMP_T20_RC");
    setenv("OPENIMP_T20_MBRC", "0", 1);     /* these checks compare against a controller without the macroblock table */
    encoder = create(640, 360, 25, 10);
    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 360;
    p.fps_num = T30_FPS(10);
    p.fps_den = 1;
    p.gop_length = 10;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    fill_payload(20000u, 30);           /* 160 kbit per picture */
    for (i = 0; i < 3u; i++) {          /* OEM thresholds: no second pass */
        before = runs;
        assert(encode(encoder, &info) == 0);
        assert(runs == before + 1u);
    }
    p.super_mode = HW_SUPERFRM_REENCODE;
    p.super_i_bits = 50000u;
    p.super_p_bits = 50000u;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    before = runs;
    assert(encode(encoder, &info) == 0);
    assert(runs > before + 1u && runs <= before + 4u);
    p.super_mode = HW_SUPERFRM_NONE;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 0; i < 3u; i++) {
        before = runs;
        assert(encode(encoder, &info) == 0);
        assert(runs == before + 1u);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    fill_payload(5000u, 30);
}
#else
/* IMP_Encoder_SetSuperFrameCfg on T21 / T23 / T30 (#2719): the limits reach the eprc controller with the next IDR
 * picture (i264e_super_rc_set only marks them), a larger picture is coded again; NONE never does.  T23 with the
 * shared reference ring judges IDR pictures only. */
static void test_eprc_superframe(void)
{
    T30HelixEncoder *encoder;
    HWEncoderParams p;
    PictureInfo info;
    unsigned int i, before;
#if defined(PLATFORM_T21)
    unsigned int idrs = 0;
#endif

    unsetenv("OPENIMP_T30_EPRC");
    unsetenv("OPENIMP_T21_EPRC");
    encoder = create(640, 368, 25, 4);
    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 368;
    p.fps_num = T30_FPS(25);
    p.fps_den = 1;
    p.gop_length = 4;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    fill_payload(20000u, 30);           /* 160 kbit per picture */
    info.idr = 1;
    for (i = 0; i < 30u || info.idr; i++) {             /* the OEM limits: one pass; stop behind an IDR picture */
        before = runs;
        assert(encode(encoder, &info) == 0);
        assert(runs == before + 1u);
    }
    p.super_mode = HW_SUPERFRM_REENCODE;
    p.super_i_bits = 50000u;
    p.super_p_bits = 50000u;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 0; ; i++) {                /* the rest of the GOP: the old limits, then the IDR picture with the new */
        before = runs;
        assert(encode(encoder, &info) == 0);
#if defined(PLATFORM_T21)
        /* T21 1.0.33 0x9d42c: the first picture of a controller has the fixed limit 0x15e000 */
        if (info.idr && idrs++ == 1u)
#else
        if (info.idr)
#endif
            break;
        assert(i < 60u && runs == before + 1u);
    }
    assert(runs > before + 1u && runs <= before + 13u);       /* at most fps / 2 times */
    p.super_mode = HW_SUPERFRM_NONE;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 0; i < 9u; i++) {
        before = runs;
        assert(encode(encoder, &info) == 0);
        assert(runs == before + 1u);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    fill_payload(5000u, 30);
}
#endif

static void test_unaligned_width_rejected(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;

    memset(&params, 0, sizeof(params));
    params.width = 1918;
    params.height = 1080;
    params.fps_num = 25;
    params.fps_den = 1;
    params.gop_length = 25;
    params.bitrate = 2000000;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) != 0);
    assert(!encoder);
}

static void test_gop_and_failures(void)
{
    T30HelixEncoder *encoder = create(1920, 1080, 25, 4);
    PictureInfo info;
    unsigned int i;

    fill_payload(5000, 30);
    for (i = 0; i < 9u; i++) {
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (i % 4u == 0u));
        assert(info.frame_num == i % 4u);
        if (info.idr) {
            assert(info.idr_pic_id == (i / 4u) % 2u);
            assert(info.level == 40u);
        }
    }

    /* Picture 9 would be P frame_num 1.  A requested IDR survives a failed
     * RUN; idr_pic_id advances once, for the IDR actually emitted. */
    OpenIMP_T30_HelixRequestIDR(encoder);
    run_result = -1;
    assert(encode(encoder, &info) != 0);
    run_result = 0;
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.frame_num == 0u && info.idr_pic_id == 1u);

    /* A failed P picture does not advance frame_num. */
    run_result = -1;
    assert(encode(encoder, &info) != 0);
    run_result = 0;
    assert(encode(encoder, &info) == 0);
    assert(!info.idr && info.frame_num == 1u);

    /* A RUN that returns without a length is a failure, not a replay of
     * the previous picture's size. */
    run_sets_length = 0;
    assert(encode(encoder, &info) != 0);
    run_sets_length = 1;
    assert(encode(encoder, &info) == 0);
    assert(!info.idr && info.frame_num == 2u);

    /* A length beyond the bitstream window (a confused or timed-out VPU)
     * is a failure: nothing is read past the window. */
    run_length_override = allocation(BS_TAG)->size;
    assert(encode(encoder, &info) != 0);
    run_length_override = 0xfffffff0u;
    assert(encode(encoder, &info) != 0);
    run_length_override = 0;
    assert(encode(encoder, &info) == 0);
    assert(!info.idr && info.frame_num == 3u);

    /* Per picture, only the command list is cleaned before RUN and only
     * the bytes the VPU reported are invalidated after it. */
    flushed_before_run = 0;
    flushed_after_run = 0;
    assert(encode(encoder, &info) == 0);
    assert(flushed_before_run > 0u && flushed_before_run <= 2060u * 8u);
    assert(flushed_after_run == payload_length);

    /* Worst-case escaping: an all-zero payload ending in the stop byte. */
    fill_payload(200000, 100);
    assert(encode(encoder, &info) == 0);
    fill_payload(5000, 30);
    OpenIMP_T30_HelixDestroy(encoder);
}

static void test_runtime_parameters(void)
{
    T30HelixEncoder *encoder = create(1920, 1080, 25, 25);
    HWEncoderParams params;
    PictureInfo info;
    unsigned int i;

    for (i = 0; i < 3u; i++)
        assert(encode(encoder, &info) == 0);

    /* Shorter GOP takes effect without an extra IDR. */
    memset(&params, 0, sizeof(params));
    params.width = 1920;
    params.height = 1080;
    params.fps_num = 25;
    params.fps_den = 1;
    params.gop_length = 4;
    params.rc_mode = HW_RC_MODE_CBR;
    params.bitrate = 2000000;
    params.qp = 30;
    params.min_qp = 20;
    params.max_qp = 45;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
#if defined(PLATFORM_T30)
    /* T30 1.0.5 (#367): GOP 4 is rounded up to a multiple of the rate (25);
     * the glue's +0xe0 flag makes the next picture an IDR, where the new
     * GOP applies (codec-t40.c calls UpdateParams per picture) */
    for (i = 3u; i < 36u; i++) {
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (i == 3u || i == 28u));
        if (info.idr)
            assert(info.level == 40u);
        assert(OpenIMP_T30_HelixGop(encoder) == 25u);
    }
    /* 60 fps: GOP 25 = 1 s -> 60 pictures; the rate change forces an IDR
     * with the level 4.2 SPS, from then on IDR every 60 pictures */
    params.fps_num = 60;
    for (i = 36u; i < 121u; i++) {
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (i == 36u || i == 96u));
        if (info.idr)
            assert(info.level == 42u);
        assert(OpenIMP_T30_HelixGop(encoder) == 60u);
    }
#else
    assert(encode(encoder, &info) == 0);
    assert(!info.idr && info.frame_num == 3u);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.level == 40u);

    /* 1080p60 needs level 4.2: new SPS, so the next picture is an IDR. */
    assert(encode(encoder, &info) == 0 && !info.idr);
    params.fps_num = 60;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.level == 42u);
#endif

    /* Unchanged parameters and zero fields are no-ops. */
    assert(encode(encoder, &info) == 0 && !info.idr);
    params.qp = 0;
    params.min_qp = 0;
    params.max_qp = 0;
    params.gop_length = 0;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    assert(encode(encoder, &info) == 0 && !info.idr);

    /* Bitrate-only and fixed-QP changes keep the stream running. */
    params.bitrate = 1000000;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    assert(encode(encoder, &info) == 0 && !info.idr);
    params.rc_mode = HW_RC_MODE_FIXQP;
    params.qp = 33;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    assert(encode(encoder, &info) == 0);
    OpenIMP_T30_HelixDestroy(encoder);
}

#if defined(PLATFORM_T30)
/* IMP_Encoder_SetChnHSkip, T30 (#24, docs/T30_HSKIP.md): the T30 1.0.5 i264e is the T10/T20 one, but its
 * i264e_validate_parameters keeps the skip words in SMART rate control only and sets m, n by the skip type (T30X b63:
 * the vendor CBR streams are plain IPPP for every skip type).  SMART: the pictures follow
 * tests/hskip/hskip_vectors_t30smart.txt (tools/hskip_oracle.py --smart30 on the T30 library: IDR, frame_num, long-term
 * flag, list modification, MMCO), with and without the T30 eprc controller; BlackEnhance writes the ENHANCE pictures
 * in software (no VPU run, QP 0).  FIXQP / CBR: the plain GOP, whatever the skip attributes. */
typedef struct {
    unsigned int cnt, idr, ft, ltr, reo, mm;
} T30HsVec;

static int t30_hs_vectors(unsigned int gop, unsigned int type, unsigned int m, unsigned int n, unsigned int same,
                          T30HsVec *v, unsigned int count)
{
    FILE *f = fopen("../hskip/hskip_vectors_t30smart.txt", "r");
    char line[256];
    unsigned int g, t, mm, nn, s, i = 0;
    int ref, rec, idc;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == 'S' && sscanf(line, "S %u %u %u %u %u", &g, &t, &mm, &nn, &s) == 5 &&
            g == gop && t == type && mm == m && nn == n && s == same) {
            for (i = 0; i < count && fgets(line, sizeof(line), f); i++)
                if (sscanf(line, "%u %u %u %d %d %u %u %d %u", &v[i].cnt, &v[i].idr, &v[i].ft, &ref, &rec,
                           &v[i].ltr, &v[i].reo, &idc, &v[i].mm) != 9)
                    break;
            fclose(f);
            return i == count ? 0 : -1;
        }
    }
    fclose(f);
    return -1;
}

/* mode: 0 FIXQP, 1 CBR, 2 SMART */
static void t30_hs_params(HWEncoderParams *params, unsigned int gop, int mode)
{
    memset(params, 0, sizeof(*params));
    params->width = 640;
    params->height = 360;
    params->fps_num = gop < 15u ? gop : 15u;     /* CreateChn rounds the GOP up to a multiple of the rate (#367) */
    params->fps_den = 1;
    params->gop_length = gop;
    params->rc_mode = mode == 2 ? HW_RC_MODE_VBR : mode ? HW_RC_MODE_CBR : HW_RC_MODE_FIXQP;
    params->bitrate = 500000;
    params->qp = 30;
    params->min_qp = 20;
    params->max_qp = 51;
    params->rc_flags = HW_RC_FLAG_APP | (mode == 2 ? HW_RC_FLAG_SMART : 0u);
}

/* T30 i264e_validate_parameters in SMART: m, n by the skip type */
static void t30_hs_mn(unsigned int gop, unsigned int type, unsigned int *m, unsigned int *n)
{
    switch (type) {
    case 1: *m = 1; *n = 1; break;
    case 2: *m = 1; *n = 2; break;
    case 3: case 4: *m = 1; *n = gop - 1u; break;
    default: *m = gop - 1u; *n = 1; break;
    }
}

/* #1215: a three-buffer structure whose third reconstruction picture does not fit in rmem: the plain GOP runs
 * (every picture coded, no long-term structure) and the allocation is tried once, not at every IDR; a new
 * SetChnHSkip value tries again */
static void test_t30_hskip_nomem(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int frame;

    unsetenv("OPENIMP_T30_EPRC");
    t30_hs_params(&params, 8u, 2);
    params.hskip_type = 5;
    params.hskip_m = 7;
    params.hskip_n = 1;
    params.hskip_flags = HW_HSKIP_SET;
    fail_third_ref = 1;
    third_ref_refusals = 0;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (frame = 0; frame < 40u; frame++) {
        fill_payload(400u + frame, 20u);
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (frame % 8u == 0u) && info.frame_num == frame % 8u);
        assert(!info.reorder && !info.mmco && !info.ltr && info.slice_bytes > 200u);
    }
    assert(third_ref_refusals == 1u);
    /* another three-buffer type: one new attempt at the next IDR */
    params.hskip_type = 6;
    params.hskip_m = 4;
    params.hskip_n = 2;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    for (frame = 40; frame < 64u; frame++) {
        fill_payload(400u + frame, 20u);
        assert(encode(encoder, &info) == 0);
        assert(!info.reorder && !info.mmco && !info.ltr);
    }
    assert(third_ref_refusals == 2u);
    OpenIMP_T30_HelixDestroy(encoder);
    fail_third_ref = 0;
    printf("T30 HSkip without rmem for the third picture: plain GOP, %u allocation attempts\n",
           third_ref_refusals);
}

/* E2-02 / E2-15: the SPS of T10/T20/T30 as the OEM i264e_sps_init (T30 1.0.5 .so 0x437fc-0x43824,
 * 0x4386c; T20 3.12.0 0x2b914, 0x2b95c): max_num_ref_frames = 2 when the channel's maxHSkipType is N4X
 * or above, else 1 (i264e_validate_parameters .so 0x49380-0x493c8), the same after every SPS rebuild
 * (i264e_idr_reconfig); gaps_in_frame_num_value_allowed_flag = 1 in every SPS. */
static unsigned int sps_idr_after(T30HelixEncoder *encoder, PictureInfo *info, unsigned int limit)
{
    unsigned int i;

    for (i = 0; i < limit; i++) {
        fill_payload(300u + i, 20u);
        assert(encode(encoder, info) == 0);
        if (info->idr)
            return 1u;
    }
    return 0u;
}

static void test_t30_sps_num_ref(void)
{
    /* max -1 = not given (the current type counts); type: the running skip type (SMART: N1X without an
     * IDR period runs no structure).  Vendor values except N2X: a running N2X structure keeps a long-term
     * and a short-term reference, so it gets 2 (beyond vendor, OPENIMP_BEYOND_VENDOR.md; the OEM writes 1) */
    static const struct { int max; unsigned int type; uint32_t refs; } c[] = {
        { -1, 0, 1 }, { -1, 1, 2 }, { -1, 2, 2 }, { -1, 5, 2 },
        { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 2 }, { 2, 0, 2 }, { 2, 1, 2 }, { 2, 2, 2 }, { 6, 0, 2 },
    };
    int hs_parse0 = hs_parse;
    unsigned int k;

    hs_parse = 1;
    setenv("OPENIMP_T30_EPRC", "0", 1);
    for (k = 0; k < sizeof(c) / sizeof(c[0]); k++) {
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        unsigned int m, n, change;

        t30_hs_params(&params, 8u, 2);
        t30_hs_mn(8u, c[k].type, &m, &n);
        params.hskip_type = c[k].type;
        params.hskip_m = m;
        params.hskip_n = n;
        params.hskip_flags = HW_HSKIP_SET;
        if (c[k].max >= 0)
            params.hskip_flags |= (uint32_t)(c[k].max + 1) << HW_HSKIP_MAX_SHIFT;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        assert(sps_idr_after(encoder, &info, 1u));
        if (info.sps_refs != c[k].refs || info.sps_gaps != 1u)
            fprintf(stderr, "sps case %u (max %d type %u): refs %u gaps %u\n", k, c[k].max, c[k].type,
                    info.sps_refs, info.sps_gaps);
        assert(info.sps_refs == c[k].refs);
        assert(info.sps_gaps == 1u);
        /* SPS rebuilds: frame rate (level), then back; the count must not change */
        for (change = 0; change < 2u; change++) {
            params.fps_num = change ? 8u : 7u;
            assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
            assert(sps_idr_after(encoder, &info, 40u));
            assert(info.sps_refs == c[k].refs);
            assert(info.sps_gaps == 1u);
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    {
        /* GOP length 1: the SPS keeps 1 (the OEM writes 0, #2254), so a longer GOP set at run time has
         * its reference from the first P picture on */
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;

        t30_hs_params(&params, 1u, 0);
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        assert(sps_idr_after(encoder, &info, 1u) && info.sps_refs == 1u);
        assert(sps_idr_after(encoder, &info, 1u) && info.sps_refs == 1u);
        OpenIMP_T30_HelixDestroy(encoder);
    }
    hs_parse = hs_parse0;
    printf("t30 SPS num_ref_frames / gaps flag vs maxHSkipType: %u cases OK\n", k);
}

/* E2-31 (#2379): a structure change whose SPS rebuild fails is all or nothing.  The failed IDR keeps the SPS of the
 * running structure (header bytes included), the next IDR tries again and its SPS carries the new count.  The old
 * code left max_num_ref_frames = 2 in the SPS struct with no header bytes: the next IDR had no SPS / PPS, and the
 * structure then started without a rebuild. */
extern int openimp_helix_test_fail_headers;

static void test_t30_hs_sps_atomic(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int m, n, idrs = 0, frame;
    int hs_parse0 = hs_parse;
    uint32_t refs[2] = { 0, 0 };

    hs_parse = 1;
    setenv("OPENIMP_T30_EPRC", "0", 1);
    t30_hs_params(&params, 8u, 2);
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    assert(sps_idr_after(encoder, &info, 1u));
    assert(info.sps_refs == 1u);
    t30_hs_mn(8u, 1u, &m, &n);
    params.hskip_type = 1;
    params.hskip_m = m;
    params.hskip_n = n;
    params.hskip_flags = HW_HSKIP_SET;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
    openimp_helix_test_fail_headers = 1;
    for (frame = 0; frame < 40u && idrs < 2u; frame++) {
        fill_payload(500u + frame, 20u);
        assert(encode(encoder, &info) == 0);    /* asserts SPS + PPS + slice in every IDR */
        if (info.idr)
            refs[idrs++] = info.sps_refs;
    }
    if (idrs != 2u || openimp_helix_test_fail_headers != 0 || refs[0] != 1u || refs[1] != 2u)
        fprintf(stderr, "hs sps atomic: %u IDRs, hook %d, refs %u then %u (want 1 then 2)\n", idrs,
                openimp_helix_test_fail_headers, refs[0], refs[1]);
    assert(idrs == 2u && openimp_helix_test_fail_headers == 0);
    assert(refs[0] == 1u && refs[1] == 2u);
    OpenIMP_T30_HelixDestroy(encoder);
    openimp_helix_test_fail_headers = 0;
    hs_parse = hs_parse0;
    printf("t30 HSkip SPS switch after a failed header build: old SPS kept, new SPS at the next IDR\n");
}

static void test_t30_hskip(void)
{
    static const unsigned int mns[4][3] = { { 7, 1, 0 }, { 7, 1, 3 }, { 4, 2, 0 }, { 3, 3, 5 } };
    unsigned int type, k, black, eprc, frame, scenarios = 0, mode;

    hs_parse = 1;
    for (eprc = 0; eprc < 2u; eprc++) {
        setenv("OPENIMP_T30_EPRC", eprc ? "1" : "0", 1);
        for (type = 0; type <= 6u; type++) {
            for (k = 0; k < 4u; k++) {
                for (black = 0; black < 2u; black++) {
                    HWEncoderParams params;
                    T30HelixEncoder *encoder = NULL;
                    PictureInfo info;
                    T30HsVec v[48];
                    unsigned int runs0, blacks = 0, m, n, same;

                    /* SMART: the application's m and n do not count, maxSameSceneCnt for N1X and H1M only */
                    t30_hs_mn(8u, type, &m, &n);
                    same = (type == 0u || type >= 5u) ? mns[k][2] : 0u;
                    if (same != 0u && same != 3u)
                        same = 3u;
                    assert(t30_hs_vectors(8u, type, m, n, same, v, 48u) == 0);
                    t30_hs_params(&params, 8u, 2);
                    params.hskip_type = type;
                    params.hskip_m = mns[k][0];
                    params.hskip_n = mns[k][1];
                    params.same_scene_gops = same;
                    params.hskip_flags = HW_HSKIP_SET | (black ? HW_HSKIP_BLACK : 0u);
                    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
                    runs0 = runs;
                    for (frame = 0; frame < 48u; frame++) {
                        fill_payload(200u + frame, 20u);
                        assert(encode(encoder, &info) == 0);
                        if (info.idr != (int)v[frame].idr || info.frame_num != (v[frame].cnt & 1023u))
                            fprintf(stderr, "eprc %u type %u k %u black %u frame %u: idr %d/%u fn %u/%u\n", eprc, type,
                                    k, black, frame, info.idr, v[frame].idr, info.frame_num, v[frame].cnt);
                        assert(info.idr == (int)v[frame].idr);
                        assert(info.frame_num == (v[frame].cnt & 1023u));
                        assert(info.ltr == (int)v[frame].ltr);
                        assert(info.reorder == (int)v[frame].reo);
                        assert(info.mmco == (v[frame].mm == 2u));
                        if (black && v[frame].ft == 3u && !v[frame].idr) {
                            assert(info.qp == 0u && info.slice_bytes < 60u);    /* the all-skip slice */
                            blacks++;
                        } else {
                            assert(info.slice_bytes > 200u);
                        }
                    }
                    assert(runs - runs0 == 48u - blacks);   /* a black picture does not reach the VPU */
                    assert(!black || type == 0u || type >= 5u || blacks > 0u);
                    OpenIMP_T30_HelixDestroy(encoder);
                    scenarios++;
                }
            }
        }
        for (mode = 0; mode < 2u; mode++) {
            /* FIXQP, CBR: i264e_validate_parameters clears the six words: the plain GOP (b63 vendor CBR: IPPP) */
            for (type = 0; type <= 6u; type++) {
                HWEncoderParams params;
                T30HelixEncoder *encoder = NULL;
                PictureInfo info;
                unsigned int runs0;

                t30_hs_params(&params, 8u, (int)mode);
                params.hskip_type = type;
                params.hskip_m = 4;
                params.hskip_n = 2;
                params.same_scene_gops = (type == 0u || type >= 5u) ? 3u : 0u;
                params.hskip_flags = HW_HSKIP_SET | HW_HSKIP_BLACK | HW_HSKIP_SCENECUT;
                assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
                runs0 = runs;
                for (frame = 0; frame < 24u; frame++) {
                    fill_payload(200u + frame, 20u);
                    assert(encode(encoder, &info) == 0);
                    assert(info.idr == (frame % 8u == 0u) && info.frame_num == frame % 8u);
                    assert(!info.ltr && !info.reorder && !info.mmco && info.slice_bytes > 200u);
                }
                assert(runs - runs0 == 24u);
                OpenIMP_T30_HelixDestroy(encoder);
                scenarios++;
            }
        }
    }
    {
        /* IMP_Encoder_SetChnHSkip at run time: i264e_reconfig_hskip_set waits for the next IDR (frame 16) */
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        T30HsVec v[32];

        unsetenv("OPENIMP_T30_EPRC");
        assert(t30_hs_vectors(8u, 5u, 7u, 1u, 0u, v, 32u) == 0);
        t30_hs_params(&params, 8u, 2);
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (frame = 0; frame < 40u; frame++) {
            fill_payload(300u + frame, 20u);
            assert(encode(encoder, &info) == 0);
            if (frame == 11u) {
                params.hskip_type = 5;
                params.hskip_m = 7;
                params.hskip_n = 1;
                params.hskip_flags = HW_HSKIP_SET;
                assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
            }
            if (frame >= 16u) {
                assert(info.idr == (int)v[frame - 16u].idr && info.frame_num == v[frame - 16u].cnt &&
                       info.reorder == (int)v[frame - 16u].reo && info.mmco == (v[frame - 16u].mm == 2u) &&
                       info.ltr == (int)v[frame - 16u].ltr);
            } else {
                assert(info.idr == (frame % 8u == 0u));
                assert(!info.reorder && !info.mmco && !info.ltr);
            }
        }
        /* SetChnHSkipBlackEnhance at run time: from the next picture, no new IDR */
        params.hskip_flags = HW_HSKIP_SET | HW_HSKIP_BLACK;
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        {
            unsigned int blacks = 0, idrs = 0;

            for (frame = 40; frame < 48u; frame++) {
                fill_payload(300u + frame, 20u);
                assert(encode(encoder, &info) == 0);
                if (v[frame - 16u].ft == 3u && !v[frame - 16u].idr) {
                    assert(info.qp == 0u && info.slice_bytes < 60u);
                    blacks++;
                }
                idrs += (unsigned int)info.idr;
                assert(info.frame_num == v[frame - 16u].cnt);
            }
            assert(blacks > 0u && idrs == 1u);      /* frame 40: the GOP's own IDR */
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    for (eprc = 0; eprc < 2u; eprc++) {
        /* bEnableScenecut (i264e_decide_reset_slice_to_idr), SMART: H1M_TRUE (m 14 n 1 by i264e_validate_parameters),
         * GOP 15, maxSameSceneCnt 3 (an LBASE picture opens every GOP of the 45-picture IDR period), 15 fps; the base
         * picture at the whole second (frame 15) is larger than the IDR picture: it is coded again as an IDR picture,
         * the structure starts again there (next IDR one IDR period later, frame 60) */
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        unsigned int runs0;

        setenv("OPENIMP_T30_EPRC", eprc ? "1" : "0", 1);
        t30_hs_params(&params, 15u, 2);
        params.hskip_type = 6;
        params.hskip_m = 4;
        params.hskip_n = 2;
        params.same_scene_gops = 3;
        params.hskip_flags = HW_HSKIP_SET | HW_HSKIP_SCENECUT;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        runs0 = runs;
        for (frame = 0; frame < 65u; frame++) {
            fill_payload(frame == 15u ? 3000u : 300u, 20u);
            assert(encode(encoder, &info) == 0);
            if (info.idr != (frame == 0u || frame == 15u || frame == 60u))
                fprintf(stderr, "scenecut eprc %u frame %u idr %d fn %u\n", eprc, frame, info.idr, info.frame_num);
            assert(info.idr == (frame == 0u || frame == 15u || frame == 60u));
            assert(info.frame_num == (frame < 15u ? frame : frame < 60u ? frame - 15u : frame - 60u));
            assert(!info.idr || info.ltr);
        }
        assert(runs - runs0 == 66u);                /* frame 15 ran twice */
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T30_EPRC");
    setenv("OPENIMP_T30_EPRC", "0", 1);
    hs_parse = 0;
    printf("T30 HSkip: %u scenarios equal to the vendor vectors\n", scenarios);
}
#endif

#if defined(PLATFORM_T30)
/* FIXQP (#271): the T30 1.0.5 library codes I pictures at QP - 3 and P pictures at QP although the channel's range
 * is [qp, qp] (T30X b55 slice QPs: FixQP 25 -> I 22 / P 25, FixQP 35 -> I 32 / P 35) */
static void test_t30_fixqp(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int n, idrs = 0;

    memset(&params, 0, sizeof(params));
    params.width = 640;
    params.height = 360;
    params.fps_num = T30_FPS(10);
    params.fps_den = 1;
    params.gop_length = 10;
    params.rc_mode = HW_RC_MODE_FIXQP;
    params.qp = 25;
    params.min_qp = params.max_qp = 25;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (n = 0; n < 25u; n++) {
        assert(encode(encoder, &info) == 0);
        assert(info.qp == (info.idr ? 22u : 25u));
        idrs += info.idr != 0;
    }
    assert(idrs == 3u);
    OpenIMP_T30_HelixDestroy(encoder);
}
#endif

#if defined(PLATFORM_T30)
/* #400: ME window of a P picture is the macroblock-aligned picture (320x180 -> 191<<16 | 319) */
static void test_t30_me_window(void)
{
    static const struct { unsigned int w, h; uint32_t v; } c[] = {
        { 320, 180, (191u << 16) | 319u }, { 320, 192, (191u << 16) | 319u }, { 640, 360, (367u << 16) | 639u },
    };
    unsigned int k;

    for (k = 0; k < sizeof(c) / sizeof(c[0]); k++) {
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;

        memset(&params, 0, sizeof(params));
        params.width = c[k].w;
        params.height = c[k].h;
        params.fps_num = T30_FPS(15);
        params.fps_den = 1;
        params.gop_length = 15;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        run_50060 = 0;
        assert(encode(encoder, &info) == 0 && info.idr);
        assert(encode(encoder, &info) == 0 && !info.idr);
        assert(run_50060 == c[k].v);
        OpenIMP_T30_HelixDestroy(encoder);
    }
}
#endif

#if defined(PLATFORM_T20)
/* FIXQP (#191): the OEM i264e_ratecontrol_init codes I pictures at QP - 3, P pictures at QP, whatever
 * the QP range; the encoder front end hands a FIXQP channel the range [qp, qp] */
static void test_t20_fixqp(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int n, idrs = 0;

    memset(&params, 0, sizeof(params));
    params.width = 640;
    params.height = 360;
    params.fps_num = T30_FPS(10);
    params.fps_den = 1;
    params.gop_length = 10;
    params.rc_mode = HW_RC_MODE_FIXQP;
    params.qp = 30;
    params.min_qp = params.max_qp = 30;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (n = 0; n < 25u; n++) {
        assert(encode(encoder, &info) == 0);
        assert(info.qp == (info.idr ? 27 : 30));
        /* T20 3.12.0 soc_vpu capture (FixQP 10..51): macroblock QP cap = QP + 3 for I and P, the ME words of
         * a P picture 0x8f3f5008 and the macroblock-aligned picture 640x360 -> 367<<16 | 639 */
        assert(run_40040 == 33u);
        assert(run_70064 == 1u);
        if (!info.idr) {
            assert(run_50040 == 0x8f3f5008u);
            assert(run_50060 == ((367u << 16) | 639u));
            assert(run_5004c == 0u);            /* 40 x 23 macroblocks: below 51 x 39 */
        }
        idrs += info.idr != 0;
    }
    assert(idrs == 3u);
    OpenIMP_T30_HelixDestroy(encoder);

    /* 0x5004c of a P picture (T20 3.12.0 hwicodec_pf_h264e_t20_enc): 0x88080303 from 51 x 39 macroblocks on (1080p), 0 below */
    {
        static const struct { unsigned int w, h; uint32_t v; } c5004c[] = {
            { 1920, 1080, 0x88080303u }, { 816, 624, 0x88080303u }, { 800, 624, 0u }, { 816, 608, 0u }, { 1280, 720, 0x88080303u },
        };
        unsigned int k;

        for (k = 0; k < sizeof(c5004c) / sizeof(c5004c[0]); k++) {
            params.width = c5004c[k].w;
            params.height = c5004c[k].h;
            assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
            run_5004c = 0xdeadbeefu;
            assert(encode(encoder, &info) == 0 && info.idr);
            assert(encode(encoder, &info) == 0 && !info.idr);
            assert(run_5004c == c5004c[k].v);
            OpenIMP_T30_HelixDestroy(encoder);
        }
        params.width = 640;
        params.height = 360;
    }

    /* 0x70064 is clear below slice QP 16: FixQP 18 codes the I pictures at 15 (clear) and the P pictures at 18 */
    params.qp = params.min_qp = params.max_qp = 18;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    for (n = 0; n < 12u; n++) {
        assert(encode(encoder, &info) == 0);
        assert(run_70064 == (info.idr ? 0u : 1u));
        assert(run_40040 == 21u);
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

/* The OEM T20 rate control (src/rc_t20) chooses every slice QP from the
 * statistics the encoder hands it: the slice size, the channel's cmpx and
 * three VPU registers.  A second controller fed the same values here must
 * agree picture by picture (the default; OPENIMP_T20_RC=0 the GOP
 * controller). */
static void test_t20_rate_control(void)
{
    T30HelixEncoder *encoder;
    RcT20 rc;
    RcT20Params p;
    PictureInfo info;
    unsigned int i, reads;

    setenv("OPENIMP_T20_RC", "1", 1);
    setenv("OPENIMP_T20_MBRC", "0", 1);     /* the plumbing checks below run without the macroblock table */
    encoder = create(1280, 720, 25, 10);
    RCT20_DefaultParams(&p);
    p.method = 1;
    p.width = 1280;
    p.height = 720;
    p.gop = 10;
    p.fps_num = 25;
    p.fps_den = 1;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    p.bitrate = 2000;
    p.max_bitrate = 2000;
    p.static_time = 2;
    p.mb_rc = 0;
    /* CBR: the I-aware P budget is OpenIMP's default; =0 gives the OEM
     * decisions.  Both against a reference controller. */
    setenv("OPENIMP_T20_RC_IAWARE", "0", 1);
    OpenIMP_T30_HelixDestroy(encoder);
    encoder = create(1280, 720, 25, 10);
    p.iaware = 0;
    for (unsigned int pass = 0; pass < 2u; pass++) {
    if (pass == 1u) {
        OpenIMP_T30_HelixDestroy(encoder);
        RCT20_Free(&rc);
        unsetenv("OPENIMP_T20_RC_IAWARE");
        encoder = create(1280, 720, 25, 10);
        p.iaware = 1;
    }
    memset(&rc, 0, sizeof(rc));
    assert(RCT20_Init(&rc, &p) == 0);
    for (i = 0; i < 45u; i++) {
        RcT20Picture pic;
        RcT20Stats st;

        fill_payload(1500u + (i % 7u) * 2500u + (i > 25u ? 20000u : 0u), 30);
        reads = reg_reads;
        assert(encode(encoder, &info) == 0);
        RCT20_Start(&rc, info.idr, NULL, 0u, &pic);
        assert(pic.idr == info.idr);
        assert(info.qp == pic.qp);
        assert(reg_reads == reads + 3u);
        st.cmpx = payload_length * 37u;
        st.bits = info.slice_bytes * 8u;
        st.reg[0] = t20_moving(runs);
        st.reg[1] = 0x1000u;
        st.reg[2] = 0x1000u;
        assert(RCT20_End(&rc, &st, &pic) == 0);
    }
    }
    OpenIMP_T30_HelixDestroy(encoder);
    RCT20_Free(&rc);

    /* OPENIMP_T20_MBRC=1: the macroblock QP table from the luma plane goes
     * into the command list (0x4006c and VPU memory 0xc5800), with the
     * OEM's macroblock tuning (0x80034) in moving scenes */
    {
        uint8_t *luma = malloc(1280u * 736u * 3u / 2u + 64u);
        unsigned int tables = 0, tuned = 0;

        assert(luma && (uintptr_t)luma < 0xffffffffu);
        for (i = 0; i < 1280u * 736u * 3u / 2u + 64u; i++)
            luma[i] = (uint8_t)((i % 1280u) / 16u % 2u ? (i * 7u) >> 3
                                                          : 40u + (i / 1280u) % 9u);
        frame_virt = (uint32_t)(uintptr_t)luma;
        setenv("OPENIMP_T20_MBRC", "1", 1);
        encoder = create(1280, 720, 25, 10);
        p.mb_rc = 1;
        assert(RCT20_Init(&rc, &p) == 0);
        for (i = 0; i < 25u; i++) {
            RcT20Picture pic;
            RcT20Stats st;
            const uint32_t *table = NULL;
            uint32_t words;

            fill_payload(1500u + (i % 5u) * 4000u, 30);
            assert(encode(encoder, &info) == 0);
            RCT20_Start(&rc, info.idr, luma, 1280u, &pic);
            assert(info.qp == pic.qp);
            words = RCT20_QpTable(&rc, &table);
            assert(words && run_qptab_words == words);
            assert(run_qptab_ctrl == (0x80000000u | (words << 21) | 0xc5800u));
            assert(!memcmp(run_qptab, table, words * 4u));
            assert(run_80034 == (RCT20_Scene(&rc) ? 0x896783e6u : 0x8202u));
            tuned += RCT20_Scene(&rc) != 0u;
            tables++;
            st.cmpx = payload_length * 37u;
            st.bits = info.slice_bytes * 8u;
            st.reg[0] = t20_moving(runs);
            st.reg[1] = 0x1000u;
            st.reg[2] = 0x1000u;
            (void)RCT20_End(&rc, &st, &pic);
        }
        assert(tables == 25u && tuned > 0u && tuned < tables);
        OpenIMP_T30_HelixDestroy(encoder);
        RCT20_Free(&rc);
        unsetenv("OPENIMP_T20_MBRC");
        frame_virt = 0;
        free(luma);
    }

    /* IMP_Encoder_SetMbRC (HWEncoderParams.mb_rc) switches the macroblock
     * QP table at run time without the environment variable */
    {
        uint8_t *luma = malloc(1280u * 736u * 3u / 2u + 64u);
        HWEncoderParams mp;
        int k;

        assert(luma && (uintptr_t)luma < 0xffffffffu);
        for (i = 0; i < 1280u * 736u * 3u / 2u + 64u; i++)
            luma[i] = (uint8_t)(i * 13u >> 2);
        frame_virt = (uint32_t)(uintptr_t)luma;
        unsetenv("OPENIMP_T20_MBRC");
        encoder = create(1280, 720, 25, 10);
        memset(&mp, 0, sizeof(mp));
        mp.width = 1280;
        mp.height = 720;
        mp.fps_num = T30_FPS(10);
        mp.fps_den = 1;
        mp.gop_length = 10;
        mp.rc_mode = HW_RC_MODE_CBR;
        mp.bitrate = 2000000;
        mp.qp = 30;
        mp.min_qp = 20;
        mp.max_qp = 45;
        fill_payload(3000u, 30);
        run_qptab_words = 0;
        assert(encode(encoder, &info) == 0);
        assert(run_qptab_words > 0u);           /* default: on, as the OEM (i264e_param_default) */
        for (k = 0; k < 3; k++) {
            mp.mb_rc = k == 1 ? HW_MBRC_OFF : HW_MBRC_ON;
            assert(OpenIMP_T30_HelixUpdateParams(encoder, &mp) == 0);
            run_qptab_words = 0;
            assert(encode(encoder, &info) == 0);
            assert(k == 1 ? run_qptab_words == 0u : run_qptab_words > 0u);
            /* HW_MBRC_DEFAULT keeps the setting */
            mp.mb_rc = HW_MBRC_DEFAULT;
            assert(OpenIMP_T30_HelixUpdateParams(encoder, &mp) == 0);
            run_qptab_words = 0;
            assert(encode(encoder, &info) == 0);
            assert(k == 1 ? run_qptab_words == 0u : run_qptab_words > 0u);
        }
        OpenIMP_T30_HelixDestroy(encoder);
        frame_virt = 0;
        free(luma);
    }

    unsetenv("OPENIMP_T20_RC");     /* default: the OEM controller */
    encoder = create(1280, 720, 25, 10);
    reads = reg_reads;
    for (i = 0; i < 3u; i++)
        assert(encode(encoder, &info) == 0);
    assert(reg_reads > reads);
    OpenIMP_T30_HelixDestroy(encoder);

    setenv("OPENIMP_T20_RC", "0", 1);  /* =0: the GOP controller */
    encoder = create(1280, 720, 25, 10);
    reads = reg_reads;
    for (i = 0; i < 3u; i++)
        assert(encode(encoder, &info) == 0);
    assert(reg_reads == reads);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T20_RC");
    fill_payload(5000, 30);
}

/* On a T10 (OPENIMP_HELIX_SOC=t10) the OEM T10 controller runs by default
 * (OPENIMP_T10_RC=0: the GOP controller) (src/rc_t10) instead: no VPU register reads, every slice QP
 * as a second controller fed the slice size and cmpx chooses it. */
static void test_t10_rate_control(void)
{
    T30HelixEncoder *encoder;
    RcT10 rc;
    RcT10Params p;
    PictureInfo info;
    unsigned int i, reads;

    setenv("OPENIMP_HELIX_SOC", "t10", 1);
    setenv("OPENIMP_T10_RC", "1", 1);
    encoder = create(640, 360, 25, 10);
    RCT10_DefaultParams(&p);
    p.method = 1;
    p.width = 640;
    p.height = 360;
    p.gop = 10;
    p.fps_num = 25;
    p.fps_den = 1;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    p.bitrate = 2000;
    p.max_bitrate = 2000;
    p.static_time = 2;
    assert(RCT10_Init(&rc, &p) == 0);
    reads = reg_reads;
    for (i = 0; i < 45u; i++) {
        RcT10Picture pic;
        RcT10Stats st;

        fill_payload(1500u + (i % 7u) * 2500u + (i > 25u ? 20000u : 0u), 30);
        assert(encode(encoder, &info) == 0);
        RCT10_Start(&rc, info.idr, &pic);
        assert(pic.idr == info.idr);
        assert(info.qp == pic.qp);
        st.cmpx = payload_length * 37u;
        st.bits = info.slice_bytes * 8u;
        assert(RCT10_End(&rc, &st, &pic) == 0);
    }
    assert(reg_reads == reads);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T10_RC");
    unsetenv("OPENIMP_HELIX_SOC");
    fill_payload(5000, 30);
}
#endif

#if defined(PLATFORM_T20)
#define T20_BS_1080P ((1920u * 1080u * 2u + 4095u) & ~4095u)
#endif
static void test_dma_footprint(void)
{
    unsigned int top_before = top_allocations;
    T30HelixEncoder *encoder = create(1920, 1080, 25, 25);

#if defined(PLATFORM_T20)
    /* room for the macroblock QP table of the T20 rate control */
    assert(allocation("t30-helix-desc")->size == 65536u);
#else
    assert(allocation("t30-helix-desc")->size == 16384u);
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* the stock 1 MiB EMC layout (996 KiB backed); the bitstream in the
     * shared buffer */
    assert(allocation("t30-helix-emc")->size == 0xf9000u);
    {
        uint32_t offsets[4];

        /* 0x3004c/0x30050/0x30054/0x30058 as the stock h264_api_enc
         * places them after 0x30018 */
        assert(T21_HelixScratchLayout(120, 68, offsets) == 0xf9000u);
        assert(offsets[0] == 0x30000u && offsets[1] == 0xb0000u &&
               offsets[2] == 0xd0000u && offsets[3] == 0xf8000u);
        /* the VPU writes 8 bytes per macroblock to 0x3004c */
        assert(T21_HelixScratchLayout(40, 23, offsets) == 143360u);
        assert(offsets[1] - offsets[0] >= 8u * 920u);
    }
    assert(allocation("t30-helix-bs") == NULL);
    assert(allocation("helix-bs")->size >= (1u << 20) + 4096u);
#else
    assert(allocation("t30-helix-emc") == NULL);
#if defined(PLATFORM_T20)
    /* T20/T10: no buffer of its own; the shared "vpuBs" (stock 0x12c000
     * pool, libimp 3.12.0) has no end register: like the T30 (#697) it is
     * width x height x 2 of the channel (#2297), and a picture above the
     * stock pool fits */
    assert(allocation("t30-helix-bs") == NULL);
    assert(OpenIMP_HelixBitstream_PoolSize() == 0x12c000u);
    {
        PictureInfo info;

        /* it grows at the first picture, after CreateChn (an earlier larger
         * channel may have grown it already: it never shrinks) */
        assert(encode(encoder, &info) == 0);
        assert(allocation("helix-bs")->size >= T20_BS_1080P);
        fill_payload(0x140000u, 30);    /* above the stock 0x12c000 pool */
        assert(encode(encoder, &info) == 0);
        fill_payload(5000, 30);
    }
#endif
#endif
    OpenIMP_T30_HelixDestroy(encoder);
#if defined(PLATFORM_T20)
    /* a second channel adds no buffer; SetPoolSize stores like stock
     * (<= 0 refused), a pool below the window grows to the window */
    {
        uint32_t bs = allocation("helix-bs")->size;
        T30HelixEncoder *second = create(1280, 720, 25, 25);
        PictureInfo info;

        assert(second && allocation("helix-bs")->size == bs);
        assert(encode(second, &info) == 0);
        OpenIMP_T30_HelixDestroy(second);
    }
    /* #2297: without rmem for w x h x 2 the stock pool and the 1 MiB
     * picture limit as before */
    OpenIMP_HelixBitstream_Exit();
    fail_bs_above = 0x200000u;
    encoder = create(1920, 1080, 25, 25);
    assert(encoder && allocation("helix-bs")->size == 0x12c000u);
    {
        PictureInfo info;

        assert(encode(encoder, &info) == 0);
        assert(allocation("helix-bs")->size == 0x12c000u);
        run_length_override = 0x12c000u;            /* refused: past its end */
        assert(encode(encoder, &info) != 0);
        run_length_override = 0;
        assert(encode(encoder, &info) == 0);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    fail_bs_above = 0;
    assert(IMP_Encoder_SetPoolSize(0) == -1);
    assert(IMP_Encoder_SetPoolSize(-5) == -1);
    OpenIMP_HelixBitstream_Exit();
    assert(IMP_Encoder_SetPoolSize(600000) == 0);
    assert(OpenIMP_HelixBitstream_PoolSize() == 600000u);
    encoder = create(1920, 1080, 25, 25);
    {
        PictureInfo info;

        assert(encode(encoder, &info) == 0);
    }
    assert(allocation("helix-bs")->size == T20_BS_1080P);   /* #2297: w x h x 2 wins */
    OpenIMP_T30_HelixDestroy(encoder);
    OpenIMP_HelixBitstream_Exit();
    assert(IMP_Encoder_SetPoolSize(0x12c000) == 0);
    assert(OpenIMP_HelixBitstream_Init() == 0);
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* 640x360: EMC scaled per macroblock (140 KiB), no buffer of its own
     * for the bitstream */
    encoder = create(640, 360, 25, 25);
    assert(allocation("t30-helix-emc")->size == 143360u);
    assert(allocation("t30-helix-bs") == NULL);
    OpenIMP_T30_HelixDestroy(encoder);
    /* the shared buffer is the stock pool size (1920 * 1080, page-rounded),
     * and IMP_Encoder_SetPoolSize keeps the 1080p window inside a smaller
     * pool: 600000 -> a 576 KiB window, no growth */
    assert(allocation("helix-bs")->size == 2076672u);
    OpenIMP_HelixBitstream_Exit();
    assert(IMP_Encoder_SetPoolSize(600000) == 0);
    encoder = create(1920, 1080, 25, 25);
    assert(allocation("helix-bs")->size == 602112u);
    {
        PictureInfo info;

        assert(encode(encoder, &info) == 0);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    OpenIMP_HelixBitstream_Exit();
    assert(IMP_Encoder_SetPoolSize(0x1fa400) == 0);
    assert(OpenIMP_HelixBitstream_Init() == 0);
#endif
    /* every encoder buffer is long-lived: all of them from the top */
    assert(top_allocations > top_before);
}

static void test_large_frame_level(void)
{
    T30HelixEncoder *encoder = create(2560, 1440, 20, 25);
    PictureInfo info;

    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.level == 50u);
    OpenIMP_T30_HelixDestroy(encoder);
}


/* The ISP writes only the visible lines of a macroblock-aligned NV12
 * buffer.  The encoder must replicate the last visible luma and chroma
 * rows into the padding it encodes (1080 -> 1088, 360 -> 368) and leave
 * the visible picture and macroblock-aligned frames untouched. */
static void check_bottom_padding(uint32_t width, uint32_t height)
{
    T30HelixEncoder *encoder = create(width, height, 25, 25);
    uint32_t aligned = (height + 15u) & ~15u;
    uint32_t chroma_height = (height + 1u) / 2u;
    size_t size = (size_t)width * aligned * 3u / 2u;
    uint8_t *buffer;
    uint8_t *expected;
    uint8_t *chroma;
    IMPFrameInfo frame;
    HWStreamBuffer *stream = NULL;
    uint64_t flushed;
    uint32_t row;
    size_t i;

    buffer = fake_rmem_map(size);
    expected = malloc(size);
    assert(expected);
    chroma = buffer + (size_t)width * aligned;
    for (i = 0; i < (size_t)width * height; i++)
        buffer[i] = (uint8_t)(16u + (i * 7u) % 200u);
    for (i = 0; i < (size_t)width * chroma_height; i++)
        chroma[i] = (i & 1u) ? 0xa5u : 0x5au;  /* known U/V, not grey */
    /* padding as an unwritten VBM buffer leaves it: zero (green) */
    memcpy(expected, buffer, size);
    for (row = height; row < aligned; row++)
        memcpy(expected + (size_t)width * row,
               expected + (size_t)width * (height - 1u), width);
    for (row = chroma_height; row < aligned / 2u; row++)
        memcpy(expected + (size_t)width * (aligned + row),
               expected + (size_t)width * (aligned + chroma_height - 1u),
               width);

    memset(&frame, 0, sizeof(frame));
    frame.width = width;
    frame.height = height;
    frame.size = (uint32_t)size;
    frame.phyAddr = (uint32_t)(uintptr_t)buffer;
    frame.virAddr = (uint32_t)(uintptr_t)buffer;
    frame.timeStamp = 1;
    in_run_window = 0;
    flushed = flushed_before_run;
    assert(OpenIMP_T30_HelixEncode(encoder, &frame, &stream) == 0);
    assert(stream);
    test_release_stream(stream);
    assert(!memcmp(buffer, expected, size));
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* the VPU repeats line 7 of the last macroblock row (0x40000 bit 7) only
     * where no visible line follows it (#2439) */
    assert((list_40000 & 0x80u) ==
           (height % 16u >= 1u && height % 16u <= 8u ? 0x80u : 0u));
#endif
    for (i = 0; i < (size_t)width * (aligned / 2u); i++)
        assert(chroma[i] == ((i & 1u) ? 0xa5u : 0x5au));
    /* the padding the CPU wrote is written back before the VPU runs */
    assert(flushed_before_run - flushed >=
           (uint64_t)width * (aligned - height) +
           (uint64_t)width * (aligned / 2u - chroma_height));

    /* a frame too small for the aligned picture is never written */
    memset(buffer + (size_t)width * height, 0,
           (size_t)width * (aligned - height));
    frame.size = (uint32_t)(width * height * 3u / 2u);
    frame.timeStamp++;
    if (OpenIMP_T30_HelixEncode(encoder, &frame, &stream) == 0) {
        test_release_stream(stream);
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
        /* nothing written below the picture: the VPU pads, as the vendor */
        assert((list_40000 & 0x80u) == (height % 16u ? 0x80u : 0u));
#endif
    }
    for (i = (size_t)width * height; i < (size_t)width * aligned; i++)
        assert(aligned == height || buffer[i] == 0u);

    free(expected);
    fake_rmem_unmap(buffer, size);
    OpenIMP_T30_HelixDestroy(encoder);
}

/* #1265: the reference pictures are not zeroed at create (the stock
 * libraries do not touch their encoder pool either, and zeroing 2 x 3.1 MB
 * cost about 57 ms of CreateChn on the T30), but their cache lines are
 * dropped; buffers the CPU fills (command list) are still zeroed.
 * #1275: the same for the T21/T23 reference ring, the T23 references, the
 * EMC scratch, the T23 bitstream area and the T10 planes.
 * OPENIMP_HELIX_ZERO_REFS=1 zeroes as before. */
static void test_references_not_zeroed(void)
{
    T30HelixEncoder *encoder;
    const FakeAllocation *ref, *desc;
    PictureInfo info;
    int pass;

    for (pass = 0; pass < 2; pass++) {
        unsigned int refs = 0, i;

        if (pass)
            setenv("OPENIMP_HELIX_ZERO_REFS", "1", 1);
        else
            unsetenv("OPENIMP_HELIX_ZERO_REFS");
        memset(ref_flushes, 0, sizeof(ref_flushes));
        poison_allocations = 1;
        encoder = create(1920, 1080, 25, 25);
        poison_allocations = 0;
        assert(encoder);
#if defined(PLATFORM_T23)
        desc = allocation("t23-helix-desc");
#else
        desc = allocation("t30-helix-desc");
#endif
        assert(desc && ((const uint8_t *)desc->mapping)[0] == 0u &&
               ((const uint8_t *)desc->mapping)[desc->size - 1u] == 0u);
        for (i = 0; i < 16u; i++) {
            const uint8_t *bytes = allocations[i].mapping;
            uint8_t want = pass ? 0u : POISON_BYTE;

            if (!bytes || !vpu_only_tag(allocations[i].tag))
                continue;
            ref = &allocations[i];
            refs++;
            /* the last word may hold a bitstream canary */
            assert(bytes[0] == want && bytes[ref->size / 2u] == want &&
                   bytes[ref->size - 8u] == want);
        }
        assert(refs >= 2u);
        /* each buffer: invalidated (not zeroed) or written back */
        assert(ref_flushes[pass ? 1 : 2] == refs);
        assert(ref_flushes[pass ? 2 : 1] == 0u);
        /* the encoder works on such a buffer: IDR, then P */
        assert(encode(encoder, &info) == 0);
        assert(encode(encoder, &info) == 0);
        OpenIMP_T30_HelixDestroy(encoder);
#if defined(PLATFORM_T30) && !defined(PLATFORM_T20) && !defined(PLATFORM_T21)
        assert(refs == 2u);
#endif
    }
    unsetenv("OPENIMP_HELIX_ZERO_REFS");
    printf("VPU-only buffers not zeroed at create (#1265, #1275): ok\n");
}

static void test_bottom_padding(void)
{
    check_bottom_padding(1920, 1080);
    check_bottom_padding(640, 360);
    check_bottom_padding(1280, 720);
    check_bottom_padding(640, 350);
    check_bottom_padding(480, 270);
    check_bottom_padding(320, 180);
}

/* Consecutive failures are counted for the caller's limit and reset by a
 * good picture; a frame too small for the visible picture is refused
 * before RUN and is not counted (a size of 0 is unknown and accepted). */
static void test_failure_count_and_input_size(void)
{
    T30HelixEncoder *encoder = create(640, 360, 25, 4);
    IMPFrameInfo frame;
    HWStreamBuffer *stream = NULL;
    PictureInfo info;
    unsigned int before;

    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    run_result = -1;
    assert(encode(encoder, &info) != 0);
    assert(encode(encoder, &info) != 0);
    assert(encode(encoder, &info) != 0);
    assert(OpenIMP_T30_HelixFailures(encoder) == 3u);
    run_result = 0;
    assert(encode(encoder, &info) == 0);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);

    memset(&frame, 0, sizeof(frame));
    frame.phyAddr = 0x10000000u;
    frame.size = 640u * 360u * 3u / 2u - 1u;
    before = runs;
    assert(OpenIMP_T30_HelixEncode(encoder, &frame, &stream) != 0);
    assert(!stream && runs == before);
    assert(OpenIMP_T30_HelixFailures(encoder) == 0u);
    frame.size = 640u * 360u * 3u / 2u;
    assert(OpenIMP_T30_HelixEncode(encoder, &frame, &stream) == 0);
    assert(stream && runs == before + 1u);
    test_release_stream(stream);
    OpenIMP_T30_HelixDestroy(encoder);
}

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* OPENIMP_T21_EPRC unset: the OEM picture rate controller (src/eprc) with
 * the statistics registers read after every picture; the IDR period follows
 * maxSameSceneCnt (same_scene_gops) in SMART rate control only (T21 1.0.33
 * i264e_validate_parameters sets it to 1 in every other mode, k = 4);
 * =0: the GOP controller, no reads. */
static void test_eprc(void)
{
    static const uint32_t modes[5] = { HW_RC_MODE_CBR, HW_RC_MODE_VBR,
                                       HW_RC_MODE_VBR, HW_RC_MODE_CBR,
                                       HW_RC_MODE_VBR };
    unsigned int k, frame, reads, pictures;

    for (k = 0; k < 5u; k++) {
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        unsigned int idrs = 0;

        if (k != 3u)
            unsetenv("OPENIMP_T21_EPRC");
        else
            setenv("OPENIMP_T21_EPRC", "0", 1);
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = 15;
        params.fps_den = 1;
        params.gop_length = 5;
        params.rc_mode = modes[k];
        params.bitrate = 500000;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 51;
        params.rc_flags = HW_RC_FLAG_APP | (k == 1u || k == 2u ? HW_RC_FLAG_SMART : 0u);
        params.same_scene_gops = k == 1u || k == 4u ? 2u : 0u;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        reads = reg_reads;
        pictures = runs;
        for (frame = 0; frame < 20u; frame++) {
            assert(encode(encoder, &info) == 0);
            if (info.idr) {
                idrs++;
                assert(frame % (k == 1u ? 10u : 5u) == 0u);
            }
        }
        assert(idrs == (k == 1u ? 2u : 4u));
        pictures = runs - pictures;
        assert(pictures >= 20u);
        assert(reg_reads - reads == (k < 3u || k == 4u ? 25u * pictures : 0u));
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T21_EPRC");
}

/* A P picture carries the mean motion of the picture before it (IDR or P) in
 * 0x5007c, the GOP controller (no statistics) 0 (#2438). */
static void test_mean_motion(void)
{
    unsigned int k, frame, checked;

    for (k = 0; k < 2u; k++) {
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;

        setenv("OPENIMP_T21_EPRC", k ? "0" : "1", 1);
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = 15;
        params.fps_den = 1;
        params.gop_length = 5;
        params.rc_mode = HW_RC_MODE_FIXQP;
        params.bitrate = 500000;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 51;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        motion_regs_on = 1;
        motion_runs = runs;
        checked = 0;
        for (frame = 0; frame < 9u; frame++) {
            assert(encode(encoder, &info) == 0);
            assert(runs - motion_runs == frame + 1u);  /* nothing coded again */
            if (info.idr)
                continue;
            assert(list_5007c == (k ? 0u : motion_word(frame)));
            checked++;
        }
        assert(checked == 7u);
        motion_regs_on = 0;
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T21_EPRC");
}

/* IMP_Encoder_SetChnHSkip, T21 (docs/T21_HSKIP.md): in SMART rate control the pictures follow the OEM structure of
 * tests/hskip/hskip_vectors_t21.txt (frame_num, IDR, long-term flag, list modification, MMCO); BlackEnhance writes the
 * ENHANCE pictures in software (no VPU run, QP 0); every other rate-control mode keeps the plain GOP. */
static int hskip_vectors(unsigned int gop, unsigned int type, unsigned int *cnt, unsigned int *idr, unsigned int *ft,
                         unsigned int *ltr, unsigned int *reo, unsigned int *mm, unsigned int n)
{
    FILE *f = fopen("../hskip/hskip_vectors_t21.txt", "r");
    char line[256];
    unsigned int g, t, m, nn, same, i = 0;
    int ref, rec, idc;

    if (!f)
        return -1;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == 'S') {
            if (sscanf(line, "S %u %u %u %u %u", &g, &t, &m, &nn, &same) == 5 && g == gop && t == type &&
                m == gop - 1u && nn == 1u && same == 0u) {
                for (i = 0; i < n && fgets(line, sizeof(line), f); i++)
                    if (sscanf(line, "%u %u %u %d %d %u %u %d %u", &cnt[i], &idr[i], &ft[i], &ref, &rec, &ltr[i],
                               &reo[i], &idc, &mm[i]) != 9)
                        break;
                fclose(f);
                return i == n ? 0 : -1;
            }
        }
    }
    fclose(f);
    return -1;
}

static void test_t21_hskip(void)
{
    static const unsigned int types[4] = { 1u, 2u, 5u, 6u };
    unsigned int k, smart, black, frame;

    unsetenv("OPENIMP_T21_EPRC");
    hs_parse = 1;
    for (k = 0; k < 4u; k++) {
        for (smart = 0; smart < 2u; smart++) {
            for (black = 0; black < 2u; black++) {
                HWEncoderParams params;
                T30HelixEncoder *encoder = NULL;
                PictureInfo info;
                unsigned int cnt[24], idr[24], ft[24], ltr[24], reo[24], mm[24], runs0, blacks = 0;

                assert(hskip_vectors(8u, types[k], cnt, idr, ft, ltr, reo, mm, 24u) == 0);
                memset(&params, 0, sizeof(params));
                params.width = 640;
                params.height = 360;
                params.fps_num = 15;
                params.fps_den = 1;
                params.gop_length = 8;
                params.rc_mode = smart ? HW_RC_MODE_VBR : HW_RC_MODE_CBR;
                params.bitrate = 500000;
                params.qp = 30;
                params.min_qp = 20;
                params.max_qp = 51;
                params.rc_flags = HW_RC_FLAG_APP | (smart ? HW_RC_FLAG_SMART : 0u);
                params.hskip_type = types[k];
                params.hskip_m = 4;
                params.hskip_n = 1;
                params.hskip_flags = HW_HSKIP_SET | (black ? HW_HSKIP_BLACK : 0u);
                assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
                runs0 = runs;
                for (frame = 0; frame < 24u; frame++) {
                    fill_payload(200u + frame, 20u);
                    assert(encode(encoder, &info) == 0);
                    if (smart) {
                        assert(info.idr == (int)idr[frame]);
                        assert(info.frame_num == cnt[frame]);
                        assert(info.ltr == (int)ltr[frame]);
                        assert(info.reorder == (int)reo[frame]);
                        assert(info.mmco == (mm[frame] == 2u));
                        if (black && ft[frame] == 3u) {
                            assert(info.qp == 0u && info.slice_bytes < 60u);        /* the all-skip slice */
                            blacks++;
                        } else {
                            assert(info.slice_bytes > 200u);
                        }
                    } else {
                        assert(info.idr == (frame % 8u == 0u));
                        assert(info.frame_num == frame % 8u && !info.reorder && !info.mmco && info.slice_bytes > 200u);
                    }
                }
                assert(runs - runs0 == 24u - blacks);   /* a black picture does not reach the VPU */
                assert(!smart || !black || types[k] == 5u || types[k] == 6u || blacks > 0u);
                OpenIMP_T30_HelixDestroy(encoder);
            }
        }
    }
    {
        /* 1080p: the encoder is created with the shared reference ring; the structure switches to separate pictures at its IDR */
        HWEncoderParams params;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        unsigned int cnt[24], idr[24], ft[24], ltr[24], reo[24], mm[24];

        assert(hskip_vectors(8u, 5u, cnt, idr, ft, ltr, reo, mm, 24u) == 0);
        memset(&params, 0, sizeof(params));
        params.width = 1920;
        params.height = 1080;
        params.fps_num = 15;
        params.fps_den = 1;
        params.gop_length = 8;
        params.rc_mode = HW_RC_MODE_VBR;
        params.bitrate = 500000;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 51;
        params.rc_flags = HW_RC_FLAG_APP | HW_RC_FLAG_SMART;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (frame = 0; frame < 24u; frame++) {
            fill_payload(300u + frame, 20u);
            assert(encode(encoder, &info) == 0);
            assert(info.idr == (frame % 8u == 0u));
            if (frame == 11u) {
                /* IMP_Encoder_SetChnHSkip at run time: waits for the next IDR (frame 16) */
                params.hskip_type = 5;
                params.hskip_m = 7;
                params.hskip_n = 1;
                params.hskip_flags = HW_HSKIP_SET;
                assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
            }
            if (frame >= 16u) {
                assert(info.frame_num == cnt[frame - 16u] && info.reorder == (int)reo[frame - 16u] &&
                       info.mmco == (mm[frame - 16u] == 2u) && info.ltr == (int)ltr[frame - 16u]);
            } else {
                assert(!info.reorder && !info.mmco && !info.ltr);
            }
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    hs_parse = 0;
}

/* IMP_Encoder_SetChnHSkip at run time (same_scene_gops): as the OEM
 * i264e_idr_reconfig the change waits for the next IDR, which follows the
 * old period, then the new period counts (no extra IDR).  SMART rate control
 * only (T21 1.0.33 i264e_validate_parameters); CBR keeps the plain GOP. */
static void test_eprc_runtime_hskip(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int frame, smart;

    unsetenv("OPENIMP_T21_EPRC");
    for (smart = 0; smart < 2u; smart++) {
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = 15;
        params.fps_den = 1;
        params.gop_length = 5;
        params.rc_mode = smart ? HW_RC_MODE_VBR : HW_RC_MODE_CBR;
        params.bitrate = 500000;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 51;
        params.rc_flags = HW_RC_FLAG_APP | (smart ? HW_RC_FLAG_SMART : 0u);
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (frame = 0; frame < 7u; frame++) {
            assert(encode(encoder, &info) == 0);
            assert(info.idr == (frame % 5u == 0u));
        }
        params.same_scene_gops = 2;
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        for (; frame < 31u; frame++) {
            assert(encode(encoder, &info) == 0);
            if (smart)
                assert(info.idr == (frame == 10u || frame == 20u || frame == 30u));
            else
                assert(info.idr == (frame % 5u == 0u));
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
}
#endif

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* eprc macroblock rate control: on by default as the OEM (#986;
 * OPENIMP_EPRC_MBRC unset or 1) from the second picture (the OEM's first
 * picture has none), off with OPENIMP_EPRC_MBRC=0; IMP_Encoder_SetMbRC
 * (HWEncoderParams.mb_rc) switches it from the next picture. */
static void test_eprc_mbrc(void)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int frame, k;

    unsetenv("OPENIMP_T21_EPRC");
    for (k = 0; k < 2u; k++) {
        if (k)
            unsetenv("OPENIMP_EPRC_MBRC");
        else
            setenv("OPENIMP_EPRC_MBRC", "0", 1);
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = 15;
        params.fps_den = 1;
        params.gop_length = 5;
        params.rc_mode = HW_RC_MODE_CBR;
        params.bitrate = 500000;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 51;
        params.rc_flags = HW_RC_FLAG_APP;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        for (frame = 0; frame < 4u; frame++) {
            assert(encode(encoder, &info) == 0);
            /* the OEM T21 picture control registers by picture type */
            assert(list_ctrl[0] == (info.idr ? 0x060407c1u : 0x030487c1u));
            assert(list_ctrl[1] == (info.idr ? 0x61615921u : 0x61615c21u));
            if (k && frame) {
                assert((list_mbrc[0] & 0xffu) == 0x15u);
                assert(list_mbrc[1] == 0x00044432u);
                assert(list_mbrc[2] == 0x012c0096u &&
                       list_mbrc[3] == 0x03e80190u &&
                       list_mbrc[4] == 0x0fa007d0u && list_mbrc[5] == 0u);
            } else {
                assert((list_mbrc[0] & 0xffu) == 0u && list_mbrc[1] == 0u &&
                       list_mbrc[2] == 0u);
            }
        }
        params.mb_rc = k ? HW_MBRC_OFF : HW_MBRC_ON;
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        assert(encode(encoder, &info) == 0);
        assert(k ? list_mbrc[1] == 0u : list_mbrc[1] == 0x00044432u);
        params.mb_rc = HW_MBRC_DEFAULT;
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        assert(encode(encoder, &info) == 0);
        assert(k ? list_mbrc[1] == 0u : list_mbrc[1] == 0x00044432u);
        OpenIMP_T30_HelixDestroy(encoder);
        encoder = NULL;
    }
    unsetenv("OPENIMP_EPRC_MBRC");
}
#endif

/* the chroma_qp_index_offset (and T21 second_chroma_qp_index_offset) of
 * the PPS of the last IDR access unit (au.rbsp[1]) */
static int32_t pps_chroma_offset(int32_t *second)
{
    Bits bits;
    int32_t offset;

    assert(au.types[1] == 8);
    bits.data = au.rbsp[1];
    bits.offset = 0;
    assert(bits_ue(&bits) == 0u && bits_ue(&bits) == 0u);
    (void)bits_read(&bits, 2);          /* cabac, bottom_field_pic_order */
    assert(bits_ue(&bits) == 0u);       /* one slice group */
    (void)bits_ue(&bits);
    (void)bits_ue(&bits);
    (void)bits_read(&bits, 3);          /* weighted prediction */
    (void)bits_se(&bits);               /* pic_init_qp */
    (void)bits_se(&bits);               /* pic_init_qs */
    offset = bits_se(&bits);
    *second = offset;
    (void)bits_read(&bits, 3);
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    {
        unsigned int list, j;

        assert(bits_read(&bits, 1) == 1u);  /* transform_8x8_mode */
        assert(bits_read(&bits, 1) == 1u);  /* pic_scaling_matrix_present */
        for (list = 0; list < 8u; list++) {
            if (!bits_read(&bits, 1))
                continue;
            {
                int32_t last = 8, next = 8;

                for (j = 0; j < (list < 6u ? 16u : 64u); j++) {
                    if (next)
                        next = (last + bits_se(&bits) + 256) % 256;
                    last = next ? next : last;
                }
            }
        }
        *second = bits_se(&bits);
    }
#endif
    /* rbsp_stop_one_bit, then zeros */
    assert(bits_read(&bits, 1) == 1u);
    while (bits.offset % 8u)
        assert(bits_read(&bits, 1) == 0u);
    assert(bits.offset / 8u == au.rbsp_length[1]);
    return offset;
}

/* IMP_Encoder_SetChnROI (OpenIMP_T30_HelixSetRoi) and
 * IMP_Encoder_SetH264TransCfg (HWEncoderParams.chroma_qp_offset): the OEM
 * EFE ROI words in every command list (T10/T20, T21 unless
 * OPENIMP_T21_ROI=0; T30: as the OEM), the chroma QP offset in the PPS and
 * 0x40120 from the next IDR on (T10: neither) */
static void test_roi_chroma(int t10)
{
    static const uint8_t roi[8][7] = {
        {1, 0, 20, 2, 5, 3, 6},         /* absolute QP 20 */
        {1, 1, (uint8_t)-5, 0, 39, 0, 1}, /* relative -5 */
        {0},
        {1, 1, 8, 10, 12, 20, 22},
        {0},
        {0, 1, 3, 1, 2, 3, 4},          /* disabled, rectangle kept */
        {0},
        {1, 0, 51, 7, 7, 9, 9},
    };
    static const uint8_t none[8][7];
    T30HelixEncoder *encoder;
    HWEncoderParams p;
    PictureInfo info;
    int32_t second;
    int roi_hw, chroma_hw;
    unsigned int i;

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    unsetenv("OPENIMP_T21_ROI");
#endif
    encoder = create(640, 360, 25, 4);
    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 360;
    p.fps_num = T30_FPS(4);
    p.fps_den = 1;
    p.gop_length = 4;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
#if defined(PLATFORM_T20)
    roi_hw = 1;
    chroma_hw = !t10;
#elif defined(PLATFORM_T21)
    roi_hw = 1;                 /* beyond vendor; OPENIMP_T21_ROI=0: off */
    chroma_hw = 1;
#else
    roi_hw = 1;                 /* T30: OEM H264E_T30_SliceInit programs them */
    chroma_hw = 0;
#endif
    (void)t10;
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(pps_chroma_offset(&second) == 0 && second == 0);
    for (i = 0; i < 10u; i++)
        assert(list_roi[i] == 0u);
    assert(!list_chroma_seen || list_chroma == 0u);
    assert(OpenIMP_T30_HelixSetRoi(encoder, roi) == 0);
    p.chroma_qp_offset = -3;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    /* ROI from the next picture; the chroma offset waits for the IDR */
    assert(encode(encoder, &info) == 0 && !info.idr);
    if (roi_hw) {
        /* qp << 2 | rel << 1 | en per region, 6-bit QP field */
        /* Helix_H264_RoiSanitize (src/t30/helix_roi.h) limits the QPs of
         * the picture: absolute inside [max QP - 25, min QP + 25], the
         * spread of all windows at most 25.  Absolute 51 (region 7) ->
         * slice QP + 13: T21 (picture QP 28) 41, T20 (QP 20) 33. */
        if (t10) {
            /* T10 test picture QP 44, no macroblock QP table (every macroblock outside the windows is at
             * the slice QP): absolute 20 kept (44 - 24, inside the 25 steps), the other windows lowered
             * for the 25 spread: relative +8 -> +1, absolute 51 -> 45 */
            assert(list_roi[0] == 0x0700ef51u);
            assert(list_roi[1] == (0x0eu << 8 | 0xb5u << 24));
        } else {
#if defined(PLATFORM_T20)
            assert(list_roi[1] == (0x0eu << 8 | 0x85u << 24));
#elif defined(PLATFORM_T21)
            assert(list_roi[1] == (0x0eu << 8 | 0xa5u << 24));
#else
            /* T30: picture QP 30 -> absolute 51 of region 7 becomes 43 */
            assert(list_roi[1] == (0x0eu << 8 | 0xadu << 24));
#endif
            assert(list_roi[0] == (0x51u | (0xecu | 3u)
                                   << 8 | 0x23u << 24));
        }
        assert(list_roi[2] == 0x06030502u && list_roi[3] == 0x01002700u);
        assert(list_roi[4] == 0u && list_roi[5] == 0x16140c0au);
        assert(list_roi[6] == 0u && list_roi[7] == 0x04030201u);
        assert(list_roi[8] == 0u && list_roi[9] == 0x09090707u);
    } else {
        for (i = 0; i < 10u; i++)
            assert(list_roi[i] == 0u);
    }
    assert(!list_chroma_seen || list_chroma == 0u);
    assert(encode(encoder, &info) == 0 && !info.idr);
    assert(encode(encoder, &info) == 0 && !info.idr);
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(pps_chroma_offset(&second) == (chroma_hw ? -3 : 0));
    assert(second == (chroma_hw ? -3 : 0));
    assert(chroma_hw ? list_chroma_seen && list_chroma == 0x1du
                     : !list_chroma_seen || list_chroma == 0u);
    /* back to 0 and no regions */
    assert(OpenIMP_T30_HelixSetRoi(encoder, none) == 0);
    p.chroma_qp_offset = 12;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 1; i < 4u; i++) {
        assert(encode(encoder, &info) == 0 && !info.idr);
        assert(list_roi[0] == 0u && list_roi[2] == 0u);
        assert(chroma_hw ? list_chroma == 0x1du : list_chroma == 0u);
    }
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(pps_chroma_offset(&second) == (chroma_hw ? 12 : 0) &&
           second == (chroma_hw ? 12 : 0));
    assert(chroma_hw ? list_chroma == 0x0cu : list_chroma == 0u);
    p.chroma_qp_offset = 0;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 0; i < 4u; i++)
        assert(encode(encoder, &info) == 0);
    assert(info.idr && pps_chroma_offset(&second) == 0 && second == 0);
    OpenIMP_T30_HelixDestroy(encoder);
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* OPENIMP_T21_ROI=0: the regions stay out of the T21 command list */
    setenv("OPENIMP_T21_ROI", "0", 1);
    encoder = create(640, 360, 25, 4);
    assert(OpenIMP_T30_HelixSetRoi(encoder, roi) == 0);
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(list_roi[0] == 0u && list_roi[2] == 0u && list_roi[9] == 0u);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T21_ROI");
#endif
}


#if defined(PLATFORM_T20)
/* IMP_Encoder_SetFisheyeEnableStatus (src/fisheye, OEM i264e_icodec_enc): with the flag the application's ROI
 * table is cleared for every picture and region 0 (macroblocks x 0..3, y 0..1) is coded at QP min(QP, 15) on I
 * pictures and at whole seconds of the frame rate; without the flag the table is the application's */
static void test_fisheye(int t10)
{
    static const uint8_t roi[8][7] = { {1, 1, (uint8_t)-4, 0, 39, 0, 22}, {0}, {0}, {0}, {0}, {0}, {0}, {0} };
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int n, regions = 0, flag;

    for (flag = 0; flag < 2u; flag++) {
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = T30_FPS(20);
        params.fps_den = 1;
        params.gop_length = 20;
        params.rc_mode = HW_RC_MODE_FIXQP;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 45;
        params.fisheye = flag;
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        assert(OpenIMP_T30_HelixSetRoi(encoder, roi) == 0);
        for (n = 0; n < 60u; n++) {
            int idr_or_second;

            assert(encode(encoder, &info) == 0);
            idr_or_second = info.idr || n % 25u == 0u;
            if (!flag) {
                /* the application's relative -4 window, no region 0 of ours */
                assert(n == 0u || list_roi[0] == (uint32_t)(((uint8_t)-4 << 2 | 3) & 0xff));
                continue;
            }
            if (idr_or_second) {
                /* qp << 2 | en for region 0, IDR coded at FixQP - 3 = 27, region QP 15: 0x3d; x 0..3, y 0..1 */
                assert(list_roi[0] == 0x3du && list_roi[2] == 0x01000300u);
                assert(list_roi[1] == 0u && list_roi[3] == 0u && list_roi[9] == 0u);
                regions++;
            } else {
                assert(list_roi[0] == 0u && list_roi[2] == 0u && list_roi[3] == 0u);
            }
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    /* IDRs at 0, 20, 40; whole seconds at 0, 25, 50 */
    assert(regions == 5u);
    (void)t10;
}
#endif

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* T21 IMP_Encoder_SetFisheyeEnableStatus (src/fisheye, docs/T21_FISHEYE.md): the vendor's i264e table never reaches the T21
 * hardware.  Without the flag the application's window is programmed (beyond vendor), with it the table is dropped and no region
 * 0 is coded, on I pictures and at whole seconds alike */
static void test_fisheye_t21(void)
{
    static const uint8_t roi[8][7] = { {1, 1, (uint8_t)-4, 0, 39, 0, 22}, {0}, {0}, {0}, {0}, {0}, {0}, {0} };
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int n, flag, late, idrs = 0;

    unsetenv("OPENIMP_T21_ROI");
    for (late = 0; late < 2u; late++)
    for (flag = 0; flag < 2u; flag++) {
        memset(&params, 0, sizeof(params));
        params.width = 640;
        params.height = 360;
        params.fps_num = T30_FPS(20);
        params.fps_den = 1;
        params.gop_length = 20;
        params.rc_mode = HW_RC_MODE_FIXQP;
        params.qp = 30;
        params.min_qp = 20;
        params.max_qp = 45;
        params.fisheye = late ? 0u : flag;      /* late: IMP_Encoder_CreateChn sets the flag after the encoder was made */
        assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
        if (late) {
            params.fisheye = flag;
            assert(OpenIMP_T30_HelixUpdateParams(encoder, &params) == 0);
        }
        assert(OpenIMP_T30_HelixSetRoi(encoder, roi) == 0);
        for (n = 0; n < 60u; n++) {
            unsigned int i;

            assert(encode(encoder, &info) == 0);
            if (info.idr)
                idrs++;
            if (!flag) {
                if (n > 0u)
                    assert(list_roi[0] != 0u);          /* the application's window */
                continue;
            }
            for (i = 0; i < 10u; i++)
                assert(list_roi[i] == 0u);
        }
        OpenIMP_T30_HelixDestroy(encoder);
    }
    assert(idrs == 12u);                                /* IDRs at 0, 20, 40 in all four runs */
}

/* T21 IMP_Encoder_SetH264TransCfg (docs/T21_H264TRANS.md): a value outside -12..12 is coded as -12 or 12 (vendor 1.0.33), a new
 * value is the encoder's own only from the next IDR picture on (the vendor's Get shows the applied value) */
static void test_chroma_clamp_t21(void)
{
    static const int ask[] = { 13, -13, 100, 5 }, want[] = { 12, -12, 12, 5 };
    T30HelixEncoder *encoder = create(640, 360, 25, 4);
    HWEncoderParams p;
    PictureInfo info;
    int32_t second;
    unsigned int k, i;

    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 360;
    p.fps_num = T30_FPS(4);
    p.fps_den = 1;
    p.gop_length = 4;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    assert(encode(encoder, &info) == 0 && info.idr);
    assert(OpenIMP_T30_HelixChromaQpOffset(encoder) == 0);
    for (k = 0; k < 4u; k++) {
        p.chroma_qp_offset = ask[k];
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
        for (i = 0; i < 3u; i++) {
            assert(encode(encoder, &info) == 0 && !info.idr);
            assert(OpenIMP_T30_HelixChromaQpOffset(encoder) == (k ? want[k - 1] : 0));
        }
        assert(encode(encoder, &info) == 0 && info.idr);
        assert(OpenIMP_T30_HelixChromaQpOffset(encoder) == want[k]);
        assert(pps_chroma_offset(&second) == want[k] && second == want[k]);
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

int OpenIMP_T21_PpsWithChromaOffset(bs_t *bits, int offset);

/* the rewritten T21 PPS with offset 0 is the stock one bit for bit */
static void test_t21_pps_rewrite(void)
{
    static const uint8_t stock[] = {
        0xee, 0x3c, 0xe1, 0x00, 0x42, 0x42, 0x00, 0x84, 0x84, 0x04, 0x4c,
        0x52, 0x1b, 0x93, 0xc5, 0x7c, 0x9f, 0x93, 0xf9, 0x3f, 0x27, 0xc9,
        0xe6, 0xe4, 0xc9, 0x24, 0x2c, 0x22, 0x42, 0x90, 0x9c, 0x9e, 0x4f,
        0xaf, 0xc9, 0xfd, 0x7e, 0x4f, 0xaf, 0x27, 0x26, 0xa4, 0xc0,
    };
    uint8_t out[128];
    bs_t bits;

    memset(out, 0, sizeof(out));
    bs_init(&bits, out, sizeof(out));
    assert(OpenIMP_T21_PpsWithChromaOffset(&bits, 0) == 0);
    assert(bs_pos(&bits) == 8 * (int)sizeof(stock));
    assert(!memcmp(out, stock, sizeof(stock)));
}
#endif

#if defined(PLATFORM_T30)
/* OEM T30 picture rate control (src/eprc/eprc_t30.c, the default for CBR,
 * VBR and SMART): every picture's QP is the one a second controller chooses
 * when it is fed the slice sizes, the 25 statistics registers and the
 * channel's cmpx the encoder hands it; OPENIMP_T30_EPRC=0 (the GOP
 * controller) reads no register. */
static void test_t30_eprc(void)
{
    T30HelixEncoder *encoder;
    Eprc30 rc;
    EprcParams p;
    PictureInfo info;
    static uint8_t slice[EPRC30_SLICE_SIZE];
    unsigned int i, j, reads;

    unsetenv("OPENIMP_T30_EPRC");
    /* the encoder against a bare vendor controller: no start floor */
    setenv("OPENIMP_T30_START_FLOOR", "0", 1);
    encoder = create(1280, 720, 25, 25);
    memset(&p, 0, sizeof(p));
    p.rc_mode = EPRC_MODE_CBR;
    p.width = 1280;
    p.height = 720;
    p.gop = 25;
    p.fps_num = 25;
    p.fps_den = 1;
    p.min_qp = 20;
    p.max_qp = 45;
    p.bitrate = 2000;
    p.max_bitrate = 2000;
    p.frm_qp_step = 3;
    p.gop_qp_step = 15;
    p.static_time = 2;
    p.change_pos = 80;
    p.quality = 4;
    p.init_qp = -1;
    assert(EPRC30_Init(&rc, &p, slice) == 0);
    for (i = 0; i < 45u; i++) {
        EprcPicture pic;
        uint32_t regs[EPRC30_STAT_REGS];

        fill_payload(1500u + (i % 7u) * 2500u + (i > 25u ? 20000u : 0u), 30);
        reads = reg_reads;
        assert(encode(encoder, &info) == 0);
        assert(EPRC30_FrameStart(&rc, info.idr, &pic) == 0);
        assert(info.qp == pic.qp);
        assert(reg_reads == reads + EPRC30_STAT_REGS);
        for (j = 0; j < EPRC30_STAT_REGS; j++)
            regs[j] = ((0x13200000u + EPRC30_StatRegs[j]) * 2654435761u) >> 9;
        assert(EPRC30_FrameEnd(&rc, info.slice_bytes, regs,
                               payload_length * 37u, &pic, 1) == 0);
    }
    /* a failed run finishes the started picture without a judge (the
     * controller stays in step), the next picture codes */
    run_result = -1;
    assert(encode(encoder, &info) != 0);
    run_result = 0;
    {
        EprcPicture pic;
        uint32_t regs[EPRC30_STAT_REGS];

        assert(EPRC30_FrameStart(&rc, 0, &pic) == 0);
        for (j = 0; j < EPRC30_STAT_REGS; j++)
            regs[j] = ((0x13200000u + EPRC30_StatRegs[j]) * 2654435761u) >> 9;
        /* the encoder passes its bitstream window and the last table */
        (void)EPRC30_FrameEnd(&rc, allocation(BS_TAG)->size - 256u,
                              regs, payload_length * 37u, &pic, 0);
        reads = reg_reads;
        assert(encode(encoder, &info) == 0);
        assert(EPRC30_FrameStart(&rc, info.idr, &pic) == 0);
        assert(info.qp == pic.qp);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    EPRC30_Free(&rc);

    setenv("OPENIMP_T30_EPRC", "0", 1);
    encoder = create(1280, 720, 25, 10);
    reads = reg_reads;
    for (i = 0; i < 5u; i++)
        assert(encode(encoder, &info) == 0);
    assert(reg_reads == reads);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T30_START_FLOOR");
    unsetenv("OPENIMP_T30_EPRC");
}

/* T30 eprc macroblock rate control in the command list (#217): with it on,
 * every try carries the words EPRC30_MbRcRegs makes of the slice block of a
 * controller fed the same inputs (0x40074 flag bits, 0x40078..0x400c8, the
 * basic-unit block of P slices); off: all zero, no basic-unit block.
 * IMP_Encoder_SetMbRC (HWEncoderParams.mb_rc) switches it from the next
 * picture, HW_MBRC_DEFAULT keeps the current state.  mode: 0 = env unset
 * (the default: on, as the OEM), 1 = OPENIMP_EPRC_MBRC=1, 2 =
 * OPENIMP_EPRC_MBRC=0. */
static void t30_mbrc_case(int mode, int expect_on)
{
    T30HelixEncoder *encoder;
    Eprc30 rc;
    EprcParams p;
    PictureInfo info;
    HWEncoderParams hp;
    static uint8_t slice[EPRC30_SLICE_SIZE];
    unsigned int i, j, k, on_pictures = 0, bu_pictures = 0;

    if (mode == 1)
        setenv("OPENIMP_EPRC_MBRC", "1", 1);
    else if (mode == 2)
        setenv("OPENIMP_EPRC_MBRC", "0", 1);
    else
        unsetenv("OPENIMP_EPRC_MBRC");
    encoder = create(1280, 720, 25, 25);
    memset(&p, 0, sizeof(p));
    p.rc_mode = EPRC_MODE_CBR;
    p.width = 1280;
    p.height = 720;
    p.gop = 25;
    p.fps_num = 25;
    p.fps_den = 1;
    p.min_qp = 20;
    p.max_qp = 45;
    p.bitrate = 2000;
    p.max_bitrate = 2000;
    p.frm_qp_step = 3;
    p.gop_qp_step = 15;
    p.static_time = 2;
    p.change_pos = 80;
    p.quality = 4;
    p.init_qp = -1;
    memset(slice, 0, sizeof(slice));     /* as the encoder's block */
    assert(EPRC30_Init(&rc, &p, slice) == 0);
    for (i = 0; i < 30u; i++) {
        EprcPicture pic;
        Eprc30MbRc m;
        uint32_t regs[EPRC30_STAT_REGS];
        unsigned int before = runs;

        fill_payload(1500u + (i % 7u) * 2500u + (i > 15u ? 20000u : 0u), 30);
        assert(encode(encoder, &info) == 0);
        assert(runs == before + 1u);            /* one try per picture here */
        assert(EPRC30_FrameStart(&rc, info.idr, &pic) == 0);
        assert(info.qp == pic.qp);
        EPRC30_MbRcRegs(slice, !info.idr, &m);
        if (expect_on) {
            int any = 0;

            assert((t30_list_40074 & m.qp_flags) == m.qp_flags);
            assert((t30_list_40074 & 0xffu) == (m.qp_flags & 0xffu));
            for (k = 0; k < EPRC30_MBRC_REGS; k++) {
                assert(t30_list_mbrc[k] == m.reg[k]);
                any |= m.reg[k] != 0u;
            }
            on_pictures += any;
            if (!info.idr && m.bu_on) {
                assert(t30_list_bu_tgt == (m.bu_n > 128u ? 128u : m.bu_n));
                assert(t30_list_bu_regs == 5u);
                bu_pictures++;
            } else {
                assert(t30_list_bu_tgt == 0u && t30_list_bu_regs == 0u);
            }
        } else {
            assert((t30_list_40074 & 0xffu) == 0u);
            for (k = 0; k < EPRC30_MBRC_REGS; k++)
                assert(t30_list_mbrc[k] == 0u);
            assert(t30_list_bu_tgt == 0u && t30_list_bu_regs == 0u);
        }
        for (j = 0; j < EPRC30_STAT_REGS; j++)
            regs[j] = ((0x13200000u + EPRC30_StatRegs[j]) * 2654435761u) >> 9;
        assert(EPRC30_FrameEnd(&rc, info.slice_bytes, regs,
                               payload_length * 37u, &pic, 1) == 0);
    }
    if (expect_on)
        assert(on_pictures > 0u && bu_pictures > 0u);
    /* SetMbRC: the other state from the next picture, DEFAULT keeps it */
    for (k = 0; k < 2u; k++) {
        memset(&hp, 0, sizeof(hp));
        hp.width = 1280;
        hp.height = 720;
        hp.fps_num = 25;
        hp.fps_den = 1;
        hp.gop_length = 10;
        hp.rc_mode = HW_RC_MODE_CBR;
        hp.bitrate = 2000000;
        hp.qp = 30;
        hp.min_qp = 20;
        hp.max_qp = 45;
        hp.mb_rc = k ? HW_MBRC_DEFAULT : (expect_on ? HW_MBRC_OFF : HW_MBRC_ON);
        assert(OpenIMP_T30_HelixUpdateParams(encoder, &hp) == 0);
        fill_payload(1500u, 30);
        assert(encode(encoder, &info) == 0);
        {
            EprcPicture pic;
            Eprc30MbRc m;
            uint32_t regs[EPRC30_STAT_REGS];

            assert(EPRC30_FrameStart(&rc, info.idr, &pic) == 0);
            EPRC30_MbRcRegs(slice, !info.idr, &m);
            for (j = 0; j < EPRC30_MBRC_REGS; j++)
                assert(t30_list_mbrc[j] == (expect_on ? 0u : m.reg[j]));
            for (j = 0; j < EPRC30_STAT_REGS; j++)
                regs[j] = ((0x13200000u + EPRC30_StatRegs[j]) * 2654435761u) >> 9;
            assert(EPRC30_FrameEnd(&rc, info.slice_bytes, regs,
                                   payload_length * 37u, &pic, 1) == 0);
        }
    }
    OpenIMP_T30_HelixDestroy(encoder);
    EPRC30_Free(&rc);
    unsetenv("OPENIMP_EPRC_MBRC");
}

static void test_t30_mbrc(void)
{
    unsetenv("OPENIMP_T30_EPRC");
    /* a bare vendor controller: no start QP, no start floor */
    setenv("OPENIMP_T30_START_FLOOR", "0", 1);
    setenv("OPENIMP_T30_START_QP", "vendor", 1);
    t30_mbrc_case(0, 1);   /* default on, as the OEM */
    t30_mbrc_case(1, 1);
    t30_mbrc_case(2, 0);
    unsetenv("OPENIMP_T30_START_QP");
    unsetenv("OPENIMP_T30_START_FLOOR");
}

static T30HelixEncoder *create_rc(uint32_t width, uint32_t height,
                                  uint32_t fps, uint32_t gop,
                                  uint32_t mode, uint32_t flags)
{
    HWEncoderParams params;
    T30HelixEncoder *encoder = NULL;

    memset(&params, 0, sizeof(params));
    params.width = width;
    params.height = height;
    params.fps_num = fps;
    params.fps_den = 1;
    params.gop_length = gop;
    params.rc_mode = mode;
    params.rc_flags = flags;
    params.bitrate = 2000000;
    params.qp = 30;
    params.min_qp = 20;
    params.max_qp = 45;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    return encoder;
}

/* #366: a frame-rate change in the middle of a GOP (IMP_Encoder_SetChnFrmRate
 * while the channel runs).  Restarting the controller there left its P budget
 * count at 0 at the second P picture (SIGFPE in EPRC30_FrameStart); the OEM
 * i264e latches the change and restarts the controller at the next IDR
 * (i264e_idr_reconfig), which the glue forces on the next picture; GOP 50
 * = 2 s becomes 20 pictures at 10 fps (#367). */
static void test_t30_frmrate_366(void)
{
    T30HelixEncoder *encoder;
    PictureInfo info;
    HWEncoderParams p;
    unsigned int i;

    unsetenv("OPENIMP_T30_EPRC");
    encoder = create(1280, 720, 25, 50);
    fill_payload(1500u, 30);
    for (i = 0; i < 7u; i++) {
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (i == 0u));
    }
    memset(&p, 0, sizeof(p));
    p.width = 1280;
    p.height = 720;
    p.fps_num = T30_FPS(10);
    p.fps_den = 1;
    p.gop_length = 50;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 2000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    for (i = 7u; i < 70u; i++) {
        assert(encode(encoder, &info) == 0);
        assert(info.idr == ((i - 7u) % 20u == 0u));
        assert(OpenIMP_T30_HelixGop(encoder) == 20u);
        assert(info.qp >= 20u && info.qp <= 45u);
    }
    OpenIMP_T30_HelixDestroy(encoder);
}

/* OPENIMP_T30_START_QP (#216, OpenIMP extra, default auto for CBR since b44). */
static void test_t30_start_qp(void)
{
    T30HelixEncoder *encoder;
    PictureInfo info;
    HWEncoderParams p;
    int q2048_25, q2048_15, q1080, q720, i;

    /* the pure mapping */
    assert(t30_start_qp(NULL, 1280, 720, 25, 1, 2000) == 26);   /* auto: 720p = vendor 26 */
    assert(t30_start_qp("", 1280, 720, 25, 1, 2000) == 26);
    assert(t30_start_qp(NULL, 2048, 1536, 15, 1, 2000) == 40);   /* default is auto */
    assert(t30_start_qp(NULL, 0, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("vendor", 1280, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("36", 1280, 720, 25, 1, 2000) == 36);
    assert(t30_start_qp("10", 1280, 720, 25, 1, 2000) == 10);
    assert(t30_start_qp("51", 1280, 720, 25, 1, 2000) == 51);
    assert(t30_start_qp("9", 1280, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("52", 1280, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("abc", 1280, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("30x", 1280, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("auto", 0, 720, 25, 1, 2000) == -1);
    assert(t30_start_qp("auto", 1280, 720, 25, 1, 0) == -1);
    /* auto: the measured converged QPs (T30X b39/b42-b45) */
    q720 = t30_start_qp("auto", 1280, 720, 25, 1, 2000);
    q1080 = t30_start_qp("auto", 1920, 1080, 25, 1, 2000);
    q2048_15 = t30_start_qp("auto", 2048, 1536, 15, 1, 2000);
    q2048_25 = t30_start_qp("auto", 2048, 1536, 25, 1, 2000);
    assert(q720 == 26);
    assert(t30_start_qp("auto", 640, 360, 25, 1, 2000) == 26);
    assert(q2048_25 == 41);                 /* b39/b44/b45: IDR 41 */
    assert(q2048_15 == 40);                 /* b42/b44/b45: IDR 38-40 */
    assert(q1080 == 32);                    /* b43: IDR 32 */
    assert(t30_start_qp("auto", 1920, 1080, 15, 1, 2000) == 29);    /* b43/b45: 28-32 */
    /* monotone in bpp within a class, the large class above the small */
    assert(t30_start_qp("auto", 1920, 1080, 25, 1, 1000) == 33);
    assert(t30_start_qp("auto", 1920, 1080, 25, 1, 1500) >= q1080);
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 1500) >= q2048_25);
    assert(q2048_15 > t30_start_qp("auto", 1920, 1080, 15, 1, 2000));
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 100) == 42);     /* floor */
    assert(t30_start_qp("auto", 320, 240, 25, 1, 3) == 34);          /* floor */
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 200000) == 26);

    /* class boundary: 1920x1088 is small, 1920x1090 large (same bpp, 8 QP apart) */
    assert(t30_start_qp("auto", 1920, 1088, 25, 1, 2000) == 32);
    assert(t30_start_qp("auto", 1920, 1090, 25, 1, 2000) == 40);
    /* NTSC frame rate: 30000/1001 = 30 fps here (bpp 0.0322) */
    assert(t30_start_qp("auto", 1920, 1080, 30000, 1001, 2000) == 32);
    assert(t30_start_qp("auto", 1920, 1080, 30, 1, 2000) == 32);
    /* below 1000 kbit/s (b45 knots); below the first knot a floor */
    assert(t30_start_qp("auto", 1920, 1080, 25, 1, 999) == 33);
    assert(t30_start_qp("auto", 1920, 1080, 25, 1, 512) == 34);     /* b45: IDR 33, P 35 */
    assert(t30_start_qp("auto", 1920, 1080, 25, 1, 128) == 34);
    assert(t30_start_qp("auto", 640, 360, 15, 1, 256) == 28);       /* b45: IDR 27-28 */
    assert(t30_start_qp("auto", 640, 360, 25, 1, 256) == 31);
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 1000) == 42);  /* b45: IDR 42 */
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 4000) == 39);  /* b45: IDR 40 */
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 8000) == 26);  /* top knot */
    assert(t30_start_qp("auto", 2048, 1536, 25, 1, 0) == -1);   /* < 1000 bit/s */

    /* through the encoder: unset = auto (720p 25 fps 2000 kbit/s: 26), "vendor" = controller default,
     * a fixed integer is the first IDR's QP, an invalid value is vendor */
    unsetenv("OPENIMP_T30_EPRC");
    unsetenv("OPENIMP_T30_START_QP");
    encoder = create(1280, 720, 25, 10);
    fill_payload(1500u, 30);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 26);
    OpenIMP_T30_HelixDestroy(encoder);
    setenv("OPENIMP_T30_START_QP", "vendor", 1);
    encoder = create(1280, 720, 25, 10);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 26);
    OpenIMP_T30_HelixDestroy(encoder);
    setenv("OPENIMP_T30_START_QP", "36", 1);
    encoder = create(1280, 720, 25, 10);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 36);
    OpenIMP_T30_HelixDestroy(encoder);
    setenv("OPENIMP_T30_START_QP", "99", 1);
    encoder = create(1280, 720, 25, 10);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 26);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T30_START_QP");
    /* a 1080p25 CBR 2000 channel starts at 32; a bitrate change re-runs the
     * controller init (as the OEM), the next IDR starts at the map value of
     * the NEW bitrate (1000 kbit/s: 33) */
    encoder = create(1920, 1080, 25, 50);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 32);
    memset(&p, 0, sizeof(p));
    p.width = 1920;
    p.height = 1080;
    p.fps_num = 25;
    p.fps_den = 1;
    p.gop_length = 50;
    p.rc_mode = HW_RC_MODE_CBR;
    p.bitrate = 1000000;
    p.qp = 30;
    p.min_qp = 20;
    p.max_qp = 45;
    assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
    OpenIMP_T30_HelixRequestIDR(encoder);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 33);
    OpenIMP_T30_HelixDestroy(encoder);
    /* VBR and SMART: auto as in CBR (from the max bitrate; b45 VBR
     * 2048x1536 25 fps started at 41: 1.6x in the first 0.5 s, vendor 26:
     * 45x), "vendor" = 26, an integer applies */
    encoder = create_rc(1920, 1080, 25, 50, HW_RC_MODE_VBR, 0);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 32);
    OpenIMP_T30_HelixDestroy(encoder);
    encoder = create_rc(1920, 1080, 25, 50, HW_RC_MODE_VBR, HW_RC_FLAG_SMART);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 32);
    OpenIMP_T30_HelixDestroy(encoder);
    setenv("OPENIMP_T30_START_QP", "vendor", 1);
    encoder = create_rc(1920, 1080, 25, 50, HW_RC_MODE_VBR, 0);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 26);
    OpenIMP_T30_HelixDestroy(encoder);
    setenv("OPENIMP_T30_START_QP", "36", 1);
    encoder = create_rc(1920, 1080, 25, 50, HW_RC_MODE_VBR, 0);
    assert(encode(encoder, &info) == 0);
    assert(info.idr && info.qp == 36);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T30_START_QP");
    setenv("OPENIMP_T30_EPRC", "0", 1);
    unsetenv("OPENIMP_T30_START_QP");
    unsetenv("OPENIMP_T30_EPRC");
    /* OPENIMP_T30_START_FLOOR: tiny pictures make the controller lower
     * the P QP by 3 per picture; with the floor (default) the first GOP
     * stays at >= the start QP (1080p25 2000: 32), the next GOP is free */
    for (i = 0; i < 2; i++) {
        unsigned int k, below = 0, below2 = 0;

        if (i)
            setenv("OPENIMP_T30_START_FLOOR", "0", 1);
        fill_payload(200u, 30);
        encoder = create(1920, 1080, 25, 25);
        assert(encode(encoder, &info) == 0 && info.idr && info.qp == 32);
        for (k = 1; k < 25u; k++) {
            assert(encode(encoder, &info) == 0 && !info.idr);
            below += info.qp < 32u;
        }
        assert(encode(encoder, &info) == 0 && info.idr);
        for (k = 1; k < 25u; k++) {
            assert(encode(encoder, &info) == 0 && !info.idr);
            below2 += info.qp < 32u;
        }
        assert(i ? below > 0u : below == 0u);
        assert(below2 > 0u);            /* restored: the application range */
        OpenIMP_T30_HelixDestroy(encoder);
    }
    unsetenv("OPENIMP_T30_START_FLOOR");
    fill_payload(1500u, 30);
    setenv("OPENIMP_T30_EPRC", "0", 1);
}

/* ---- #702: a CABAC I slice of I_PCM macroblocks (H.264 7.3.5, 9.3.4) as
 * the fake VPU output, so the black start stream really decodes ---- */
static const uint8_t pcm_lps[64][4] = {
    {128, 176, 208, 240}, {128, 167, 197, 227}, {128, 158, 187, 216}, {123, 150, 178, 205},
    {116, 142, 169, 195}, {111, 135, 160, 185}, {105, 128, 152, 175}, {100, 122, 144, 166},
    {95, 116, 137, 158}, {90, 110, 130, 150}, {85, 104, 123, 142}, {81, 99, 117, 135},
    {77, 94, 111, 128}, {73, 89, 105, 122}, {69, 85, 100, 116}, {66, 80, 95, 110},
    {62, 76, 90, 104}, {59, 72, 86, 99}, {56, 69, 81, 94}, {53, 65, 77, 89},
    {51, 62, 73, 85}, {48, 59, 69, 80}, {46, 56, 66, 76}, {43, 53, 63, 72},
    {41, 50, 59, 69}, {39, 48, 56, 65}, {37, 45, 54, 62}, {35, 43, 51, 59},
    {33, 41, 48, 56}, {32, 39, 46, 53}, {30, 37, 43, 50}, {29, 35, 41, 48},
    {27, 33, 39, 45}, {26, 31, 37, 43}, {24, 30, 35, 41}, {23, 28, 33, 39},
    {22, 27, 32, 37}, {21, 26, 30, 35}, {20, 24, 29, 33}, {19, 23, 27, 31},
    {18, 22, 26, 30}, {17, 21, 25, 28}, {16, 20, 23, 27}, {15, 19, 22, 25},
    {14, 18, 21, 24}, {14, 17, 20, 23}, {13, 16, 19, 22}, {12, 15, 18, 21},
    {12, 14, 17, 20}, {11, 14, 16, 19}, {11, 13, 15, 18}, {10, 12, 15, 17},
    {10, 12, 14, 16}, {9, 11, 13, 15}, {9, 11, 12, 14}, {8, 10, 12, 14},
    {8, 9, 11, 13}, {7, 9, 11, 12}, {7, 9, 10, 12}, {7, 8, 10, 11},
    {6, 8, 9, 11}, {6, 7, 9, 10}, {6, 7, 8, 9}, {2, 2, 2, 2},
};
static const uint8_t pcm_trans_lps[64] = {
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

typedef struct {
    uint32_t low, range, n, acc;
    int first, outstanding, nbits;
} PcmEnc;

static void pe_raw(PcmEnc *e, int b)
{
    e->acc = (e->acc << 1) | (uint32_t)b;
    if (++e->nbits == 8) {
        assert(e->n < sizeof(payload));
        payload[e->n++] = (uint8_t)e->acc;
        e->acc = 0;
        e->nbits = 0;
    }
}

static void pe_put(PcmEnc *e, int b)
{
    if (e->first)
        e->first = 0;
    else
        pe_raw(e, b);
    for (; e->outstanding > 0; e->outstanding--)
        pe_raw(e, 1 - b);
}

static void pe_renorm(PcmEnc *e)
{
    while (e->range < 256u) {
        if (e->low < 256u) {
            pe_put(e, 0);
        } else if (e->low >= 512u) {
            e->low -= 512u;
            pe_put(e, 1);
        } else {
            e->low -= 256u;
            e->outstanding++;
        }
        e->range <<= 1;
        e->low <<= 1;
    }
}

static void pe_init(PcmEnc *e)
{
    e->low = 0;
    e->range = 510;
    e->first = 1;
    e->outstanding = 0;
}

/* context: state[0] pStateIdx, state[1] valMPS */
static void pe_decision(PcmEnc *e, uint8_t *state, int bin)
{
    uint32_t rlps = pcm_lps[state[0]][(e->range >> 6) & 3u];

    e->range -= rlps;
    if (bin != state[1]) {
        e->low += e->range;
        e->range = rlps;
        if (state[0] == 0)
            state[1] = (uint8_t)(1 - state[1]);
        state[0] = pcm_trans_lps[state[0]];
    } else if (state[0] < 62) {
        state[0]++;
    }
    pe_renorm(e);
}

static void pe_terminate(PcmEnc *e, int bin)
{
    e->range -= 2;
    if (!bin) {
        pe_renorm(e);
        return;
    }
    /* EncodeFlush (9.3.4.5) */
    e->low += e->range;
    e->range = 2;
    pe_renorm(e);
    pe_put(e, (int)((e->low >> 9) & 1u));
    pe_raw(e, (int)((e->low >> 8) & 1u));
    pe_raw(e, 1);
}

static const uint8_t *pcm_map(uint32_t address)
{
    if (address >= 0x10000000u && address < 0x14000000u)
        return (const uint8_t *)(uintptr_t)(frame_virt + (address - 0x10000000u));
    return (const uint8_t *)(uintptr_t)address;        /* fake rmem: phys = mapping */
}

static void pcm_slice(uint32_t luma_address, uint32_t chroma_address, uint32_t qp)
{
    /* I slice mb_type contexts 3..5 (m, n of Table 9-12) */
    static const int mn[3][2] = { {20, -15}, {2, 54}, {3, 74} };
    const uint8_t *luma = pcm_map(luma_address);
    const uint8_t *chroma = pcm_map(chroma_address);
    uint32_t mbw = pcm_w / 16u, mbh = pcm_h16 / 16u, x, y, r, c;
    uint8_t ctx[3][2];
    PcmEnc e;
    int i;

    assert(luma && chroma && frame_virt);
    for (i = 0; i < 3; i++) {
        int pre = ((mn[i][0] * (int)(qp > 51u ? 51u : qp)) >> 4) + mn[i][1];

        pre = pre < 1 ? 1 : pre > 126 ? 126 : pre;
        ctx[i][0] = (uint8_t)(pre <= 63 ? 63 - pre : pre - 64);
        ctx[i][1] = (uint8_t)(pre > 63);
    }
    memset(&e, 0, sizeof(e));
    pe_init(&e);
    for (y = 0; y < mbh; y++)
        for (x = 0; x < mbw; x++) {
            /* mb_type I_PCM: bin 0 = 1 (ctxIdxInc: neighbours not I_NxN),
             * bin 1 = terminate 1, then flush, alignment, samples */
            pe_decision(&e, ctx[(x > 0u) + (y > 0u)], 1);
            pe_terminate(&e, 1);
            while (e.nbits)
                pe_raw(&e, 0);
            for (r = 0; r < 16u; r++)
                for (c = 0; c < 16u; c++) {
                    uint8_t v = luma[(y * 16u + r) * pcm_w + x * 16u + c];

                    for (i = 7; i >= 0; i--)
                        pe_raw(&e, (v >> i) & 1);
                }
            for (i = 0; i < 2; i++)
                for (r = 0; r < 8u; r++)
                    for (c = 0; c < 8u; c++) {
                        uint8_t v = chroma[(y * 8u + r) * pcm_w + (x * 8u + c) * 2u + (uint32_t)i];
                        int b;

                        for (b = 7; b >= 0; b--)
                            pe_raw(&e, (v >> b) & 1);
                    }
            pe_init(&e);
            pe_terminate(&e, x + 1u == mbw && y + 1u == mbh);  /* end_of_slice_flag */
        }
    while (e.nbits)             /* the flush wrote the stop bit */
        pe_raw(&e, 0);
    payload_length = e.n;
}

static unsigned int live_allocations(void)
{
    unsigned int i, n = 0;

    for (i = 0; i < 16u; i++)
        n += allocations[i].mapping != NULL;
    return n;
}

/* the reconstruction buffer whose chroma plane the last RUN read (#702) */
static const FakeAllocation *bs_input_ref(uint32_t luma_size)
{
    unsigned int i;

    for (i = 0; i < 16u; i++)
        if (allocations[i].mapping && !strcmp(allocations[i].tag, "t30-helix-ref") &&
            run_raw_c == (uint32_t)(uintptr_t)allocations[i].mapping + luma_size)
            return &allocations[i];
    return NULL;
}

/* OPENIMP_T30_BLACK_START (#216, default on): black pictures until the
 * picture settled, then a live IDR with a fresh controller.  #702: no
 * buffer of its own (the black IDR reads the idle reconstruction buffer,
 * the black P pictures are all-skip slices), the frame is only read. */
static void t30_bs_fill(uint8_t *f, uint32_t w, uint32_t h16, uint8_t y,
                        uint8_t c)
{
    memset(f, y, (size_t)w * h16);
    memset(f + (size_t)w * h16, c, (size_t)w * h16 / 2u);
}

/* #702: encode a black start with I_PCM pictures from the fake VPU, decode
 * the stream with ffmpeg (errors fatal) and compare every picture: `black`
 * black pictures (Y 16, UV 128), then the live IDR equal to its input.
 * Returns the number of pictures decoded. */
static unsigned int t30_bs_decode(const HWEncoderParams *params,
                                  unsigned int black)
{
    const uint32_t dw = params->width, dh = params->height;
    const uint32_t dh16 = (dh + 15u) & ~15u;
    const size_t dsize = (size_t)dw * dh16 * 3u / 2u;
    const size_t osize = (size_t)dw * dh * 3u / 2u;
    char dump[] = "/tmp/helix702-XXXXXX";
    char cmd[512], yuv[64];
    uint8_t *frame = malloc(dsize), *live = malloc(dsize);
    uint8_t *out = malloc((black + 2u) * osize);
    T30HelixEncoder *encoder = NULL;
    PictureInfo info;
    unsigned int i, runs0;
    uint32_t k, x, y;
    size_t got;
    FILE *f;
    int fd = mkstemp(dump);

    assert(fd >= 0 && frame && live && out);
    close(fd);
    for (k = 0; k < dw * dh16; k++)                 /* a live gradient */
        live[k] = (uint8_t)(32u + (k % dw) / 2u + (k / dw) / 4u);
    for (; k < dsize; k += 2u) {
        live[k] = (uint8_t)(100u + (k % dw) / 8u);
        live[k + 1u] = (uint8_t)(150u - ((k - dw * dh16) / dw) / 4u);
    }
    frame_virt = (uint32_t)(uintptr_t)frame;
    run_pcm = 1;
    pcm_w = dw;
    pcm_h16 = dh16;
    setenv("HELIX_TEST_DUMP", dump, 1);
    assert(OpenIMP_T30_HelixCreate(&encoder, params) == 0);
    runs0 = runs;
    /* black pictures: a picture that keeps changing, the live gradient
     * last (the bound) or twice (settled) */
    for (i = 0; i < black; i++) {
        if (i + 1u == black)
            memcpy(frame, live, dsize);
        else
            t30_bs_fill(frame, dw, dh16, (uint8_t)(60u + 30u * i), 128);
        assert(encode(encoder, &info) == 0 && info.idr == (i == 0u));
        if (i == 0u)
            runs0 = runs;       /* the IDR may be coded again (eprc) */
        assert(i == 0u || (info.qp == 0u && info.slice_bytes < 60u));
        assert(runs == runs0);  /* the all-skip pictures do not run */
    }
    assert(encode(encoder, &info) == 0 && info.idr);    /* live */
    assert(runs > runs0);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("HELIX_TEST_DUMP");
    run_pcm = 0;
    frame_virt = 0;
    snprintf(yuv, sizeof(yuv), "%s.yuv", dump);
    snprintf(cmd, sizeof(cmd),
             "ffmpeg -nostdin -v error -xerror -err_detect explode -i %s "
             "-fps_mode passthrough -f rawvideo -pix_fmt yuv420p -y %s",
             dump, yuv);
    assert(system(cmd) == 0);
    f = fopen(yuv, "rb");
    assert(f);
    got = fread(out, 1, (black + 2u) * osize, f);
    fclose(f);
    assert(got == (black + 1u) * osize);
    for (i = 0; i < black; i++) {
        const uint8_t *p = out + i * osize;

        for (k = 0; k < dw * dh; k++)
            assert(p[k] == 16u);
        for (; k < osize; k++)
            assert(p[k] == 128u);
    }
    {
        const uint8_t *p = out + black * osize;

        for (y = 0; y < dh; y++)
            for (x = 0; x < dw; x++)
                assert(p[y * dw + x] == live[y * dw + x]);
        for (y = 0; y < dh / 2u; y++)
            for (x = 0; x < dw / 2u; x++) {
                assert(p[dw * dh + y * (dw / 2u) + x] ==
                       live[dw * dh16 + y * dw + 2u * x]);
                assert(p[dw * dh * 5u / 4u + y * (dw / 2u) + x] ==
                       live[dw * dh16 + y * dw + 2u * x + 1u]);
            }
    }
    remove(yuv);
    remove(dump);
    free(frame);
    free(live);
    free(out);
    return black + 1u;
}

static void test_t30_black_start(void)
{
    const uint32_t w = 640, h = 360, h16 = 368;
    const uint32_t chroma = 0x10000000u + w * h16;
    uint8_t a[T30_BLACK_START_SAMPLES], b[T30_BLACK_START_SAMPLES];
    const size_t fsize = (size_t)w * h16 * 3u / 2u;
    T30BlackStart bs;
    T30HelixEncoder *encoder;
    PictureInfo info;
    const FakeAllocation *ref;
    uint8_t *frame, *copy;
    uint32_t k;
    unsigned int i, n0, n1, runs0;

    /* the pure parts */
    assert(t30_black_start_wanted(NULL) && t30_black_start_wanted("1") &&
           !t30_black_start_wanted("0"));
    assert(t30_black_start_limit(25, 1) == 8u);
    assert(t30_black_start_limit(15, 1) == 7u);         /* 0.47 s */
    assert(t30_black_start_limit(30000, 1001) == 8u);
    assert(t30_black_start_limit(5, 1) == 2u);
    assert(t30_black_start_limit(1, 1) == 1u);
    assert(t30_black_start_limit(25, 0) == 1u);
    frame = malloc((size_t)w * h16 * 3u / 2u);
    assert(frame);
    t30_bs_fill(frame, w, h16, 90, 120);
    t30_black_start_sample(frame, frame + w * h16, w, w, h, a);
    for (k = 0; k < T30_BLACK_START_SAMPLES; k++)
        assert(a[k] == (k < 256u ? 90u : 120u));
    memset(b, 91, sizeof(b));
    memcpy(b + 256, a + 256, T30_BLACK_START_SAMPLES - 256u);
    assert(t30_black_start_diff16(a, b) == 11u);        /* 256/384 level */
    memset(b, 92, 256);
    assert(t30_black_start_diff16(a, b) == 21u);        /* 1.33: settled */
    memset(b, 93, 256);
    assert(t30_black_start_diff16(a, b) == 32u);        /* 2.0: not */
    t30_black_start_reset(&bs, 1);
    assert(t30_black_start_step(&bs, a, 25, 1) == 1);   /* no previous */
    assert(t30_black_start_step(&bs, a, 25, 1) == 0 && !bs.active);
    assert(t30_black_start_step(&bs, a, 25, 1) == 0);   /* over */
    t30_black_start_reset(&bs, 0);
    assert(t30_black_start_step(&bs, a, 25, 1) == 0);

    unsetenv("OPENIMP_T30_EPRC");
    unsetenv("OPENIMP_T30_START_QP");
    unsetenv("OPENIMP_T30_BLACK_START");
    frame_virt = (uint32_t)(uintptr_t)frame;
    copy = malloc(fsize);
    assert(copy);
    hs_parse = 1;               /* the all-skip pictures carry their own payload */
    /* settles at picture 2: black IDR, black all-skip P, live IDR (#702:
     * no buffer of its own, the frame only read) */
    n0 = live_allocations();
    encoder = create(w, h, 25, 50);
    n1 = live_allocations();
    t30_bs_fill(frame, w, h16, 60, 128);
    memcpy(copy, frame, fsize);
    runs0 = runs;
    assert(encode(encoder, &info) == 0 && info.idr && info.frame_num == 0u);
    assert(runs == runs0 + 1u && !memcmp(frame, copy, fsize));
    assert(live_allocations() == n1 && !allocation("t30-helix-black"));
    ref = bs_input_ref(w * h16);        /* the idle reconstruction buffer */
    assert(ref && ref->size == w * h16 * 3u / 2u);
    for (k = 0; k < w * h16; k += 997u)
        assert(((const uint8_t *)ref->mapping)[k] == 16u);
    for (k = w * h16; k < ref->size; k += 499u)
        assert(((const uint8_t *)ref->mapping)[k] == 128u);
    t30_bs_fill(frame, w, h16, 80, 128);                /* AE still moving */
    memcpy(copy, frame, fsize);
    assert(encode(encoder, &info) == 0 && !info.idr);
    assert(info.frame_num == 1u && info.qp == 0u && !info.reorder && !info.mmco);
    assert(runs == runs0 + 1u);         /* all-skip: the VPU does not run */
    assert(!memcmp(frame, copy, fsize));
    t30_bs_fill(frame, w, h16, 81, 128);                /* settled */
    assert(encode(encoder, &info) == 0 && info.idr && info.frame_num == 0u);
    assert(info.idr_pic_id == 1u && runs == runs0 + 2u);
    assert(run_raw_c == chroma && live_allocations() == n1);
    assert(info.qp == 26);      /* fresh controller: the start QP (auto, 360p = 26) */
    for (i = 0; i < 3u; i++) {
        t30_bs_fill(frame, w, h16, (uint8_t)(10u + 40u * i), 128);
        assert(encode(encoder, &info) == 0 && !info.idr);
        assert(run_raw_c == chroma && info.frame_num == i + 1u && info.qp);
    }
    OpenIMP_T30_HelixDestroy(encoder);
    assert(live_allocations() == n0);
    /* never settles: the bound, 8 black pictures at 25 fps, 7 at 15 fps;
     * one VPU run (the black IDR), frame_num 0..limit-1 */
    for (k = 25; k >= 15u; k -= 10u) {
        uint32_t limit = t30_black_start_limit(k, 1);

        encoder = create(w, h, k, 50);
        runs0 = runs;
        for (i = 0; i < limit; i++) {
            t30_bs_fill(frame, w, h16, (uint8_t)(20u + 20u * i), 128);
            assert(encode(encoder, &info) == 0 && info.idr == (i == 0u));
            assert(info.frame_num == i && runs == runs0 + 1u);
            assert(live_allocations() == n1);
        }
        t30_bs_fill(frame, w, h16, 250, 128);
        assert(encode(encoder, &info) == 0 && info.idr && runs == runs0 + 2u);
        assert(run_raw_c == chroma);
        assert(info.qp == 26);  /* not the QP the controller reached on black */
        OpenIMP_T30_HelixDestroy(encoder);
    }
    /* destroyed during the black start: nothing leaks */
    encoder = create(w, h, 25, 50);
    assert(encode(encoder, &info) == 0 && live_allocations() == n1);
    t30_bs_fill(frame, w, h16, 120, 128);
    assert(encode(encoder, &info) == 0 && !info.idr);   /* destroyed after an all-skip P */
    OpenIMP_T30_HelixDestroy(encoder);
    assert(live_allocations() == n0);
    /* off: live from picture 0 */
    setenv("OPENIMP_T30_BLACK_START", "0", 1);
    encoder = create(w, h, 25, 50);
    runs0 = runs;
    assert(encode(encoder, &info) == 0 && info.idr && run_raw_c == chroma);
    assert(encode(encoder, &info) == 0 && !info.idr && run_raw_c == chroma);
    assert(runs == runs0 + 2u && info.qp);
    OpenIMP_T30_HelixDestroy(encoder);
    unsetenv("OPENIMP_T30_BLACK_START");
    /* no mapping (frame without virAddr): live as before */
    frame_virt = 0;
    encoder = create(w, h, 25, 50);
    assert(encode(encoder, &info) == 0 && info.idr && run_raw_c == chroma);
    OpenIMP_T30_HelixDestroy(encoder);

    /* the stream decodes (ffmpeg on the host, when installed): the fake
     * VPU codes its input as I_PCM, so the decoded pictures are what the
     * VPU read: black IDR + all-skip P (black) + the live IDR, for the
     * plain GOP and under the HSkip structures (long-term references) */
    if (system("command -v ffmpeg >/dev/null 2>&1") == 0) {
        HWEncoderParams p;
        unsigned int type, pictures = 0;

        free(frame);
        frame = NULL;
        memset(&p, 0, sizeof(p));
        p.width = 320;
        p.height = 180;
        p.fps_num = 25;
        p.fps_den = 1;
        p.gop_length = 50;
        p.rc_mode = HW_RC_MODE_CBR;
        p.bitrate = 2000000;
        p.qp = 30;
        p.min_qp = 20;
        p.max_qp = 45;
        pictures += t30_bs_decode(&p, 3u);
        for (type = 1; type <= 4u; type++) {
            t30_hs_params(&p, 8u, 2);
            p.width = 320;
            p.height = 180;
            p.hskip_type = type;
            p.hskip_m = 4;
            p.hskip_n = 2;
            p.hskip_flags = HW_HSKIP_SET;
            pictures += t30_bs_decode(&p, 4u);   /* 8 fps: 4 black at most */
        }
        printf("T30 black start: %u pictures (black IDR, all-skip P, live "
               "IDR; plain and HSkip 1..4) decode with ffmpeg, exact\n",
               pictures);
    } else {
        printf("T30 black start: ffmpeg not installed, decode check skipped\n");
    }
    hs_parse = 0;
    frame_virt = 0;
    free(copy);
    free(frame);
    setenv("OPENIMP_T30_EPRC", "0", 1);
}
#endif

#if defined(HELIX_VENDOR_GOP)
/* #367: IDR pictures under SetChnFrmRate / SetGOPSize at run time against
 * the vendor glue (tools/eprc_t30_oracle.py LIB --h264-reconf --gop >
 * tests/t30/t30_gop_vectors.txt): the new GOP and rate are latched and
 * apply at the next IDR, CreateChn rounds the GOP up to a multiple of the rate, a new rate keeps its whole seconds
 * and a GOP asked for is rounded up to a multiple of the rate.  The
 * parameters go in before every picture, as codec-t40.c does.
 * #1001: an 'S num den' line gives the sensor rate of the scenarios after
 * it; the encoder then gets min(sensor, channel rate) as
 * p2_t2x_enc_rate_poll hands it over (t2x_enc_rate_pick), and every change
 * must be an 'R picture num den' line of the vendor glue. */
static void test_t30_gop_vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[4096];
    unsigned int scenarios = 0, rate_checks = 0;
    unsigned int src_num = 0, src_den = 0;

    assert(f);
    unsetenv("OPENIMP_T30_EPRC");
    unsetenv("OPENIMP_HELIX_VENDOR_GOP");   /* T20/T21: the vendor glue on */
    fill_payload(1500u, 30);
    while (fgets(line, sizeof(line), f)) {
        HWEncoderParams p;
        T30HelixEncoder *encoder = NULL;
        PictureInfo info;
        unsigned int num, den, gop, pics, i, n = 0, nr = 0, r_used = 0;
        unsigned int ev_pic[16], ev_a[16], ev_b[16];
        unsigned int r_pic[16], r_num[16], r_den[16];
        unsigned int chn_num, chn_den, enc_num, enc_den;
        char ev_kind[16];
        long pos;
        char *c;

        if (sscanf(line, "S %u %u", &src_num, &src_den) == 2)
            continue;
        if (sscanf(line, "G %u %u %u %u", &num, &den, &gop, &pics) != 4)
            continue;
        for (;;) {
            pos = ftell(f);
            if (!fgets(line, sizeof(line), f))
                assert(0);
            if (line[0] == 'R') {
                assert(nr < 16u);
                assert(sscanf(line, "R %u %u %u", &r_pic[nr], &r_num[nr],
                              &r_den[nr]) == 3);
                nr++;
                continue;
            }
            if (line[0] != 'E')
                break;
            assert(n < 16u);
            ev_b[n] = 0;
            assert(sscanf(line, "E %u %c %u %u", &ev_pic[n], &ev_kind[n],
                          &ev_a[n], &ev_b[n]) >= 3);
            n++;
        }
        (void)pos;
        assert(line[0] == 'I');
        memset(&p, 0, sizeof(p));
        p.width = 640;
        p.height = 360;
        p.fps_num = num;
        p.fps_den = den;
        p.gop_length = gop;
        p.rc_mode = HW_RC_MODE_CBR;
        p.bitrate = 1000000;
        p.qp = 30;
        p.min_qp = 20;
        p.max_qp = 45;
        assert(OpenIMP_T30_HelixCreate(&encoder, &p) == 0);
        chn_num = enc_num = num;
        chn_den = enc_den = den;
        c = line + 1;
        for (i = 0; i < pics; i++) {
            unsigned int k, next_idr;

            for (k = 0; k < n; k++) {
                if (ev_pic[k] != i)
                    continue;
                if (ev_kind[k] == 'r') {
                    chn_num = p.fps_num = ev_a[k];
                    chn_den = p.fps_den = ev_b[k];
                } else {
                    p.gop_length = ev_a[k];     /* as AL_Codec_Encode_SetGopParam */
                    p.gop_requests++;
                }
            }
            if (src_num) {
                uint32_t en, ed;

                assert(t2x_enc_rate_pick(src_num, src_den, chn_num, chn_den,
                                         &en, &ed));
                if ((uint64_t)en * enc_den != (uint64_t)enc_num * ed) {
                    if (r_used >= nr || r_pic[r_used] != i ||
                        (uint64_t)r_num[r_used] * ed !=
                        (uint64_t)en * r_den[r_used]) {
                        fprintf(stderr, "gop vectors: scenario %u picture %u: "
                                "encoder rate %u/%u, vendor %s\n", scenarios,
                                i, en, ed, r_used < nr ? "other" : "none");
                        assert(0);
                    }
                    r_used++;
                    rate_checks++;
                    enc_num = en;
                    enc_den = ed;
                }
                p.fps_num = enc_num;
                p.fps_den = enc_den;
            }
            assert(OpenIMP_T30_HelixUpdateParams(encoder, &p) == 0);
            assert(encode(encoder, &info) == 0);
            while (*c == ' ')
                c++;
            next_idr = *c ? (unsigned int)strtoul(c, NULL, 10) : ~0u;
            if (info.idr != (i == next_idr)) {
                fprintf(stderr, "gop vectors: scenario %u picture %u: IDR %d, "
                        "vendor %d\n", scenarios, i, info.idr, i == next_idr);
                assert(0);
            }
            if (info.idr)
                (void)strtoul(c, &c, 10);
        }
        OpenIMP_T30_HelixDestroy(encoder);
        if (r_used != nr) {
            fprintf(stderr, "gop vectors: scenario %u: %u vendor rates, %u "
                    "here\n", scenarios, nr, r_used);
            assert(0);
        }
        scenarios++;
    }
    fclose(f);
    assert(scenarios > 0u);
    setenv("OPENIMP_T30_EPRC", "0", 1);
    setenv("OPENIMP_HELIX_VENDOR_GOP", "0", 1);
    fill_payload(5000, 30);
    printf("T30 GOP vectors: %u scenarios equal (%u encoder rates)\n",
           scenarios, rate_checks);
}

#if defined(PLATFORM_T30)
/* #367: CreateChn rounds the GOP up to a multiple of the rate; only a later
 * rate change under one second makes the vendor glue's GOP 0 (its
 * i264e_ratecontrol_init then divides by 0); OpenIMP keeps the GOP. */
static void test_t30_short_gop(void)
{
    T30HelixEncoder *encoder = create(640, 360, 25, 10);
    PictureInfo info;
    unsigned int i;

    for (i = 0; i < 25u; i++) {
        assert(encode(encoder, &info) == 0);
        assert(info.idr == (i % 10u == 0u));
    }
    assert(OpenIMP_T30_HelixGop(encoder) == 10u);
    OpenIMP_T30_HelixDestroy(encoder);
    /* GetGOPSize before the first picture: the CreateChn GOP of the glue */
    assert(OpenIMP_T30_GopCreate(30u, 25u, 1u) == 50u);   /* T30X device b59 */
    assert(OpenIMP_T30_GopCreate(50u, 25u, 1u) == 50u);
    assert(OpenIMP_T30_GopCreate(60u, 25u, 1u) == 75u);
    assert(OpenIMP_T30_GopCreate(30u, 15u, 1u) == 30u);
    assert(OpenIMP_T30_GopCreate(10u, 25u, 1u) == 25u);
    assert(OpenIMP_T30_GopCreate(10u, 10u, 1u) == 10u);
}
#else
/* #367, T20 3.12.0 / T21 1.0.33: CreateChn rounds the GOP up to a multiple of
 * the reduced rate (T20 of num * den, T21 of num; 25/1 for a rate of 0) and
 * hands it to i264e as it is.  The device values are in the vector files
 * (apitest case gopfps, vendor libimp on a camera). */
static void test_t2x_gop_create(void)
{
    assert(OpenIMP_T30_GopCreate(20u, 15u, 1u) == 30u);
    assert(OpenIMP_T30_GopCreate(30u, 15u, 1u) == 30u);
    assert(OpenIMP_T30_GopCreate(30u, 25u, 1u) == 50u);
    assert(OpenIMP_T30_GopCreate(10u, 25u, 1u) == 25u);   /* no whole-second truncation */
    assert(OpenIMP_T30_GopCreate(30u, 0u, 0u) == 50u);    /* rate 0: 25/1 */
    assert(OpenIMP_T30_GopCreate(30u, 30u, 2u) == 30u);   /* reduced: 15/1 */
#if defined(PLATFORM_T20)
    assert(OpenIMP_T30_GopCreate(40u, 15u, 2u) == 60u);   /* measured: 15/2, GOP 40 -> 60 */
#else
    assert(OpenIMP_T30_GopCreate(40u, 15u, 2u) == 45u);
#endif
    printf("T2x GOP create: equal\n");
}
#endif
#endif

int main(int argc, char **argv)
{
    unsigned int i;

    (void)argc;
    (void)argv;
    /* Keep every heap block below 4 GiB for the 32-bit address fields. */
    mallopt(M_MMAP_THRESHOLD, 1 << 30);
    /* T20/T21: the checks below use GOPs shorter than a second, which the vendor
     * glue rounds up (#367); they run with the GOP applied as given */
    setenv("OPENIMP_HELIX_VENDOR_GOP", "0", 1);
#if defined(PLATFORM_T30)
    setenv("OPENIMP_T30_EPRC", "0", 1);    /* the checks before test_t30_eprc are of the GOP controller */
#endif
    fill_payload(5000, 30);
    test_gop_and_failures();
    test_failure_count_and_input_size();
    test_runtime_parameters();
    test_large_frame_level();
    test_dma_footprint();
    test_references_not_zeroed();
    test_bottom_padding();
    test_unaligned_width_rejected();
    test_color2grey();
    test_roi_chroma(0);
#if defined(PLATFORM_T30)
    test_t30_eprc();
    test_t30_mbrc();
    test_t30_start_qp();
    test_t30_frmrate_366();
    test_t30_black_start();
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    test_t21_pps_rewrite();
    test_eprc();
    test_mean_motion();
    test_eprc_runtime_hskip();
    test_t21_hskip();
    test_eprc_mbrc();
    test_fisheye_t21();
    test_chroma_clamp_t21();
#endif
#if defined(PLATFORM_T30)
    test_t30_hskip();
    test_t30_sps_num_ref();
    test_t30_hs_sps_atomic();
    test_t30_hskip_nomem();
    test_t30_fixqp();
    test_t30_short_gop();
#else
    test_t2x_gop_create();
#endif
#if defined(HELIX_VENDOR_GOP)
    if (argc > 1)
        test_t30_gop_vectors(argv[1]);
#endif
#if defined(PLATFORM_T30)
    test_t30_me_window();
#endif
#if !defined(PLATFORM_T20)
    test_eprc_superframe();
#endif
#if defined(PLATFORM_T20)
    test_t20_fixqp();
    test_t20_rate_control();
    test_t10_rate_control();
    test_t20_superframe();
    setenv("OPENIMP_HELIX_SOC", "t10", 1);
    test_roi_chroma(1);
    test_fisheye(1);
    unsetenv("OPENIMP_HELIX_SOC");
    test_fisheye(0);
#endif
    /* nothing leaks; the shared bitstream buffer is kept for the process */
    for (i = 0; i < 16u; i++)
        assert(!allocations[i].mapping ||
               !strcmp(allocations[i].tag, "helix-bs"));
#if defined(PLATFORM_T20)
    printf("T20 Helix encoder tests passed (%u runs)\n", runs);
#elif defined(PLATFORM_T21)
    printf("T21 Helix encoder tests passed (%u runs)\n", runs);
#else
    printf("T30 Helix encoder tests passed (%u runs)\n", runs);
#endif
    return 0;
}
