/**
 * DMA Allocator Implementation
 * Based on reverse engineering of libimp.so v1.1.6
 * Integrates with kernel driver for physical memory allocation
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <pthread.h>

#include "dma_alloc.h"
#include "rmem_arena.h"
#include "imp_log_int.h"

/* Best-effort check that a pointer looks like a C string within max bytes */
static int is_probably_cstring(const char *p, size_t max)
{
    if (!p) return 0;
    for (size_t i = 0; i < max; ++i) {
        unsigned char c = (unsigned char)p[i];
        if (c == '\0') return 1;
        if (c < 0x09 || (c > 0x0d && c < 0x20)) return 0; /* control chars */
    }
    return 0;
}

/* Internal DMA buffer record. Exported/OEM-facing info uses IMPDMABufferInfo. */
typedef struct {
    char name[96];              /* 0x00-0x5f: Buffer name */
    char tag[32];               /* 0x60-0x7f: Tag */
    void *virt_addr;            /* Native virtual address */
    uint32_t phys_addr;         /* 0x84: Physical address */
    uint32_t size;              /* 0x88: Buffer size */
    uint32_t flags;             /* 0x8c: Flags */
    uint32_t pool_id;           /* 0x90: Pool ID */
    uint32_t extra_refs;        /* references taken with IMP_Sp_Alloc (all SoCs of this file); each IMP_Free drops one before the buffer goes */
} DMABufferRecord;

/* ioctl commands for memory allocation */
#define IOCTL_MEM_ALLOC     0xc0104d01  /* Allocate memory */
#define IOCTL_MEM_FREE      0xc0104d02  /* Free memory */
#define IOCTL_MEM_GET_PHY   0xc0104d03  /* Get physical address */
#define IOCTL_MEM_FLUSH     0xc0104d04  /* Flush cache */

/* Mainline T31 exposes coherent allocations through the AVPU device as a
 * last-resort fallback.  Keep the legacy /dev/rmem and bootloader-reserved
 * arena paths ahead of it so the encoder can own the AVPU channel. */
#define AVPU_GET_DMA_MMAP   _IOWR('q', 26, struct avpu_dma_info)
#define AVPU_FLUSH_CACHE    _IOWR('q', 14, int)

struct avpu_dma_info {
    uint32_t fd;       /* page-aligned mmap offset returned by the driver */
    uint32_t size;
    uint32_t phy_addr;
} __attribute__((aligned(4)));

struct avpu_flush_cache_info {
    uint32_t addr;
    uint32_t len;
    uint32_t dir;
};

/* Memory allocation request structure */
typedef struct {
    uint32_t size;              /* Requested size */
    uint32_t align;             /* Alignment */
    uint32_t phys_addr;         /* Output: physical address */
    uint32_t flags;             /* Allocation flags */
} mem_alloc_req_t;

/* Global buffer registry */
#define MAX_DMA_BUFFERS 128
static DMABufferRecord *g_buffer_registry[MAX_DMA_BUFFERS] = {NULL};
static pthread_mutex_t g_registry_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Global state */
static int g_mem_fd = -1;
static pthread_mutex_t g_dma_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_alloc_mutex = PTHREAD_MUTEX_INITIALIZER;
static int g_dma_initialized = 0;
static int g_rmem_supported = 0;  /* set when a DMA-capable backend is ready */

/* RMEM-specific globals (reserved-arena allocator, see rmem_arena.h) */
static int g_is_rmem = 0;
static int g_is_avpu = 0;
static int g_is_devmem_rmem = 0;
static uint32_t g_rmem_base_phys;
static size_t g_rmem_size;
static void *g_rmem_virt_base = NULL;
static RmemArena g_rmem_arena;    /* under g_alloc_mutex */
static int g_rmem_arena_ready = 0;
static int g_rmem_stream_started;   /* under g_alloc_mutex */
static size_t g_rmem_peak_logged;   /* under g_alloc_mutex */
static int g_rmem_oom_mapped = 0;   /* map logged at the first OOM */
static char g_chosen_dev_path[64] = {0};

static const uint32_t kCompatMaxAllocSize = 256u * 1024u * 1024u;

int IMP_FlushCache(void *virt_addr, uint32_t size, int dir);

/* OPENIMP_RMEM_NO_REUSE=1 keeps freed arena memory reserved, as the old
 * bump allocator did, to rule out reuse while debugging. */
static int rmem_reuse_enabled(void)
{
    static int enabled = -1;

    if (enabled < 0) {
        const char *value = getenv("OPENIMP_RMEM_NO_REUSE");

        enabled = !(value && value[0] == '1');
    }
    return enabled;
}

/* Called with g_alloc_mutex held. */
static void rmem_arena_release(DMABufferRecord *buf)
{
    size_t len = 0;

    if (!rmem_reuse_enabled())
        return;
    if (rmem_arena_free(&g_rmem_arena,
                        (size_t)(buf->phys_addr - g_rmem_base_phys), &len) != 0)
        IMP_LOG_ERR("DMA", "rmem free: no allocation at phys=0x%08x", buf->phys_addr);
    else
        LOG_DMA("Free: rmem phys=0x%x len=0x%zx used=%zu/%zu",
                buf->phys_addr, len, g_rmem_arena.used, g_rmem_arena.size);
}

/**
 * Register buffer in global registry
 */
static int register_buffer(DMABufferRecord *buf) {
    pthread_mutex_lock(&g_registry_mutex);

    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        if (g_buffer_registry[i] == NULL) {
            g_buffer_registry[i] = buf;
            pthread_mutex_unlock(&g_registry_mutex);
            return 0;
        }
    }

    pthread_mutex_unlock(&g_registry_mutex);
    LOG_DMA("register_buffer: registry full");
    return -1;
}

/**
 * Unregister buffer from global registry
 */
static void unregister_buffer(DMABufferRecord *buf) {
    pthread_mutex_lock(&g_registry_mutex);

    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        if (g_buffer_registry[i] == buf) {
            g_buffer_registry[i] = NULL;
            break;
        }
    }

    pthread_mutex_unlock(&g_registry_mutex);
}

/*
 * Lookups copy the record while g_registry_mutex is held and return the
 * copy: a concurrent IMP_Free/DMA_FreeDescriptor frees the heap record as
 * soon as the lock is dropped, so callers must never keep the pointer
 * (#2323, S-09).
 */
static int lookup_buffer_by_phys(uint32_t phys_addr, DMABufferRecord *out) {
    pthread_mutex_lock(&g_registry_mutex);

    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        if (g_buffer_registry[i] != NULL &&
            g_buffer_registry[i]->phys_addr == phys_addr) {
            *out = *g_buffer_registry[i];
            pthread_mutex_unlock(&g_registry_mutex);
            return 1;
        }
    }

    pthread_mutex_unlock(&g_registry_mutex);
    return 0;
}

static int lookup_buffer_containing_phys(uint32_t phys_addr, uint32_t *offset_out,
                                         DMABufferRecord *out) {
    pthread_mutex_lock(&g_registry_mutex);

    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        DMABufferRecord *buf = g_buffer_registry[i];
        if (buf == NULL) {
            continue;
        }
        if (phys_addr >= buf->phys_addr && phys_addr < buf->phys_addr + buf->size) {
            if (offset_out != NULL) {
                *offset_out = phys_addr - buf->phys_addr;
            }
            *out = *buf;
            pthread_mutex_unlock(&g_registry_mutex);
            return 1;
        }
    }

    pthread_mutex_unlock(&g_registry_mutex);
    return 0;
}

static int lookup_buffer_containing_virt(const void *virt_addr, uint32_t *offset_out,
                                         DMABufferRecord *out) {
    uintptr_t virt = (uintptr_t)virt_addr;

    pthread_mutex_lock(&g_registry_mutex);

    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        DMABufferRecord *buf = g_buffer_registry[i];
        if (buf == NULL || buf->virt_addr == NULL) {
            continue;
        }

        uintptr_t base = (uintptr_t)buf->virt_addr;
        uintptr_t end = base + buf->size;
        if (virt >= base && virt < end) {
            if (offset_out != NULL) {
                *offset_out = (uint32_t)(virt - base);
            }
            *out = *buf;
            pthread_mutex_unlock(&g_registry_mutex);
            return 1;
        }
    }

    pthread_mutex_unlock(&g_registry_mutex);
    return 0;
}

/* Finds the live record for an address and takes it out of the registry in
 * one step, so concurrent frees of one address cannot both get the record
 * (the loser sees "not live" and does nothing). */
