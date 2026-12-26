/*
 * T40/T41: capture buffers the ISP has not written yet (openimp #2470).
 *
 * The T41 frame-done handler moves the buffer the MSCA reports AND every
 * buffer queued before it to the done list, with the same time stamp (stock
 * tx-isp-t41 frame_chan_event, decompiled; the open driver does the same).  When the
 * MSCA takes an address without writing a frame, a buffer that is still as
 * allocated comes back as a finished frame: an empty, green picture, without
 * the privacy masks, as the first (IDR) frame of the stream.
 *
 * EnableChn puts a pattern into the last chroma row of each new buffer.  While
 * the pattern is there, no frame has been written to the end of the buffer.
 * Only new buffers: a used one may still be read by the encoder after its
 * release, so nothing is written into it again.
 */
#ifndef OPENIMP_P1_UNWRITTEN_H
#define OPENIMP_P1_UNWRITTEN_H

#include <stdint.h>
#include <string.h>

#define P1_UNWRITTEN_BYTES 64u
/* returned per buffer and EnableChn before the check is given up: a layout
 * where the ISP never writes that row must not stop the stream */
#define P1_UNWRITTEN_DROPS 4u

/* offset of the pattern in a capture buffer (NV12, ALIGN16 pitch, chroma after
 * ALIGN16 luma rows); 0 = no place for it, no check */
static inline uint32_t p1_unwritten_offset(uint32_t size, uint32_t width, uint32_t height)
{
    uint32_t pitch, off;

    if (width < P1_UNWRITTEN_BYTES || height < 2u || width > 8192u || height > 8192u)
        return 0;
    pitch = (width + 15u) & ~15u;
    off = pitch * ((height + 15u) & ~15u) + pitch * (height / 2u - 1u);
    return off + P1_UNWRITTEN_BYTES <= size ? off : 0;
}

static inline uint8_t p1_unwritten_byte(uint32_t i)
{
    return (uint8_t)(i * 151u + 0x5bu) ^ (uint8_t)(i >> 2);
}

static inline void p1_unwritten_put(uint8_t *at)
{
    uint32_t i;

    for (i = 0; i < P1_UNWRITTEN_BYTES; i++)
        at[i] = p1_unwritten_byte(i);
}

static inline int p1_unwritten_there(const uint8_t *at)
{
    uint32_t i;

    for (i = 0; i < P1_UNWRITTEN_BYTES; i++)
        if (at[i] != p1_unwritten_byte(i))
            return 0;
    return 1;
}

#endif
