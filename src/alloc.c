#include "alloc.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALLOC_DEFAULT_MEM_MB 512u
#define ALLOC_MIN_MEM_MB 16u
#define ALLOC_MAX_MEM_MB 2048u
#define ALLOC_BYTES_PER_MIB ((size_t)1024u * (size_t)1024u)
#define ALLOC_ARENA_ALIGN ((size_t)64u)

static unsigned char *g_arena_base = NULL;
static size_t g_arena_cap = 0u;
static size_t g_arena_used = 0u;

static size_t parse_mem_mb(const char *env_val) {
    if (env_val == NULL || env_val[0] == '\0') {
        return ALLOC_DEFAULT_MEM_MB;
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
    unsigned char *buf = calloc((size_t)1u, cap_bytes);
    if (buf == NULL) {
        (void)fprintf(stderr, "alloc_init: failed to allocate %zu bytes\n", cap_bytes);
        exit(EXIT_FAILURE);
    }

    g_arena_base = buf;
    g_arena_cap = cap_bytes;
    g_arena_used = 0u;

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
    free(g_arena_base);
    g_arena_base = NULL;
    g_arena_cap = 0u;
    g_arena_used = 0u;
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