static DMABufferRecord *claim_buffer(uintptr_t addr)
{
    DMABufferRecord *found = NULL;
    int slot = -1;

    pthread_mutex_lock(&g_registry_mutex);
    for (int pass = 0; pass < 3 && !found; pass++) {
        if (pass != 1 && addr > UINT32_MAX)
            continue;
        for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
            DMABufferRecord *b = g_buffer_registry[i];
            int hit;

            if (b == NULL)
                continue;
            if (pass == 0)
                hit = b->phys_addr == (uint32_t)addr;
            else if (pass == 1)
                hit = b->virt_addr != NULL && addr >= (uintptr_t)b->virt_addr &&
                      addr < (uintptr_t)b->virt_addr + b->size;
            else
                hit = (uint32_t)addr >= b->phys_addr &&
                      (uint32_t)addr < b->phys_addr + b->size;
            if (hit) {
                found = b;
                slot = i;
                break;
            }
        }
    }
    if (found && found->extra_refs > 0) {
        /* Shared by IMP_Sp_Alloc: this free only drops one reference.  The marker
         * tells IMP_Free that the buffer stays alive. */
        found->extra_refs--;
        pthread_mutex_unlock(&g_registry_mutex);
        return (DMABufferRecord *)(uintptr_t)1;
    }
    if (found)
        g_buffer_registry[slot] = NULL;
    pthread_mutex_unlock(&g_registry_mutex);
    return found;
}

static void fill_dma_info(IMPDMABufferInfo *info_out, const DMABufferRecord *buf)
{
    if (info_out == NULL || buf == NULL) {
        return;
    }

    memset(info_out, 0, sizeof(*info_out));
    memcpy(info_out->name, buf->name, sizeof(info_out->name));
    memcpy(info_out->tag, buf->tag, sizeof(info_out->tag));
    info_out->virt_addr = (uint32_t)(uintptr_t)buf->virt_addr;
    info_out->phys_addr = buf->phys_addr;
    info_out->size = buf->size;
    info_out->flags = buf->flags;
    info_out->pool_id = buf->pool_id;
}

static int size_arg_is_reasonable(intptr_t size)
{
    return size > 0 && (uint64_t)size <= kCompatMaxAllocSize;
}

static int tag_arg_looks_valid(const char *tag)
{
    return tag != NULL && is_probably_cstring(tag, 32);
}

/* The descriptor of a vendor-form call can lie as low as a legacy size: the
 * .data / heap of a non-PIE program starts at 4 MB. With a size but no owner
 * it is a descriptor when it is writable memory of this process (as #2324 on
 * T40 / T41, #2345). */
static int arg_is_descriptor(uintptr_t addr)
{
    char line[256], perms[8];
    uintptr_t cur = addr, end = addr + sizeof(IMPDMABufferInfo);
    unsigned long lo, hi;
    FILE *maps = fopen("/proc/self/maps", "r");

    if (!maps)
        return 1;               /* cannot tell: the vendor form wins */
    while (cur < end && fgets(line, sizeof(line), maps)) {
        if (sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) == 3 &&
            lo <= cur && cur < hi && perms[0] == 'r' && perms[1] == 'w')
            cur = hi;
    }
    fclose(maps);
    return cur >= end;
}

static int looks_like_pointer_style_alloc(uintptr_t arg1, intptr_t arg2, const char *arg3)
{
    if (arg1 == 0 || arg1 > kCompatMaxAllocSize) {
        return 0;
    }
    if (!size_arg_is_reasonable(arg2)) {
        return 1;
    }
    if (arg3 == NULL) {
        return !arg_is_descriptor(arg1);
    }
    return !tag_arg_looks_valid(arg3);
}

static int looks_like_pointer_style_pool_alloc(uintptr_t arg2, intptr_t arg3, const char *arg4)
{
    if (arg2 == 0 || arg2 > kCompatMaxAllocSize) {
        return 0;
    }
    if (!size_arg_is_reasonable(arg3)) {
        return 1;
    }
    if (arg4 == NULL) {
        return !arg_is_descriptor(arg2);
    }
    return !tag_arg_looks_valid(arg4);
}

/**
 * Initialize DMA allocator
 */
static int rmem_range_valid(uint32_t base, size_t size)
{
    uint64_t end = (uint64_t)base + (uint64_t)size;

    return base != 0 && size != 0 &&
           (base & 0xfffu) == 0 && (size & 0xfffu) == 0 &&
           end <= (UINT64_C(1) << 32);
}

static int parse_uint32_exact(const char *value, uint32_t *result)
{
    char *endp = NULL;
    unsigned long parsed;

    if (value == NULL || *value == '\0' || result == NULL)
        return -1;
    errno = 0;
    parsed = strtoul(value, &endp, 0);
    if (errno != 0 || endp == value || *endp != '\0' || parsed > UINT32_MAX)
        return -1;
    *result = (uint32_t)parsed;
    return 0;
}

static int parse_size_exact(const char *value, size_t *result)
{
    char *endp = NULL;
    unsigned long parsed;

    if (value == NULL || *value == '\0' || result == NULL)
        return -1;
    errno = 0;
    parsed = strtoul(value, &endp, 0);
    if (errno != 0 || endp == value || *endp != '\0' || parsed == 0)
        return -1;
    *result = (size_t)parsed;
    return 0;
}

static int configure_rmem_from_env(void)
{
    const char *env_base = getenv("OPENIMP_RMEM_BASE");
    const char *env_size = getenv("OPENIMP_RMEM_SIZE");
    uint32_t base;
    size_t size;

    if ((!env_base || !*env_base) && (!env_size || !*env_size))
        return 0;
    if (!env_base || !*env_base || !env_size || !*env_size ||
        parse_uint32_exact(env_base, &base) != 0 ||
        parse_size_exact(env_size, &size) != 0 ||
        !rmem_range_valid(base, size)) {
        LOG_DMA("RMEM environment override rejected: both page-aligned base and size are required");
        return -1;
    }

    g_rmem_base_phys = base;
    g_rmem_size = size;
    LOG_DMA("RMEM overridden by env: base=0x%08x size=%zu (0x%zx)",
            g_rmem_base_phys, g_rmem_size, g_rmem_size);
    return 1;
}

static int configure_rmem_from_cmdline(void)
{
    char cmdline[1024];
    char *field;
    char *saveptr = NULL;
    char *endp;
    unsigned long amount;
    unsigned long base;
    uint64_t multiplier = 1;
    uint64_t bytes;
    FILE *fp;

    fp = fopen("/proc/cmdline", "r");
    if (fp == NULL)
        return 0;
    if (fgets(cmdline, sizeof(cmdline), fp) == NULL) {
        fclose(fp);
        return 0;
    }
    fclose(fp);

    field = strtok_r(cmdline, " \t\r\n", &saveptr);
    while (field != NULL && strncmp(field, "rmem=", 5) != 0)
        field = strtok_r(NULL, " \t\r\n", &saveptr);
    if (field == NULL)
        return 0;
    field += 5;
    errno = 0;
    amount = strtoul(field, &endp, 0);
    if (errno != 0 || endp == field)
        goto invalid;

    if (*endp == 'M' || *endp == 'm') {
        multiplier = 1024u * 1024u;
        endp++;
    } else if (*endp == 'K' || *endp == 'k') {
        multiplier = 1024u;
        endp++;
    }
    if (*endp != '@' || amount > UINT64_MAX / multiplier)
        goto invalid;
    bytes = (uint64_t)amount * multiplier;

    field = endp + 1;
    errno = 0;
    base = strtoul(field, &endp, 0);
    if (errno != 0 || endp == field || *endp != '\0' ||
        base > UINT32_MAX || bytes > SIZE_MAX)
        goto invalid;

    if (bytes == 0) {
        LOG_DMA("RMEM disabled by kernel command line");
        return 0;
    }
    if (!rmem_range_valid((uint32_t)base, (size_t)bytes))
        goto invalid;

    g_rmem_base_phys = (uint32_t)base;
    g_rmem_size = (size_t)bytes;
    LOG_DMA("RMEM parsed from cmdline: base=0x%08x size=%zu (0x%zx)",
            g_rmem_base_phys, g_rmem_size, g_rmem_size);
    return 1;

invalid:
    LOG_DMA("RMEM kernel command line value is malformed or unsafe");
    return -1;
}

