/*
 * T32 / T33 "eprc" rate control (src/eprc/eprc_t33_h264.c / _h265.c): pinned
 * calls of the vendor controller (#2507).
 *
 * tools/t32/eprc33/pinrec.py runs a scenario with the vendor 2.2.0 library
 * under unicorn (its jzm_enc_api_nofpic_h264.o / _h265.o are byte-identical to
 * the T33 2.0.2.1 ones) and writes, per controller entry call, the bytes the
 * encoder changed since the last call and 64-bit sums of the vendor's memory
 * after the call.  Here our controller gets the same memory, is called the
 * same way, and all of its memory must be the vendor's.  The scenarios are the
 * ones the QP vectors (rc33_test, rc65_test) do not reach: hardware revision 7
 * (every T33), the I share with engine statistics, the still vote, intra
 * refresh, ROI and motion tables, out-of-range configuration.
 *
 * eprc33pin_test [-v] FILE (S / D / Z / C lines, format: pinrec.py)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eprc/eprc_t33_mem.h"
#include "eprc/eprc_t33.h"

#define P_BASE 0x50000000u      /* tools/eprc_oracle.py HEAP */
#define P_SIZE 0x180000u
#define B_BASE (P_BASE + 0x1000000u)
#define B_SIZE 0x10000u
#define PAGE   4096u

typedef void (*eprc_fn)(E33 *X, uint32_t e);
static const eprc_fn fn264[4] = { eprc_t33_h264_default_set, eprc_t33_h264_video_cfg, eprc_t33_h264_frame_start,
                                  eprc_t33_h264_frame_end };
static const eprc_fn fn265[4] = { eprc_t33_h265_default_set, eprc_t33_h265_video_cfg, eprc_t33_h265_frame_start,
                                  eprc_t33_h265_frame_end };
static const char *const fn_name[4] = { "default_set", "VIDEO_CFG", "FRAME_START", "FRAME_END" };

static uint8_t mem_p[P_SIZE], mem_b[B_SIZE], tpl[0x228];
static uint32_t tpl_n;
static uint64_t mul[P_SIZE / 8u];

static void mults(void)
{
    for (uint64_t i = 0; i < P_SIZE / 8u; i++) {
        uint64_t z = (i + 1u) * 0x9e3779b97f4a7c15u;

        z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9u;
        z = (z ^ z >> 27) * 0x94d049bb133111ebu;
        mul[i] = (z ^ z >> 31) | 1u;
    }
}

/* sum of the little-endian words times mul[]; the arena is host memory, as in the controller */
static uint64_t h64(const uint8_t *m, uint32_t n)
{
    uint64_t h = 0;

    for (uint32_t i = 0; i < n; i += 8u) {
        uint64_t w = 0;

        memcpy(&w, m + i, n - i < 8u ? n - i : 8u);
        h += w * mul[i / 8u];
    }
    return h;
}

static uint8_t *region(char r, uint32_t *size)
{
    *size = r == 'P' ? P_SIZE : r == 'B' ? B_SIZE : r == 'T' ? tpl_n : 0u;
    return r == 'P' ? mem_p : r == 'B' ? mem_b : tpl;
}

static int hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int main(int argc, char **argv)
{
    int verbose = argc > 1 && !strcmp(argv[1], "-v"), bad_lines = 0;
    static char line[2u * P_SIZE + 64u], name[200];
    unsigned scen = 0, calls = 0, bad = 0, scen_bad = 0, call = 0, codec = 0;
    uint32_t e = 0;
    FILE *f;
    E33 X;

    if (argc < 2 + verbose || !(f = fopen(argv[1 + verbose], "r"))) {
        fprintf(stderr, "usage: eprc33pin_test [-v] FILE\n");
        return 2;
    }
    mults();
    memset(&X, 0, sizeof(X));
    while (fgets(line, sizeof(line), f)) {
        uint32_t off, size, n;
        unsigned long long h[3];
        unsigned fn;
        char r;
        int at;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "S %u %x %n", &codec, &e, &at) == 2) {
            snprintf(name, sizeof(name), "%.*s", (int)strcspn(line + at, "\n"), line + at);
            memset(mem_p, 0, sizeof(mem_p));
            memset(mem_b, 0, sizeof(mem_b));
            memset(tpl, 0, sizeof(tpl));
            memset(&X, 0, sizeof(X));
            X.r[0] = mem_p;
            X.rb[0] = P_BASE;
            X.rs[0] = P_SIZE;
            X.r[1] = mem_b;
            X.rb[1] = X.calloc_addr = B_BASE;
            X.rs[1] = B_SIZE;
            X.r[2] = tpl;
            /* the vendor .data the controller patches: md_ctrl_set / cnst_pmd_qp_thrd+8 */
            X.rb[2] = codec == 264u ? 0x200c4cu : 0x2014b4u;
            X.rs[2] = tpl_n = codec == 264u ? 0x228u : 4u;
            X.frame = P_BASE + 0x8000u;
            scen++;
            call = scen_bad = 0;
        } else if (sscanf(line, "D %c %x %n", &r, &off, &at) == 2) {
            uint8_t *m = region(r, &size);
            const char *s = line + at;

            for (; hexval(s[0]) >= 0 && hexval(s[1]) >= 0 && off < size; s += 2, off++)
                m[off] = (uint8_t)(hexval(s[0]) << 4 | hexval(s[1]));
            bad_lines += *s != '\n';
        } else if (sscanf(line, "Z %c %x %x", &r, &off, &n) == 3) {
            uint8_t *m = region(r, &size);

            if (off < size && n <= size - off)
                memset(m + off, 0, n);
            else
                bad_lines++;
        } else if (sscanf(line, "C %u %llx %llx %llx", &fn, &h[0], &h[1], &h[2]) == 4 && fn < 4u && scen) {
            int dp, db, dt;

            call++;
            calls++;
            if (scen_bad)
                continue;               /* the state is off from the first difference on */
            X.fault = 0;
            (codec == 264u ? fn264 : fn265)[fn](&X, e);
            memset(mem_p + 0x8000u, 0, 0x8000u);
            dp = h64(mem_p, P_SIZE) != h[0];
            db = h64(mem_b, B_SIZE) != h[1];
            dt = h64(tpl, tpl_n) != h[2];
            if (dp || db || dt || X.fault) {
                bad++;
                scen_bad = 1;
                printf("DIFF H.%u '%s' call %u %s:%s%s%s, %d accesses outside\n", codec, name, call, fn_name[fn],
                       dp ? " encoder memory" : "", db ? " state block" : "", dt ? " .data words" : "", X.fault);
            }
        } else {
            bad_lines++;
        }
        if (verbose && line[0] == 'S')
            printf("%s\n", name);
    }
    fclose(f);
    printf("eprc33pin: %u scenarios, %u vendor calls, %u scenarios differ, %d bad lines\n", scen, calls, bad, bad_lines);
    return bad || bad_lines || !calls;
}
