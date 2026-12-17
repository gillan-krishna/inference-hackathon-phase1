#ifndef INFER_STORE_H
#define INFER_STORE_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORE_HEADER_BYTES 4096u
#define STORE_INDEX_ENTRY_BYTES 16u
#define STORE_RECORD_HEAD_BYTES 16u
#define STORE_MAX_VALUES 4096u
#define STORE_MAGIC_STR "P1STORE1"
#define STORE_CACHE_SETS 131072u
#define STORE_CACHE_WAYS 3u
#define STORE_PREFIX_BUCKETS 65536u
#define STORE_SYNC_PREREDUCE_MAX_COUNT 200000u
#define STORE_SYNC_PREREDUCE_MAX_BYTES ((uint64_t)512u * 1024u * 1024u)

typedef struct store_index_entry {
    uint64_t key;
    uint64_t record_offset;
} store_index_entry_t;

typedef struct store_cache_set {
    uint32_t seq;
    uint32_t meta;
    uint64_t keys[STORE_CACHE_WAYS];
    double scores[STORE_CACHE_WAYS];
    uint64_t pad_tail;
} store_cache_set_t;

typedef struct store_bg_state {
    uint64_t next_idx;
    uint64_t advise_pos;
    unsigned char *scan_buf;
    size_t scan_buf_cap;
    pthread_t thread;
    uint32_t worker_count;
    bool thread_started;
    _Alignas(64) int stop;
    bool done;
} store_bg_state_t;

typedef struct entity_store {
    int fd;
    uint64_t count;
    uint64_t index_offset;
    uint64_t records_offset;
    uint64_t file_size;
    uint64_t key_min;
    uint64_t key_max;
    uint32_t prefix_shift;
    bool use_avx2;
    const store_index_entry_t *index_entries;
    uint32_t *prefix_hi;
    store_cache_set_t *cache;
    uint64_t *precomputed_bits;
    store_bg_state_t *bg;
} entity_store_t;

int store_open(entity_store_t *store, const char *data_dir, uint32_t worker_count);
void store_close(entity_store_t *store);
int store_lookup_score(const entity_store_t *store, uint64_t key,
                       double *out_score, bool *out_found);
void store_pre_reduce_step(const entity_store_t *store);

static inline void store_prefetch_key(const entity_store_t *store, uint64_t key) {
    if (store != NULL && store->cache != NULL) {
        uint64_t h = (key * UINT64_C(11400714819323198485)) >> 47u;
        size_t idx = (size_t)(h & (uint64_t)(STORE_CACHE_SETS - 1u));
        __builtin_prefetch(&store->cache[idx], 0, 1);
    }
}

#endif /* INFER_STORE_H */