static int dma_init(void) {
    int cmdline_config;
    int env_config;
    int rmem_configured;

    if (g_dma_initialized) {
        return g_rmem_supported ? 0 : -1;
    }

    pthread_mutex_lock(&g_dma_mutex);

    if (g_dma_initialized) {
        pthread_mutex_unlock(&g_dma_mutex);
        return g_rmem_supported ? 0 : -1;
    }

    /* The bootloader is authoritative for the reserved arena.  Environment
     * values remain a useful explicit override for development profiles. */
    cmdline_config = configure_rmem_from_cmdline();
    env_config = configure_rmem_from_env();
    if (cmdline_config < 0 || env_config < 0) {
        LOG_DMA("DMA init: refusing an invalid reserved-memory configuration");
        goto unavailable;
    }
    rmem_configured = cmdline_config > 0 || env_config > 0;

    /* Check if RMEM should be disabled (T31 workaround for kernel bugs) */
    const char *disable_rmem_env = getenv("OPENIMP_DISABLE_RMEM");
    int disable_rmem = (disable_rmem_env && disable_rmem_env[0] == '1');

    const char *candidates[] = {
        "/dev/memalloc",
        "/dev/ion-ingenic",
        "/dev/ion",
        "/dev/jz-mm",
        "/dev/mmem",
        "/dev/isp-mem",
        "/dev/vicbuf",
        NULL
    };

    g_mem_fd = -1;
    if (!disable_rmem && rmem_configured) {
        int fd = open("/dev/rmem", O_RDWR | O_CLOEXEC);

        if (fd >= 0) {
            void *base = mmap(NULL, g_rmem_size, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fd, (off_t)g_rmem_base_phys);

            if (base != MAP_FAILED) {
                g_mem_fd = fd;
                g_rmem_supported = 1;
                g_rmem_virt_base = base;
                g_is_rmem = 1;
                strncpy(g_chosen_dev_path, "/dev/rmem",
                        sizeof(g_chosen_dev_path) - 1);
                LOG_DMA("DMA init: /dev/rmem mapped at %p size=%zu base_phys=0x%08x",
                        base, g_rmem_size, g_rmem_base_phys);
            } else {
                LOG_DMA("DMA init: mmap of /dev/rmem failed (%s)",
                        strerror(errno));
                close(fd);
            }
        }
    } else if (disable_rmem) {
        LOG_DMA("DMA init: skipping /dev/rmem (OPENIMP_DISABLE_RMEM=1)");
    } else {
        LOG_DMA("DMA init: skipping /dev/rmem without a valid reserved-memory range");
    }

    for (int i = 0; candidates[i] != NULL; i++) {
        int fd;

        if (g_mem_fd >= 0)
            break;
        fd = open(candidates[i], O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            g_mem_fd = fd;
            g_rmem_supported = 1;
            strncpy(g_chosen_dev_path, candidates[i], sizeof(g_chosen_dev_path) - 1);
            LOG_DMA("DMA init: using %s", candidates[i]);
            break;
        }
    }

    if (g_mem_fd < 0 && rmem_configured &&
        g_rmem_base_phys != 0 && g_rmem_size != 0) {
        int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
        if (fd >= 0) {
            void *base = mmap(NULL, g_rmem_size, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fd, (off_t)g_rmem_base_phys);
            if (base != MAP_FAILED) {
                g_mem_fd = fd;
                g_rmem_supported = 1;
                g_rmem_virt_base = base;
                g_is_rmem = 1;
                g_is_devmem_rmem = 1;
                strncpy(g_chosen_dev_path, "/dev/mem",
                        sizeof(g_chosen_dev_path) - 1);
                LOG_DMA("DMA init: reserved arena mapped uncached through /dev/mem at %p size=%zu base_phys=0x%08x",
                        base, g_rmem_size, g_rmem_base_phys);
            } else {
                LOG_DMA("DMA init: reserved /dev/mem mmap failed (%s)",
                        strerror(errno));
                close(fd);
            }
        }
    }

    if (g_mem_fd < 0) {
        int fd = open("/dev/avpu", O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            g_mem_fd = fd;
            g_rmem_supported = 1;
            g_is_avpu = 1;
            strncpy(g_chosen_dev_path, "/dev/avpu",
                    sizeof(g_chosen_dev_path) - 1);
            LOG_DMA("DMA init: using AVPU coherent allocator");
        } else {
            g_rmem_supported = 0;
            LOG_DMA("DMA init: no DMA-capable allocator is available");
        }
    }

    g_dma_initialized = 1;
    pthread_mutex_unlock(&g_dma_mutex);
    return g_rmem_supported ? 0 : -1;

unavailable:
    g_rmem_supported = 0;
    g_dma_initialized = 1;
    pthread_mutex_unlock(&g_dma_mutex);
    return -1;
}

/* IMP_MemPool pools (T23 / T31 / T32 / T33 IMP_System_MemPoolRequest).  Like the vendor
 * (#2322, review S-08) a pool is one block taken from rmem at InitPool and
 * the allocations made for the pool (DMA_PoolAllocDescriptor /
 * IMP_PoolAlloc with its id) are carved out of that block; a full pool
 * fails the allocation (no fallback to the arena, T41 doc row 5.1).  The
 * block's own record is kept out of the registry, so a carved buffer at
 * offset 0 is never confused with the pool. */
#define MAX_MEM_POOLS 32        /* stock request_mempool */
#define DMA_FLAG_POOL_CARVED 0x8

typedef struct {
    int in_use;
    int pool_id;
    uint32_t size;
    uint32_t phys_base;
    void *virt_base;
    DMABufferRecord *block;     /* the rmem block, not in the registry */
    RmemArena *arena;           /* carve map of the block */
    int live;                   /* carved buffers still allocated */
} MemPoolEntry;

static MemPoolEntry g_mem_pools[MAX_MEM_POOLS];
static pthread_mutex_t mempool_mutex = PTHREAD_MUTEX_INITIALIZER;

/* 1 = carved, 0 = no such pool (caller uses the arena), -1 = pool full */
static int mempool_carve(int pool_id, DMABufferRecord *buf)
{
    MemPoolEntry *pool;
    size_t off = 0;
    int ret = 0;

    if (pool_id < 0 || pool_id >= MAX_MEM_POOLS)
        return 0;
    pthread_mutex_lock(&mempool_mutex);
    pool = &g_mem_pools[pool_id];
    if (pool->in_use && pool->arena != NULL) {
        if (rmem_arena_alloc(pool->arena, buf->size, &off) == 0) {
            buf->virt_addr = (void *)((uintptr_t)pool->virt_base + off);
            buf->phys_addr = pool->phys_base + (uint32_t)off;
            buf->flags |= DMA_FLAG_POOL_CARVED;
            pool->live++;
            ret = 1;
        } else {
            IMP_LOG_ERR("DMA", "pool %d: no room for %u bytes (%zu of %u used)",
                        pool_id, buf->size, pool->arena->used, pool->size);
            ret = -1;
        }
    }
    pthread_mutex_unlock(&mempool_mutex);
    return ret;
}

static void mempool_uncarve(DMABufferRecord *buf)
{
    MemPoolEntry *pool;
    size_t len = 0;

    if (buf->pool_id >= MAX_MEM_POOLS)
        return;
    pthread_mutex_lock(&mempool_mutex);
    pool = &g_mem_pools[buf->pool_id];
    if (pool->in_use && pool->arena != NULL &&
        rmem_arena_free(pool->arena, buf->phys_addr - pool->phys_base, &len) == 0)
        pool->live--;
    else
        IMP_LOG_ERR("DMA", "pool %u: no allocation at phys=0x%08x",
                    buf->pool_id, buf->phys_addr);
    pthread_mutex_unlock(&mempool_mutex);
}

static int dma_free_buffer(DMABufferRecord *buf)
{
    if (buf == NULL) {
        return -1;
    }

    LOG_DMA("Free: phys=0x%x virt=%p", buf->phys_addr, buf->virt_addr);

    /* Out of the registry before the pages can be handed out again, so a
     * lookup never finds two records for one address (a no-op when the
     * caller already claimed the record). */
    unregister_buffer(buf);

    if (buf->virt_addr != NULL) {
        /* The pages go to the next owner, which may be a DMA device: write
         * back and drop our dirty lines first, or a later eviction would
         * overwrite what the device wrote there (arena, and a buffer carved
         * from a pool, #2476). */
        if ((buf->flags & (0x2 | DMA_FLAG_POOL_CARVED)) && g_is_rmem)
            DMA_RmemFlushCache(buf->virt_addr, buf->size, 0 /* wb + inv */);
        if (buf->flags & DMA_FLAG_POOL_CARVED) {
            mempool_uncarve(buf);
        } else if ((buf->flags & 0x2) && g_is_rmem) {
            pthread_mutex_lock(&g_alloc_mutex);
            rmem_arena_release(buf);
            pthread_mutex_unlock(&g_alloc_mutex);
        } else if ((buf->flags & 0x4) && g_is_avpu) {
            /* The AVPU channel owns the coherent allocation.  Unmapping the
             * userspace alias here is sufficient; the driver releases the
             * allocation when the channel fd closes. */
            munmap(buf->virt_addr, buf->size);
        } else if ((buf->flags & 0x1) && g_rmem_supported && g_mem_fd >= 0) {
            mem_alloc_req_t req;
            munmap(buf->virt_addr, buf->size);
            memset(&req, 0, sizeof(req));
            req.size = buf->size;
            req.phys_addr = buf->phys_addr;
            if (ioctl(g_mem_fd, IOCTL_MEM_FREE, &req) != 0) {
                LOG_DMA("Free: IOCTL_MEM_FREE failed for phys=0x%x (%s)", buf->phys_addr, strerror(errno));
            }
        } else {
            free(buf->virt_addr);
        }
    }

    free(buf);
    return 0;
}

/* Peak and shortage reporting.  Neither runs per frame: the peak line is
 * printed when the peak grows after a stream started, the shortage line
 * when an allocation fails. */
static void rmem_log_peak(size_t peak, size_t size)
{
    IMP_LOG_INFO("DMA", "rmem peak %zu KB of %zu KB (free %zu KB)",
                 peak / 1024u, size / 1024u,
                 (size - (peak < size ? peak : size)) / 1024u);
}

