#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <sys/mman.h>
#endif

#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#define ALLOC_ASAN_POISON(addr, sz) ASAN_POISON_MEMORY_REGION((addr), (sz))
#define ALLOC_ASAN_UNPOISON(addr, sz) ASAN_UNPOISON_MEMORY_REGION((addr), (sz))
#else
#define ALLOC_ASAN_POISON(addr, sz) ((void)(addr), (void)(sz))
#define ALLOC_ASAN_UNPOISON(addr, sz) ((void)(addr), (void)(sz))
#endif

#define ALLOC_DEFAULT_MEM_MB 1024u
#define ALLOC_MIN_MEM_MB 16u
#define ALLOC_MAX_MEM_MB 2048u
#define ALLOC_BYTES_PER_MIB ((size_t)1024u * (size_t)1024u)
#define ALLOC_ARENA_ALIGN ((size_t)64u)

#define ALLOC_HDR_SIZE ((size_t)16u)
#define ALLOC_MAGIC_SLAB 0x534C4142u
#define ALLOC_MAGIC_HEAP 0x48454150u
#define ALLOC_NUM_CLASSES 12u
#define ALLOC_MAX_POOLS 128u

typedef struct alloc_hdr {
    uint32_t magic;
    uint16_t class_idx;
    uint16_t pool_id;
    uint64_t req_size;
} alloc_hdr_t;

_Static_assert(sizeof(alloc_hdr_t) == ALLOC_HDR_SIZE, "alloc_hdr_t must be 16 bytes");
_Static_assert(offsetof(alloc_hdr_t, req_size) == 8u, "alloc_hdr_t req_size offset must be 8 bytes");

typedef struct alloc_pool {
    _Alignas(64) unsigned char *local_free[ALLOC_NUM_CLASSES];
    _Alignas(64) unsigned char *remote_free[ALLOC_NUM_CLASSES];
} alloc_pool_t;

static const size_t k_class_caps[ALLOC_NUM_CLASSES] = {
    32u, 64u, 128u, 256u, 512u, 1024u,
    2048u, 4096u, 8192u, 16384u, 32768u, 65536u
};

static unsigned char *g_arena_base = NULL;
static size_t g_arena_cap = 0u;
static size_t g_arena_used = 0u;
static bool g_arena_mmap = false;

static _Alignas(64) alloc_pool_t g_pools[ALLOC_MAX_POOLS];
static uint32_t g_pool_count = 0u;
static uint32_t g_pool_gen = 1u;

static _Thread_local int32_t tls_pool_id = -1;
static _Thread_local uint32_t tls_pool_gen = 0u;

static size_t detect_cgroup_default_mb(void) {
#ifdef __linux__
    FILE *fp = fopen("/sys/fs/cgroup/memory.max", "r");
    if (fp != NULL) {
        char buf[64];
        size_t n = fread(buf, 1u, sizeof(buf) - 1u, fp);
        (void)fclose(fp);
        buf[n] = '\0';
        if (buf[0] >= '0' && buf[0] <= '9') {
            char *end = NULL;
            errno = 0;
            unsigned long long limit_bytes = strtoull(buf, &end, 10);
            if (errno == 0 && end != buf && limit_bytes > 0ull) {
                unsigned long long half_mb = (limit_bytes / 2ull) / (unsigned long long)ALLOC_BYTES_PER_MIB;
                if (half_mb < (unsigned long long)ALLOC_MIN_MEM_MB) {
                    return ALLOC_MIN_MEM_MB;
                }
                if (half_mb < (unsigned long long)ALLOC_DEFAULT_MEM_MB) {
                    return (size_t)half_mb;
                }
            }
        }
    }
#endif
    return ALLOC_DEFAULT_MEM_MB;
}

static size_t parse_mem_mb(const char *env_val) {
    if (env_val == NULL || env_val[0] == '\0') {
        return detect_cgroup_default_mb();
    }

    const char *p = env_val;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p < '0' || *p > '9') {
        return ALLOC_DEFAULT_MEM_MB;
    }

    char *endptr = NULL;
    errno = 0;
    unsigned long parsed = strtoul(p, &endptr, 10);
    if (endptr == p || *endptr != '\0') {
        return ALLOC_DEFAULT_MEM_MB;
    }
    if (errno == ERANGE || parsed > (unsigned long)ALLOC_MAX_MEM_MB) {
        return ALLOC_MAX_MEM_MB;
    }
    if (parsed < (unsigned long)ALLOC_MIN_MEM_MB) {
        return ALLOC_MIN_MEM_MB;
    }
    return (size_t)parsed;
}

