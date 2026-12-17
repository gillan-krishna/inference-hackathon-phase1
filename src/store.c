#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "store.h"
#include "alloc.h"
#include "trace.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/resource.h>
#endif
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#endif

#define STORE_SCORE_UNSET UINT64_C(0x7ff8000000000001)
#define STORE_SCAN_BUF_BYTES ((size_t)2u * (size_t)1024u * (size_t)1024u)
#define STORE_SCAN_STACK_BYTES ((size_t)131072u)
#define STORE_FADVISE_GRANULARITY ((uint64_t)4u * 1024u * 1024u)

_Static_assert(sizeof(store_index_entry_t) == STORE_INDEX_ENTRY_BYTES,
               "store_index_entry_t must match on-disk 16-byte layout");
_Static_assert((STORE_CACHE_SETS & (STORE_CACHE_SETS - 1u)) == 0u,
               "STORE_CACHE_SETS must be a power of 2");
_Static_assert(sizeof(store_cache_set_t) == 64u,
               "store_cache_set_t must be 64 bytes (1 cache line)");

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

static uint64_t double_to_bits(double v) {
    uint64_t bits = 0u;
    (void)memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static double bits_to_double(uint64_t bits) {
    double v = 0.0;
    (void)memcpy(&v, &bits, sizeof(v));
    return v;
}

#if defined(__x86_64__) && defined(__GNUC__) && defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
static __attribute__((target("avx2"), noinline)) double sum_f32_le_avx2(const unsigned char *p, size_t count) {
    size_t i = 0u;
    __m256d acc0 = _mm256_setzero_pd();
    __m256d acc1 = _mm256_setzero_pd();
    __m256d acc2 = _mm256_setzero_pd();
    __m256d acc3 = _mm256_setzero_pd();
    for (; i + 16u <= count; i += 16u) {
        float tmp[16];
        (void)memcpy(tmp, p + (i * (size_t)4u), sizeof(tmp));
        acc0 = _mm256_add_pd(acc0, _mm256_cvtps_pd(_mm_loadu_ps(tmp)));
        acc1 = _mm256_add_pd(acc1, _mm256_cvtps_pd(_mm_loadu_ps(tmp + 4)));
        acc2 = _mm256_add_pd(acc2, _mm256_cvtps_pd(_mm_loadu_ps(tmp + 8)));
        acc3 = _mm256_add_pd(acc3, _mm256_cvtps_pd(_mm_loadu_ps(tmp + 12)));
    }
    for (; i + 8u <= count; i += 8u) {
        float tmp[8];
        (void)memcpy(tmp, p + (i * (size_t)4u), sizeof(tmp));
        acc0 = _mm256_add_pd(acc0, _mm256_cvtps_pd(_mm_loadu_ps(tmp)));
        acc1 = _mm256_add_pd(acc1, _mm256_cvtps_pd(_mm_loadu_ps(tmp + 4)));
    }
    __m256d acc = _mm256_add_pd(_mm256_add_pd(acc0, acc1), _mm256_add_pd(acc2, acc3));
    double lanes[4];
    _mm256_storeu_pd(lanes, acc);
    double sum = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
    for (; i < count; i++) {
        float f = 0.0f;
        uint32_t bits = read_le_u32(p + (i * (size_t)4u));
        (void)memcpy(&f, &bits, sizeof(f));
        sum += (double)f;
    }
    return sum;
}
#endif

static double sum_f32_le(const unsigned char *p, size_t count, bool use_avx2) {
#if defined(__x86_64__) && defined(__GNUC__) && defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    if (use_avx2 && count >= 8u) {
        return sum_f32_le_avx2(p, count);
    }
#else
    (void)use_avx2;
#endif
    double sum = 0.0;
    size_t i = 0u;
#if defined(__SSE2__) && defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    __m128d acc0 = _mm_setzero_pd();
    __m128d acc1 = _mm_setzero_pd();
    for (; i + 4u <= count; i += 4u) {
        float tmp[4];
        (void)memcpy(tmp, p + (i * (size_t)4u), sizeof(tmp));
        __m128 vf = _mm_loadu_ps(tmp);
        acc0 = _mm_add_pd(acc0, _mm_cvtps_pd(vf));
        acc1 = _mm_add_pd(acc1, _mm_cvtps_pd(_mm_movehl_ps(vf, vf)));
    }
    __m128d acc = _mm_add_pd(acc0, acc1);
    double pair[2];
    _mm_storeu_pd(pair, acc);
    sum = pair[0] + pair[1];
#endif
    for (; i < count; i++) {
        float f = 0.0f;
        uint32_t bits = read_le_u32(p + (i * (size_t)4u));
        (void)memcpy(&f, &bits, sizeof(f));
        sum += (double)f;
    }
    return sum;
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

static size_t store_cache_set_index(uint64_t key) {
    uint64_t h = (key * UINT64_C(11400714819323198485)) >> 47u;
    return (size_t)(h & (uint64_t)(STORE_CACHE_SETS - 1u));
}

static bool store_cache_probe(const entity_store_t *store, uint64_t key, double *out_score) {
    if (store->cache == NULL) {
        return false;
    }
    store_cache_set_t *set = &store->cache[store_cache_set_index(key)];
    uint32_t s1 = __atomic_load_n(&set->seq, __ATOMIC_ACQUIRE);
    if ((s1 & 1u) != 0u || s1 == 0u) {
        return false;
    }
    uint32_t valid_mask = __atomic_load_n(&set->meta, __ATOMIC_RELAXED) & 0x7u;
    for (unsigned int w = 0u; w < STORE_CACHE_WAYS; w++) {
        if ((valid_mask & (1u << w)) == 0u) {
            continue;
        }
        if (__atomic_load_n(&set->keys[w], __ATOMIC_RELAXED) == key) {
            double c_score = 0.0;
            __atomic_load(&set->scores[w], &c_score, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint32_t s2 = __atomic_load_n(&set->seq, __ATOMIC_RELAXED);
            if (s1 == s2) {
                *out_score = c_score;
                return true;
            }
            return false;
        }
    }
    return false;
}

static void store_cache_insert(const entity_store_t *store, uint64_t key, double score) {
    if (store->cache == NULL) {
        return;
    }
    store_cache_set_t *set = &store->cache[store_cache_set_index(key)];
    uint32_t s1 = __atomic_load_n(&set->seq, __ATOMIC_RELAXED);
    if ((s1 & 1u) != 0u) {
        return;
    }
    if (!__atomic_compare_exchange_n(&set->seq,
                                     &s1,
                                     s1 + 1u,
                                     false,
                                     __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED)) {
        return;
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint32_t meta = set->meta;
    uint32_t valid_mask = meta & 0x7u;
    uint32_t rr = (meta >> 4u) & 3u;
    if (rr >= STORE_CACHE_WAYS) {
        rr = 0u;
    }
    unsigned int target = STORE_CACHE_WAYS;

    for (unsigned int w = 0u; w < STORE_CACHE_WAYS; w++) {
        if ((valid_mask & (1u << w)) != 0u && set->keys[w] == key) {
            target = w;
            break;
        }
    }
    if (target == STORE_CACHE_WAYS) {
        for (unsigned int w = 0u; w < STORE_CACHE_WAYS; w++) {
            if ((valid_mask & (1u << w)) == 0u) {
                target = w;
                break;
            }
        }
    }
    if (target == STORE_CACHE_WAYS) {
        target = rr;
        rr = (rr + 1u);
        if (rr >= STORE_CACHE_WAYS) {
            rr = 0u;
        }
    }

    __atomic_store_n(&set->keys[target], key, __ATOMIC_RELAXED);
    __atomic_store(&set->scores[target], &score, __ATOMIC_RELAXED);
    valid_mask |= (1u << target);
    __atomic_store_n(&set->meta, valid_mask | (rr << 4u), __ATOMIC_RELAXED);
    __atomic_store_n(&set->seq, s1 + 2u, __ATOMIC_RELEASE);
}

static int store_find_index(const entity_store_t *store,
                            uint64_t key,
                            uint64_t *out_idx,
                            uint64_t *out_offset,
                            bool *out_found) {
    uint64_t lo = 0u;
    uint64_t hi = store->count;

    if (store->index_entries != NULL) {
        if (key < store->key_min || key > store->key_max) {
            *out_found = false;
            return 0;
        }
        if (store->prefix_hi != NULL) {
            uint64_t delta = key - store->key_min;
            uint32_t bucket = (uint32_t)(delta >> store->prefix_shift);
            if (bucket >= STORE_PREFIX_BUCKETS) {
                bucket = STORE_PREFIX_BUCKETS - 1u;
            }
            lo = (uint64_t)store->prefix_hi[bucket];
            hi = (uint64_t)store->prefix_hi[bucket + 1u];
        }
        /* Branchless lower-bound binary search (CMOV, zero branch mispredictions). */
        const store_index_entry_t *entries = store->index_entries;
        uint64_t len = hi - lo;
        while (len > 1u) {
            uint64_t half = len >> 1u;
            uint64_t mid = lo + half;
            lo = (entries[mid].key <= key) ? mid : lo;
            len -= half;
        }
        if (lo < hi && entries[lo].key == key) {
            *out_idx = lo;
            *out_offset = entries[lo].record_offset;
            *out_found = true;
            return 0;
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
            *out_idx = mid;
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

static void store_drop_page_cache(int fd, uint64_t off, uint64_t len) {
#ifdef __linux__
    if (len > 0u && off <= (uint64_t)INT64_MAX && len <= (uint64_t)INT64_MAX) {
        (void)posix_fadvise(fd, (off_t)off, (off_t)len, POSIX_FADV_DONTNEED);
    }
#else
    (void)fd;
    (void)off;
    (void)len;
#endif
}

static void store_pre_reduce_bytes(const entity_store_t *store, uint64_t budget_bytes, bool seed_cache) {
    if (store == NULL || store->fd < 0 || store->bg == NULL ||
        __atomic_load_n(&store->bg->done, __ATOMIC_ACQUIRE) ||
        store->index_entries == NULL || store->precomputed_bits == NULL) {
        return;
    }

    store_bg_state_t *bg = store->bg;
    unsigned char stack_buf[STORE_SCAN_STACK_BYTES];
    unsigned char *buf = (bg->scan_buf != NULL && bg->scan_buf_cap > 0u) ? bg->scan_buf : stack_buf;
    size_t buf_cap = (bg->scan_buf != NULL && bg->scan_buf_cap > 0u) ? bg->scan_buf_cap : sizeof(stack_buf);
    uint64_t win_off = 0u;
    size_t win_len = 0u;
    uint64_t processed = 0u;

    while (processed < budget_bytes &&
           bg->next_idx < store->count &&
           !__atomic_load_n(&bg->stop, __ATOMIC_ACQUIRE)) {
        uint64_t idx = bg->next_idx;
        uint64_t key = store->index_entries[idx].key;
        uint64_t roff = store->index_entries[idx].record_offset;
        bg->next_idx = idx + 1u;

        if (roff < store->records_offset || roff >= store->file_size ||
            store->file_size - roff < (uint64_t)STORE_RECORD_HEAD_BYTES) {
            continue;
        }

        if (win_len == 0u || roff < win_off ||
            (roff - win_off) + (uint64_t)STORE_RECORD_HEAD_BYTES > (uint64_t)win_len) {
            uint64_t remain = store->file_size - roff;
            size_t chunk_len = (remain > (uint64_t)buf_cap) ? buf_cap : (size_t)remain;
            if (pread_exact(store->fd, buf, chunk_len, roff) != 0) {
                __atomic_store_n(&bg->done, true, __ATOMIC_RELEASE);
                break;
            }
            win_off = roff;
            win_len = chunk_len;
            processed += (uint64_t)chunk_len;

            if (win_off >= bg->advise_pos + STORE_FADVISE_GRANULARITY) {
                store_drop_page_cache(store->fd, bg->advise_pos, win_off - bg->advise_pos);
                bg->advise_pos = win_off;
            }
        }

        size_t rel = (size_t)(roff - win_off);
        uint64_t rkey = read_le_u64(buf + rel);
        uint32_t n = read_le_u32(buf + rel + 8u);
        if (rkey != key || n < 1u || n > STORE_MAX_VALUES) {
            continue;
        }
        size_t rec_bytes = (size_t)STORE_RECORD_HEAD_BYTES + ((size_t)n * (size_t)4u);
        if ((uint64_t)rec_bytes > store->file_size - roff) {
            continue;
        }

        if (rel + rec_bytes > win_len) {
            uint64_t remain = store->file_size - roff;
            size_t chunk_len = (remain > (uint64_t)buf_cap) ? buf_cap : (size_t)remain;
            if (chunk_len < rec_bytes || pread_exact(store->fd, buf, chunk_len, roff) != 0) {
                continue;
            }
            win_off = roff;
            win_len = chunk_len;
            rel = 0u;
            processed += (uint64_t)chunk_len;
        }

        double sum = sum_f32_le(buf + rel + STORE_RECORD_HEAD_BYTES, (size_t)n, store->use_avx2);
        uint64_t bits = double_to_bits(sum);
        if (bits != STORE_SCORE_UNSET) {
            __atomic_store_n(&store->precomputed_bits[idx], bits, __ATOMIC_RELAXED);
        }
        if (seed_cache) {
            store_cache_insert(store, key, sum);
        }
    }

    if (bg->next_idx >= store->count) {
        if (store->file_size > bg->advise_pos) {
            store_drop_page_cache(store->fd, bg->advise_pos, store->file_size - bg->advise_pos);
            bg->advise_pos = store->file_size;
        }
        __atomic_store_n(&bg->done, true, __ATOMIC_RELEASE);
    }
}

static void *store_bg_thread_main(void *arg) {
    const entity_store_t *store = (const entity_store_t *)arg;
    store_bg_state_t *bg = store->bg;
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, (bg->worker_count == 1u) ? 10 : 5);
    if (store->file_size > store->records_offset &&
        store->records_offset <= (uint64_t)INT64_MAX &&
        (store->file_size - store->records_offset) <= (uint64_t)INT64_MAX) {
        (void)posix_fadvise(store->fd,
                            (off_t)store->records_offset,
                            (off_t)(store->file_size - store->records_offset),
                            POSIX_FADV_SEQUENTIAL);
    }
#endif
    uint64_t chunk_budget = (bg->worker_count == 1u)
                                ? ((uint64_t)4u * 1024u * 1024u)
                                : ((uint64_t)16u * 1024u * 1024u);
    while (!__atomic_load_n(&bg->stop, __ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&bg->done, __ATOMIC_ACQUIRE)) {
        store_pre_reduce_bytes(store, chunk_budget, false);
        (void)sched_yield();
    }
    return NULL;
}

void store_pre_reduce_step(const entity_store_t *store) {
    if (store == NULL || store->bg == NULL || store->bg->thread_started) {
        return;
    }
    store_pre_reduce_bytes(store, (uint64_t)STORE_SCAN_STACK_BYTES, false);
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
    store_drop_page_cache(store->fd, store->index_offset, (uint64_t)index_bytes);

#if !defined(__BYTE_ORDER__) || (__BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__)
    for (uint64_t i = 0u; i < store->count; i++) {
        const unsigned char *raw = (const unsigned char *)&entries[i];
        uint64_t k = read_le_u64(raw);
        uint64_t roff = read_le_u64(raw + 8u);
        entries[i].key = k;
        entries[i].record_offset = roff;
    }
#endif
    store->index_entries = entries;
    store->key_min = entries[0].key;
    store->key_max = entries[store->count - 1u].key;
    uint64_t key_span = (store->key_max > store->key_min) ? (store->key_max - store->key_min) : 0u;
    uint32_t shift = 0u;
    if (key_span > 0u) {
        unsigned int span_bits = 64u - (unsigned int)__builtin_clzll((unsigned long long)key_span);
        if (span_bits > 16u) {
            shift = (uint32_t)(span_bits - 16u);
        }
    }
    store->prefix_shift = shift;

    if (store->count <= (uint64_t)UINT32_MAX) {
        size_t prefix_bytes = ((size_t)STORE_PREFIX_BUCKETS + 1u) * sizeof(uint32_t);
        uint32_t *prefix = (uint32_t *)alloc_aligned(prefix_bytes, (size_t)64u);
        if (prefix != NULL) {
            uint32_t b = 0u;
            for (uint64_t i = 0u; i < store->count; i++) {
                uint64_t delta = (entries[i].key >= store->key_min) ? (entries[i].key - store->key_min) : 0u;
                uint32_t hi = (uint32_t)(delta >> shift);
                if (hi >= STORE_PREFIX_BUCKETS) {
                    hi = STORE_PREFIX_BUCKETS - 1u;
                }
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

    used = alloc_used_bytes();
    avail = (cap > used) ? (cap - used) : 0u;
    if (store->count <= (uint64_t)(SIZE_MAX / sizeof(uint64_t))) {
        size_t score_bytes = (size_t)store->count * sizeof(uint64_t);
        if (score_bytes <= avail / 4u) {
            uint64_t *scores = (uint64_t *)alloc_aligned(score_bytes, (size_t)64u);
            store_bg_state_t *bg = (store_bg_state_t *)alloc_aligned(sizeof(store_bg_state_t), (size_t)64u);
            if (scores != NULL && bg != NULL) {
                for (uint64_t i = 0u; i < store->count; i++) {
                    scores[i] = STORE_SCORE_UNSET;
                }
                bg->next_idx = 0u;
                bg->advise_pos = store->records_offset;
                bg->scan_buf = (unsigned char *)alloc_aligned(STORE_SCAN_BUF_BYTES, (size_t)64u);
                bg->scan_buf_cap = (bg->scan_buf != NULL) ? STORE_SCAN_BUF_BYTES : 0u;
                bg->thread_started = false;
                bg->stop = 0;
                bg->done = false;
                store->precomputed_bits = scores;
                store->bg = bg;
            }
        }
    }

    return 0;
}

int store_open(entity_store_t *store, const char *data_dir, uint32_t worker_count) {
    if (store == NULL || data_dir == NULL) {
        return -1;
    }

    store->fd = -1;
    store->count = 0u;
    store->index_offset = 0u;
    store->records_offset = 0u;
    store->file_size = 0u;
    store->key_min = 0u;
    store->key_max = 0u;
    store->prefix_shift = 48u;
    store->key_min = 0u;
    store->key_max = 0u;
    store->prefix_shift = 48u;
#if defined(__x86_64__) && defined(__GNUC__)
    __builtin_cpu_init();
    store->use_avx2 = (__builtin_cpu_supports("avx2") != 0);
#else
    store->use_avx2 = false;
#endif
    store->index_entries = NULL;
    store->prefix_hi = NULL;
    store->cache = NULL;
    store->precomputed_bits = NULL;
    store->bg = NULL;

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

    size_t cache_bytes = (size_t)STORE_CACHE_SETS * sizeof(store_cache_set_t);
    store_cache_set_t *cache = (store_cache_set_t *)alloc_aligned(cache_bytes, (size_t)64u);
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

    if (store->precomputed_bits != NULL && store->bg != NULL) {
        store->bg->worker_count = worker_count;
        if (store->count <= (uint64_t)STORE_SYNC_PREREDUCE_MAX_COUNT &&
            store->file_size <= STORE_SYNC_PREREDUCE_MAX_BYTES) {
            store_pre_reduce_bytes(store, UINT64_MAX, true);
        } else if (pthread_create(&store->bg->thread, NULL, store_bg_thread_main, store) == 0) {
            store->bg->thread_started = true;
        } else {
#ifdef __linux__
            (void)posix_fadvise(store->fd, (off_t)0, (off_t)0, POSIX_FADV_RANDOM);
#endif
        }
    } else {
#ifdef __linux__
        (void)posix_fadvise(store->fd, (off_t)0, (off_t)0, POSIX_FADV_RANDOM);
#endif
    }

    return 0;
}

void store_close(entity_store_t *store) {
    if (store == NULL) {
        return;
    }
    if (store->bg != NULL && store->bg->thread_started) {
        __atomic_store_n(&store->bg->stop, 1, __ATOMIC_RELEASE);
        (void)pthread_join(store->bg->thread, NULL);
        store->bg->thread_started = false;
    }
    if (store->fd >= 0) {
        (void)close(store->fd);
        store->fd = -1;
    }
    store->count = 0u;
    store->index_offset = 0u;
    store->records_offset = 0u;
    store->file_size = 0u;
    store->key_min = 0u;
    store->key_max = 0u;
    store->prefix_shift = 48u;
    store->index_entries = NULL;
    store->prefix_hi = NULL;
    store->cache = NULL;
    store->precomputed_bits = NULL;
    store->bg = NULL;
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

    /* Fast path: probe 4-way set-associative cache BEFORE touching index. */
    TRACE_BEGIN(t_store);
    double cached = 0.0;
    if (store_cache_probe(store, key, &cached)) {
        *out_score = cached;
        *out_found = true;
        TRACE_END(TRACE_STAGE_STORE_HIT, t_store, 0u);
        return 0;
    }

    uint64_t entry_idx = 0u;
    uint64_t record_offset = 0u;
    bool found = false;
    if (store_find_index(store, key, &entry_idx, &record_offset, &found) != 0) {
        return -1;
    }
    if (!found) {
        return 0;
    }

    if (store->precomputed_bits != NULL) {
        uint64_t bits = __atomic_load_n(&store->precomputed_bits[entry_idx], __ATOMIC_RELAXED);
        if (bits != STORE_SCORE_UNSET) {
            double score = bits_to_double(bits);
            store_cache_insert(store, key, score);
            *out_score = score;
            *out_found = true;
            TRACE_END(TRACE_STAGE_STORE_PRECOMP, t_store, 0u);
            return 0;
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

    size_t first_vals_bytes = first_len - (size_t)STORE_RECORD_HEAD_BYTES;
    size_t in_first_bytes = (total_vals_bytes <= first_vals_bytes) ? total_vals_bytes : first_vals_bytes;
    size_t in_first_count = in_first_bytes / (size_t)4u;

    double sum = sum_f32_le(buf + STORE_RECORD_HEAD_BYTES, in_first_count, store->use_avx2);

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
        sum += sum_f32_le(tail, tail_count, store->use_avx2);
    }

    if (store->precomputed_bits != NULL) {
        uint64_t bits = double_to_bits(sum);
        if (bits != STORE_SCORE_UNSET) {
            __atomic_store_n(&store->precomputed_bits[entry_idx], bits, __ATOMIC_RELAXED);
        }
    }
    store_cache_insert(store, key, sum);
    TRACE_END(TRACE_STAGE_STORE_COLD_PREAD, t_store, n);

    *out_score = sum;
    *out_found = true;
    return 0;
}