static void rmem_log_alloc_failed(const RmemArena *a, size_t req,
                                  const char *owner)
{
    size_t len = rmem_arena_round(req);
    size_t tail = rmem_arena_tail_gap(a);
    size_t largest = rmem_arena_largest_gap(a);
    size_t free_b = a->size - (a->used < a->size ? a->used : a->size);
    size_t missing, new_size;

    if (a->count >= RMEM_ARENA_MAX_EXTENTS) {
        IMP_LOG_ERR("DMA", "rmem allocation of %zu KB for %s failed: allocation table full (%d extents), free %zu KB",
                    (req + 1023u) / 1024u, owner, a->count, free_b / 1024u);
        return;
    }
    /* Growing the arena only enlarges the gap behind the last extent. */
    missing = len > tail ? len - tail : 0;
    new_size = (a->size + missing + 0xfffffu) & ~(size_t)0xfffffu;
    IMP_LOG_ERR("DMA", "rmem allocation of %zu KB for %s failed: free %zu KB, largest block %zu KB; raise rmem by at least %zu KB (suggest rmem=%zuM)",
                (req + 1023u) / 1024u, owner, free_b / 1024u,
                largest / 1024u, (missing + 1023u) / 1024u,
                new_size >> 20);
}

#if defined(PLATFORM_T23)
/*
 * openimp #1173 stage 4: T23 kernel fast start (tx_isp_t23 fast_start=1, the vendor Zeratul K_MODE prime).
 * The kernel took the rmem head for its NCU buffer and primed frame channel 0 with nrvbs NV12 buffers of
 * init_vw * align16(init_vh) * 3/2 bytes right after it (vendor tx-isp-fast.c frame_channel0_fast_start).
 * Like the vendor libimp's RVBMPool0, the library reserves exactly that region before any other rmem
 * allocation, so the ISP never writes into foreign buffers, and VBMCreatePool(0) adopts the primed buffers
 * (the kernel ignores the first user setup of the channel and keeps them queued, so the frames captured
 * before the streamer started are delivered).  The driver reports the layout in its read-only module
 * parameters (no bootarg change needed); without fast start nothing changes.
 */
static int g_fs_checked;
static IMPDMABufferInfo g_fs_pool0;
static uint32_t g_fs_frame, g_fs_nrvbs;
static int g_fs_recheck;            /* refused: look at fs_chn0_paddr again behind the next channel 0 frame */
static pthread_mutex_t g_fs_lock = PTHREAD_MUTEX_INITIALIZER;

static int dma_fs_param(const char *name, uint32_t *v)
{
    char path[96], b[32], *end;
    int fd, n;

    snprintf(path, sizeof(path), "/sys/module/tx_isp_t23/parameters/%s", name);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    n = (int)read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0)
        return -1;
    b[n] = 0;
    *v = (uint32_t)strtoul(b, &end, 0);
    return end == b ? -1 : 0;
}

static int dma_alloc_descriptor_internal(int pool_id, IMPDMABufferInfo *info_out, int size, const char *tag, int top);


static void dma_fast_start_reserve(void)
{
    IMPDMABufferInfo head;
    uint32_t paddr, w, h, n, frame;

    if (g_fs_checked)
        return;
    g_fs_checked = 1;
    if (!g_is_rmem || dma_fs_param("fs_chn0_paddr", &paddr) != 0 || paddr == 0)
        return;
    if (dma_fs_param("init_vw", &w) != 0 || dma_fs_param("init_vh", &h) != 0 ||
        dma_fs_param("nrvbs", &n) != 0 || !w || !h || !n)
        return;
    frame = w * ((h + 15) & ~15u) * 3 / 2;
    if (paddr <= g_rmem_base_phys || (paddr & 0xfff) != 0 ||
        (uint64_t)paddr + (uint64_t)n * frame > (uint64_t)g_rmem_base_phys + g_rmem_size) {
        IMP_LOG_ERR("DMA", "fast start: ch0 buffers 0x%08x x%u outside rmem, not adopted", paddr, n);
        return;
    }
    memset(&head, 0, sizeof(head));
    if (dma_alloc_descriptor_internal(-1, &head, (int)(paddr - g_rmem_base_phys), "fastncu", 0) < 0)
        return;
    if (head.phys_addr != g_rmem_base_phys ||
        dma_alloc_descriptor_internal(-1, &g_fs_pool0, (int)(n * frame), "RVBMPool0", 0) < 0 ||
        g_fs_pool0.phys_addr != paddr) {
        /* not at the rmem head (an allocation came first): keep what we got, the ISP may write there */
        IMP_LOG_ERR("DMA", "fast start: RVBMPool0 not at the kernel buffers (0x%08x != 0x%08x), not adopted",
                    g_fs_pool0.phys_addr, paddr);
        memset(&g_fs_pool0, 0, sizeof(g_fs_pool0));
        return;
    }
    g_fs_frame = frame;
    g_fs_nrvbs = n;
    LOG_DMA("fast start: RVBMPool0 %ux%u x%u at 0x%08x (kernel-primed channel 0)", w, h, n, paddr);
}

int DMA_FastStartTakePool0(int frame_size, int count, IMPDMABufferInfo *info)
{
    if (info == NULL)
        return -1;
    pthread_mutex_lock(&g_fs_lock);
    if (g_fs_pool0.phys_addr == 0) {
        pthread_mutex_unlock(&g_fs_lock);
        return -1;
    }
    if ((uint32_t)frame_size != g_fs_frame || (uint32_t)count != g_fs_nrvbs) {
        /* stays reserved: the ISP keeps writing the primed buffers until the user buffers take over
         * (DMA_FastStartFrame0) */
        __atomic_store_n(&g_fs_recheck, 1, __ATOMIC_RELAXED);
        pthread_mutex_unlock(&g_fs_lock);
        IMP_LOG_ERR("DMA", "fast start: channel 0 pool %d x %d != kernel prime %u x %u (init_vw/init_vh/nrvbs), not adopted",
                    count, frame_size, g_fs_nrvbs, g_fs_frame);
        return -1;
    }
    *info = g_fs_pool0;
    memset(&g_fs_pool0, 0, sizeof(g_fs_pool0));
    pthread_mutex_unlock(&g_fs_lock);
    return 0;
}

/*
 * #2548: a channel 0 frame came out of the driver.  After a refused prime the driver sets fs_chn0_paddr to 0 once a
 * frame has ended outside the primed buffers, before it hands that frame out.  Only this value says that the ISP no
 * longer writes there; a driver that leaves it set (before open-tx-isp #2548) keeps the range reserved as before.
 * One look per refused pool, not per frame.
 */
void DMA_FastStartFrame0(void)
{
    uint32_t paddr, old = 0;

    if (!__atomic_load_n(&g_fs_recheck, __ATOMIC_RELAXED))
        return;
    pthread_mutex_lock(&g_fs_lock);
    if (g_fs_recheck) {
        __atomic_store_n(&g_fs_recheck, 0, __ATOMIC_RELAXED);
        if (dma_fs_param("fs_chn0_paddr", &paddr) == 0 && paddr == 0) {
            old = g_fs_pool0.phys_addr;
            memset(&g_fs_pool0, 0, sizeof(g_fs_pool0));
        }
    }
    pthread_mutex_unlock(&g_fs_lock);
    if (old == 0)
        return;
    DMA_FreePhys(old);
    LOG_DMA("fast start: the ISP has left the refused buffers 0x%08x, %u bytes free again", old, g_fs_nrvbs * g_fs_frame);
}
#else
int DMA_FastStartTakePool0(int frame_size, int count, IMPDMABufferInfo *info)
{
    (void)frame_size; (void)count; (void)info;
    return -1;
}

void DMA_FastStartFrame0(void)
{
}
#endif

