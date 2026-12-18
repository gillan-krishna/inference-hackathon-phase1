#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "store.h"
#include "alloc.h"
#include "trace.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#endif

#define STORE_HT_EMPTY UINT32_MAX
#define STORE_RW_WRITER UINT32_C(0x80000000)
#define STORE_REC_MAX_BYTES ((size_t)STORE_MAX_VALUES * (size_t)4u)
#define STORE_REC_BUF_BYTES ((size_t)STORE_RECORD_HEAD_BYTES + STORE_REC_MAX_BYTES)
#define STORE_FIRST_PREAD_BYTES ((size_t)4096u)
#define STORE_SHARD_MIN_DATA_CAP ((uint32_t)32768u)
#define STORE_AVG_REC_EST_BYTES ((size_t)1024u)

#define STORE_IO_MAX_THREADS 24u
#define STORE_IO_Q_CAP 2048u
#define STORE_IO_Q_MASK (STORE_IO_Q_CAP - 1u)
#define STORE_IO_COMP_CAP 512u
#define STORE_IO_COMP_MASK (STORE_IO_COMP_CAP - 1u)

typedef struct store_io_req {
    uint64_t key;
    uint64_t record_offset;
    uint32_t worker_id;
    uint32_t job_idx;
} store_io_req_t;

typedef struct store_io_worker_q {
    _Alignas(64) pthread_mutex_t mu;
    store_io_comp_t *ring;
    uint32_t head;
    uint32_t tail;
    int wake_efd;
    uint32_t *in_epoll_ptr;
    uint32_t wake_armed;
    _Alignas(64) uint32_t comp_count;
} store_io_worker_q_t;

struct store_io_pool {
    const entity_store_t *store;
    _Alignas(64) pthread_mutex_t mu;
    pthread_cond_t cv;
    store_io_req_t *ring;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t idle_threads;
    uint32_t thread_count;
    uint32_t max_workers;
    bool stop;
    pthread_t threads[STORE_IO_MAX_THREADS];
    store_io_worker_q_t *worker_qs;
};

_Static_assert(sizeof(store_index_entry_t) == STORE_INDEX_ENTRY_BYTES,
               "store_index_entry_t must match on-disk 16-byte layout");
_Static_assert(sizeof(store_rec_slot_t) == 16u,
               "store_rec_slot_t must be 16 bytes");
_Static_assert((STORE_REC_SHARDS & (STORE_REC_SHARDS - 1u)) == 0u,
               "STORE_REC_SHARDS must be a power of 2");
_Static_assert((STORE_IO_Q_CAP & (STORE_IO_Q_CAP - 1u)) == 0u,
               "STORE_IO_Q_CAP must be a power of 2");
_Static_assert((STORE_IO_COMP_CAP & (STORE_IO_COMP_CAP - 1u)) == 0u,
               "STORE_IO_COMP_CAP must be a power of 2");

