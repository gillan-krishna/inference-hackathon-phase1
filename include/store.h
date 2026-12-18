#ifndef INFER_STORE_H
#define INFER_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORE_HEADER_BYTES 4096u
#define STORE_INDEX_ENTRY_BYTES 16u
#define STORE_RECORD_HEAD_BYTES 16u
#define STORE_MAX_VALUES 4096u
#define STORE_MAGIC_STR "P1STORE1"
#define STORE_PREFIX_BUCKETS 65536u
#define STORE_REC_SHARDS 256u

typedef struct store_index_entry {
    uint64_t key;
    uint64_t record_offset;
} store_index_entry_t;

typedef struct store_rec_slot {
    uint64_t key;
    uint32_t data_off;
    uint16_t count;
    uint8_t active;
    uint8_t accessed;
} store_rec_slot_t;

typedef struct store_rec_shard {
    _Alignas(64) uint32_t rwlock;
    uint32_t write_pos;
    uint32_t head;
    uint32_t tail;
    uint32_t live_count;
    uint32_t slot_cap;
    uint32_t slot_mask;
    uint32_t ht_mask;
    uint32_t data_cap;
    unsigned char *data;
    store_rec_slot_t *slots;
    uint32_t *ht;
} store_rec_shard_t;

typedef struct store_io_pool store_io_pool_t;

typedef struct store_io_comp {
    double score;
    uint32_t job_idx;
    int32_t rc;
} store_io_comp_t;

typedef enum store_probe_res {
    STORE_PROBE_ERR = -1,
    STORE_PROBE_HIT = 0,
    STORE_PROBE_NOT_FOUND = 1,
    STORE_PROBE_MISS = 2
} store_probe_res_t;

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
    store_rec_shard_t *shards;
    store_io_pool_t *io_pool;
} entity_store_t;

int store_open(entity_store_t *store, const char *data_dir, uint32_t worker_count);
void store_close(entity_store_t *store);
int store_lookup_score(const entity_store_t *store, uint64_t key,
                       double *out_score, bool *out_found);
store_probe_res_t store_probe_or_locate(const entity_store_t *store, uint64_t key,
                                        double *out_score, uint64_t *out_record_offset);
int store_read_and_eval_at(const entity_store_t *store, uint64_t key,
                           uint64_t record_offset, double *out_score);

void store_io_register_worker(const entity_store_t *store, uint32_t worker_id,
                              int wake_efd, uint32_t *in_epoll_ptr);
void store_io_unregister_worker(const entity_store_t *store, uint32_t worker_id);
int store_io_submit(const entity_store_t *store, uint32_t worker_id, uint32_t job_idx,
                    uint64_t key, uint64_t record_offset);
bool store_io_has_completions(const entity_store_t *store, uint32_t worker_id);
uint32_t store_io_drain(const entity_store_t *store, uint32_t worker_id,
                        store_io_comp_t *out_comps, uint32_t max_comps);

static inline void store_prefetch_key(const entity_store_t *store, uint64_t key) {
    if (store != NULL && store->shards != NULL) {
        uint64_t h = key * UINT64_C(11400714819323198485);
        const store_rec_shard_t *shard =
            &store->shards[(size_t)((h >> 56u) & (uint64_t)(STORE_REC_SHARDS - 1u))];
        __builtin_prefetch(shard, 0, 1);
        if (shard->ht != NULL) {
            uint32_t b = (uint32_t)((h >> 32u) & (uint64_t)shard->ht_mask);
            __builtin_prefetch(&shard->ht[b], 0, 1);
        }
    }
}

#endif /* INFER_STORE_H */