static int dma_alloc_descriptor_internal(int pool_id, IMPDMABufferInfo *info_out, int size, const char *tag, int top)
{
    if (info_out == NULL || size <= 0) {
        LOG_DMA("Alloc: invalid parameters");
        return -1;
    }

    if (dma_init() < 0) {
        LOG_DMA("Alloc: initialization failed");
        return -1;
    }
#if defined(PLATFORM_T23)
    dma_fast_start_reserve();    /* first rmem user: reserve the kernel fast-start head (#1173) */
#endif

    int log_map = 0;
    size_t log_peak = 0, log_peak_size = 0;
    DMABufferRecord *buf = (DMABufferRecord*)calloc(1, sizeof(DMABufferRecord));
    if (buf == NULL) {
        LOG_DMA("Alloc: calloc failed");
        return -1;
    }

    if (tag_arg_looks_valid(tag)) {
        strncpy(buf->tag, tag, sizeof(buf->tag) - 1);
    } else {
        buf->tag[0] = '\0';
    }
    buf->name[0] = '\0';
    buf->size = (uint32_t)size;
    buf->pool_id = (pool_id >= 0) ? (uint32_t)pool_id : 0;

    switch (mempool_carve(pool_id, buf)) {
    case -1:
        free(buf);
        return -1;
    case 1:
        goto carved;
    default:
        break;
    }

    /* Serializing the complete backend operation prevents concurrent
     * callers from receiving the same physical pages. */
    pthread_mutex_lock(&g_alloc_mutex);
    if (g_rmem_supported && g_mem_fd >= 0) {
        if (g_is_rmem && g_rmem_virt_base != NULL) {
            size_t off = 0;

            if (!g_rmem_arena_ready) {
                rmem_arena_init(&g_rmem_arena, g_rmem_size);
                g_rmem_arena_ready = 1;
            }
            if ((top ? rmem_arena_alloc_top(&g_rmem_arena, (size_t)size, &off)
                     : rmem_arena_alloc(&g_rmem_arena, (size_t)size, &off)) == 0) {
                buf->virt_addr = (void*)((uintptr_t)g_rmem_virt_base + off);
                buf->phys_addr = g_rmem_base_phys + (uint32_t)off;
                buf->flags |= 0x2;
                if (g_rmem_stream_started &&
                    g_rmem_arena.peak_used > g_rmem_peak_logged) {
                    g_rmem_peak_logged = g_rmem_arena.peak_used;
                    log_peak = g_rmem_arena.peak_used;
                    log_peak_size = g_rmem_arena.size;
                }
                LOG_DMA("Alloc: %s size=%d phys=0x%x virt=%p (rmem off=0x%zx used=%zu/%zu)",
                        buf->name[0] ? buf->name : "(unnamed)", size, buf->phys_addr, buf->virt_addr, off,
                        g_rmem_arena.used, g_rmem_arena.size);
            } else {
                rmem_log_alloc_failed(&g_rmem_arena, (size_t)size,
                                      buf->tag[0] ? buf->tag : "untagged");
                /* The map says who holds the arena; once per run is
                 * enough (it is printed after the lock is dropped). */
                if (!g_rmem_oom_mapped) {
                    g_rmem_oom_mapped = 1;
                    log_map = 1;
                }
            }
        } else if (g_is_avpu) {
            struct avpu_dma_info info;
            void *virt;

            memset(&info, 0, sizeof(info));
            info.size = (uint32_t)size;
            if (ioctl(g_mem_fd, AVPU_GET_DMA_MMAP, &info) == 0 &&
                info.phy_addr != 0) {
                virt = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
                            g_mem_fd, (off_t)info.fd);
                if (virt != MAP_FAILED) {
                    buf->virt_addr = virt;
                    buf->phys_addr = info.phy_addr;
                    buf->flags |= 0x4;
                    LOG_DMA("Alloc: %s size=%d phys=0x%x virt=%p (avpu coherent off=0x%x)",
                            buf->name[0] ? buf->name : "(unnamed)", size,
                            buf->phys_addr, buf->virt_addr, info.fd);
                } else {
                    LOG_DMA("Alloc: AVPU mmap failed for phys=0x%x off=0x%x (%s)",
                            info.phy_addr, info.fd, strerror(errno));
                }
            } else {
                LOG_DMA("Alloc: AVPU_GET_DMA_MMAP failed (%s)", strerror(errno));
            }
        } else {
            mem_alloc_req_t req;
            memset(&req, 0, sizeof(req));
            req.size = (uint32_t)size;
            req.align = 4096;
            if (ioctl(g_mem_fd, IOCTL_MEM_ALLOC, &req) == 0 && req.phys_addr != 0) {
                void *virt = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, g_mem_fd, (off_t)req.phys_addr);
                if (virt != MAP_FAILED) {
                    buf->virt_addr = virt;
                    buf->phys_addr = req.phys_addr;
                    buf->flags |= 0x1;
                    LOG_DMA("Alloc: %s size=%d phys=0x%x virt=%p (kernel)",
                            buf->name[0] ? buf->name : "(unnamed)", size, buf->phys_addr, buf->virt_addr);
                } else {
                    LOG_DMA("Alloc: mmap failed for phys=0x%x (%s)", req.phys_addr, strerror(errno));
                    if (ioctl(g_mem_fd, IOCTL_MEM_FREE, &req) != 0)
                        LOG_DMA("Alloc: failed to release phys=0x%x after mmap failure (%s)",
                                req.phys_addr, strerror(errno));
                }
            } else {
                LOG_DMA("Alloc: IOCTL_MEM_ALLOC failed (%s)", strerror(errno));
            }
        }
    }

    if (buf->virt_addr == NULL) {
        pthread_mutex_unlock(&g_alloc_mutex);
        if (log_map)
            DMA_LogRmem("at the first out-of-memory");
        LOG_DMA("Alloc: no DMA-backed storage for %s size=%d",
                buf->name[0] ? buf->name : "(unnamed)", size);
        free(buf);
        return -1;
    }
    pthread_mutex_unlock(&g_alloc_mutex);
    if (log_peak)
        rmem_log_peak(log_peak, log_peak_size);

carved:
    if (register_buffer(buf) < 0) {
        LOG_DMA("Alloc: failed to register buffer");
        if (buf->flags & DMA_FLAG_POOL_CARVED) {
            mempool_uncarve(buf);
        } else if ((buf->flags & 0x2) && g_is_rmem) {
            pthread_mutex_lock(&g_alloc_mutex);
            rmem_arena_release(buf);
            pthread_mutex_unlock(&g_alloc_mutex);
        } else if ((buf->flags & 0x4) && g_is_avpu) {
            munmap(buf->virt_addr, buf->size);
        } else if ((buf->flags & 0x1) && g_rmem_supported && g_mem_fd >= 0) {
            mem_alloc_req_t req = { .size = (uint32_t)buf->size, .phys_addr = buf->phys_addr };

            munmap(buf->virt_addr, buf->size);
            if (ioctl(g_mem_fd, IOCTL_MEM_FREE, &req) != 0)
                LOG_DMA("Alloc: failed to release phys=0x%x (%s)", buf->phys_addr, strerror(errno));
        } else {
            free(buf->virt_addr);
        }
        free(buf);
        return -1;
    }

    fill_dma_info(info_out, buf);
    return 0;
}

uintptr_t IMP_Alloc(void *name_or_size, intptr_t size, char *tag) {
    uintptr_t arg1 = (uintptr_t)name_or_size;

    if (looks_like_pointer_style_alloc(arg1, size, tag)) {
        IMPDMABufferInfo info;
        memset(&info, 0, sizeof(info));
        if (dma_alloc_descriptor_internal(-1, &info, (int)arg1, "compat", 0) != 0) {
            return (uintptr_t)NULL;
        }
        LOG_DMA("Alloc compat: size=%u virt=0x%08x phys=0x%08x", (unsigned)arg1, info.virt_addr, info.phys_addr);
        return (uintptr_t)info.virt_addr;
    }

    return (uintptr_t)dma_alloc_descriptor_internal(-1, (IMPDMABufferInfo*)name_or_size, (int)size, tag, 0);
}

uintptr_t IMP_PoolAlloc(int pool_id, void *name_or_size, intptr_t size, char *tag) {
    uintptr_t arg2 = (uintptr_t)name_or_size;

    if (looks_like_pointer_style_pool_alloc(arg2, size, tag)) {
        IMPDMABufferInfo info;
        memset(&info, 0, sizeof(info));
        if (dma_alloc_descriptor_internal(pool_id, &info, (int)arg2, "compat_pool", 0) != 0) {
            return (uintptr_t)NULL;
        }
        LOG_DMA("PoolAlloc compat: pool=%d size=%u virt=0x%08x phys=0x%08x", pool_id, (unsigned)arg2, info.virt_addr, info.phys_addr);
        return (uintptr_t)info.virt_addr;
    }

    return (uintptr_t)dma_alloc_descriptor_internal(pool_id, (IMPDMABufferInfo*)name_or_size, (int)size, tag, 0);
}

int IMP_Free(uintptr_t phys_or_virt_addr) {
    static int warned_unknown;
    DMABufferRecord *buf;

    if (phys_or_virt_addr == 0) {
        return -1;
    }

    buf = claim_buffer(phys_or_virt_addr);
    if (buf == NULL) {
        /* Not live: a double free or a foreign address.  Ignored. */
        if (!__atomic_exchange_n(&warned_unknown, 1, __ATOMIC_RELAXED))
            IMP_LOG_ERR("DMA", "free of an address that is not a live "
                        "allocation ignored (arg=%p); further ones not logged",
                        (void *)phys_or_virt_addr);
        LOG_DMA("Free: buffer not found in registry (arg=%p)", (void*)phys_or_virt_addr);
        return 0;
    }

    if (buf == (DMABufferRecord *)(uintptr_t)1)
        return 0;
    return dma_free_buffer(buf);
}

/**
 * IMP_Get_Info - Get buffer information
 * Based on decompilation at 0x16754
 */
int IMP_Get_Info(void *info_out, uint32_t phys_addr) {
    if (info_out == NULL || phys_addr == 0) {
        return -1;
    }

    /* Look up buffer by physical address */
    DMABufferRecord rec;
    if (!lookup_buffer_by_phys(phys_addr, &rec)) {
        LOG_DMA("Get_Info: buffer not found for phys=0x%x", phys_addr);
        return -1;
    }

    fill_dma_info((IMPDMABufferInfo*)info_out, &rec);

    LOG_DMA("Get_Info: phys=0x%x, virt=%p, size=%u",
            phys_addr, rec.virt_addr, rec.size);

    return 0;
}