static inline void store_cpu_pause(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

static inline uint64_t store_hash_key(uint64_t key) {
    return key * UINT64_C(11400714819323198485);
}

static inline size_t store_shard_index(uint64_t h) {
    return (size_t)((h >> 56u) & (uint64_t)(STORE_REC_SHARDS - 1u));
}

static inline uint32_t store_bucket_index(uint64_t h, uint32_t ht_mask) {
    return (uint32_t)((h >> 32u) & (uint64_t)ht_mask);
}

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
    if (i + 4u <= count) {
        float tmp[4];
        (void)memcpy(tmp, p + (i * (size_t)4u), sizeof(tmp));
        acc0 = _mm256_add_pd(acc0, _mm256_cvtps_pd(_mm_loadu_ps(tmp)));
        i += 4u;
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

static void shard_rdlock(store_rec_shard_t *shard) {
    unsigned int spins = 0u;
    for (;;) {
        uint32_t cur = __atomic_load_n(&shard->rwlock, __ATOMIC_RELAXED);
        if ((cur & STORE_RW_WRITER) != 0u) {
            spins++;
            if ((spins & 63u) == 0u) {
                (void)sched_yield();
            } else {
                store_cpu_pause();
            }
            continue;
        }
        if (__atomic_compare_exchange_n(&shard->rwlock,
                                        &cur,
                                        cur + 1u,
                                        true,
                                        __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            return;
        }
    }
}

static void shard_rdunlock(store_rec_shard_t *shard) {
    (void)__atomic_fetch_sub(&shard->rwlock, 1u, __ATOMIC_RELEASE);
}

static bool shard_try_wrlock(store_rec_shard_t *shard) {
    for (unsigned int spins = 0u; spins < 256u; spins++) {
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&shard->rwlock,
                                        &expected,
                                        STORE_RW_WRITER,
                                        true,
                                        __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED)) {
            return true;
        }
        store_cpu_pause();
    }
    return false;
}

static void shard_wrunlock(store_rec_shard_t *shard) {
    __atomic_store_n(&shard->rwlock, 0u, __ATOMIC_RELEASE);
}

static uint32_t shard_ht_find(const store_rec_shard_t *shard, uint64_t key, uint64_t h) {
    uint32_t mask = shard->ht_mask;
    uint32_t b = store_bucket_index(h, mask);
    for (;;) {
        uint32_t sidx = shard->ht[b];
        if (sidx == STORE_HT_EMPTY) {
            return STORE_HT_EMPTY;
        }
        if (shard->slots[sidx].key == key) {
            return sidx;
        }
        b = (b + 1u) & mask;
    }
}

static void shard_ht_insert(store_rec_shard_t *shard, uint64_t key, uint32_t slot_idx) {
    uint32_t mask = shard->ht_mask;
    uint32_t b = store_bucket_index(store_hash_key(key), mask);
    while (shard->ht[b] != STORE_HT_EMPTY) {
        b = (b + 1u) & mask;
    }
    shard->ht[b] = slot_idx;
}

static void shard_ht_delete(store_rec_shard_t *shard, uint64_t key, uint32_t slot_idx) {
    uint32_t mask = shard->ht_mask;
    uint32_t b = store_bucket_index(store_hash_key(key), mask);
    while (shard->ht[b] != STORE_HT_EMPTY) {
        if (shard->ht[b] == slot_idx) {
            uint32_t hole = b;
            uint32_t cur = (hole + 1u) & mask;
            while (shard->ht[cur] != STORE_HT_EMPTY) {
                uint32_t cur_sidx = shard->ht[cur];
                uint32_t ideal = store_bucket_index(store_hash_key(shard->slots[cur_sidx].key), mask);
                if (((hole - ideal) & mask) < ((cur - ideal) & mask)) {
                    shard->ht[hole] = cur_sidx;
                    hole = cur;
                }
                cur = (cur + 1u) & mask;
            }
            shard->ht[hole] = STORE_HT_EMPTY;
            return;
        }
        b = (b + 1u) & mask;
    }
}

static void shard_evict_tail_locked(store_rec_shard_t *shard,
                                    bool allow_promote,
                                    bool *has_promo,
                                    uint64_t *promo_key,
                                    uint16_t *promo_count,
                                    unsigned char *promo_buf) {
    uint32_t tidx = shard->tail;
    store_rec_slot_t *slot = &shard->slots[tidx];
    if (allow_promote && !(*has_promo) &&
        __atomic_load_n(&slot->accessed, __ATOMIC_RELAXED) != 0u &&
        slot->count > 0u && slot->count <= STORE_MAX_VALUES) {
        size_t pbytes = (size_t)slot->count * (size_t)4u;
        if (pbytes <= STORE_REC_MAX_BYTES &&
            (uint64_t)slot->data_off + (uint64_t)pbytes <= (uint64_t)shard->data_cap) {
            (void)memcpy(promo_buf, shard->data + slot->data_off, pbytes);
            *promo_key = slot->key;
            *promo_count = slot->count;
            *has_promo = true;
        }
    }
    shard_ht_delete(shard, slot->key, tidx);
    slot->active = 0u;
    slot->accessed = 0u;
    shard->tail = (tidx + 1u) & shard->slot_mask;
    shard->live_count--;
}

static void shard_insert_one_locked(store_rec_shard_t *shard,
                                    uint64_t key,
                                    const unsigned char *raw_f32,
                                    uint32_t count,
                                    bool allow_promote,
                                    bool *has_promo,
                                    uint64_t *promo_key,
                                    uint16_t *promo_count,
                                    unsigned char *promo_buf) {
    if (count < 1u || count > STORE_MAX_VALUES || shard->slot_cap < 4u) {
        return;
    }
    uint32_t rec_bytes = count * 4u;
    if (rec_bytes > (shard->data_cap / 2u)) {
        return;
    }

    uint64_t h = store_hash_key(key);
    if (shard_ht_find(shard, key, h) != STORE_HT_EMPTY) {
        return;
    }

    while (shard->live_count >= shard->slot_cap) {
        shard_evict_tail_locked(shard, allow_promote, has_promo,
                                promo_key, promo_count, promo_buf);
    }

    if (shard->write_pos + rec_bytes > shard->data_cap) {
        while (shard->live_count > 0u &&
               shard->slots[shard->tail].data_off >= shard->write_pos) {
            shard_evict_tail_locked(shard, allow_promote, has_promo,
                                    promo_key, promo_count, promo_buf);
        }
        shard->write_pos = 0u;
    }

    uint32_t end_pos = shard->write_pos + rec_bytes;
    while (shard->live_count > 0u &&
           shard->slots[shard->tail].data_off >= shard->write_pos &&
           shard->slots[shard->tail].data_off < end_pos) {
        shard_evict_tail_locked(shard, allow_promote, has_promo,
                                promo_key, promo_count, promo_buf);
    }

    uint32_t hidx = shard->head;
    (void)memcpy(shard->data + shard->write_pos, raw_f32, (size_t)rec_bytes);
    shard->slots[hidx].key = key;
    shard->slots[hidx].data_off = shard->write_pos;
    shard->slots[hidx].count = (uint16_t)count;
    shard->slots[hidx].active = 1u;
    shard->slots[hidx].accessed = 0u;
    shard_ht_insert(shard, key, hidx);

    shard->head = (hidx + 1u) & shard->slot_mask;
    shard->live_count++;
    shard->write_pos = end_pos;
}

static void shard_insert_raw_locked(store_rec_shard_t *shard,
                                    uint64_t key,
                                    const unsigned char *raw_f32,
                                    uint32_t count) {
    unsigned char promo_buf[STORE_REC_MAX_BYTES];
    bool has_promo = false;
    uint64_t promo_key = 0u;
    uint16_t promo_count = 0u;

    shard_insert_one_locked(shard, key, raw_f32, count, true,
                            &has_promo, &promo_key, &promo_count, promo_buf);
    if (has_promo && promo_key != key) {
        bool unused_promo = false;
        shard_insert_one_locked(shard, promo_key, promo_buf, (uint32_t)promo_count, false,
                                &unused_promo, &promo_key, &promo_count, promo_buf);
    }
}

static bool store_rec_cache_eval(const entity_store_t *store,
                                 uint64_t key,
                                 double *out_score,
                                 uint32_t *out_count) {
    if (store->shards == NULL) {
        return false;
    }
    uint64_t h = store_hash_key(key);
    store_rec_shard_t *shard = &store->shards[store_shard_index(h)];
    if (shard->ht == NULL || shard->data == NULL) {
        return false;
    }

    shard_rdlock(shard);
    uint32_t sidx = shard_ht_find(shard, key, h);
    if (sidx == STORE_HT_EMPTY) {
        shard_rdunlock(shard);
        return false;
    }

    store_rec_slot_t *slot = &shard->slots[sidx];
    if (__atomic_load_n(&slot->accessed, __ATOMIC_RELAXED) == 0u) {
        __atomic_store_n(&slot->accessed, 1u, __ATOMIC_RELAXED);
    }
    uint32_t n = (uint32_t)slot->count;
    double score = sum_f32_le(shard->data + slot->data_off, (size_t)n, store->use_avx2);
    shard_rdunlock(shard);

    *out_score = score;
    *out_count = n;
    return true;
}

static void store_rec_cache_insert(const entity_store_t *store,
                                   uint64_t key,
                                   const unsigned char *raw_f32,
                                   uint32_t count) {
    if (store->shards == NULL) {
        return;
    }
    uint64_t h = store_hash_key(key);
    store_rec_shard_t *shard = &store->shards[store_shard_index(h)];
    if (shard->ht == NULL || shard->data == NULL) {
        return;
    }
    if (!shard_try_wrlock(shard)) {
        return;
    }
    shard_insert_raw_locked(shard, key, raw_f32, count);
    shard_wrunlock(shard);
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

static uint32_t next_pow2_u32(uint32_t v) {
    if (v <= 8u) {
        return 8u;
    }
    uint32_t p = 8u;
    while (p < v && p <= (UINT32_C(1) << 20u)) {
        p <<= 1u;
    }
    return p;
}

static void store_init_raw_cache(entity_store_t *store, uint32_t worker_count) {
    if (store->count == 0u) {
        return;
    }

    size_t cap = alloc_capacity_bytes();
    size_t used = alloc_used_bytes();
    size_t avail = (cap > used) ? (cap - used) : 0u;

    size_t wc = (worker_count > 0u) ? (size_t)worker_count : (size_t)1u;
    size_t reserve = ((size_t)32u + (wc * (size_t)24u)) * (size_t)1024u * (size_t)1024u;
    if (reserve < cap / 3u) {
        reserve = cap / 3u;
    }
    if (avail <= reserve) {
        return;
    }

    size_t budget = avail - reserve;
    uint64_t records_bytes = (store->file_size > store->records_offset)
                                 ? (store->file_size - store->records_offset)
                                 : 0u;
    size_t min_total_data = (size_t)STORE_REC_SHARDS * (size_t)STORE_SHARD_MIN_DATA_CAP;
    size_t min_budget = ((min_total_data * (size_t)100u) / (size_t)80u) +
                        ((size_t)2u * (size_t)1024u * (size_t)1024u);
    if (records_bytes > 0u) {
        uint64_t wanted = records_bytes + (records_bytes / 4u) + (uint64_t)min_budget;
        if (wanted < (uint64_t)budget) {
            budget = (size_t)wanted;
        }
    }

    if (budget < min_budget) {
        return;
    }

    /* Split budget: ~85% raw f32 record bytes, ~15% slot + hash metadata. */
    size_t total_data = (budget * (size_t)85u) / (size_t)100u;
    uint32_t shard_data_cap = (uint32_t)((total_data / (size_t)STORE_REC_SHARDS) & ~(size_t)63u);
    if (shard_data_cap < STORE_SHARD_MIN_DATA_CAP) {
        return;
    }

    uint32_t est_slots = shard_data_cap / (uint32_t)STORE_AVG_REC_EST_BYTES;
    if (est_slots < 16u) {
        est_slots = 16u;
    }
    uint32_t slot_cap = next_pow2_u32(est_slots);
    uint32_t ht_cap = slot_cap * 2u;

    size_t shards_bytes = (size_t)STORE_REC_SHARDS * sizeof(store_rec_shard_t);
    size_t slots_bytes = (size_t)STORE_REC_SHARDS * (size_t)slot_cap * sizeof(store_rec_slot_t);
    size_t ht_bytes = (size_t)STORE_REC_SHARDS * (size_t)ht_cap * sizeof(uint32_t);
    size_t data_bytes = (size_t)STORE_REC_SHARDS * (size_t)shard_data_cap;

    if (shards_bytes + slots_bytes + ht_bytes + data_bytes > avail - reserve) {
        size_t overhead = shards_bytes + slots_bytes + ht_bytes;
        if (overhead >= avail - reserve) {
            return;
        }
        size_t max_data = (avail - reserve) - overhead;
        shard_data_cap = (uint32_t)((max_data / (size_t)STORE_REC_SHARDS) & ~(size_t)63u);
        if (shard_data_cap < STORE_SHARD_MIN_DATA_CAP) {
            return;
        }
        data_bytes = (size_t)STORE_REC_SHARDS * (size_t)shard_data_cap;
    }

    store_rec_shard_t *shards = (store_rec_shard_t *)alloc_aligned(shards_bytes, (size_t)64u);
    store_rec_slot_t *all_slots = (store_rec_slot_t *)alloc_aligned(slots_bytes, (size_t)64u);
    uint32_t *all_ht = (uint32_t *)alloc_aligned(ht_bytes, (size_t)64u);
    unsigned char *all_data = (unsigned char *)alloc_aligned(data_bytes, (size_t)64u);
    if (shards == NULL || all_slots == NULL || all_ht == NULL || all_data == NULL) {
        return;
    }

    (void)memset(shards, 0, shards_bytes);
    (void)memset(all_slots, 0, slots_bytes);
    (void)memset(all_ht, 0xFF, ht_bytes);

    for (size_t s = 0u; s < (size_t)STORE_REC_SHARDS; s++) {
        shards[s].rwlock = 0u;
        shards[s].write_pos = 0u;
        shards[s].head = 0u;
        shards[s].tail = 0u;
        shards[s].live_count = 0u;
        shards[s].slot_cap = slot_cap;
        shards[s].slot_mask = slot_cap - 1u;
        shards[s].ht_mask = ht_cap - 1u;
        shards[s].data_cap = shard_data_cap;
        shards[s].data = all_data + (s * (size_t)shard_data_cap);
        shards[s].slots = all_slots + (s * (size_t)slot_cap);
        shards[s].ht = all_ht + (s * (size_t)ht_cap);
    }

    store->shards = shards;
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

    return 0;
}

int store_read_and_eval_at(const entity_store_t *store,
                           uint64_t key,
                           uint64_t record_offset,
                           double *out_score) {
    if (store == NULL || out_score == NULL || store->fd < 0) {
        return -1;
    }
    if (record_offset < store->records_offset ||
        record_offset >= store->file_size ||
        store->file_size - record_offset < (uint64_t)STORE_RECORD_HEAD_BYTES) {
        return -1;
    }

    TRACE_BEGIN(t_pread);
    uint64_t avail_file = store->file_size - record_offset;
    size_t first_len = (avail_file > (uint64_t)STORE_FIRST_PREAD_BYTES)
                           ? STORE_FIRST_PREAD_BYTES
                           : (size_t)avail_file;
    unsigned char buf[STORE_REC_BUF_BYTES];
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
    if ((uint64_t)total_rec_bytes > avail_file || total_rec_bytes > sizeof(buf)) {
        return -1;
    }

    if (total_rec_bytes > first_len) {
        size_t tail_bytes = total_rec_bytes - first_len;
        if (pread_exact(store->fd, buf + first_len, tail_bytes,
                        record_offset + (uint64_t)first_len) != 0) {
            return -1;
        }
    }

    const unsigned char *raw_f32 = buf + STORE_RECORD_HEAD_BYTES;
    double sum = sum_f32_le(raw_f32, (size_t)n, store->use_avx2);
    store_rec_cache_insert(store, key, raw_f32, n);

    *out_score = sum;
    TRACE_END(TRACE_STAGE_STORE_COLD_PREAD, t_pread, n);
    return 0;
}

static void *store_io_thread_main(void *arg) {
    store_io_pool_t *pool = (store_io_pool_t *)arg;
#ifdef __linux__
    (void)pthread_setname_np(pthread_self(), "store-io");
#endif
    for (;;) {
        (void)pthread_mutex_lock(&pool->mu);
        while (pool->count == 0u && !pool->stop) {
            pool->idle_threads++;
            (void)pthread_cond_wait(&pool->cv, &pool->mu);
            pool->idle_threads--;
        }
        if (pool->count == 0u && pool->stop) {
            (void)pthread_mutex_unlock(&pool->mu);
            break;
        }
        store_io_req_t req = pool->ring[pool->tail];
        pool->tail = (pool->tail + 1u) & STORE_IO_Q_MASK;
        pool->count--;
        (void)pthread_mutex_unlock(&pool->mu);

        double score = 0.0;
        uint32_t cached_n = 0u;
        int rc = 0;
        if (!store_rec_cache_eval(pool->store, req.key, &score, &cached_n)) {
            rc = store_read_and_eval_at(pool->store, req.key, req.record_offset, &score);
        }

        if (req.worker_id < pool->max_workers) {
            store_io_worker_q_t *wq = &pool->worker_qs[req.worker_id];
            (void)pthread_mutex_lock(&wq->mu);
            uint32_t cidx = wq->head;
            wq->ring[cidx].score = score;
            wq->ring[cidx].job_idx = req.job_idx;
            wq->ring[cidx].rc = (int32_t)rc;
            wq->head = (cidx + 1u) & STORE_IO_COMP_MASK;
            (void)__atomic_add_fetch(&wq->comp_count, 1u, __ATOMIC_SEQ_CST);
            if (wq->wake_efd >= 0 && wq->in_epoll_ptr != NULL &&
                __atomic_load_n(wq->in_epoll_ptr, __ATOMIC_SEQ_CST) != 0u &&
                __atomic_exchange_n(&wq->wake_armed, 1u, __ATOMIC_ACQ_REL) == 0u) {
                uint64_t one = 1u;
                ssize_t ignored = write(wq->wake_efd, &one, sizeof(one));
                (void)ignored;
            }
            (void)pthread_mutex_unlock(&wq->mu);
        }
    }
    return NULL;
}

static void store_io_pool_start(entity_store_t *store, uint32_t worker_count) {
    uint32_t max_w = (worker_count > 0u) ? worker_count : 1u;
    uint32_t nthreads = (max_w <= 2u) ? 16u : 24u;
    if (nthreads > STORE_IO_MAX_THREADS) {
        nthreads = STORE_IO_MAX_THREADS;
    }

    store_io_pool_t *pool = (store_io_pool_t *)alloc_aligned(sizeof(store_io_pool_t), (size_t)64u);
    store_io_req_t *ring = (store_io_req_t *)alloc_aligned(
        (size_t)STORE_IO_Q_CAP * sizeof(store_io_req_t), (size_t)64u);
    store_io_worker_q_t *wqs = (store_io_worker_q_t *)alloc_aligned(
        (size_t)max_w * sizeof(store_io_worker_q_t), (size_t)64u);
    store_io_comp_t *comp_rings = (store_io_comp_t *)alloc_aligned(
        (size_t)max_w * (size_t)STORE_IO_COMP_CAP * sizeof(store_io_comp_t), (size_t)64u);
    if (pool == NULL || ring == NULL || wqs == NULL || comp_rings == NULL) {
        return;
    }

    (void)memset(pool, 0, sizeof(*pool));
    (void)memset(wqs, 0, (size_t)max_w * sizeof(store_io_worker_q_t));
    pool->store = store;
    pool->ring = ring;
    pool->worker_qs = wqs;
    pool->max_workers = max_w;

    if (pthread_mutex_init(&pool->mu, NULL) != 0) {
        return;
    }
    if (pthread_cond_init(&pool->cv, NULL) != 0) {
        (void)pthread_mutex_destroy(&pool->mu);
        return;
    }

    for (uint32_t w = 0u; w < max_w; w++) {
        (void)pthread_mutex_init(&wqs[w].mu, NULL);
        wqs[w].ring = comp_rings + ((size_t)w * (size_t)STORE_IO_COMP_CAP);
        wqs[w].wake_efd = -1;
        wqs[w].in_epoll_ptr = NULL;
        wqs[w].wake_armed = 0u;
        wqs[w].comp_count = 0u;
    }

    uint32_t spawned = 0u;
    for (uint32_t i = 0u; i < nthreads; i++) {
        if (pthread_create(&pool->threads[spawned], NULL,
                           store_io_thread_main, pool) == 0) {
            spawned++;
        }
    }

    pool->thread_count = spawned;
    if (spawned == 0u) {
        for (uint32_t w = 0u; w < max_w; w++) {
            (void)pthread_mutex_destroy(&wqs[w].mu);
        }
        (void)pthread_cond_destroy(&pool->cv);
        (void)pthread_mutex_destroy(&pool->mu);
        return;
    }

    store->io_pool = pool;
}

static void store_io_pool_stop(entity_store_t *store) {
    store_io_pool_t *pool = store->io_pool;
    if (pool == NULL) {
        return;
    }
    (void)pthread_mutex_lock(&pool->mu);
    pool->stop = true;
    (void)pthread_cond_broadcast(&pool->cv);
    (void)pthread_mutex_unlock(&pool->mu);

    for (uint32_t i = 0u; i < pool->thread_count; i++) {
        (void)pthread_join(pool->threads[i], NULL);
    }
    for (uint32_t w = 0u; w < pool->max_workers; w++) {
        (void)pthread_mutex_destroy(&pool->worker_qs[w].mu);
    }
    (void)pthread_cond_destroy(&pool->cv);
    (void)pthread_mutex_destroy(&pool->mu);
    store->io_pool = NULL;
}

void store_io_register_worker(const entity_store_t *store, uint32_t worker_id,
                              int wake_efd, uint32_t *in_epoll_ptr) {
    if (store == NULL || store->io_pool == NULL || worker_id >= store->io_pool->max_workers) {
        return;
    }
    store_io_worker_q_t *wq = &store->io_pool->worker_qs[worker_id];
    (void)pthread_mutex_lock(&wq->mu);
    wq->wake_efd = wake_efd;
    wq->in_epoll_ptr = in_epoll_ptr;
    wq->wake_armed = 0u;
    (void)pthread_mutex_unlock(&wq->mu);
}

void store_io_unregister_worker(const entity_store_t *store, uint32_t worker_id) {
    if (store == NULL || store->io_pool == NULL || worker_id >= store->io_pool->max_workers) {
        return;
    }
    store_io_worker_q_t *wq = &store->io_pool->worker_qs[worker_id];
    (void)pthread_mutex_lock(&wq->mu);
    wq->wake_efd = -1;
    wq->in_epoll_ptr = NULL;
    wq->wake_armed = 0u;
    (void)pthread_mutex_unlock(&wq->mu);
}

int store_io_submit(const entity_store_t *store, uint32_t worker_id, uint32_t job_idx,
                    uint64_t key, uint64_t record_offset) {
    if (store == NULL || store->io_pool == NULL || worker_id >= store->io_pool->max_workers) {
        return -1;
    }
    store_io_pool_t *pool = store->io_pool;
    (void)pthread_mutex_lock(&pool->mu);
    if (pool->stop || pool->count >= STORE_IO_Q_CAP) {
        (void)pthread_mutex_unlock(&pool->mu);
        return -1;
    }
    uint32_t hidx = pool->head;
    pool->ring[hidx].key = key;
    pool->ring[hidx].record_offset = record_offset;
    pool->ring[hidx].worker_id = worker_id;
    pool->ring[hidx].job_idx = job_idx;
    pool->head = (hidx + 1u) & STORE_IO_Q_MASK;
    pool->count++;
    bool should_signal = (pool->idle_threads > 0u);
    (void)pthread_mutex_unlock(&pool->mu);

    if (should_signal) {
        (void)pthread_cond_signal(&pool->cv);
    }
    return 0;
}

bool store_io_has_completions(const entity_store_t *store, uint32_t worker_id) {
    if (store == NULL || store->io_pool == NULL || worker_id >= store->io_pool->max_workers) {
        return false;
    }
    return __atomic_load_n(&store->io_pool->worker_qs[worker_id].comp_count, __ATOMIC_SEQ_CST) != 0u;
}

uint32_t store_io_drain(const entity_store_t *store, uint32_t worker_id,
                        store_io_comp_t *out_comps, uint32_t max_comps) {
    if (store == NULL || store->io_pool == NULL || out_comps == NULL || max_comps == 0u ||
        worker_id >= store->io_pool->max_workers) {
        return 0u;
    }
    store_io_worker_q_t *wq = &store->io_pool->worker_qs[worker_id];
    if (__atomic_load_n(&wq->comp_count, __ATOMIC_ACQUIRE) == 0u) {
        __atomic_store_n(&wq->wake_armed, 0u, __ATOMIC_RELAXED);
        return 0u;
    }

    (void)pthread_mutex_lock(&wq->mu);
    uint32_t avail = __atomic_load_n(&wq->comp_count, __ATOMIC_RELAXED);
    uint32_t take = (avail < max_comps) ? avail : max_comps;
    for (uint32_t i = 0u; i < take; i++) {
        out_comps[i] = wq->ring[wq->tail];
        wq->tail = (wq->tail + 1u) & STORE_IO_COMP_MASK;
    }
    if (take > 0u) {
        (void)__atomic_sub_fetch(&wq->comp_count, take, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&wq->wake_armed, 0u, __ATOMIC_RELEASE);
    (void)pthread_mutex_unlock(&wq->mu);
    return take;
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
#if defined(__x86_64__) && defined(__GNUC__)
    __builtin_cpu_init();
    store->use_avx2 = (__builtin_cpu_supports("avx2") != 0);
#else
    store->use_avx2 = false;
#endif
    store->index_entries = NULL;
    store->prefix_hi = NULL;
    store->shards = NULL;
    store->io_pool = NULL;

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

    store->fd = fd;
    store->count = count;
    store->index_offset = index_offset;
    store->records_offset = records_offset;
    store->file_size = file_size;

    if (store_try_load_index(store) != 0) {
        store_close(store);
        return -1;
    }

    store_init_raw_cache(store, worker_count);
    store_io_pool_start(store, worker_count);

#ifdef __linux__
    (void)posix_fadvise(store->fd, (off_t)0, (off_t)0, POSIX_FADV_RANDOM);
#endif

    return 0;
}

void store_close(entity_store_t *store) {
    if (store == NULL) {
        return;
    }
    store_io_pool_stop(store);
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
    store->shards = NULL;
    store->io_pool = NULL;
}

store_probe_res_t store_probe_or_locate(const entity_store_t *store,
                                        uint64_t key,
                                        double *out_score,
                                        uint64_t *out_record_offset) {
    if (store == NULL || out_score == NULL || out_record_offset == NULL || store->fd < 0) {
        return STORE_PROBE_ERR;
    }
    *out_score = 0.0;
    *out_record_offset = 0u;
    if (store->count == 0u) {
        return STORE_PROBE_NOT_FOUND;
    }

    TRACE_BEGIN(t_store);
    double score = 0.0;
    uint32_t cached_n = 0u;
    if (store_rec_cache_eval(store, key, &score, &cached_n)) {
        *out_score = score;
        TRACE_END(TRACE_STAGE_STORE_HIT, t_store, cached_n);
        return STORE_PROBE_HIT;
    }

    uint64_t entry_idx = 0u;
    uint64_t record_offset = 0u;
    bool found = false;
    if (store_find_index(store, key, &entry_idx, &record_offset, &found) != 0) {
        return STORE_PROBE_ERR;
    }
    if (!found) {
        return STORE_PROBE_NOT_FOUND;
    }
    (void)entry_idx;
    *out_record_offset = record_offset;
    return STORE_PROBE_MISS;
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

    uint64_t record_offset = 0u;
    store_probe_res_t pr = store_probe_or_locate(store, key, out_score, &record_offset);
    if (pr == STORE_PROBE_HIT) {
        *out_found = true;
        return 0;
    }
    if (pr == STORE_PROBE_NOT_FOUND) {
        return 0;
    }
    if (pr == STORE_PROBE_ERR) {
        return -1;
    }
    if (store_read_and_eval_at(store, key, record_offset, out_score) != 0) {
        return -1;
    }
    *out_found = true;
    return 0;
}
