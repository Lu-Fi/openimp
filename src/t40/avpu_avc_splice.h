#ifndef OPENIMP_AVPU_AVC_SPLICE_H
#define OPENIMP_AVPU_AVC_SPLICE_H

/*
 * H.264 CAVLC slice-header splice of the T31 / T40 / T41 AVPU (#2248).
 *
 * CABAC slice data starts on a byte boundary (cabac_alignment_one_bit), so
 * the host writes the whole header and the entropy stage appends whole
 * bytes.  CAVLC slice data continues at the next bit.  The vendor
 * GenerateAvcSliceHeader (SliceHdrWriter.c.o: T31 1.1.6 0x16c4, T40 1.3.1
 * 0x145c, T41 1.2.5 0x1d54) therefore hands the last 16 + (bits & 7) header
 * bits to Enc2, which emits them in front of the slice data:
 * - bit count: SliceParam +0xf8 / +0x100 / +0xf3 (T31 / T40 / T41), 0 for
 *   CABAC; the whole header when it is shorter than 24 bits;
 * - tail: +0x100 / +0x108 / +0xf8, BE32(p[-1..2]) >> (8 - (bits & 7)) with p
 *   = the payload start (stream offset 0x220);
 * - host-written prefix: everything before those tail bytes.
 * SliceParamToCmdRegsEnc2 packs the count into bits 28:24 and the tail into
 * the next word (T31 / T40 words 0x1e / 0x1f), or both into one word
 * (T41 0x814, tail 23:0; SliceParamToCmdRegsEnc1 0xe7c-0xeb0 packs the same
 * word at 0x18, which is the one the T41 core uses).
 */
#include <stdint.h>

typedef struct AvpuAvcSplice {
    uint32_t prefix_end; /* end of the host-written part in the buffer */
    uint32_t tail_bytes; /* bytes behind it which Enc2 writes itself */
    uint32_t bits;       /* header bits in word, right-aligned */
    uint32_t word;
} AvpuAvcSplice;

/* nal_end = end of the escaped slice NAL (header bits zero-padded, no stop
 * bit) in buf, slice_bits = header length without the NAL header byte.
 * Returns 0 when there is nothing valid to splice. */
static inline int avpu_avc_cavlc_splice(const uint8_t *buf, uint32_t nal_end,
                                        uint32_t slice_bits,
                                        AvpuAvcSplice *out)
{
    const uint8_t *p;

    /* No AVC header is shorter; the vendor word needs a 2..3 byte tail. */
    if (slice_bits < 17u || nal_end < 4u)
        return 0;

    out->bits = slice_bits < 24u ? slice_bits : 16u + (slice_bits & 7u);
    out->tail_bytes = (out->bits + 7u) >> 3;
    out->prefix_end = nal_end - out->tail_bytes;
    p = buf + out->prefix_end;
    out->word = (((uint32_t)p[-1] << 24) | ((uint32_t)p[0] << 16) |
                 ((uint32_t)p[1] << 8) |
                 (out->tail_bytes > 2u ? p[2] : 0u)) >>
                (8u - (slice_bits & 7u));
    return 1;
}

/* T31 / T40 Enc2 words 0x1c (bit 10 = CABAC), 0x1e and 0x1f. */
static inline void avpu_avc_cavlc_enc2_words(uint32_t *cmd, uint32_t bits,
                                             uint32_t word)
{
    cmd[0x1c] &= ~0x00000400u;
    cmd[0x1e] = (cmd[0x1e] & 0xe0ffffffu) | ((bits & 0x1fu) << 24);
    cmd[0x1f] = word;
}

/* T41 word 6 (0x18) and entropy block word 5 (0x814). */
static inline uint32_t avpu_avc_cavlc_t41_word(uint32_t bits, uint32_t word)
{
    return ((bits & 0x1fu) << 24) | (word & 0x00ffffffu);
}

#endif
