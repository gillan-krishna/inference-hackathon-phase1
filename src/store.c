#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "store.h"
#include "alloc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

_Static_assert(sizeof(store_index_entry_t) == STORE_INDEX_ENTRY_BYTES,
               "store_index_entry_t must match on-disk 16-byte layout");
_Static_assert((STORE_CACHE_SLOTS & (STORE_CACHE_SLOTS - 1u)) == 0u,
               "STORE_CACHE_SLOTS must be a power of 2");

static uint32_t read_le_u32(const unsigned char *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static uint64_t read_le_u64(const unsigned char *p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8u) |
           ((uint64_t)p[2] << 16u) |
           ((uint64_t)p[3] << 24u) |
           ((uint64_t)p[4] << 32u) |
           ((uint64_t)p[5] << 40u) |
           ((uint64_t)p[6] << 48u) |
           ((uint64_t)p[7] << 56u);
}

static int pread_exact(int fd, unsigned char *buf, size_t len, uint64_t offset) {
    size_t done = 0u;
    while (done < len) {
        if (offset > UINT64_MAX - (uint64_t)done) {
            return -1;
        }
        uint64_t cur_off = offset + (uint64_t)done;
        if (cur_off > (uint64_t)INT64_MAX) {
            return -1;
        }
        ssize_t rc = pread(fd, buf + done, len - done, (off_t)cur_off);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (rc == 0) {
            return -1;
        }
        done += (size_t)rc;
    }
    return 0;
}

static int store_try_load_index(entity_store_t *store) {
    if (store->count == 0u) {
        return 0;
    }
    if (store->count > (uint64_t)(SIZE_MAX / STORE_INDEX_ENTRY_BYTES)) {
        return 0;
    }

    size_t index_bytes = (size_t)store->count * (size_t)STORE_INDEX_ENTRY_BYTES;
    size_t cap = alloc_capacity_bytes();
    size_t used = alloc_used_bytes();
    size_t avail = (cap > used) ? (cap - used) : 0u;
    if (index_bytes > avail / 2u) {
        return 0;
    }

    store_index_entry_t *entries = (store_index_entry_t *)alloc_aligned(index_bytes, (size_t)64u);
    if (entries == NULL) {
        return 0;
    }

    const size_t chunk_cap = (size_t)4u * (size_t)1024u * (size_t)1024u;
    size_t done = 0u;
    unsigned char *raw_dst = (unsigned char *)entries;
    while (done < index_bytes) {
        size_t remain = index_bytes - done;
        size_t chunk = (remain < chunk_cap) ? remain : chunk_cap;
        if (pread_exact(store->fd,
                        raw_dst + done,
                        chunk,
                        store->index_offset + (uint64_t)done) != 0) {
            return -1;
        }
        done += chunk;
    }

    for (uint64_t i = 0u; i < store->count; i++) {
        const unsigned char *raw = (const unsigned char *)&entries[i];
        uint64_t k = read_le_u64(raw);
        uint64_t roff = read_le_u64(raw + 8u);
        entries[i].key = k;
        entries[i].record_offset = roff;
    }
    store->index_entries = entries;

    if (store->count <= (uint64_t)UINT32_MAX) {
        size_t prefix_bytes = ((size_t)STORE_PREFIX_BUCKETS + 1u) * sizeof(uint32_t);
        uint32_t *prefix = (uint32_t *)alloc_aligned(prefix_bytes, (size_t)64u);
        if (prefix != NULL) {
            uint32_t b = 0u;
            for (uint64_t i = 0u; i < store->count; i++) {
                uint32_t hi = (uint32_t)(entries[i].key >> 48u);
                while (b <= hi) {
                    prefix[b] = (uint32_t)i;
                    b++;
                }
            }
            while (b <= STORE_PREFIX_BUCKETS) {
                prefix[b] = (uint32_t)store->count;
                b++;
            }
            store->prefix_hi = prefix;
        }
    }

    return 0;
}

