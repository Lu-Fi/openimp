/*
 * #2248: H.264 CAVLC slice-header splice of the T31 / T40 / T41 AVPU.
 *
 * vendor[]: the unmodified vendor GenerateAvcSliceHeader (SliceHdrWriter.c.o
 * of the SDK libimp.a: T31 1.1.6, T40 1.3.1, T41 1.2.5) run in an emulator
 * with the CAVLC channel, encode1 argument 6 = 1; all three libraries give
 * the same values.  nal = the slice NAL with the header tail, bits / word =
 * the SliceParam fields which SliceParamToCmdRegsEnc2 packs.  Header lengths
 * 0..7 bits beyond a byte, I and P (the 5-bit frame_num rows give the odd
 * lengths; OpenIMP writes 4 bits like the vendor SPS).
 *
 * Every row goes through the splice helper, the 4-bit rows also through the
 * real codec-t40.c header writer and command builder.  The CABAC streams and
 * commands are pinned to the values of before #2248.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/codec-t40.c"

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

struct row {
    int idr, fn_bits;
    uint32_t frame_num, poc, idr_pic_id;
    int qp_delta;
    uint32_t slice_bits, bits, word;
    const char *nal;
};

static const struct row vendor[] = {
    { 0, 4,  1, 0x002, 0,   0, 28, 20, 0x0e2010dbu, "0000000121e2010db0" },
    { 0, 5,  1, 0x002, 0,   0, 29, 21, 0x1c2010dbu, "0000000121e10086d8" },
    { 0, 4,  1, 0x002, 0,  -1, 30, 22, 0x388041dbu, "0000000121e201076c" },
    { 0, 5,  1, 0x002, 0,  -1, 31, 23, 0x708041dbu, "0000000121e10083b6" },
    { 0, 4,  1, 0x002, 0,  -3, 32, 16, 0x000103dbu, "0000000121e20103db" },
    { 0, 5,  1, 0x002, 0,  -3, 33, 17, 0x000103dbu, "0000000121e10081ed80" },
    { 0, 4,  1, 0x002, 0,  -7, 34, 18, 0x000407dbu, "0000000121e20101f6c0" },
    { 0, 5,  1, 0x002, 0,  -7, 35, 19, 0x000407dbu, "0000000121e10080fb60" },
    { 0, 4,  1, 0x002, 0, -12, 36, 20, 0x00100cdbu, "0000000121e20100cdb0" },
    { 0, 5,  1, 0x002, 0, -12, 37, 21, 0x00100cdbu, "0000000121e1008066d8" },
    { 0, 4,  1, 0x002, 0, -25, 38, 22, 0x004019dbu, "0000000121e20100676c" },
    { 0, 5,  1, 0x002, 0, -25, 39, 23, 0x004019dbu, "0000000121e1008033b6" },
    { 1, 4,  0, 0x000, 0,   0, 30, 22, 0x2e1000dbu, "0000000125b840036c" },
    { 1, 5,  0, 0x000, 0,   0, 31, 23, 0x5c1000dbu, "0000000125b82001b6" },
    { 1, 4,  0, 0x000, 0,  -1, 32, 16, 0x004001dbu, "0000000125b84001db" },
    { 1, 5,  0, 0x000, 0,  -1, 33, 17, 0x004001dbu, "0000000125b82000ed80" },
    { 1, 4,  0, 0x000, 0,  -3, 34, 18, 0x010003dbu, "0000000125b84000f6c0" },
    { 1, 5,  0, 0x000, 0,  -3, 35, 19, 0x010003dbu, "0000000125b820007b60" },
    { 1, 4,  0, 0x000, 0,  -7, 36, 20, 0x040007dbu, "0000000125b840007db0" },
    { 1, 5,  0, 0x000, 0,  -7, 37, 21, 0x040007dbu, "0000000125b820003ed8" },
    { 1, 4,  0, 0x000, 0, -12, 38, 22, 0x10000cdbu, "0000000125b84000336c" },
    { 1, 5,  0, 0x000, 0, -12, 39, 23, 0x10000cdbu, "0000000125b8200019b6" },
    { 1, 4,  0, 0x000, 0, -25, 40, 16, 0x000019dbu, "0000000125b8400019db" },
    { 1, 5,  0, 0x000, 0, -25, 41, 17, 0x000019dbu, "0000000125b820000ced80" },
    { 1, 4,  0, 0x000, 1, -25, 42, 18, 0x000019dbu, "0000000125b820000676c0" },
    { 1, 5,  0, 0x000, 1, -25, 43, 19, 0x000019dbu, "0000000125b81000033b60" },
};

#define CAP 0x40000u
static uint8_t stream[CAP];
static uint32_t slot[2048];

static ALAvpuContext *new_ctx(uint32_t profile, uint32_t entropy)
{
    ALAvpuContext *c = calloc(1, sizeof(*c));

    assert(c);
    c->fd = -1;
    c->stream_bufs_used = 1;
    c->stream_bufs[0].map = stream;
    c->stream_bufs[0].phy_addr = 0x06700000u;
    c->stream_buf_size = (int)CAP;
    c->enc_w = 1280u;
    c->enc_h = 720u;
    c->fps_num = 25u;
    c->fps_den = 1u;
    c->gop_length = 25u;
    c->bitrate = 2000000u;
    c->min_qp = 1u;
    c->max_qp = 51u;
    c->rc_mode = HW_RC_MODE_FIXQP;
    c->profile = profile;
    c->entropy_mode = entropy;
    c->rec_buf.phy_addr = 0x06300000u;
    c->interm_buf.phy_addr = 0x06600000u;
    c->rec_trace_buf.phy_addr = 0x06200000u;
    c->cl_entry_size = sizeof(slot);
    return c;
}

/* Header + command of one picture; returns the prefix length. */
static uint32_t picture(ALAvpuContext *c, int idr, uint32_t number, uint32_t qp)
{
    uint32_t pos;

    memset(stream, 0, sizeof(stream));
    memset(slot, 0, sizeof(slot));
    c->idr_frame_number = 100u;
    c->frame_number = 100u + number;
    c->qp = qp;
    pos = avpu_prewrite_stream_headers(c, 0, idr);
    assert(pos != 0u);
#if defined(PLATFORM_T41)
    assert(avpu_t41_fill_command(c, slot, 0, 0x06b00000u, idr) == 0);
#else
    fill_cmd_regs_enc1(c, slot, 0, 0x06b00000u, pos, idr,
                       idr ? 0u : 0x06400000u);
#endif
    return pos;
}