/**
 * IMP_FrameSource_GetPool - Get pool ID for a channel
 * Based on decompilation
 */
__attribute__((weak)) int IMP_FrameSource_GetPool(int chn) {
    (void)chn;

    /* Return -1 to indicate no pool available */
    /* This will cause VBM to use IMP_Alloc instead of IMP_PoolAlloc */
    return -1;
}

/**
 * Flush cache for DMA buffer
 */
int IMP_Flush_Cache(uint32_t phys_addr, uint32_t size) {
    if (phys_addr == 0 || size == 0) {
        return -1;
    }

    return IMP_FlushCache(DMA_PhysToVirt(phys_addr), size, 1);
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info_out, int size, const char *tag)
{
    return dma_alloc_descriptor_internal(-1, info_out, size, tag, 0);
}

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info_out, int size, const char *tag)
{
    return dma_alloc_descriptor_internal(-1, info_out, size, tag, 1);
}

int DMA_PoolAllocDescriptor(int pool_id, IMPDMABufferInfo *info_out, int size, const char *tag)
{
    return dma_alloc_descriptor_internal(pool_id, info_out, size, tag, 0);
}

int DMA_FreePhys(uint32_t phys_addr)
{
    return IMP_Free((uintptr_t)phys_addr);
}

void *DMA_PhysToVirt(uint32_t phys_addr)
{
    uint32_t offset = 0;
    DMABufferRecord rec;

    if (phys_addr == 0) {
        return NULL;
    }

    if (lookup_buffer_containing_phys(phys_addr, &offset, &rec) &&
        rec.virt_addr != NULL) {
        return (void*)((uintptr_t)rec.virt_addr + offset);
    }

    if (dma_init() == 0 && g_is_rmem && g_rmem_virt_base != NULL &&
        phys_addr >= g_rmem_base_phys &&
        phys_addr < g_rmem_base_phys + g_rmem_size) {
        return (void*)((uintptr_t)g_rmem_virt_base + (phys_addr - g_rmem_base_phys));
    }

    return NULL;
}

uint32_t DMA_VirtToPhys(const void *virt_addr)
{
    uint32_t offset = 0;
    DMABufferRecord rec;
    uintptr_t virt;

    if (virt_addr == NULL) {
        return 0;
    }

    if (lookup_buffer_containing_virt(virt_addr, &offset, &rec)) {
        return rec.phys_addr + offset;
    }

    virt = (uintptr_t)virt_addr;
    if (dma_init() == 0 && g_is_rmem && g_rmem_virt_base != NULL) {
        uintptr_t base = (uintptr_t)g_rmem_virt_base;
        uintptr_t end = base + g_rmem_size;
        if (virt >= base && virt < end) {
            return g_rmem_base_phys + (uint32_t)(virt - base);
        }
    }

    return (uint32_t)virt;
}



int DMA_Get_RMEM_Base(uint32_t *base_phys_out)
{
    if (base_phys_out == NULL)
        return -1;
    if (g_is_rmem && g_rmem_virt_base != NULL) {
        *base_phys_out = g_rmem_base_phys;
        return 0;
    }
    return -1;
}

/* Log every live allocation in the reserved arena, lowest address first. */
void DMA_LogRmem(const char *reason)
{
    uint32_t last = 0u;
    size_t used;
    size_t size;
    size_t gap;
    int count;

    if (!g_is_rmem || g_rmem_virt_base == NULL)
        return;
    pthread_mutex_lock(&g_alloc_mutex);
    used = g_rmem_arena.used;
    size = g_rmem_arena.size;
    gap = rmem_arena_largest_gap(&g_rmem_arena);
    count = g_rmem_arena.count;
    pthread_mutex_unlock(&g_alloc_mutex);
    IMP_LOG_INFO("DMA", "rmem %s: %zu of %zu bytes in %d allocations, "
                 "largest free block %zu", reason ? reason : "map", used,
                 size, count, gap);
    pthread_mutex_lock(&g_registry_mutex);
    for (;;) {
        DMABufferRecord *next = NULL;
        int i;

        for (i = 0; i < MAX_DMA_BUFFERS; i++) {
            DMABufferRecord *buf = g_buffer_registry[i];

            if (buf && (buf->flags & 0x2) && buf->phys_addr >= last &&
                (!next || buf->phys_addr < next->phys_addr))
                next = buf;
        }
        if (!next)
            break;
        IMP_LOG_INFO("DMA", "rmem  0x%08x +%-8u %s%s%s", next->phys_addr,
                     next->size, next->tag, next->name[0] ? " " : "",
                     next->name);
        last = next->phys_addr + 1u;
    }
    pthread_mutex_unlock(&g_registry_mutex);
}

int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free)
{
    if (!g_is_rmem || g_rmem_virt_base == NULL)
        return -1;
    pthread_mutex_lock(&g_alloc_mutex);
    if (used)
        *used = g_rmem_arena.used;
    if (size)
        *size = g_rmem_arena.size;
    if (largest_free)
        *largest_free = rmem_arena_largest_gap(&g_rmem_arena);
    pthread_mutex_unlock(&g_alloc_mutex);
    return 0;
}

int DMA_RmemPeak(size_t *peak)
{
    if (!g_is_rmem || g_rmem_virt_base == NULL)
        return -1;
    pthread_mutex_lock(&g_alloc_mutex);
    if (peak)
        *peak = g_rmem_arena.peak_used;
    pthread_mutex_unlock(&g_alloc_mutex);
    return 0;
}

void DMA_RmemStreamStarted(void)
{
    size_t peak, size;
    int first;

    if (!g_is_rmem || g_rmem_virt_base == NULL)
        return;
    pthread_mutex_lock(&g_alloc_mutex);
    first = !g_rmem_stream_started;
    g_rmem_stream_started = 1;
    peak = g_rmem_arena.peak_used;
    size = g_rmem_arena_ready ? g_rmem_arena.size : g_rmem_size;
    if (peak > g_rmem_peak_logged)
        g_rmem_peak_logged = peak;
    else if (!first)
        peak = 0;
    pthread_mutex_unlock(&g_alloc_mutex);
    if (first || peak)
        rmem_log_peak(peak, size);
}

int DMA_Is_RMEM(void)
{
    return (g_is_rmem && g_rmem_virt_base != NULL) ? 1 : 0;
}

/* IMP_FlushCache(vaddr, size, dir): vendor T23 1.3.0 0x15a98, T31 1.1.6
 * 0x17418, T32 2.2.0 0x212b0, T33 2.0.2.1 0x279cc keep a0..a2 and tail-call
 * the allocator flush method (+116); the kmem one (T31 alloc_kmem_flush_cache
 * 0x17ccc..0x17d1c) is ioctl(fd, 0xc00c7200, {vaddr, size, dir}) and returns
 * its result.  dir is passed through (1 = write back, 2 = invalidate).
 * Before #2320 ours took no dir and returned 0 on rmem without flushing. */
int IMP_FlushCache(void *virt_addr, uint32_t size, int dir) {
    if (virt_addr == NULL || size == 0) {
        return -1;
    }

    if (dma_init() != 0)
        return -1;
    if (g_is_rmem || g_is_avpu)
        return DMA_RmemFlushCache(virt_addr, size, dir);

    if (g_rmem_supported && g_mem_fd >= 0) {
        uint32_t phys_addr = DMA_VirtToPhys(virt_addr);
        if (phys_addr != 0) {
            mem_alloc_req_t req;
            memset(&req, 0, sizeof(req));
            req.phys_addr = phys_addr;
            req.size = size;
            if (ioctl(g_mem_fd, IOCTL_MEM_FLUSH, &req) != 0) {
                LOG_DMA("FlushCache: ioctl failed for phys=0x%x (%s)", phys_addr, strerror(errno));
            }
        }
    }

    return 0;
}

void *IMP_Phys_to_Virt(uint32_t phys_addr)
{
    return DMA_PhysToVirt(phys_addr);
}

uint32_t IMP_Virt_to_Phys(void *virt_addr)
{
    return DMA_VirtToPhys(virt_addr);
}

void IMP_PoolFree(void *ptr)
{
    (void)IMP_Free((uintptr_t)ptr);
}

/* Vendor T23 0x17f48, T31 0x196e8, T32 0x253f4, T33 0x29788: return 0, no
 * flush.  Ours also writes the lines back (beyond vendor, 6.x (#2320)) and
 * keeps the NULL / 0 refusal; the result stays 0 like the vendor. */
int IMP_PoolFlushCache(void *ptr, uint32_t size)
{
    if (ptr == NULL || size == 0)
        return -1;
    (void)IMP_FlushCache(ptr, size, 1);
    return 0;
}

void *IMP_PoolPhys_to_Virt(uint32_t phys_addr)
{
    return DMA_PhysToVirt(phys_addr);
}

uint32_t IMP_PoolVirt_to_Phys(void *virt_addr)
{
    return DMA_VirtToPhys(virt_addr);
}