int store_open(entity_store_t *store, const char *data_dir) {
    if (store == NULL || data_dir == NULL) {
        return -1;
    }

    store->fd = -1;
    store->count = 0u;
    store->index_offset = 0u;
    store->records_offset = 0u;
    store->file_size = 0u;
    store->index_entries = NULL;
    store->prefix_hi = NULL;
    store->cache = NULL;

    char path[1024];
    int path_len = snprintf(path, sizeof(path), "%s/entities.store", data_dir);
    if (path_len < 0 || (size_t)path_len >= sizeof(path)) {
        return -1;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    unsigned char hdr[STORE_HEADER_BYTES];
    if (pread_exact(fd, hdr, STORE_HEADER_BYTES, 0u) != 0) {
        (void)close(fd);
        return -1;
    }
    if (memcmp(hdr, STORE_MAGIC_STR, (size_t)8u) != 0) {
        (void)close(fd);
        return -1;
    }

    uint64_t count = read_le_u64(hdr + 8u);
    uint64_t index_offset = read_le_u64(hdr + 16u);
    uint64_t records_offset = read_le_u64(hdr + 24u);
    uint64_t file_size = read_le_u64(hdr + 32u);

    if (file_size < (uint64_t)STORE_HEADER_BYTES ||
        index_offset < (uint64_t)STORE_HEADER_BYTES ||
        index_offset > file_size ||
        records_offset < (uint64_t)STORE_HEADER_BYTES ||
        records_offset > file_size ||
        count > (file_size - index_offset) / (uint64_t)STORE_INDEX_ENTRY_BYTES) {
        (void)close(fd);
        return -1;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size < file_size) {
        (void)close(fd);
        return -1;
    }

    size_t cache_bytes = (size_t)STORE_CACHE_SLOTS * sizeof(store_cache_slot_t);
    store_cache_slot_t *cache = (store_cache_slot_t *)alloc_aligned(cache_bytes, (size_t)64u);
    if (cache == NULL) {
        (void)close(fd);
        return -1;
    }
    (void)memset(cache, 0, cache_bytes);

    store->fd = fd;
    store->count = count;
    store->index_offset = index_offset;
    store->records_offset = records_offset;
    store->file_size = file_size;
    store->cache = cache;

    if (store_try_load_index(store) != 0) {
        store_close(store);
        return -1;
    }

    return 0;
}

void store_close(entity_store_t *store) {
    if (store == NULL) {
        return;
    }
    if (store->fd >= 0) {
        (void)close(store->fd);
        store->fd = -1;
    }
    store->count = 0u;
    store->index_offset = 0u;
    store->records_offset = 0u;
    store->file_size = 0u;
    store->index_entries = NULL;
    store->prefix_hi = NULL;
    store->cache = NULL;
}

static int store_find_record_offset(const entity_store_t *store,
                                    uint64_t key,
                                    uint64_t *out_offset,
                                    bool *out_found) {
    uint64_t lo = 0u;
    uint64_t hi = store->count;

    if (store->index_entries != NULL) {
        if (store->prefix_hi != NULL) {
            uint32_t bucket = (uint32_t)(key >> 48u);
            lo = (uint64_t)store->prefix_hi[bucket];
            hi = (uint64_t)store->prefix_hi[bucket + 1u];
        }
        while (lo < hi) {
            uint64_t mid = lo + ((hi - lo) >> 1u);
            uint64_t mid_key = store->index_entries[mid].key;
            if (mid_key == key) {
                *out_offset = store->index_entries[mid].record_offset;
                *out_found = true;
                return 0;
            }
            if (mid_key < key) {
                lo = mid + 1u;
            } else {
                hi = mid;
            }
        }
        *out_found = false;
        return 0;
    }

    unsigned char entry_buf[STORE_INDEX_ENTRY_BYTES];
    while (lo < hi) {
        uint64_t mid = lo + ((hi - lo) >> 1u);
        uint64_t off = store->index_offset + (mid * (uint64_t)STORE_INDEX_ENTRY_BYTES);
        if (pread_exact(store->fd, entry_buf, STORE_INDEX_ENTRY_BYTES, off) != 0) {
            return -1;
        }
        uint64_t mid_key = read_le_u64(entry_buf);
        if (mid_key == key) {
            *out_offset = read_le_u64(entry_buf + 8u);
            *out_found = true;
            return 0;
        }
        if (mid_key < key) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }

    *out_found = false;
    return 0;
}

int store_lookup_score(const entity_store_t *store,
                       uint64_t key,
                       double *out_score,
                       bool *out_found) {
    if (store == NULL || out_score == NULL || out_found == NULL) {
        return -1;
    }

    *out_score = 0.0;
    *out_found = false;

    if (store->fd < 0) {
        return -1;
    }
    if (store->count == 0u) {
        return 0;
    }

    uint64_t record_offset = 0u;
    bool found = false;
    if (store_find_record_offset(store, key, &record_offset, &found) != 0) {
        return -1;
    }
    if (!found) {
        return 0;
    }

    store_cache_slot_t *slot = NULL;
    uint64_t s1 = 0u;
    if (store->cache != NULL) {
        uint64_t h = (key * 11400714819323198485ull) >> 46u;
        size_t idx = (size_t)(h & (uint64_t)(STORE_CACHE_SLOTS - 1u));
        slot = &store->cache[idx];
        s1 = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1ull) == 0ull && s1 != 0ull) {
            uint64_t c_key = __atomic_load_n(&slot->key, __ATOMIC_RELAXED);
            double c_score = 0.0;
            __atomic_load(&slot->score, &c_score, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint64_t s2 = __atomic_load_n(&slot->seq, __ATOMIC_RELAXED);
            if (s1 == s2 && c_key == key) {
                *out_score = c_score;
                *out_found = true;
                return 0;
            }
        }
    }

    if (record_offset < store->records_offset ||
        record_offset >= store->file_size ||
        store->file_size - record_offset < (uint64_t)STORE_RECORD_HEAD_BYTES) {
        return -1;
    }

    uint64_t avail_file = store->file_size - record_offset;
    size_t first_len = (avail_file > (uint64_t)4096u) ? (size_t)4096u : (size_t)avail_file;
    unsigned char buf[4096];
    if (pread_exact(store->fd, buf, first_len, record_offset) != 0) {
        return -1;
    }

    uint64_t rkey = read_le_u64(buf);
    uint32_t n = read_le_u32(buf + 8u);
    if (rkey != key || n < 1u || n > STORE_MAX_VALUES) {
        return -1;
    }

    size_t total_vals_bytes = (size_t)n * (size_t)4u;
    size_t total_rec_bytes = (size_t)STORE_RECORD_HEAD_BYTES + total_vals_bytes;
    if ((uint64_t)total_rec_bytes > avail_file) {
        return -1;
    }

    double sum = 0.0;
    size_t first_vals_bytes = first_len - (size_t)STORE_RECORD_HEAD_BYTES;
    size_t in_first_bytes = (total_vals_bytes <= first_vals_bytes) ? total_vals_bytes : first_vals_bytes;
    size_t in_first_count = in_first_bytes / (size_t)4u;

    for (size_t i = 0u; i < in_first_count; i++) {
        float f = 0.0f;
        uint32_t bits = read_le_u32(buf + STORE_RECORD_HEAD_BYTES + (i * (size_t)4u));
        (void)memcpy(&f, &bits, sizeof(f));
        sum += (double)f;
    }

    if (total_rec_bytes > first_len) {
        size_t tail_bytes = total_rec_bytes - first_len;
        unsigned char tail[16384];
        if (tail_bytes > sizeof(tail)) {
            return -1;
        }
        if (pread_exact(store->fd, tail, tail_bytes, record_offset + (uint64_t)first_len) != 0) {
            return -1;
        }
        size_t tail_count = (size_t)n - in_first_count;
        for (size_t i = 0u; i < tail_count; i++) {
            float f = 0.0f;
            uint32_t bits = read_le_u32(tail + (i * (size_t)4u));
            (void)memcpy(&f, &bits, sizeof(f));
            sum += (double)f;
        }
    }

    if (slot != NULL && (s1 & 1ull) == 0ull) {
        uint64_t expected_even = s1;
        if (__atomic_compare_exchange_n(&slot->seq,
                                        &expected_even,
                                        expected_even + 1ull,
                                        false,
                                        __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            __atomic_thread_fence(__ATOMIC_RELEASE);
            __atomic_store_n(&slot->key, key, __ATOMIC_RELAXED);
            __atomic_store(&slot->score, &sum, __ATOMIC_RELAXED);
            __atomic_store_n(&slot->seq, expected_even + 2ull, __ATOMIC_RELEASE);
        }
    }

    *out_score = sum;
    *out_found = true;
    return 0;
}