static uint32_t unhex(const char *s, uint8_t *out)
{
    uint32_t n = 0u;
    unsigned int v;

    for (; s[0] && s[1]; s += 2, ++n) {
        assert(sscanf(s, "%2x", &v) == 1);
        out[n] = (uint8_t)v;
    }
    return n;
}

static int fails;

static void check_helper(const struct row *r)
{
    uint8_t nal[32];
    uint32_t len = unhex(r->nal, nal);
    AvpuAvcSplice s;

    if (!avpu_avc_cavlc_splice(nal, len, r->slice_bits, &s) ||
        s.bits != r->bits || s.word != r->word ||
        s.prefix_end != len - s.tail_bytes ||
        s.tail_bytes != (r->bits + 7u) / 8u) {
        fprintf(stderr, "FAIL helper: slice_bits %u: bits %u word %08x, vendor %u %08x\n",
                r->slice_bits, s.bits, s.word, r->bits, r->word);
        fails++;
    }
}

static void check_codec(const struct row *r)
{
    ALAvpuContext *c = new_ctx(HW_PROFILE_BASELINE, 0u);
    uint8_t nal[32];
    uint32_t len = unhex(r->nal, nal), tail = (r->bits + 7u) / 8u;
    uint32_t pos, qp = (uint32_t)(26 + r->qp_delta), bits, word, want = r->word;
    uint32_t cabac;

#if defined(PLATFORM_T31)
    c->t31_next_idr_pic_id = r->idr_pic_id;
#elif defined(PLATFORM_T41)
    if (r->idr && !r->idr_pic_id) {     /* the T41 writer sends 1 */
        free(c);
        return;
    }
#else
    if (r->idr_pic_id) {                /* the T40 writer sends 0 */
        free(c);
        return;
    }
#endif
    pos = picture(c, r->idr, r->poc / 2u, qp);
#if defined(PLATFORM_T41)
    bits = slot[0x814 / 4] >> 24;
    word = slot[0x814 / 4] & 0x00ffffffu;
    want &= 0x00ffffffu;
    cabac = (slot[3] | slot[0x804 / 4]) & 0x400u;
    if (slot[6] != slot[0x814 / 4]) {   /* the word the core uses */
        fprintf(stderr, "FAIL codec: word 6 %08x, 0x814 %08x\n", slot[6],
                slot[0x814 / 4]);
        fails++;
    }
#else
    bits = (slot[0x1e] >> 24) & 0x1fu;
    word = slot[0x1f];
    cabac = (slot[0x02] | slot[0x1c]) & 0x400u;
    if ((slot[0x1e] & 0xfffffu) != 3599u)
        fails++;
#endif
    /* prefix without the tail, at stream[0] and right before 0x220 */
    if (bits != r->bits || word != want || cabac || pos < len - tail ||
        memcmp(stream + pos - (len - tail), nal, len - tail) ||
        memcmp(stream + 0x220 - (len - tail), nal, len - tail) ||
        c->stream_header_offset_by_buf[0] != pos) {
        fprintf(stderr, "FAIL codec: idr %d qp %u slice_bits %u: bits %u word %08x "
                "cabac %x pos %u, vendor %u %08x\n", r->idr, qp, r->slice_bits,
                bits, word, cabac, pos, r->bits, want);
        fails++;
    }
    free(c);
}