/* OEM-compatible rmem cache flush: ioctl(rmem_fd, 0xc00c7200, {vaddr, size, dir})
 * This is the exact ioctl the stock libimp's alloc_kmem_flush_cache() uses.
 * The rmem kernel module handles MIPS cache maintenance correctly for DMA. */
#define RMEM_IOCTL_FLUSH_CACHE  0xc00c7200  /* _IOWR('r', 0, 12-byte-struct) */

struct rmem_flush_info {
    unsigned int addr;   /* cached userspace address in the mapped rmem arena */
    unsigned int size;   /* size in bytes */
    unsigned int dir;    /* 1=WBACK, 2=INV */
};

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    uintptr_t address;
    uintptr_t virtual_base;
    uint32_t phys_addr;
    static unsigned int flush_count;
    unsigned int index;
    int ret;

    if (!virt_addr || size == 0) return -1;
    if (dma_init() != 0 || g_mem_fd < 0) return -1;
    /* #2139: the kernel flush ioctls (rmem, AVPU) pass the direction to dma_cache_sync(), which BUG()s on
     * DMA_NONE and on anything above it; 0 .. 2 are the only valid values (every caller passes one of them) */
    if ((unsigned int)dir > 2u && !g_is_devmem_rmem) {
        LOG_DMA("FlushCache: refused direction %d (valid: 0 .. 2)", dir);
        return -1;
    }

    if (g_is_devmem_rmem) {
        uintptr_t address = (uintptr_t)virt_addr;
        uintptr_t base = (uintptr_t)g_rmem_virt_base;
        uint64_t offset;

        if (address >= base && address - base < g_rmem_size) {
            offset = address - base;
        } else if (address >= g_rmem_base_phys &&
                   address - g_rmem_base_phys < g_rmem_size) {
            offset = address - g_rmem_base_phys;
        } else {
            LOG_DMA("DevmemFlushCache: address %p is outside reserved arena",
                    virt_addr);
            return -1;
        }
        if (offset + size > g_rmem_size) {
            LOG_DMA("DevmemFlushCache: range address=%p size=0x%x exceeds reserved arena",
                    virt_addr, size);
            return -1;
        }

        /* O_SYNC /dev/mem mappings are uncached on MIPS, so CPU stores and
         * device DMA already observe the same physical bytes. */
        index = __sync_add_and_fetch(&flush_count, 1);
        if (index <= 12) {
            LOG_DMA("DevmemFlushCache: uncached virt=%p phys=0x%08x size=0x%x dir=%d [#%u]",
                    virt_addr, g_rmem_base_phys + (uint32_t)offset, size, dir,
                    index);
        }
        return 0;
    }

    if (g_is_avpu) {
        struct avpu_flush_cache_info info;
        DMABufferRecord rec;
        const DMABufferRecord *buf = NULL;
        uint32_t offset = 0;

        if (lookup_buffer_containing_virt(virt_addr, &offset, &rec) ||
            lookup_buffer_containing_phys((uint32_t)(uintptr_t)virt_addr,
                                          &offset, &rec))
            buf = &rec;
        if (buf == NULL || buf->virt_addr == NULL) {
            LOG_DMA("AvpuFlushCache: address %p is outside DMA allocations",
                    virt_addr);
            return -1;
        }

        /* The driver flushes user virtual addresses only: translate a
         * physical address to the buffer's mapping, and keep the range
         * inside the owning buffer (callers round short flushes up). */
        info.addr = (uint32_t)((uintptr_t)buf->virt_addr + offset);
        info.len = size;
        if (offset >= buf->size) {
            LOG_DMA("AvpuFlushCache: offset 0x%x is outside the buffer (size 0x%x)", offset, buf->size);
            return -1;
        }
        if (info.len > buf->size - offset)
            info.len = buf->size - offset;
        /* #2139: the kernel BUG()s on len 0; offset < size above and size != 0 keep it at 1 or more */
        if (info.len == 0)
            return -1;
        info.dir = (uint32_t)dir;
        ret = ioctl(g_mem_fd, AVPU_FLUSH_CACHE, &info);
        index = __sync_add_and_fetch(&flush_count, 1);
        if (index <= 12 || ret != 0) {
            LOG_DMA("AvpuFlushCache: virt=%p phys=0x%08x size=0x%x dir=%d ret=%d [#%u]",
                    virt_addr, buf->phys_addr + offset, info.len, dir, ret,
                    index);
        }
        return ret;
    }

    /*
     * T31's 3.10 rmem driver passes info.addr straight to
     * dma_cache_sync().  It therefore requires the cached userspace alias,
     * not the physical DMA address.  Keep the physical translation below
     * solely for validating that the requested range belongs to our arena
     * and for diagnostics.
     */
    address = (uintptr_t)virt_addr;
    virtual_base = (uintptr_t)g_rmem_virt_base;
    if (g_is_rmem &&
        address >= virtual_base &&
        address - virtual_base < g_rmem_size) {
        phys_addr = g_rmem_base_phys + (uint32_t)(address - virtual_base);
    } else if (address >= g_rmem_base_phys &&
               address - g_rmem_base_phys < g_rmem_size) {
        /* Accept a physical address from legacy callers, but convert it back
         * to the cached alias before issuing the ioctl. */
        phys_addr = (uint32_t)address;
        address = virtual_base + (address - g_rmem_base_phys);
    } else {
        LOG_DMA("RmemFlushCache: address %p is outside rmem mapping", virt_addr);
        return -1;
    }

    if ((uint64_t)(phys_addr - g_rmem_base_phys) + size > g_rmem_size) {
        LOG_DMA("RmemFlushCache: range phys=0x%08x size=0x%x exceeds rmem",
                phys_addr, size);
        return -1;
    }

    struct rmem_flush_info info;
    info.addr = (unsigned int)address;
    info.size = size;
    info.dir = (unsigned int)dir;
    ret = ioctl(g_mem_fd, RMEM_IOCTL_FLUSH_CACHE, &info);
    index = __sync_add_and_fetch(&flush_count, 1);
    if (index <= 12 || ret != 0) {
        LOG_DMA("RmemFlushCache: virt=%p phys=0x%08x size=0x%x dir=%d ret=%d [#%u]",
                virt_addr, phys_addr, size, dir, ret, index);
    }
    return ret;
}

/* ========== IMP_MemPool — Pool management (from OEM BN audit) ========== */


int IMP_MemPool_InitPool(int pool_id, uint32_t size, int flags) {
    IMPDMABufferInfo info;
    MemPoolEntry *pool;

    if (pool_id < 0 || pool_id >= MAX_MEM_POOLS) {
        LOG_DMA("MemPool_InitPool: invalid pool_id %d", pool_id);
        return -1;
    }
    if (size == 0 || size > kCompatMaxAllocSize) {
        LOG_DMA("MemPool_InitPool: invalid size %u", size);
        return -1;
    }

    pthread_mutex_lock(&mempool_mutex);

    pool = &g_mem_pools[pool_id];
    if (pool->in_use) {
        LOG_DMA("MemPool_InitPool: pool %d already in use", pool_id);
        pthread_mutex_unlock(&mempool_mutex);
        return -1;
    }

    /* This path needs both addresses.  Calling the dual-ABI IMP_Alloc with a
     * NULL descriptor returns a status value, not an allocation address. */
    memset(&info, 0, sizeof(info));
    if (DMA_AllocDescriptor(&info, (int)size, "mempool") != 0 ||
        info.phys_addr == 0 || info.virt_addr == 0) {
        LOG_DMA("MemPool_InitPool: DMA allocation failed for pool %d, size %u",
                pool_id, size);
        pthread_mutex_unlock(&mempool_mutex);
        return -1;
    }

    /* the block leaves the registry: lookups and frees of carved buffers
     * must find the carved record, never the block */
    pool->block = claim_buffer(info.phys_addr);
    pool->arena = (RmemArena *)calloc(1, sizeof(*pool->arena));
    if (pool->block == NULL || pool->block == (DMABufferRecord *)(uintptr_t)1 ||
        pool->arena == NULL) {
        LOG_DMA("MemPool_InitPool: pool %d set-up failed", pool_id);
        if (pool->block != NULL && pool->block != (DMABufferRecord *)(uintptr_t)1)
            dma_free_buffer(pool->block);
        else
            IMP_Free(info.phys_addr);
        free(pool->arena);
        memset(pool, 0, sizeof(*pool));
        pthread_mutex_unlock(&mempool_mutex);
        return -1;
    }
    rmem_arena_init(pool->arena, size);
    pool->in_use = 1;
    pool->pool_id = pool_id;
    pool->size = size;
    pool->phys_base = info.phys_addr;
    pool->virt_base = (void *)(uintptr_t)info.virt_addr;
    (void)flags;

    pthread_mutex_unlock(&mempool_mutex);
    LOG_DMA("MemPool_InitPool: pool=%d size=%u phys=0x%x",
            pool_id, size, info.phys_addr);
    return 0;
}

