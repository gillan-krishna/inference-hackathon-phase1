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
#define STORE_CACHE_SLOTS 262144u
#define STORE_PREFIX_BUCKETS 65536u

typedef struct store_index_entry {
    uint64_t key;
    uint64_t record_offset;
} store_index_entry_t;

typedef struct store_cache_slot {
    uint64_t seq;
    uint64_t key;
    double score;
} store_cache_slot_t;

typedef struct entity_store {
    int fd;
    uint64_t count;
    uint64_t index_offset;
    uint64_t records_offset;
    uint64_t file_size;
    const store_index_entry_t *index_entries;
    uint32_t *prefix_hi;
    store_cache_slot_t *cache;
} entity_store_t;

int store_open(entity_store_t *store, const char *data_dir);
void store_close(entity_store_t *store);
int store_lookup_score(const entity_store_t *store, uint64_t key,
                       double *out_score, bool *out_found);

#endif /* INFER_STORE_H */