/* A Baseline request is Baseline/CAVLC in the real codec (no fallback). */
static void check_request(void)
{
    AL_CodecEncode *e = calloc(1, sizeof(*e));

    assert(e);
    {
        uint32_t profile_word = 66u;

        memcpy(e->codec_param + 0x20, &profile_word, sizeof(profile_word));
        e->entropy_mode = 0u;
        avpu_sync_runtime_encode_state(e);
    }
    if (e->avpu.profile != HW_PROFILE_BASELINE || e->avpu.entropy_mode != 0u) {
        fprintf(stderr, "FAIL request: profile %d entropy %u\n",
                (int)e->avpu.profile, e->avpu.entropy_mode);
        fails++;
    }
    free(e);
}

/* FNV-1a over the header prefix and the command of CABAC pictures. */
static uint32_t cabac_hash(uint32_t profile, uint32_t rc_mode)
{
    ALAvpuContext *c = new_ctx(profile, 1u);
    uint32_t h = 0x811c9dc5u, k, i, pos;

    c->rc_mode = rc_mode;
    for (k = 0u; k < 4u; ++k) {
        pos = picture(c, k == 0u, k, 20u + 7u * k);
        for (i = 0u; i < 0x220u; ++i)
            h = (h ^ stream[i]) * 0x01000193u;
        for (i = 0u; i < sizeof(slot); ++i)
            h = (h ^ ((const uint8_t *)slot)[i]) * 0x01000193u;
        h = (h ^ pos) * 0x01000193u;
    }
    free(c);
    return h;
}

int main(void)
{
    setenv("OPENIMP_VUI_RANGE", "0", 1);    /* the pinned streams carry the vendor's range flag (#2553) */
    setenv("OPENIMP_VUI_MATRIX", "0", 1);   /* and the vendor's matrix (#2554) */
    /* High FixQP, Main FixQP, High CBR, Main CBR on the code before #2248 */
#if defined(PLATFORM_T41)
    static const uint32_t cabac[4] = { 0x5e2b515au, 0x84c4d75fu, 0xcb3bdd78u, 0x023cb031u };
#elif defined(PLATFORM_T31)
    static const uint32_t cabac[4] = { 0x440d0025u, 0x58766aacu, 0x3c0392dfu, 0x789134d6u };
#else
    static const uint32_t cabac[4] = { 0x0f52f261u, 0x4bf62110u, 0xbb20df69u, 0x0ef5f3fcu };
#endif
    uint32_t odd = 0u, i;

    for (i = 0u; i < sizeof(vendor) / sizeof(vendor[0]); ++i) {
        odd |= 1u << ((vendor[i].slice_bits & 7u) + (vendor[i].idr ? 8u : 0u));
        check_helper(&vendor[i]);
        if (vendor[i].fn_bits == 4)
            check_codec(&vendor[i]);
    }
    assert(odd == 0xffffu); /* 0..7 bits beyond a byte, I and P */

    for (i = 0u; i < 4u; ++i) {
        uint32_t h = cabac_hash((i & 1u) ? HW_PROFILE_MAIN : HW_PROFILE_HIGH,
                                (i & 2u) ? HW_RC_MODE_CBR : HW_RC_MODE_FIXQP);

        if (h != cabac[i]) {
            fprintf(stderr, "FAIL CABAC case %u: hash 0x%08x\n", i, h);
            fails++;
        }
    }
    check_request();

    if (fails) {
        fprintf(stderr, "avc cavlc splice: %d failure(s)\n", fails);
        return 1;
    }
    printf("avc cavlc splice: OK\n");
    return 0;
}
