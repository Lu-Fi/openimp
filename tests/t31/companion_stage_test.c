/*
 * #2289 (E1a-34): the T31 AVPU "companion stage" (a JPEG-core job per H.264
 * picture, copied from an OEM trace with JPEG channels running) must stay
 * off unless OPENIMP_T31_COMPANION_STAGE=1; the vendor starts the JPEG core
 * only for a JPEG channel. Before the fix it ran by default whenever the
 * software JPEG encoder was selected (OPENIMP_T31_HW_JPEG=0) and wrote into
 * another AVC stream buffer of the channel.
 *
 * Usage: companion_stage_test <expected 0|1>, environment set by the caller.
 */
#include <stdarg.h>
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

int main(int argc, char **argv)
{
    int want = argc > 1 ? atoi(argv[1]) : 0;
    int got = avpu_t31_companion_stage_enabled();
    const char *hw = getenv("OPENIMP_T31_HW_JPEG");
    const char *cs = getenv("OPENIMP_T31_COMPANION_STAGE");

    if (got != want) {
        printf("FAIL: companion stage %d, want %d (HW_JPEG=%s STAGE=%s)\n",
               got, want, hw ? hw : "-", cs ? cs : "-");
        return 1;
    }
    printf("companion-stage: %d as wanted (HW_JPEG=%s STAGE=%s)\n", got,
           hw ? hw : "-", cs ? cs : "-");
    return 0;
}
