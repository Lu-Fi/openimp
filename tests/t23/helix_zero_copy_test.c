/* Host test of the T23 Helix bridge input path: frames in OpenIMP's
 * reserved memory go to the worker by physical address (no copy), others
 * and OPENIMP_T23_HELIX_COPY=1 are copied, a worker that cannot reach a
 * frame turns zero-copy off with that frame still encoded, and an exit with
 * no worker leaves descriptor 0 alone.  "recover": sporadic per-picture
 * worker errors never use up the restart budget (E2-17); "broken": a worker
 * that keeps failing still runs out of restarts; "params": a refused
 * SetParam keeps the last accepted value for the replay (E2-20). */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "t23/openimp_t23_helix_bridge.h"
#include "../fake_rmem.h"

#define WIDTH 64u
#define HEIGHT 32u
#define FRAME_SIZE (WIDTH * HEIGHT * 3u / 2u)
#define FAKE_UNREACHABLE_PHYS 0xdead0000u

/* --- stubs for the libimp parts the bridge uses --- */
static uintptr_t rmem_begin, rmem_end;
static uintptr_t unreachable_begin;
static unsigned int writebacks;

int openimp_t23_persist_enabled(void) { return 0; }
void openimp_t23_persist_write(const char *message, size_t size)
{
    (void)message;
    (void)size;
}

uint32_t DMA_VirtToPhys(const void *virt)
{
    uintptr_t v = (uintptr_t)virt;

    if (v == unreachable_begin)
        return FAKE_UNREACHABLE_PHYS;
    if (v >= rmem_begin && v < rmem_end)
        return (uint32_t)(v + 0x1000u);
    return (uint32_t)v;     /* the real one's "unknown" answer */
}

int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{
    (void)size;
    assert(dir == 1);
    if (DMA_VirtToPhys(virt) == (uint32_t)(uintptr_t)virt)
        return -1;
    writebacks++;
    return 0;
}

/* The worker's rmem slice: an address range only, the fake worker does
 * not touch it. */
static unsigned int slices;

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    memset(info, 0, sizeof(*info));
    info->phys_addr = 0x08000000u;
    info->size = (uint32_t)size;
    slices++;
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    assert(phys == 0x08000000u && slices > 0);
    slices--;
    return 0;
}

void DMA_LogRmem(const char *when)
{
    (void)when;
}
/* --- */

static unsigned char *frame_memory(void)
{
    unsigned char *p = fake_rmem_map(FRAME_SIZE);
    uint32_t i;

    for (i = 0; i < FRAME_SIZE; i++)
        p[i] = (unsigned char)(i * 7u + 3u);
    return p;
}

static uint32_t checksum(const unsigned char *p)
{
    uint32_t value = 0u, i;

    for (i = 0; i < FRAME_SIZE; i++)
        value = value * 31u + p[i];
    return value;
}

static void encode(T23HelixBridge *bridge, unsigned char *virt,
                   uint32_t phys, char *kind, unsigned int *flags,
                   uint32_t *value)
{
    IMPFrameInfo frame;
    unsigned char out[16];
    uint32_t length = sizeof(out);

    memset(&frame, 0, sizeof(frame));
    frame.width = WIDTH;
    frame.height = HEIGHT;
    frame.size = FRAME_SIZE;
    frame.virAddr = (uint32_t)(uintptr_t)virt;
    frame.phyAddr = phys;
    assert(OpenIMP_T23_HelixEncodeInto(bridge, &frame, out, &length) == 0);
    assert(length == 6u);
    *kind = (char)out[0];
    *flags = out[1];
    memcpy(value, out + 2, sizeof(*value));
}

