/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * T32 offline LDC parameter file check (openimp #978, beyond vendor, approved by the user 2026-11-29).
 *
 * The vendor libimp 2.2.0 reads the 0x444 byte PRJ007 file into a malloc(0x444) buffer and hands buf + 0x10
 * to the kernel without looking at it; the kernel copies 0x448 bytes from there (20 bytes past the chunk) and
 * programs width / height / strides from the block.  Here the file is checked first:
 *   size 1092 (0x444), word0 == 0x444, ident "PRJ007" at +8, block width / height (file +28 / +32) equal to the
 *   job size and non-zero, and the buffer large enough for the kernel copy (16 + 1096 bytes).
 * Pure function, host-tested by tests/t32/ldc_par_test.c.
 */
#ifndef OPENIMP_T32_LDC_PAR_H
#define OPENIMP_T32_LDC_PAR_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LDC_PAR_FILE 0x444u          /* file size and word 0 */
#define LDC_PAR_HDR 16u              /* file header before the block */
#define LDC_PAR_KCOPY 1096u          /* bytes the kernel copies from the block */
#define LDC_PAR_BUF (LDC_PAR_HDR + LDC_PAR_KCOPY)

enum ldc_par_err {
    LDC_PAR_OK = 0,
    LDC_PAR_SIZE,                    /* file size != 1092 */
    LDC_PAR_BUFSZ,                   /* buffer smaller than 16 + 1096 */
    LDC_PAR_WORD0,                   /* word 0 != 0x444 */
    LDC_PAR_IDENT,                   /* no "PRJ007" */
    LDC_PAR_DIM,                     /* block width / height zero or not the job size */
};

static inline uint32_t ldc_par_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline enum ldc_par_err ldc_par_check(const uint8_t *buf, size_t fsize, size_t bufsize, unsigned w,
                                             unsigned h)
{
    if (fsize != LDC_PAR_FILE)
        return LDC_PAR_SIZE;
    if (bufsize < LDC_PAR_BUF)
        return LDC_PAR_BUFSZ;
    if (ldc_par_u32(buf) != LDC_PAR_FILE)
        return LDC_PAR_WORD0;
    if (memcmp(buf + 8, "PRJ007", 6) != 0)
        return LDC_PAR_IDENT;
    /* block +12 / +16 (width / height) = file +28 / +32 */
    if (!w || !h || ldc_par_u32(buf + LDC_PAR_HDR + 12) != w || ldc_par_u32(buf + LDC_PAR_HDR + 16) != h)
        return LDC_PAR_DIM;
    return LDC_PAR_OK;
}

static inline const char *ldc_par_err_str(enum ldc_par_err e)
{
    static const char *const s[] = { "ok", "file size is not 1092", "buffer smaller than 16 + 1096 bytes",
                                     "word 0 is not 0x444", "no PRJ007 ident",
                                     "block width / height zero or not the channel size" };
    return (unsigned)e < sizeof(s) / sizeof(s[0]) ? s[e] : "?";
}

#endif
