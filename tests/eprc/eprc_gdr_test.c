/* T23 intra refresh (GDR) and channel start QP of the picture rate control
 * against the vendor 1.3.0 code: tools/eprc_gdr_oracle.py wrote the
 * vectors (#2260). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eprc/eprc.h"
#include "eprc/eprc_internal.h"

static uint8_t slice[EPRC_SLICE_SIZE];
static uint16_t map[65536];

/* the statistics of tools/eprc_oracle.py do not matter here: the vectors
 * hold the QP of refresh pictures and IDRs, not of the P pictures between */
int main(int argc, char **argv)
{
    char line[256];
    FILE *f = argc > 1 ? fopen(argv[1], "r") : NULL;
    Eprc rc;
    EprcParams p;
    int active = 0, checked = 0, refresh = 0, failed = 0, init = 0, n = 0;

    if (!f)
        return 2;
    while (fgets(line, sizeof(line), f)) {
        int v[13];

        if (sscanf(line, "S %d %d %d %d %d %d %d %d", &v[0], &v[1], &v[2],
                   &v[3], &v[4], &v[5], &v[6], &v[7]) == 8) {
            if (active)
                EPRC_Free(&rc);
            memset(&p, 0, sizeof(p));
            p.rc_mode = (uint32_t)v[0];
            p.width = (uint32_t)v[1];
            p.height = (uint32_t)v[2];
            p.gop = (uint32_t)v[3];
            p.fps_num = 25;
            p.fps_den = 1;
            p.min_qp = (uint32_t)v[4];
            p.max_qp = (uint32_t)v[5];
            p.bitrate = p.max_bitrate = (uint32_t)v[6];
            p.frm_qp_step = 3;
            p.gop_qp_step = 15;
            p.static_time = 2;
            p.change_pos = 80;
            p.quality = 4;
            p.bg_interval_gops = 2;
            p.init_qp = -1;
            init = v[7];
            memset(slice, 0, sizeof(slice));
            if (EPRC_Init(&rc, &p, slice) != 0)
                return 2;
            active = 1;
            n = 0;
        } else if (active &&
                   sscanf(line, "F %d %d %d %d %d %d %d %d %d %d %d %d %d",
                          &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                          &v[7], &v[8], &v[9], &v[10], &v[11],
                          &v[12]) == 13) {
            EprcFrameIn in;
            EprcPicture pic;
            uint32_t regs[EPRC_STAT_REGS], i, wrong = 0;

            memset(&in, 0, sizeof(in));
            in.frames_since_idr = (uint32_t)v[0];
            for (i = 0; i < 4; i++)
                in.pic[i] = (uint32_t)v[1 + i];
            in.init_qp = init;
            if (EPRC_FrameStart(&rc, &in, &pic) != 0)
                return 1;
            if (pic.type != v[5] || EU8(slice, 976) != v[7] ||
                EU8(slice, 984) != v[8] || EU8(slice, 985) != v[9] ||
                (pic.ctrl[0] >> 14 & 1u) != (uint32_t)v[7] ||
                pic.gdr.on != v[7])
                wrong = 1;
            if (n == 0 && pic.qp != v[6])
                wrong = 1;
            if (v[7]) {
                uint32_t mbs = ((p.width + 15u) / 16u) *
                               ((p.height + 15u) / 16u);

                if (pic.gdr.mbs != mbs || pic.gdr.refresh != v[10] ||
                    v[10] != (v[12] >= 0))
                    wrong = 1;
                EPRC_GdrMap(&pic.gdr, map);
                for (i = 0; i < mbs; i++) {
                    uint16_t want = v[12] < 0 ? 0u
                        : (int)i >= v[11] && (int)i < v[12] ? 0x9000u
                                                            : 0x8000u;
                    if (map[i] != want)
                        wrong = 1;
                }
                refresh += v[10];
            }
            if (wrong && failed++ < 10)
                fprintf(stderr, "picture %d: %s got type %d qp %d on %d "
                        "refresh %d %u..%u\n", n, line, pic.type, pic.qp,
                        pic.gdr.on, pic.gdr.refresh, pic.gdr.first,
                        pic.gdr.end);
            checked++;
            n++;
            memset(regs, 0, sizeof(regs));
            EPRC_FrameEnd(&rc, 4000, regs, &pic);
        } else if (line[0] == 'S' || line[0] == 'F') {
            return 2;
        }
    }
    printf("%s: %d pictures, %d with intra refresh, against the OEM "
           "encoder, %d differ\n", argv[1], checked, refresh, failed);
    return failed != 0 || refresh == 0;
}