static int window_untouched(const T23HelixBridge *bridge)
{
    const unsigned char *p = bridge->shared_buffer;
    uint32_t i;

    for (i = 0; i < bridge->input_size; i++)
        if (p[i])
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    T23HelixBridge bridge;
    T23EncoderYuvIn input;
    unsigned char *pool, *heap, *unreachable;
    uint32_t pool_phys, value;
    unsigned int flags;
    char kind;
    int copy_mode = argc > 1 && strcmp(argv[1], "copy") == 0;

    assert(argc > 2);
    setenv("OPENIMP_T23_HELIX_HELPER", argv[2], 1);
    if (!strcmp(argv[1], "exit-no-worker")) {
        /* A channel that never had a worker tears down with a zeroed bridge. If
         * descriptor 0 is a client's socket, it gets no EXIT and stays open. */
        int pair[2], rc;
        struct pollfd peer;

        rc = socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
        assert(rc == 0);
        rc = dup2(pair[0], 0);
        assert(rc == 0);
        memset(&bridge, 0, sizeof(bridge));
        OpenIMP_T23_HelixExit(&bridge);
        OpenIMP_T23_HelixExit(&bridge); /* and again, as a stopped bridge */
        rc = fcntl(0, F_GETFD);
        assert(rc != -1);
        peer.fd = pair[1];
        peer.events = POLLIN;
        peer.revents = 0;
        rc = poll(&peer, 1, 0);
        assert(rc == 0);
        (void)rc;
        puts("An exit with no worker sends nothing and closes nothing");
        return 0;
    }
    if (!strcmp(argv[1], "params")) {
        uint32_t good = 7u, bad = 0xbadu;

        memset(&input, 0, sizeof(input));
        memset(&bridge, 0, sizeof(bridge));
        assert(OpenIMP_T23_HelixInitYuv(&bridge, WIDTH, HEIGHT, &input) == 0);
        assert(OpenIMP_T23_HelixSetParam(&bridge, T23_I264E_GOP, 0, &good,
                                         sizeof(good)) == 0);
        assert(OpenIMP_T23_HelixSetParam(&bridge, T23_I264E_GOP, 0, &bad,
                                         sizeof(bad)) != 0);
        assert(OpenIMP_T23_HelixSetParam(&bridge, T23_I264E_FPS, 0, &bad,
                                         sizeof(bad)) != 0);
        assert(bridge.cache && bridge.cache->count == 1u);
        assert(bridge.cache->params[0].id == T23_I264E_GOP);
        memcpy(&value, bridge.cache->params[0].data, sizeof(value));
        assert(value == good);
        OpenIMP_T23_HelixExit(&bridge);
        puts("T23 Helix refused parameters keep the accepted value");
        return 0;
    }
    if (!strcmp(argv[1], "recover") || !strcmp(argv[1], "broken")) {
        int broken = !strcmp(argv[1], "broken");
        IMPFrameInfo frame;
        unsigned char out[16];
        uint32_t length, i, failures = 0u;
        unsigned char *mem = frame_memory();

        /* Every worker process fails its Nth picture; the retry after the
         * restart is its replacement's first. */
        char link_path[4096];

        snprintf(link_path, sizeof(link_path), "%s-fail%u", argv[2],
                 broken ? 2u : 260u);
        unlink(link_path);
        assert(symlink(argv[2], link_path) == 0);
        setenv("OPENIMP_T23_HELIX_HELPER", link_path, 1);
        setenv("OPENIMP_T23_HELIX_COPY", "1", 1);
        memset(&input, 0, sizeof(input));
        memset(&bridge, 0, sizeof(bridge));
        assert(OpenIMP_T23_HelixInitYuv(&bridge, WIDTH, HEIGHT, &input) == 0);
        memset(&frame, 0, sizeof(frame));
        frame.width = WIDTH;
        frame.height = HEIGHT;
        frame.size = FRAME_SIZE;
        frame.virAddr = (uint32_t)(uintptr_t)mem;
        for (i = 0; i < (broken ? 40u : 12u * 260u); i++) {
            length = sizeof(out);
            if (OpenIMP_T23_HelixEncodeInto(&bridge, &frame, out,
                                            &length) != 0)
                failures++;
        }
        if (broken) {
            /* 8 restarts, then the failing pictures are dropped. */
            assert(bridge.recoveries == 8u);
            assert(failures > 0u);
        } else {
            /* 259 pictures per worker: 12 errors over the run, all recovered. */
            assert(failures == 0u);
            assert(bridge.recoveries <= 1u);
            assert(bridge.restarts == 12u);
        }
        assert(!bridge.failed && bridge.worker_pid > 0);
        OpenIMP_T23_HelixExit(&bridge);
        unlink(link_path);
        printf("T23 Helix %s worker tests passed\n", argv[1]);
        return 0;
    }
    if (copy_mode)
        setenv("OPENIMP_T23_HELIX_COPY", "1", 1);
    pool = frame_memory();
    heap = frame_memory();
    unreachable = frame_memory();
    rmem_begin = (uintptr_t)pool;
    rmem_end = rmem_begin + FRAME_SIZE;
    unreachable_begin = (uintptr_t)unreachable;
    pool_phys = (uint32_t)((uintptr_t)pool + 0x1000u);

    memset(&input, 0, sizeof(input));
    memset(&bridge, 0, sizeof(bridge));
    assert(OpenIMP_T23_HelixInitYuv(&bridge, WIDTH, HEIGHT, &input) == 0);

    /* A pool frame: by physical address, written back, nothing copied. */
    encode(&bridge, pool, pool_phys, &kind, &flags, &value);
    if (copy_mode) {
        assert(kind == 'C' && value == checksum(pool) && flags == 0u);
        assert(writebacks == 0u);
    } else {
        assert(kind == 'P' && value == pool_phys);
        assert(flags == T23_HELIX_INIT_ZERO_COPY);
        assert(writebacks == 1u);
        assert(window_untouched(&bridge));
    }

    /* A frame whose physical address does not match its mapping (user
     * memory): copied. */
    encode(&bridge, heap, 0x12345000u, &kind, &flags, &value);
    assert(kind == 'C' && value == checksum(heap));

    if (!copy_mode) {
        /* The worker cannot map it: this frame is copied and zero-copy is
         * off for the session. */
        encode(&bridge, unreachable, FAKE_UNREACHABLE_PHYS, &kind, &flags,
               &value);
        assert(kind == 'C' && value == checksum(unreachable));
        assert(!bridge.zero_copy);
        encode(&bridge, pool, pool_phys, &kind, &flags, &value);
        assert(kind == 'C' && value == checksum(pool));
    }

    OpenIMP_T23_HelixExit(&bridge);
    printf("T23 Helix %s input tests passed\n",
           copy_mode ? "copy" : "zero-copy");
    return 0;
}