void alloc_init(void) {
    if (g_arena_base != NULL) {
        return;
    }

    size_t mem_mb = parse_mem_mb(getenv("SERVER_MEM_MB"));
    if (mem_mb > SIZE_MAX / ALLOC_BYTES_PER_MIB) {
        mem_mb = ALLOC_MAX_MEM_MB;
    }

    size_t cap_bytes = mem_mb * ALLOC_BYTES_PER_MIB;
    unsigned char *buf = NULL;
    bool used_mmap = false;

#ifdef __linux__
    void *mapped = mmap(NULL, cap_bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, (off_t)0);
    if (mapped != MAP_FAILED) {
        buf = (unsigned char *)mapped;
        used_mmap = true;
#ifdef MADV_HUGEPAGE
        (void)madvise(mapped, cap_bytes, MADV_HUGEPAGE);
#endif
    }
#endif
    if (buf == NULL) {
        buf = (unsigned char *)calloc((size_t)1u, cap_bytes);
    }
    if (buf == NULL) {
        (void)fprintf(stderr, "alloc_init: failed to allocate %zu bytes\n", cap_bytes);
        exit(EXIT_FAILURE);
    }

    g_arena_base = buf;
    g_arena_cap = cap_bytes;
    g_arena_used = 0u;
    g_arena_mmap = used_mmap;

    (void)memset(g_pools, 0, sizeof(g_pools));
    __atomic_store_n(&g_pool_count, 0u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_pool_gen, 1u, __ATOMIC_RELEASE);

    /* Align initial offset to 64 bytes if the backing buffer is less aligned. */
    uintptr_t base_addr = (uintptr_t)g_arena_base;
    uintptr_t align_mask = (uintptr_t)ALLOC_ARENA_ALIGN - (uintptr_t)1u;
    uintptr_t misalign = base_addr & align_mask;
    if (misalign != 0u) {
        size_t pad = (size_t)((uintptr_t)ALLOC_ARENA_ALIGN - misalign);
        if (pad <= g_arena_cap) {
            g_arena_used = pad;
        }
    }
}

void alloc_shutdown(void) {
    if (g_arena_base != NULL) {
        ALLOC_ASAN_UNPOISON(g_arena_base, g_arena_cap);
#ifdef __linux__
        if (g_arena_mmap) {
            (void)munmap(g_arena_base, g_arena_cap);
        } else {
            free(g_arena_base);
        }
#else
        free(g_arena_base);
#endif
    }
    g_arena_base = NULL;
    g_arena_cap = 0u;
    g_arena_used = 0u;
    g_arena_mmap = false;
    (void)memset(g_pools, 0, sizeof(g_pools));
    __atomic_store_n(&g_pool_count, 0u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_pool_gen, 1u, __ATOMIC_RELEASE);
}

