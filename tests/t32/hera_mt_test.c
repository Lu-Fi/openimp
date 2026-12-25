/*
 * Two channel threads build HERA H.264 lists at the same time (E3-22):
 * every result must equal the single-threaded one.  The CABAC start states
 * used to go through one process-wide static scratch buffer, so a thread
 * could pick up the other channel's slice type / QP (fails on the old code
 * at once).  Also: the T33 controller's out-of-region sink is per
 * controller (E33), so a fault store of one controller never shows up in
 * another's fault load; with the old shared sink that was a data race the
 * compiler mostly folds away (guard only, no failing case on the old code).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t32/openimp_t32_hera.h"
#include "eprc/eprc_t33_mem.h"

#define STATE_LOOPS 200000
#define LIST_LOOPS  2000
#define SINK_LOOPS  2000000

static uint8_t ref_st[2][460];
static uint32_t ref_list[2][T32_HERA_LIST_MAX_PAIRS * 2];
static size_t ref_n[2];
static volatile int go;

static void pic(T32HeraH264Pic *p, int ch)
{
    memset(p, 0, sizeof(*p));
    p->width = ch ? 640u : 1920u;
    p->height = ch ? 368u : 1088u;
    p->p_frame = ch;                    /* channel 0 I at QP 20, channel 1 P at QP 45 */
    p->qp = ch ? 45 : 20;
    p->src_y = 0x01000000u;
    p->src_c = 0x01200000u;
    p->src_stride = p->width;
    p->ring_y = 0x02000000u;
    p->ring_y_end = 0x02400000u;
    p->ring_c = 0x02400000u;
    p->ring_c_end = 0x02600000u;
    p->recon_y = p->ring_y;
    p->recon_c = p->ring_c;
    p->ref_y = p->ring_y;
    p->ref_c = p->ring_c;
    p->bs0 = 0x03000000u;
    p->cps = 0x04000000u;
    p->ai = 0x04100000u;
    p->qpt = 0x04200000u;
    p->ipc = 0x04300000u;
}

static void *chan(void *arg)
{
    int ch = (int)(long)arg;
    uint8_t st[460];
    uint32_t *list = malloc(T32_HERA_LIST_BYTES);
    T32HeraH264Pic p;
    long bad = 0;

    pic(&p, ch);
    while (!go)
        ;
    for (int i = 0; i < STATE_LOOPS; i++) {
        t32_hera_cabac_states(ch, ch ? 45 : 20, st);
        bad += memcmp(st, ref_st[ch], sizeof(st)) != 0;
    }
    for (int i = 0; list && i < LIST_LOOPS; i++) {
        size_t n = t32_hera_h264_list(&p, list);

        bad += n != ref_n[ch] || memcmp(list, ref_list[ch], n * 8u) != 0;
    }
    free(list);
    return (void *)bad;
}

static uint8_t region[64];
static E33 sx[2];

static void *sink_store(void *arg)
{
    (void)arg;
    while (!go)
        ;
    for (int i = 0; i < SINK_LOOPS; i++)
        e33_st_U32(&sx[0], 0x9000u, 0xffffffffu);       /* outside: counted, sink */
    return NULL;
}

static void *sink_load(void *arg)
{
    long bad = 0;

    (void)arg;
    while (!go)
        ;
    for (int i = 0; i < SINK_LOOPS; i++)
        bad += e33_ld_U32(&sx[1], 0x9000u) != 0;        /* an unmapped load reads zero */
    return (void *)bad;
}

int main(void)
{
    pthread_t t[2];
    void *r[2];
    long bad = 0;

    for (int ch = 0; ch < 2; ch++) {
        T32HeraH264Pic p;

        t32_hera_cabac_states(ch, ch ? 45 : 20, ref_st[ch]);
        pic(&p, ch);
        ref_n[ch] = t32_hera_h264_list(&p, ref_list[ch]);
        if (!ref_n[ch]) {
            fprintf(stderr, "hera_mt: channel %d: no list\n", ch);
            return 1;
        }
    }
    if (!memcmp(ref_st[0], ref_st[1], 460)) {
        fprintf(stderr, "hera_mt: both channels have the same states\n");
        return 1;
    }
    for (int ch = 0; ch < 2; ch++)
        pthread_create(&t[ch], NULL, chan, (void *)(long)ch);
    go = 1;
    for (int ch = 0; ch < 2; ch++) {
        pthread_join(t[ch], &r[ch]);
        bad += (long)r[ch];
    }
    if (bad) {
        fprintf(stderr, "hera_mt: %ld results differ from the single-thread ones\n", bad);
        return 1;
    }

    go = 0;
    for (int i = 0; i < 2; i++) {
        sx[i].r[0] = region;
        sx[i].rb[0] = 0x1000u;
        sx[i].rs[0] = sizeof(region);
    }
    pthread_create(&t[0], NULL, sink_store, NULL);
    pthread_create(&t[1], NULL, sink_load, NULL);
    go = 1;
    pthread_join(t[0], NULL);
    pthread_join(t[1], &r[1]);
    if ((long)r[1] || sx[0].fault != SINK_LOOPS || sx[1].fault != SINK_LOOPS) {
        fprintf(stderr, "hera_mt: E33 sink: %ld non-zero loads, faults %d / %d\n",
                (long)r[1], sx[0].fault, sx[1].fault);
        return 1;
    }
    printf("hera_mt: 2 channel threads, CABAC states + lists == single thread, E33 sink per controller: ok\n");
    return 0;
}