int IMP_MemPool_Release(int pool_id) {
    if (pool_id < 0 || pool_id >= MAX_MEM_POOLS) {
        LOG_DMA("MemPool_Release: invalid pool_id %d", pool_id);
        return -1;
    }

    pthread_mutex_lock(&mempool_mutex);

    MemPoolEntry *pool = &g_mem_pools[pool_id];
    if (!pool->in_use) {
        pthread_mutex_unlock(&mempool_mutex);
        return 0;
    }

    if (pool->live > 0) {
        /* carved buffers still in use: the block must stay (#2322) */
        LOG_DMA("MemPool_Release: pool %d has %d live buffers", pool_id, pool->live);
        pthread_mutex_unlock(&mempool_mutex);
        return -1;
    }
    if (pool->block != NULL)
        dma_free_buffer(pool->block);
    free(pool->arena);

    memset(pool, 0, sizeof(*pool));
    pthread_mutex_unlock(&mempool_mutex);
    LOG_DMA("MemPool_Release: pool=%d freed", pool_id);
    return 0;
}

int IMP_MemPool_GetById(int pool_id, void *info_out) {
    if (pool_id < 0 || pool_id >= MAX_MEM_POOLS || info_out == NULL) {
        return -1;
    }

    pthread_mutex_lock(&mempool_mutex);

    MemPoolEntry *pool = &g_mem_pools[pool_id];
    if (!pool->in_use) {
        pthread_mutex_unlock(&mempool_mutex);
        return -1;
    }

    /* OEM returns pool info — fill a generic struct with phys/virt/size */
    IMPDMABufferInfo *out = (IMPDMABufferInfo *)info_out;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "mempool_%d", pool_id);
    out->phys_addr = pool->phys_base;
    out->virt_addr = (uint32_t)(uintptr_t)pool->virt_base;
    out->size = pool->size;
    out->pool_id = (uint32_t)pool_id;

    pthread_mutex_unlock(&mempool_mutex);
    return 0;
}

/* ========== IMP_Alloc debug/attr functions (from OEM BN audit) ========== */

/* Per-buffer allocation attributes (OEM stores alignment, cache policy, etc.) */
typedef struct {
    uint32_t alignment;
    uint32_t cache_policy;  /* 0=cached, 1=uncached */
} AllocAttr;

static AllocAttr g_alloc_attr = {0x1000, 0}; /* Default: 4K alignment, cached */
static AllocAttr g_pool_alloc_attr = {0x1000, 0};

/* Vendor form on every SoC that builds this file (spAllocMem; T20 3.12.0 / T21 1.0.33, T23 1.3.0 IMP_Sp_Alloc 0x155c0/0x155c8,
 * T30 1.0.5 0x1dcb8/0x1dcc0, T31 1.1.6 0x16f40/0x16f48, T32 2.2.0 0x208a4/0x208ac, T33 2.0.2.1 0x27148/0x27150: info and address
 * must be non-zero, then the allocator method and IMP_Get_Info(info, addr)).  The second argument is the PHYSICAL address of a live
 * allocation; the call takes one more reference on that buffer (vendor counter at node +16 on T20/T21, +48 on T31 spAllocMem
 * 0x13a5c..0x13a68), fills the descriptor and returns 0; -1 for an unknown address.  Every IMP_Sp_Alloc is paired with one more
 * IMP_Free; the buffer is released by the last one.  Before #2321 T23/T30/T31/T32/T33 exported a (size, tag) form instead. */
int IMP_Sp_Alloc(IMPDMABufferInfo *info, uintptr_t phys_addr) {
    DMABufferRecord *buf = NULL;
    int i;

    if (info == NULL || phys_addr == 0)
        return -1;
    pthread_mutex_lock(&g_registry_mutex);
    for (i = 0; i < MAX_DMA_BUFFERS; i++) {
        if (g_buffer_registry[i] != NULL && g_buffer_registry[i]->phys_addr == (uint32_t)phys_addr) {
            buf = g_buffer_registry[i];
            buf->extra_refs++;
            fill_dma_info(info, buf);   /* under the lock: a concurrent IMP_Free may drop the record */
            break;
        }
    }
    pthread_mutex_unlock(&g_registry_mutex);
    if (buf == NULL)
        return -1;
    return 0;
}

int IMP_Alloc_Set_Attr(uint32_t alignment, uint32_t cache_policy) {
    g_alloc_attr.alignment = (alignment > 0) ? alignment : 0x1000;
    g_alloc_attr.cache_policy = cache_policy;
    LOG_DMA("Alloc_Set_Attr: align=%u, cache=%u", g_alloc_attr.alignment, g_alloc_attr.cache_policy);
    return 0;
}

int IMP_Alloc_Get_Attr(uint32_t *alignment, uint32_t *cache_policy) {
    if (alignment) *alignment = g_alloc_attr.alignment;
    if (cache_policy) *cache_policy = g_alloc_attr.cache_policy;
    return 0;
}

int IMP_Alloc_Dump(void) {
    pthread_mutex_lock(&g_registry_mutex);
    int count = 0;
    size_t total_size = 0;

    LOG_DMA("===== IMP_Alloc_Dump =====");
    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        DMABufferRecord *buf = g_buffer_registry[i];
        if (buf != NULL) {
            LOG_DMA("  [%d] phys=0x%08x virt=%p size=%u tag=%s",
                    i, buf->phys_addr, buf->virt_addr, buf->size, buf->tag);
            total_size += buf->size;
            count++;
        }
    }
    LOG_DMA("  Total: %d buffers, %zu bytes", count, total_size);
    pthread_mutex_unlock(&g_registry_mutex);

    pthread_mutex_lock(&g_alloc_mutex);
    if (g_rmem_arena_ready)
        LOG_DMA("  rmem: used %zu of %zu, largest free block %zu, %d allocations",
                g_rmem_arena.used, g_rmem_arena.size,
                rmem_arena_largest_gap(&g_rmem_arena), g_rmem_arena.count);
    pthread_mutex_unlock(&g_alloc_mutex);
    LOG_DMA("==========================");
    return 0;
}

int IMP_Alloc_Dump_To_File(const char *path) {
    if (!path) return -1;

    FILE *fp = fopen(path, "w");
    if (!fp) {
        LOG_DMA("Alloc_Dump_To_File: cannot open %s: %s", path, strerror(errno));
        return -1;
    }

    pthread_mutex_lock(&g_registry_mutex);
    int count = 0;
    size_t total_size = 0;

    fprintf(fp, "===== IMP_Alloc_Dump =====\n");
    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        DMABufferRecord *buf = g_buffer_registry[i];
        if (buf != NULL) {
            fprintf(fp, "[%d] phys=0x%08x virt=%p size=%u pool=%u tag=%s name=%s\n",
                    i, buf->phys_addr, buf->virt_addr, buf->size,
                    buf->pool_id, buf->tag, buf->name);
            total_size += buf->size;
            count++;
        }
    }
    fprintf(fp, "Total: %d buffers, %zu bytes\n", count, total_size);

    pthread_mutex_unlock(&g_registry_mutex);
    fclose(fp);
    return 0;
}

int IMP_PoolAlloc_Set_Attr(uint32_t alignment, uint32_t cache_policy) {
    g_pool_alloc_attr.alignment = (alignment > 0) ? alignment : 0x1000;
    g_pool_alloc_attr.cache_policy = cache_policy;
    LOG_DMA("PoolAlloc_Set_Attr: align=%u, cache=%u",
            g_pool_alloc_attr.alignment, g_pool_alloc_attr.cache_policy);
    return 0;
}

int IMP_PoolAlloc_Get_Attr(uint32_t *alignment, uint32_t *cache_policy) {
    if (alignment) *alignment = g_pool_alloc_attr.alignment;
    if (cache_policy) *cache_policy = g_pool_alloc_attr.cache_policy;
    return 0;
}

int IMP_PoolAlloc_Dump(void) {
    LOG_DMA("===== IMP_PoolAlloc_Dump =====");

    pthread_mutex_lock(&mempool_mutex);
    for (int i = 0; i < MAX_MEM_POOLS; i++) {
        MemPoolEntry *pool = &g_mem_pools[i];
        if (pool->in_use) {
            LOG_DMA("  Pool[%d]: phys=0x%08x virt=%p size=%u",
                    i, pool->phys_base, pool->virt_base, pool->size);
        }
    }
    pthread_mutex_unlock(&mempool_mutex);

    /* Also dump pool-allocated buffers from the registry */
    pthread_mutex_lock(&g_registry_mutex);
    int count = 0;
    for (int i = 0; i < MAX_DMA_BUFFERS; i++) {
        DMABufferRecord *buf = g_buffer_registry[i];
        if (buf != NULL && buf->pool_id > 0) {
            LOG_DMA("  Buf[%d] pool=%u phys=0x%08x size=%u tag=%s",
                    i, buf->pool_id, buf->phys_addr, buf->size, buf->tag);
            count++;
        }
    }
    LOG_DMA("  Pool buffers: %d", count);
    LOG_DMA("==============================");
    pthread_mutex_unlock(&g_registry_mutex);
    return 0;
}
