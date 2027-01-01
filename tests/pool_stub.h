/* IMP_Encoder_SetPool (#2721) for tests without the allocator: no pool exists.  The calls themselves: tests/t31/pool_2721_test.c */
#ifndef TESTS_POOL_STUB_H
#define TESTS_POOL_STUB_H
#ifdef POOL_STUB_CODEC
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)        /* T40 / T41: the test has its own */
int IMP_MemPool_GetById(int pool_id, void *info);
int IMP_MemPool_GetById(int pool_id, void *info) { (void)pool_id; (void)info; return -1; }
int AL_Codec_Encode_Create(void **codec, void *params);
int AL_Codec_Encode_CreatePool(void **codec, void *params, int pool_id);
int AL_Codec_Encode_CreatePool(void **codec, void *params, int pool_id) { (void)pool_id; return AL_Codec_Encode_Create(codec, params); }
int AL_Codec_Encode_SetPool(void *codec, int pool_id);
int AL_Codec_Encode_SetPool(void *codec, int pool_id) { (void)codec; (void)pool_id; return -1; }
#endif
#else
int DMA_PoolAllocDescriptor(int pool_id, IMPDMABufferInfo *info, int size, const char *tag);
int DMA_PoolAllocDescriptor(int pool_id, IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)pool_id; (void)info; (void)size; (void)tag;
    return -1;
}
#endif
#endif
