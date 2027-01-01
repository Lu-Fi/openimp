/*
 * osd_ts_queue.h -- IMP_OSD_SetRgnAttrWithTimestamp: which attribute of a region belongs to a picture (all SoCs).
 *
 * Stock keeps up to 25 attributes with their time stamp per region; the OSD compares the time stamp of each picture
 * with them (T31 1.1.6 osd_process 0xc13f4-0xc1590; the same code in T20 3.12.0 osd_update 0x80284, T21 1.0.33
 * 0x7933c, T23 1.3.0 0xab1f0, T30, T32, T33, T40 and T41 osd_process 0xb1920):
 *   picture older than the first entry        the region is not drawn
 *   between the first and the second entry    the first entry
 *   not older than the second entry           the first entry is done, look again
 *   only one entry left, picture not older    that entry
 * "minus" and "plus" of IMPOSDRgnTimestamp are not read by any stock library.
 * OpenIMP: the last entry left gives way to the attribute of the last Set call (the same one, until a plain
 * IMP_OSD_SetRgnAttr follows; stock ignores that from then on); with a full queue the oldest entry makes
 * room (stock refuses the call from then on, e.g. while the region is in no running group); a picture without a time
 * stamp gets the last attribute.
 */
#ifndef OPENIMP_OSD_TS_QUEUE_H
#define OPENIMP_OSD_TS_QUEUE_H

#include <stddef.h>
#include <stdint.h>

#define OSD_TS_DEPTH 25u

typedef struct {
    unsigned int head, count;
    struct {
        uint64_t ts;
        void *item;
    } e[OSD_TS_DEPTH];
} OsdTsQueue;

enum { OSD_TS_LAST, OSD_TS_ITEM, OSD_TS_HIDE };

/* the oldest entry leaves; returns its item */
static inline void *osd_ts_drop(OsdTsQueue *q)
{
    void *item;

    if (!q || !q->count)
        return NULL;
    item = q->e[q->head].item;
    q->head = (q->head + 1u) % OSD_TS_DEPTH;
    q->count--;
    return item;
}

/* returns the item that had to make room, or NULL */
static inline void *osd_ts_put(OsdTsQueue *q, uint64_t ts, void *item)
{
    void *old = q->count == OSD_TS_DEPTH ? osd_ts_drop(q) : NULL;
    unsigned int at = (q->head + q->count) % OSD_TS_DEPTH;

    q->e[at].ts = ts;
    q->e[at].item = item;
    q->count++;
    return old;
}

/* OSD_TS_ITEM: *item is the attribute of the picture; finished entries go to put() */
static inline int osd_ts_pick(OsdTsQueue *q, uint64_t frame_ts, void (*put)(void *item), void **item)
{
    *item = NULL;
    if (!q || !q->count || !frame_ts)
        return OSD_TS_LAST;
    while (q->count > 1u && frame_ts >= q->e[q->head].ts &&
           frame_ts >= q->e[(q->head + 1u) % OSD_TS_DEPTH].ts)
        put(osd_ts_drop(q));
    if (frame_ts < q->e[q->head].ts)
        return OSD_TS_HIDE;
    if (q->count == 1u)
        return OSD_TS_LAST;
    *item = q->e[q->head].item;
    return OSD_TS_ITEM;
}

#endif