void *alloc_aligned(size_t size, size_t align) {
    if (g_arena_base == NULL || size == 0u) {
        return NULL;
    }
    if (align < sizeof(void *) || (align & (align - 1u)) != 0u) {
        return NULL;
    }

    uintptr_t base_addr = (uintptr_t)g_arena_base;
    uintptr_t mask = (uintptr_t)align - (uintptr_t)1u;
    size_t cur_used = __atomic_load_n(&g_arena_used, __ATOMIC_RELAXED);

    for (;;) {
        if (cur_used > g_arena_cap) {
            return NULL;
        }
        uintptr_t cur_addr = base_addr + (uintptr_t)cur_used;
        if (cur_addr > UINTPTR_MAX - mask) {
            return NULL;
        }

        uintptr_t aligned_addr = (cur_addr + mask) & ~mask;
        size_t aligned_off = (size_t)(aligned_addr - base_addr);
        if (aligned_off > g_arena_cap || size > g_arena_cap - aligned_off) {
            return NULL;
        }

        size_t next_used = aligned_off + size;
        if (__atomic_compare_exchange_n(&g_arena_used,
                                        &cur_used,
                                        next_used,
                                        false,
                                        __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            return g_arena_base + aligned_off;
        }
    }
}

size_t alloc_capacity_bytes(void) {
    return g_arena_cap;
}

size_t alloc_used_bytes(void) {
    return __atomic_load_n(&g_arena_used, __ATOMIC_ACQUIRE);
}

/* ------------------------------------------------------------------------- */
/* Lock-Free Per-Thread Slab Pool (R3-compliant, 16-byte aligned payloads)   */
/* ------------------------------------------------------------------------- */

static int32_t size_to_class(size_t size) {
    if (size <= 32u) {
        return 0;
    }
    if (size > 65536u) {
        return -1;
    }
    unsigned int lz = (unsigned int)__builtin_clzll((unsigned long long)(size - 1u));
    return (int32_t)(59u - lz);
}

static size_t class_refill_count(uint32_t class_idx) {
    size_t stride = ALLOC_HDR_SIZE + k_class_caps[class_idx];
    size_t target = 65536u;
    if (class_idx >= 6u && class_idx <= 8u) {
        target = 131072u;
    } else if (class_idx == 9u) {
        return 8u;
    } else if (class_idx == 10u) {
        return 4u;
    } else if (class_idx >= 11u) {
        return 2u;
    }
    size_t cnt = target / stride;
    return (cnt > 0u) ? cnt : 1u;
}

static void write_hdr(unsigned char *payload, const alloc_hdr_t *hdr) {
    (void)memcpy(payload - ALLOC_HDR_SIZE, hdr, sizeof(*hdr));
}

static inline void write_req_size(unsigned char *payload, size_t req) {
    uint64_t req_sz = (uint64_t)req;
    (void)memcpy(payload - sizeof(uint64_t), &req_sz, sizeof(req_sz));
}

static alloc_hdr_t read_hdr(const unsigned char *payload) {
    alloc_hdr_t hdr;
    (void)memcpy(&hdr, payload - ALLOC_HDR_SIZE, sizeof(hdr));
    return hdr;
}

static unsigned char *load_next_ptr(unsigned char *payload) {
    unsigned char *next = NULL;
    ALLOC_ASAN_UNPOISON(payload, sizeof(next));
    (void)memcpy(&next, payload, sizeof(next));
    return next;
}

static void store_next_ptr(unsigned char *payload, unsigned char *next) {
    ALLOC_ASAN_UNPOISON(payload, sizeof(next));
    (void)memcpy(payload, &next, sizeof(next));
}

static int32_t get_thread_pool_id(void) {
    uint32_t cur_gen = __atomic_load_n(&g_pool_gen, __ATOMIC_RELAXED);
    if (__builtin_expect(tls_pool_gen != cur_gen, 0)) {
        tls_pool_gen = cur_gen;
        uint32_t id = __atomic_fetch_add(&g_pool_count, 1u, __ATOMIC_RELAXED);
        tls_pool_id = (id < ALLOC_MAX_POOLS) ? (int32_t)id : -1;
    }
    return tls_pool_id;
}

static unsigned char *refill_class(alloc_pool_t *pool, uint16_t pool_id, uint32_t class_idx) {
    size_t cap = k_class_caps[class_idx];
    size_t stride = ALLOC_HDR_SIZE + cap;
    size_t count = class_refill_count(class_idx);

    unsigned char *chunk = (unsigned char *)alloc_aligned(count * stride, ALLOC_ARENA_ALIGN);
    if (chunk == NULL && count > 1u) {
        count = 1u;
        chunk = (unsigned char *)alloc_aligned(stride, ALLOC_ARENA_ALIGN);
    }
    if (chunk == NULL) {
        return NULL;
    }

    alloc_hdr_t hdr;
    hdr.magic = ALLOC_MAGIC_SLAB;
    hdr.class_idx = (uint16_t)class_idx;
    hdr.pool_id = pool_id;
    hdr.req_size = 0u;

    /* Push blocks [1 .. count-1] onto local_free and return block 0 directly. */
    unsigned char *head = pool->local_free[class_idx];
    for (size_t i = count; i > 1u; i--) {
        unsigned char *blk = chunk + ((i - 1u) * stride);
        unsigned char *payload = blk + ALLOC_HDR_SIZE;
        write_hdr(payload, &hdr);
        store_next_ptr(payload, head);
        ALLOC_ASAN_POISON(payload, cap);
        head = payload;
    }
    pool->local_free[class_idx] = head;

    unsigned char *first_payload = chunk + ALLOC_HDR_SIZE;
    write_hdr(first_payload, &hdr);
    return first_payload;
}

static void *heap_fallback_malloc(size_t size) {
    if (size > SIZE_MAX - ALLOC_HDR_SIZE) {
        return NULL;
    }
    unsigned char *raw = (unsigned char *)malloc(ALLOC_HDR_SIZE + size);
    if (raw == NULL) {
        return NULL;
    }
    alloc_hdr_t hdr;
    hdr.magic = ALLOC_MAGIC_HEAP;
    hdr.class_idx = 0u;
    hdr.pool_id = 0u;
    hdr.req_size = (uint64_t)size;
    unsigned char *payload = raw + ALLOC_HDR_SIZE;
    write_hdr(payload, &hdr);
    return payload;
}

void *alloc_pool_malloc(size_t size) {
    size_t req = (size == 0u) ? 1u : size;
    int32_t cls = size_to_class(req);
    if (cls < 0 || g_arena_base == NULL) {
        return heap_fallback_malloc(req);
    }

    int32_t pid = get_thread_pool_id();
    if (pid < 0) {
        return heap_fallback_malloc(req);
    }

    uint32_t cidx = (uint32_t)cls;
    alloc_pool_t *pool = &g_pools[(uint32_t)pid];
    unsigned char *payload = pool->local_free[cidx];

    if (payload == NULL) {
        /* Drain any cross-thread remote frees in one atomic exchange (ABA-free). */
        unsigned char *remote = NULL;
        if (__builtin_expect(__atomic_load_n(&pool->remote_free[cidx], __ATOMIC_RELAXED) != NULL, 0)) {
            remote = __atomic_exchange_n(&pool->remote_free[cidx], NULL, __ATOMIC_ACQ_REL);
        }
        if (remote != NULL) {
            payload = remote;
            pool->local_free[cidx] = load_next_ptr(remote);
        } else {
            payload = refill_class(pool, (uint16_t)pid, cidx);
            if (payload == NULL) {
                return heap_fallback_malloc(req);
            }
        }
    } else {
        pool->local_free[cidx] = load_next_ptr(payload);
    }

    size_t cap = k_class_caps[cidx];
    ALLOC_ASAN_UNPOISON(payload, req);
    if (req < cap) {
        ALLOC_ASAN_POISON(payload + req, cap - req);
    }

    write_req_size(payload, req);
    return payload;
}

void *alloc_pool_calloc(size_t nmemb, size_t size) {
    if (nmemb != 0u && size > SIZE_MAX / nmemb) {
        return NULL;
    }
    size_t total = nmemb * size;
    void *ptr = alloc_pool_malloc(total);
    if (ptr != NULL && total > 0u) {
        (void)memset(ptr, 0, total);
    }
    return ptr;
}

void alloc_pool_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    unsigned char *payload = (unsigned char *)ptr;
    alloc_hdr_t hdr = read_hdr(payload);

    if (hdr.magic == ALLOC_MAGIC_HEAP) {
        free(payload - ALLOC_HDR_SIZE);
        return;
    }
    if (hdr.magic != ALLOC_MAGIC_SLAB ||
        hdr.class_idx >= ALLOC_NUM_CLASSES ||
        hdr.pool_id >= ALLOC_MAX_POOLS) {
        return;
    }

    uint32_t cidx = (uint32_t)hdr.class_idx;
    size_t cap = k_class_caps[cidx];

    int32_t my_pid = get_thread_pool_id();
    alloc_pool_t *owner = &g_pools[(uint32_t)hdr.pool_id];

    if (my_pid == (int32_t)hdr.pool_id) {
        store_next_ptr(payload, owner->local_free[cidx]);
        ALLOC_ASAN_POISON(payload, cap);
        owner->local_free[cidx] = payload;
        return;
    }

    ALLOC_ASAN_POISON(payload + sizeof(unsigned char *), cap - sizeof(unsigned char *));
    unsigned char *head = __atomic_load_n(&owner->remote_free[cidx], __ATOMIC_RELAXED);
    for (;;) {
        store_next_ptr(payload, head);
        if (__atomic_compare_exchange_n(&owner->remote_free[cidx],
                                        &head,
                                        payload,
                                        false,
                                        __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
            return;
        }
    }
}

void *alloc_pool_realloc(void *ptr, size_t size) {
    if (ptr == NULL) {
        return alloc_pool_malloc(size);
    }
    if (size == 0u) {
        alloc_pool_free(ptr);
        return NULL;
    }

    unsigned char *payload = (unsigned char *)ptr;
    alloc_hdr_t hdr = read_hdr(payload);

    if (hdr.magic == ALLOC_MAGIC_SLAB && hdr.class_idx < ALLOC_NUM_CLASSES) {
        size_t cap = k_class_caps[hdr.class_idx];
        if (size <= cap) {
            ALLOC_ASAN_UNPOISON(payload, size);
            if (size < cap) {
                ALLOC_ASAN_POISON(payload + size, cap - size);
            }
            write_req_size(payload, size);
            return payload;
        }

        void *new_ptr = alloc_pool_malloc(size);
        if (new_ptr == NULL) {
            return NULL;
        }
        size_t copy_len = (size_t)hdr.req_size;
        if (copy_len > size) {
            copy_len = size;
        }
        if (copy_len > 0u) {
            (void)memcpy(new_ptr, payload, copy_len);
        }
        alloc_pool_free(payload);
        return new_ptr;
    }

    if (hdr.magic == ALLOC_MAGIC_HEAP) {
        if (size > SIZE_MAX - ALLOC_HDR_SIZE) {
            return NULL;
        }
        unsigned char *raw = (unsigned char *)realloc(payload - ALLOC_HDR_SIZE,
                                                      ALLOC_HDR_SIZE + size);
        if (raw == NULL) {
            return NULL;
        }
        unsigned char *new_payload = raw + ALLOC_HDR_SIZE;
        hdr.req_size = (uint64_t)size;
        write_hdr(new_payload, &hdr);
        return new_payload;
    }

    return NULL;
}
