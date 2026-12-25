/*
 * #2334 (E1a-07b / E1a-07c): AL_Codec_Encode_Create / Destroy resources.
 *
 * Builds the real src/t40/codec-t40.c for the host (PLATFORM_T40, T41, T31,
 * T30, T23).  (b) Create allocates no file descriptor (the eventfd it made
 * was never read or written; vendor AL_Codec_Encode_Create uses
 * Rtos_CreateEvent, a malloc'd mutex + cond, T31 1.1.6 0x7a284), neither on
 * success nor on a refused Create (all CODEC_MAX_INSTANCES slots taken).
 * (c) T23 / T30: the user-data lock is destroyed before the codec memory is
 * freed, on a refused Create and on Destroy.
 */
#include <dirent.h>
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
/* back-end release stubs: codec_create_cleanup_stubs.c */

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* live mutexes (init without destroy) and the ones freed while live */
#define LIVE_MAX 4096
static void *live[LIVE_MAX];
static int ud_leaked;
int __real_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a);
int __wrap_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a)
{
    int i;

    for (i = 0; i < LIVE_MAX; i++)
        if (!live[i]) { live[i] = m; break; }
    return __real_pthread_mutex_init(m, a);
}
int __real_pthread_mutex_destroy(pthread_mutex_t *m);
int __wrap_pthread_mutex_destroy(pthread_mutex_t *m)
{
    int i;

    for (i = 0; i < LIVE_MAX; i++)
        if (live[i] == m) live[i] = NULL;
    return __real_pthread_mutex_destroy(m);
}
void __real_free(void *p);
void __wrap_free(void *p)
{
    int i;

#if defined(PLATFORM_T30) || defined(PLATFORM_T23)
    if (p)
        for (i = 0; i < LIVE_MAX; i++)
            if (live[i] == (char *)p + offsetof(AL_CodecEncode, ud_lock)) {
                ud_leaked++;
                live[i] = NULL;
            }
#else
    (void)i;
#endif
    __real_free(p);
}

static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0;

    if (!d)
        return -1;
    while ((e = readdir(d)))
        n += e->d_name[0] != '.';
    closedir(d);
    return n - 1;                       /* the DIR's own fd */
}

int main(void)
{
    static uint8_t params[0x800];       /* zeroed: AVC, width 0 (no back end) */
    void *codec[CODEC_MAX_INSTANCES];
    void *extra = NULL;
    int fd0, i, ok = 1;

    setenv("OPENIMP_HELIX_LAZY_CREATE", "1", 1);
    fd0 = fd_count();
    for (i = 0; i < CODEC_MAX_INSTANCES; i++)
        ok &= AL_Codec_Encode_Create(&codec[i], params) == 0;
    CHECK(ok);
    CHECK(fd_count() == fd0);           /* (b) no fd per channel */
    CHECK(AL_Codec_Encode_Create(&extra, params) == -1 && !extra);
    CHECK(fd_count() == fd0);           /* (b) nor per refused Create */
    CHECK(ud_leaked == 0);              /* (c) refused Create */
    for (i = 0; i < CODEC_MAX_INSTANCES; i++)
        CHECK(AL_Codec_Encode_Destroy(codec[i]) == 0);
    CHECK(fd_count() == fd0);
    CHECK(ud_leaked == 0);              /* (c) Destroy */
    if (fails) {
        fprintf(stderr, "codec_create_cleanup_test: %d failure(s) (ud leaked %d, fds %d -> %d)\n",
                fails, ud_leaked, fd0, fd_count());
        return 1;
    }
    printf("codec_create_cleanup_test: PASS (%d slots + 1 refused, no fd, no live ud_lock freed)\n",
           CODEC_MAX_INSTANCES);
    return 0;
}
