/* enc_lock_test (#2210) and enc_codes_test (#2266): the FrameSource / VPU / HERA layer below the encoder core;
 * enc_layer_sink / enc_layer_ctx are the frame sink the encoder registered */
#define _GNU_SOURCE
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t32_hera_h265.h"
#include "t32/openimp_t33_hera.h"
#include "t32/openimp_t32_vpu.h"

OpenIMP_T32_FrameSink enc_layer_sink;
void *enc_layer_ctx;

int OpenIMP_FrameSource_RegisterSink(int devID, int grpID, OpenIMP_T32_FrameSink s, void *ctx)
{
    (void)devID; (void)grpID;
    enc_layer_sink = s;
    enc_layer_ctx = ctx;
    return 0;
}
uint32_t enc_layer_src_fps = 25;
int OpenIMP_FrameSource_SrcRate(int fs_chn, uint32_t *num, uint32_t *den) { (void)fs_chn; *num = enc_layer_src_fps; *den = 1; return 0; }
int OpenIMP_T32_FsSourceOf(int devID, int grpID) { (void)devID; (void)grpID; return 0; }
/* the largest free rmem block (#2486, enc_whole_test) */
size_t enc_layer_rmem = SIZE_MAX;
int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free);
int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free)
{
    (void)used; (void)size;
    if (largest_free)
        *largest_free = enc_layer_rmem;
    return 0;
}
/* #2720: bytes live in the pool of a channel and outside of every pool; a pool with no room */
uint32_t enc_layer_pool_bytes, enc_layer_common_bytes, enc_layer_pool_room = 0xffffffffu;
int enc_layer_pool_id = -1;
int OpenIMP_T32_VpuBufAlloc(T32VpuBuf *b, uint32_t size, const char *tag)
{
    return OpenIMP_T32_VpuBufAllocPool(b, size, tag, -1);
}
int OpenIMP_T32_VpuBufAllocPool(T32VpuBuf *b, uint32_t size, const char *tag, int pool)
{
    void *p;

    (void)tag;
    if (pool >= 0) {
        enc_layer_pool_id = pool;
        if (enc_layer_pool_bytes + size > enc_layer_pool_room) {
            memset(b, 0, sizeof(*b));
            return -1;
        }
        enc_layer_pool_bytes += size;
    } else {
        enc_layer_common_bytes += size;
    }
    memset(b, 0, sizeof(*b));
    if (size > enc_layer_rmem)
        return -1;
    /* the buffer words are 32-bit (MIPS): memory below 2 GiB */
    p = mmap(NULL, size ? size : 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p == MAP_FAILED)
        return -1;
    b->dma.virt_addr = (uint32_t)(uintptr_t)p;
    b->dma.phys_addr = (uint32_t)(uintptr_t)p;
    b->size = size ? size : 4096;
    return 0;
}
/* the HERA buffer sizes (out words: the stubs must fill them) */
void t32_hera_aux_sizes(uint32_t width, uint32_t height, uint32_t size[4])
{
    (void)width; (void)height;
    size[0] = size[1] = size[2] = size[3] = 4096;
}
uint32_t t32_hera_h265_work_size(uint32_t width, uint32_t height)
{
    (void)width; (void)height;
    return 4096;
}
uint32_t t32_hera_h265_work_fill(T32HeraH265Pic *p, uint32_t pa, uint8_t *va, uint32_t size,
                                 const uint8_t *tab, const uint32_t *off, uint32_t span, uint32_t wrote,
                                 uint32_t *n)
{
    int i;

    (void)va; (void)size; (void)tab; (void)off; (void)span; (void)wrote;
    for (i = 0; i < T32_HERA5_AUX; i++)
        p->aux[i] = pa;
    *n = 0;
    return 0;
}
uint32_t t33_hera_ring_bytes(uint32_t width, uint32_t height) { (void)width; (void)height; return 4096; }
void t33_hera_ring_layout(uint32_t width, uint32_t height, T33HeraRing *r) { (void)width; (void)height; memset(r, 0, sizeof(*r)); }
void OpenIMP_T32_VpuBufFree(T32VpuBuf *b)
{
    if (b->dma.virt_addr)
        munmap((void *)(uintptr_t)b->dma.virt_addr, b->size);
    memset(b, 0, sizeof(*b));
}
