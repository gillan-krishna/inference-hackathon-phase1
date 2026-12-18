#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "transport.h"

#include "alloc.h"
#include "quic_sys.h"
#include "sink.h"
#include "trace.h"

#ifdef PROFILE_QLOG
#include <fcntl.h>
#include <stdlib.h>
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#ifdef __linux__
#include <sys/eventfd.h>
#endif
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/filter.h>
#include <sys/syscall.h>
#endif

#ifndef SO_ATTACH_REUSEPORT_CBPF
#define SO_ATTACH_REUSEPORT_CBPF 51
#endif
#ifndef UDP_SEGMENT
#define UDP_SEGMENT 103
#endif
#ifndef UDP_GRO
#define UDP_GRO 104
#endif
#ifndef SOL_UDP
#define SOL_UDP 17
#endif
#ifndef SO_BUSY_POLL
#define SO_BUSY_POLL 46
#endif
#ifndef SO_PREFER_BUSY_POLL
#define SO_PREFER_BUSY_POLL 69
#endif
#ifndef SO_BUSY_POLL_BUDGET
#define SO_BUSY_POLL_BUDGET 70
#endif

#ifndef SSL_TLSEXT_ERR_OK
#define SSL_TLSEXT_ERR_OK 0
#endif
#ifndef SSL_TLSEXT_ERR_ALERT_FATAL
#define SSL_TLSEXT_ERR_ALERT_FATAL 2
#endif

#define TR_MAX_WORKERS 1024u
#define TR_SERVER_SCIDLEN 8u
#define TR_IO_BATCH 128u
#define TR_RX_PKT_CAP 2048u
#define TR_RX_GRO_PKT_CAP 16384u
#define TR_RX_CMSG_CAP 64u
#define TR_TX_PKT_CAP 1536u
#define TR_SMALL_REQ_CAP 8192u
#define TR_SMALL_RESP_CAP 512u
#define TR_LARGE_SLAB_CAP 67584u
#define TR_CLOSE_BUF_CAP ((size_t)NGTCP2_MAX_UDP_PAYLOAD_SIZE)
#define TR_PENDING_RESP_CAP 512u
#define TR_SINK_BATCH_MAX 8u
#define TR_SINK_ASYNC_BUF_CAP 65536u
#define TR_MAX_TX_PER_CONN 256u
#define TR_SOCK_BUF_BYTES (16 * 1024 * 1024)
#define TR_STATIC_SECRET_LEN 32u

enum {
    TR_CONN_FREE = 0,
    TR_CONN_ACTIVE = 1,
    TR_CONN_CLOSING = 2,
    TR_CONN_DRAINING = 3
};

enum {
    TR_METHOD_OTHER = 0,
    TR_METHOD_GET = 1,
    TR_METHOD_POST = 2
};

enum {
    TR_PATH_OTHER = 0,
    TR_PATH_HEALTHZ = 1,
    TR_PATH_INFER = 2
};

typedef struct tr_worker tr_worker_t;
typedef struct tr_conn_slot tr_conn_slot_t;

typedef struct tr_stream_ctx {
    int64_t stream_id;
    tr_conn_slot_t *owner;
    struct tr_stream_ctx *conn_next;
    struct tr_stream_ctx *conn_prev;
    uint32_t stream_idx;
    uint32_t stream_gen;
    uint32_t next_free;

    uint8_t *req_buf;
    const uint8_t *req_zc_ptr;
    size_t req_len;
    size_t req_cap;
    int32_t req_large_slab_idx;

    uint8_t *resp_buf;
    size_t resp_len;
    int32_t resp_large_slab_idx;

    uint64_t content_length;
    uint16_t resp_status;
    uint8_t method;
    uint8_t path_kind;
    bool has_cl;
    bool body_too_large;
    bool has_content_type;
    bool content_type_exact_json;
    bool req_zero_copy;
    bool resp_submitted;
    bool in_use;

    size_t content_type_len;
    char content_type[128];
    char status_str[8];
    char cl_str[24];

    uint8_t small_req_buf[TR_SMALL_REQ_CAP];
    uint8_t small_resp_buf[TR_SMALL_RESP_CAP];
} tr_stream_ctx_t;

struct tr_conn_slot {
    tr_worker_t *worker;
    ngtcp2_conn *conn;
    nghttp3_conn *httpconn;
    WOLFSSL *ssl;
    ngtcp2_crypto_conn_ref conn_ref;
    ngtcp2_ccerr last_error;
    ngtcp2_cid odcid;
    struct sockaddr_in peer_addr;
    socklen_t peer_addrlen;

    tr_stream_ctx_t *streams_head;
    tr_stream_ctx_t *cur_rx_stream;
    size_t cur_rx_data_consumed;
    uint64_t rx_conn_consumed;

    uint64_t expiry_ns;
    uint64_t close_pkts_recv;
    uint64_t close_next_pkts;
    uint64_t close_bytes_recv;
    uint64_t close_bytes_sent;

    uint32_t slot_idx;
    uint32_t gen;
    uint32_t next_free;
    uint32_t heap_idx;
    uint32_t closing_prev;
    uint32_t closing_next;
    int32_t close_buf_idx;
    uint16_t close_pkt_len;
    uint16_t closed_bidi_streams;
    uint16_t pending_tx_streams;

    uint8_t state;
    uint8_t scid_seq;
    bool has_odcid;
    bool dirty;
    bool in_closing_list;
    bool cur_rx_fin;
    bool in_rx_read;
    bool h3_ready;
};

typedef struct tr_odcid_bucket {
    uint8_t cid[NGTCP2_MAX_CIDLEN];
    uint8_t cidlen;
    uint8_t used;
    uint32_t slot_idx;
} tr_odcid_bucket_t;

typedef struct tr_heap_node {
    uint64_t expiry_ns;
    uint32_t slot_idx;
} tr_heap_node_t;

typedef struct tr_pending_resp {
    uint32_t slot_idx;
    uint32_t gen;
    uint32_t stream_idx;
    uint32_t stream_gen;
} tr_pending_resp_t;

_Static_assert(sizeof(tr_pending_resp_t) == 16u, "tr_pending_resp_t must be 16 bytes");

#define TR_ASYNC_STORE_CAP 256u
#define TR_ASYNC_STORE_TEXT_CAP 1024u

typedef struct tr_store_job {
    uint32_t slot_idx;
    uint32_t conn_gen;
    uint32_t stream_idx;
    uint32_t stream_gen;
    uint32_t rid_off;
    uint32_t rid_len;
    uint32_t fam_off;
    uint32_t fam_len;
    uint32_t ver_off;
    uint32_t ver_len;
    double stub_output;
    uint32_t match_count;
    sink_match_t matches[REQUEST_MAX_SINK_MATCHES];
    char text[TR_ASYNC_STORE_TEXT_CAP];
} tr_store_job_t;

typedef struct tr_sink_batch {
    char *bufs[SINK_FILE_COUNT];
    size_t lens[SINK_FILE_COUNT];
    uint8_t dirty_mask;
    bool in_flight;
    uint32_t resp_count;
    tr_pending_resp_t resps[TR_PENDING_RESP_CAP];
    sink_async_req_t reqs[SINK_FILE_COUNT];
    _Alignas(64) uint32_t remaining_sinks;
    int8_t err_flag;
} tr_sink_batch_t;

struct tr_worker {
    _Alignas(64) uint32_t worker_id;
    uint32_t worker_count;
    uint32_t cpu_id;
    uint16_t scid_xor;
    bool gso_enabled;
    bool gro_enabled;
    bool tx_has_gso_cand;
    bool epoll_pwait2_unsupported;
    bool async_sinks;
    size_t rx_pkt_cap;
    uint32_t worker_fastmod_c;
    uint64_t rng_state;
    uint64_t cur_now_ns;

    const server_config_t *cfg;
    const manifest_t *manifest;
    const entity_store_t *store;
    volatile sig_atomic_t *stop_flag;
    volatile sig_atomic_t *reload_flag;
    const manifest_t *const *active_manifest;
    transport_reload_fn reload_fn;
    void *reload_ctx;

    WOLFSSL_CTX *ssl_ctx;
    int udp_fd;
    int epoll_fd;
    int reload_wake_fd;
    int sink_wake_efd;
    int store_wake_efd;
    struct sockaddr_in local_addr;

    tr_store_job_t *store_jobs;
    int32_t *store_job_next;
    int32_t store_job_free_head;
    uint32_t pending_store_jobs;

    uint8_t static_secret[TR_STATIC_SECRET_LEN];
    sink_writer_t sinks;
    tr_sink_batch_t *sink_batches;
    uint32_t sink_batch_count;
    size_t sink_batch_cap;
    uint32_t cur_sink_batch;
    uint32_t in_flight_batch_mask;
    _Alignas(64) uint32_t done_batch_mask;
    _Alignas(64) uint32_t in_epoll;
    parsed_request_t scratch_parsed;

    tr_conn_slot_t *conns;
    uint32_t max_conns;
    uint32_t conn_alloc_count;
    uint32_t conn_free_head;
    uint32_t active_conn_count;
    uint32_t closing_head;
    uint32_t closing_tail;

    tr_odcid_bucket_t *odcid_ht;
    uint32_t odcid_ht_cap;

    tr_stream_ctx_t *streams;
    uint32_t max_streams;
    uint32_t stream_alloc_count;
    uint32_t stream_free_head;

    uint8_t *large_slabs;
    int32_t *large_slab_next;
    uint32_t max_large_slabs;
    int32_t large_slab_free_head;

    uint8_t *close_bufs;
    int32_t *close_buf_next;
    uint32_t max_close_bufs;
    int32_t close_buf_free_head;
    uint8_t scratch_close_buf[TR_CLOSE_BUF_CAP];

    tr_heap_node_t *timer_heap;
    uint32_t timer_heap_len;

    uint32_t *dirty_conns;
    uint32_t dirty_count;

    tr_pending_resp_t pending_resps[TR_PENDING_RESP_CAP];
    uint32_t pending_resp_count;

    struct mmsghdr rx_msgs[TR_IO_BATCH];
    struct iovec rx_iovs[TR_IO_BATCH];
    struct sockaddr_in rx_addrs[TR_IO_BATCH];
    _Alignas(16) uint8_t rx_cmsgs[TR_IO_BATCH][TR_RX_CMSG_CAP];
    uint8_t *rx_bufs;

    struct mmsghdr tx_msgs[TR_IO_BATCH];
    struct iovec tx_iovs[TR_IO_BATCH];
    struct sockaddr_in tx_addrs[TR_IO_BATCH];
    uint8_t *tx_bufs;
    uint32_t tx_count;

    uint8_t vn_buf[NGTCP2_MAX_UDP_PAYLOAD_SIZE];
};

_Static_assert((sizeof(tr_worker_t) % 64u) == 0u,
               "tr_worker_t must be a multiple of 64 bytes to prevent false sharing");

static uint64_t monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 1u;
    }
    return (uint64_t)ts.tv_sec * NGTCP2_SECONDS + (uint64_t)ts.tv_nsec;
}

static uint64_t worker_rand64(tr_worker_t *w)
{
    uint64_t x = w->rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    w->rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static uint32_t next_pow2_u32(uint32_t v)
{
    uint32_t p = 1u;
    while (p < v && p < (1u << 30)) {
        p <<= 1;
    }
    return p;
}

static uint64_t fnv1a_bytes(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

typedef struct tr_csprng {
    uint32_t state[16];
    uint8_t buf[64];
    size_t pos;
    bool initialized;
} tr_csprng_t;

static _Thread_local tr_csprng_t tls_csprng;

static uint32_t chacha_rotl32(uint32_t v, unsigned int n)
{
    return (v << n) | (v >> (32u - n));
}

static uint32_t chacha_load_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void chacha_store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void chacha_qr(uint32_t x[16], unsigned int a, unsigned int b,
                      unsigned int c, unsigned int d)
{
    x[a] += x[b]; x[d] = chacha_rotl32(x[d] ^ x[a], 16u);
    x[c] += x[d]; x[b] = chacha_rotl32(x[b] ^ x[c], 12u);
    x[a] += x[b]; x[d] = chacha_rotl32(x[d] ^ x[a], 8u);
    x[c] += x[d]; x[b] = chacha_rotl32(x[b] ^ x[c], 7u);
}

static void chacha20_refill(tr_csprng_t *rng)
{
    uint32_t x[16];
    (void)memcpy(x, rng->state, sizeof(x));

    for (unsigned int r = 0u; r < 10u; r++) {
        chacha_qr(x, 0u, 4u, 8u, 12u);
        chacha_qr(x, 1u, 5u, 9u, 13u);
        chacha_qr(x, 2u, 6u, 10u, 14u);
        chacha_qr(x, 3u, 7u, 11u, 15u);
        chacha_qr(x, 0u, 5u, 10u, 15u);
        chacha_qr(x, 1u, 6u, 11u, 12u);
        chacha_qr(x, 2u, 7u, 8u, 13u);
        chacha_qr(x, 3u, 4u, 9u, 14u);
    }

    for (unsigned int i = 0u; i < 16u; i++) {
        chacha_store_le32(rng->buf + ((size_t)i * 4u), x[i] + rng->state[i]);
    }

    rng->state[12]++;
    if (rng->state[12] == 0u) {
        rng->state[13]++;
    }
    rng->pos = 0u;
}

static int os_getrandom_exact(uint8_t *dest, size_t len)
{
    size_t off = 0u;
    while (off < len) {
        ssize_t n = getrandom(dest + off, len - off, 0u);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int tr_csprng_init_tls(void)
{
    uint8_t seed[40];
    if (os_getrandom_exact(seed, sizeof(seed)) != 0) {
        return -1;
    }

    tls_csprng.state[0] = 0x61707865u;
    tls_csprng.state[1] = 0x3320646eu;
    tls_csprng.state[2] = 0x79622d32u;
    tls_csprng.state[3] = 0x6b206574u;
    for (unsigned int i = 0u; i < 8u; i++) {
        tls_csprng.state[4u + i] = chacha_load_le32(seed + ((size_t)i * 4u));
    }
    tls_csprng.state[12] = 0u;
    tls_csprng.state[13] = 0u;
    tls_csprng.state[14] = chacha_load_le32(seed + 32u);
    tls_csprng.state[15] = chacha_load_le32(seed + 36u);
    tls_csprng.pos = sizeof(tls_csprng.buf);
    tls_csprng.initialized = true;
    return 0;
}

static int tr_csprng_fill(uint8_t *dest, size_t len)
{
    if (!tls_csprng.initialized) {
        if (tr_csprng_init_tls() != 0) {
            return -1;
        }
    }

    size_t off = 0u;
    while (off < len) {
        if (tls_csprng.pos >= sizeof(tls_csprng.buf)) {
            chacha20_refill(&tls_csprng);
        }
        size_t avail = sizeof(tls_csprng.buf) - tls_csprng.pos;
        size_t take = (len - off < avail) ? (len - off) : avail;
        (void)memcpy(dest + off, tls_csprng.buf + tls_csprng.pos, take);
        tls_csprng.pos += take;
        off += take;
    }
    return 0;
}

#ifdef WC_RNG_SEED_CB
static int tr_wolfssl_seed_cb(OS_Seed *os, byte *seed, word32 sz)
{
    (void)os;
    if (seed == NULL) {
        return -1;
    }
    return (tr_csprng_fill((uint8_t *)seed, (size_t)sz) == 0) ? 0 : -1;
}
#endif

static int fill_secure_random(uint8_t *dest, size_t len)
{
    return tr_csprng_fill(dest, len);
}

static void *tr_mem_malloc(size_t size, void *user_data)
{
    (void)user_data;
    return alloc_pool_malloc(size);
}

static void tr_mem_free(void *ptr, void *user_data)
{
    (void)user_data;
    alloc_pool_free(ptr);
}

static void *tr_mem_calloc(size_t nmemb, size_t size, void *user_data)
{
    (void)user_data;
    return alloc_pool_calloc(nmemb, size);
}

static void *tr_mem_realloc(void *ptr, size_t size, void *user_data)
{
    (void)user_data;
    return alloc_pool_realloc(ptr, size);
}

static const ngtcp2_mem g_ngtcp2_mem = {
    .user_data = NULL,
    .malloc = tr_mem_malloc,
    .free = tr_mem_free,
    .calloc = tr_mem_calloc,
    .realloc = tr_mem_realloc,
};

static const nghttp3_mem g_nghttp3_mem = {
    .user_data = NULL,
    .malloc = tr_mem_malloc,
    .free = tr_mem_free,
    .calloc = tr_mem_calloc,
    .realloc = tr_mem_realloc,
};

/* ------------------------------------------------------------------------- */
/* ODCID open-addressed hash table (backward-shift deletion)                 */
/* ------------------------------------------------------------------------- */

static uint32_t odcid_find(const tr_worker_t *w, const uint8_t *cid, size_t cidlen)
{
    if (cidlen == 0u || cidlen > NGTCP2_MAX_CIDLEN) {
        return UINT32_MAX;
    }
    uint32_t mask = w->odcid_ht_cap - 1u;
    uint32_t idx = (uint32_t)fnv1a_bytes(cid, cidlen) & mask;
    for (uint32_t step = 0u; step < w->odcid_ht_cap; step++) {
        const tr_odcid_bucket_t *b = &w->odcid_ht[idx];
        if (b->used == 0u) {
            return UINT32_MAX;
        }
        if ((size_t)b->cidlen == cidlen && memcmp(b->cid, cid, cidlen) == 0) {
            return b->slot_idx;
        }
        idx = (idx + 1u) & mask;
    }
    return UINT32_MAX;
}

static int odcid_insert(tr_worker_t *w, const ngtcp2_cid *cid, uint32_t slot_idx)
{
    if (cid->datalen == 0u || cid->datalen > NGTCP2_MAX_CIDLEN) {
        return -1;
    }
    uint32_t mask = w->odcid_ht_cap - 1u;
    uint32_t idx = (uint32_t)fnv1a_bytes(cid->data, cid->datalen) & mask;
    for (uint32_t step = 0u; step < w->odcid_ht_cap; step++) {
        tr_odcid_bucket_t *b = &w->odcid_ht[idx];
        if (b->used == 0u) {
            (void)memcpy(b->cid, cid->data, cid->datalen);
            b->cidlen = (uint8_t)cid->datalen;
            b->used = 1u;
            b->slot_idx = slot_idx;
            return 0;
        }
        if ((size_t)b->cidlen == cid->datalen && memcmp(b->cid, cid->data, cid->datalen) == 0) {
            b->slot_idx = slot_idx;
            return 0;
        }
        idx = (idx + 1u) & mask;
    }
    return -1;
}

static void odcid_remove(tr_worker_t *w, const ngtcp2_cid *cid)
{
    if (cid->datalen == 0u || cid->datalen > NGTCP2_MAX_CIDLEN) {
        return;
    }
    uint32_t mask = w->odcid_ht_cap - 1u;
    uint32_t idx = (uint32_t)fnv1a_bytes(cid->data, cid->datalen) & mask;
    uint32_t found = UINT32_MAX;
    for (uint32_t step = 0u; step < w->odcid_ht_cap; step++) {
        tr_odcid_bucket_t *b = &w->odcid_ht[idx];
        if (b->used == 0u) {
            return;
        }
        if ((size_t)b->cidlen == cid->datalen && memcmp(b->cid, cid->data, cid->datalen) == 0) {
            found = idx;
            break;
        }
        idx = (idx + 1u) & mask;
    }
    if (found == UINT32_MAX) {
        return;
    }

    uint32_t hole = found;
    uint32_t cur = (hole + 1u) & mask;
    for (uint32_t step = 0u; step < w->odcid_ht_cap; step++) {
        tr_odcid_bucket_t *b = &w->odcid_ht[cur];
        if (b->used == 0u) {
            break;
        }
        uint32_t home = (uint32_t)fnv1a_bytes(b->cid, b->cidlen) & mask;
        if (((cur - home) & mask) >= ((cur - hole) & mask)) {
            w->odcid_ht[hole] = *b;
            hole = cur;
        }
        cur = (cur + 1u) & mask;
    }
    w->odcid_ht[hole].used = 0u;
}

/* ------------------------------------------------------------------------- */
/* Indexed binary min-heap for per-connection QUIC timers                    */
/* ------------------------------------------------------------------------- */

static void heap_swap(tr_worker_t *w, uint32_t a, uint32_t b)
{
    tr_heap_node_t tmp = w->timer_heap[a];
    w->timer_heap[a] = w->timer_heap[b];
    w->timer_heap[b] = tmp;
    w->conns[w->timer_heap[a].slot_idx].heap_idx = a;
    w->conns[w->timer_heap[b].slot_idx].heap_idx = b;
}

static void heap_sift_up(tr_worker_t *w, uint32_t idx)
{
    while (idx > 0u) {
        uint32_t parent = (idx - 1u) / 2u;
        if (w->timer_heap[parent].expiry_ns <= w->timer_heap[idx].expiry_ns) {
            break;
        }
        heap_swap(w, parent, idx);
        idx = parent;
    }
}

static void heap_sift_down(tr_worker_t *w, uint32_t idx)
{
    for (;;) {
        uint32_t left = idx * 2u + 1u;
        uint32_t right = left + 1u;
        uint32_t smallest = idx;
        if (left < w->timer_heap_len &&
            w->timer_heap[left].expiry_ns < w->timer_heap[smallest].expiry_ns) {
            smallest = left;
        }
        if (right < w->timer_heap_len &&
            w->timer_heap[right].expiry_ns < w->timer_heap[smallest].expiry_ns) {
            smallest = right;
        }
        if (smallest == idx) {
            break;
        }
        heap_swap(w, idx, smallest);
        idx = smallest;
    }
}

static void timer_heap_update(tr_worker_t *w, tr_conn_slot_t *slot, uint64_t expiry_ns)
{
    slot->expiry_ns = expiry_ns;
    if (slot->heap_idx == UINT32_MAX) {
        if (expiry_ns == UINT64_MAX) {
            return;
        }
        uint32_t pos = w->timer_heap_len;
        w->timer_heap_len++;
        w->timer_heap[pos].expiry_ns = expiry_ns;
        w->timer_heap[pos].slot_idx = slot->slot_idx;
        slot->heap_idx = pos;
        heap_sift_up(w, pos);
        return;
    }

    uint32_t pos = slot->heap_idx;
    if (expiry_ns == UINT64_MAX) {
        uint32_t last = w->timer_heap_len - 1u;
        w->timer_heap_len = last;
        slot->heap_idx = UINT32_MAX;
        if (pos < last) {
            w->timer_heap[pos] = w->timer_heap[last];
            w->conns[w->timer_heap[pos].slot_idx].heap_idx = pos;
            heap_sift_up(w, pos);
            heap_sift_down(w, pos);
        }
        return;
    }

    uint64_t old = w->timer_heap[pos].expiry_ns;
    if (expiry_ns == old) {
        return;
    }
    w->timer_heap[pos].expiry_ns = expiry_ns;
    if (expiry_ns < old) {
        heap_sift_up(w, pos);
    } else {
        heap_sift_down(w, pos);
    }
}

static void timer_heap_remove(tr_worker_t *w, tr_conn_slot_t *slot)
{
    timer_heap_update(w, slot, UINT64_MAX);
}

/* ------------------------------------------------------------------------- */
/* Slab & Stream Pool Management                                             */
/* ------------------------------------------------------------------------- */

static int32_t acquire_large_slab(tr_worker_t *w)
{
    int32_t idx = w->large_slab_free_head;
    if (idx < 0) {
        return -1;
    }
    w->large_slab_free_head = w->large_slab_next[idx];
    w->large_slab_next[idx] = -1;
    return idx;
}

static void release_large_slab(tr_worker_t *w, int32_t idx)
{
    if (idx < 0 || (uint32_t)idx >= w->max_large_slabs) {
        return;
    }
    w->large_slab_next[idx] = w->large_slab_free_head;
    w->large_slab_free_head = idx;
}

static uint8_t *large_slab_ptr(tr_worker_t *w, int32_t idx)
{
    return w->large_slabs + ((size_t)(uint32_t)idx * TR_LARGE_SLAB_CAP);
}

static int32_t acquire_close_buf(tr_worker_t *w)
{
    int32_t idx = w->close_buf_free_head;
    if (idx < 0) {
        return -1;
    }
    w->close_buf_free_head = w->close_buf_next[idx];
    w->close_buf_next[idx] = -1;
    return idx;
}

static void release_close_buf(tr_worker_t *w, int32_t idx)
{
    if (idx < 0 || (uint32_t)idx >= w->max_close_bufs) {
        return;
    }
    w->close_buf_next[idx] = w->close_buf_free_head;
    w->close_buf_free_head = idx;
}

static uint8_t *close_buf_ptr(tr_worker_t *w, int32_t idx)
{
    return w->close_bufs + ((size_t)(uint32_t)idx * TR_CLOSE_BUF_CAP);
}

static tr_stream_ctx_t *acquire_stream(tr_worker_t *w, tr_conn_slot_t *slot, int64_t stream_id)
{
    uint32_t idx;
    if (w->stream_free_head != UINT32_MAX) {
        idx = w->stream_free_head;
        w->stream_free_head = w->streams[idx].next_free;
    } else if (w->stream_alloc_count < w->max_streams) {
        idx = w->stream_alloc_count;
        w->stream_alloc_count++;
        w->streams[idx].stream_idx = idx;
        w->streams[idx].stream_gen = 1u;
    } else {
        return NULL;
    }
    tr_stream_ctx_t *st = &w->streams[idx];

    st->stream_id = stream_id;
    st->owner = slot;
    st->next_free = UINT32_MAX;
    st->req_buf = st->small_req_buf;
    st->req_zc_ptr = NULL;
    st->req_len = 0u;
    st->req_cap = TR_SMALL_REQ_CAP;
    st->req_large_slab_idx = -1;
    st->resp_buf = st->small_resp_buf;
    st->resp_len = 0u;
    st->resp_large_slab_idx = -1;
    st->content_length = 0u;
    st->resp_status = 0u;
    st->method = TR_METHOD_OTHER;
    st->path_kind = TR_PATH_OTHER;
    st->has_cl = false;
    st->body_too_large = false;
    st->has_content_type = false;
    st->content_type_exact_json = false;
    st->req_zero_copy = false;
    st->resp_submitted = false;
    st->in_use = true;
    st->content_type_len = 0u;

    st->conn_prev = NULL;
    st->conn_next = slot->streams_head;
    if (slot->streams_head != NULL) {
        slot->streams_head->conn_prev = st;
    }
    slot->streams_head = st;
    return st;
}

static void release_stream(tr_worker_t *w, tr_conn_slot_t *slot, tr_stream_ctx_t *st)
{
    if (st == NULL || !st->in_use) {
        return;
    }
    if (slot->cur_rx_stream == st) {
        slot->cur_rx_stream = NULL;
    }

    if (st->conn_prev != NULL) {
        st->conn_prev->conn_next = st->conn_next;
    } else if (slot->streams_head == st) {
        slot->streams_head = st->conn_next;
    }
    if (st->conn_next != NULL) {
        st->conn_next->conn_prev = st->conn_prev;
    }
    st->conn_next = NULL;
    st->conn_prev = NULL;

    st->req_zero_copy = false;
    st->req_zc_ptr = NULL;
    if (st->req_large_slab_idx >= 0) {
        release_large_slab(w, st->req_large_slab_idx);
        st->req_large_slab_idx = -1;
    }
    if (st->resp_large_slab_idx >= 0) {
        release_large_slab(w, st->resp_large_slab_idx);
        st->resp_large_slab_idx = -1;
    }

    st->in_use = false;
    st->stream_gen++;
    st->owner = NULL;
    st->next_free = w->stream_free_head;
    w->stream_free_head = st->stream_idx;
}

static void release_all_conn_streams(tr_worker_t *w, tr_conn_slot_t *slot)
{
    while (slot->streams_head != NULL) {
        release_stream(w, slot, slot->streams_head);
    }
}

/* ------------------------------------------------------------------------- */
/* Connection Lifecycle & Packet Sending                                     */
/* ------------------------------------------------------------------------- */

static void send_mmsg_range(tr_worker_t *w, uint32_t start, uint32_t count)
{
    uint32_t sent_total = 0u;
    while (sent_total < count) {
        unsigned int rem = (unsigned int)(count - sent_total);
        int rc = sendmmsg(w->udp_fd, &w->tx_msgs[start + sent_total], rem, MSG_DONTWAIT);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            /* EAGAIN or transient socket error: drop unsent UDP batch; QUIC retransmits. */
            break;
        }
        if (rc == 0) {
            break;
        }
        sent_total += (uint32_t)rc;
    }
}

static inline bool tx_same_peer(const tr_worker_t *w, uint32_t a, uint32_t b)
{
    return w->tx_addrs[a].sin_addr.s_addr == w->tx_addrs[b].sin_addr.s_addr &&
           w->tx_addrs[a].sin_port == w->tx_addrs[b].sin_port &&
           w->tx_msgs[a].msg_hdr.msg_namelen == w->tx_msgs[b].msg_hdr.msg_namelen;
}

static void flush_tx_batch(tr_worker_t *w)
{
    if (w->tx_count == 0u) {
        return;
    }

    if (!w->gso_enabled || !w->tx_has_gso_cand || w->tx_count < 4u) {
        send_mmsg_range(w, 0u, w->tx_count);
        w->tx_count = 0u;
        w->tx_has_gso_cand = false;
        return;
    }

    uint32_t i = 0u;
    uint32_t span_start = 0u;
    while (i < w->tx_count) {
        size_t seg_len = w->tx_iovs[i].iov_len;
        uint32_t run = 1u;
        if (w->gso_enabled && seg_len >= 1200u && seg_len <= 65507u && (i + 3u) < w->tx_count) {
            size_t total_bytes = seg_len;
            while ((i + run) < w->tx_count && run < 48u &&
                   tx_same_peer(w, i, i + run)) {
                size_t cur_len = w->tx_iovs[i + run].iov_len;
                if (cur_len == 0u || cur_len > seg_len || (total_bytes + cur_len) > 60000u) {
                    break;
                }
                total_bytes += cur_len;
                run++;
                if (cur_len < seg_len) {
                    break;
                }
            }
        }

        if (run < 4u) {
            i++;
            continue;
        }

        if (i > span_start) {
            send_mmsg_range(w, span_start, i - span_start);
        }

        union {
            struct cmsghdr align;
            unsigned char buf[CMSG_SPACE(sizeof(uint16_t))];
        } ctrl;
        (void)memset(&ctrl, 0, sizeof(ctrl));

        struct msghdr mh;
        (void)memset(&mh, 0, sizeof(mh));
        mh.msg_name = &w->tx_addrs[i];
        mh.msg_namelen = w->tx_msgs[i].msg_hdr.msg_namelen;
        mh.msg_iov = &w->tx_iovs[i];
        mh.msg_iovlen = (size_t)run;
        mh.msg_control = ctrl.buf;
        mh.msg_controllen = sizeof(ctrl.buf);

        struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
        if (cm != NULL) {
            cm->cmsg_level = SOL_UDP;
            cm->cmsg_type = UDP_SEGMENT;
            cm->cmsg_len = CMSG_LEN(sizeof(uint16_t));
            uint16_t gso_sz = (uint16_t)seg_len;
            (void)memcpy(CMSG_DATA(cm), &gso_sz, sizeof(gso_sz));
        }

        ssize_t sr;
        do {
            sr = sendmsg(w->udp_fd, &mh, MSG_DONTWAIT);
        } while (sr < 0 && errno == EINTR);

        if (sr < 0) {
            int err = errno;
            if (err == EINVAL || err == ENOPROTOOPT || err == EIO) {
                w->gso_enabled = false;
                send_mmsg_range(w, i, w->tx_count - i);
                w->tx_count = 0u;
                w->tx_has_gso_cand = false;
                return;
            }
        }

        i += run;
        span_start = i;
    }

    if (w->tx_count > span_start) {
        send_mmsg_range(w, span_start, w->tx_count - span_start);
    }
    w->tx_count = 0u;
    w->tx_has_gso_cand = false;
}

static void commit_tx_slot(tr_worker_t *w, const struct sockaddr *dst,
                           socklen_t dstlen, size_t len)
{
    uint32_t idx = w->tx_count;
    if (__builtin_expect(dstlen == (socklen_t)sizeof(struct sockaddr_in), 1)) {
        (void)memcpy(&w->tx_addrs[idx], dst, sizeof(struct sockaddr_in));
    } else {
        (void)memcpy(&w->tx_addrs[idx], dst, (size_t)dstlen);
    }
    w->tx_iovs[idx].iov_len = len;
    w->tx_msgs[idx].msg_hdr.msg_namelen = dstlen;
    w->tx_msgs[idx].msg_len = 0u;
    if (len >= 1200u) {
        w->tx_has_gso_cand = true;
    }
    w->tx_count++;
}

static void queue_tx_packet(tr_worker_t *w, const struct sockaddr *dst,
                            socklen_t dstlen, const uint8_t *data, size_t len)
{
    if (len == 0u || len > TR_TX_PKT_CAP || dstlen == 0u ||
        (size_t)dstlen > sizeof(struct sockaddr_in)) {
        return;
    }
    if (w->tx_count >= TR_IO_BATCH) {
        flush_tx_batch(w);
    }

    uint32_t idx = w->tx_count;
    uint8_t *buf = w->tx_bufs + ((size_t)idx * TR_TX_PKT_CAP);
    (void)memcpy(buf, data, len);
    commit_tx_slot(w, dst, dstlen, len);
}

static void mark_conn_dirty(tr_worker_t *w, tr_conn_slot_t *slot)
{
    if (!slot->dirty && slot->state == TR_CONN_ACTIVE) {
        slot->dirty = true;
        if (w->dirty_count < w->max_conns) {
            w->dirty_conns[w->dirty_count] = slot->slot_idx;
            w->dirty_count++;
        }
    }
}

static void closing_list_add(tr_worker_t *w, tr_conn_slot_t *slot)
{
    if (slot->in_closing_list) {
        return;
    }
    uint32_t idx = slot->slot_idx;
    slot->closing_prev = w->closing_tail;
    slot->closing_next = UINT32_MAX;
    if (w->closing_tail != UINT32_MAX) {
        w->conns[w->closing_tail].closing_next = idx;
    } else {
        w->closing_head = idx;
    }
    w->closing_tail = idx;
    slot->in_closing_list = true;
}

static void closing_list_remove(tr_worker_t *w, tr_conn_slot_t *slot)
{
    if (!slot->in_closing_list) {
        return;
    }
    if (slot->closing_prev != UINT32_MAX) {
        w->conns[slot->closing_prev].closing_next = slot->closing_next;
    } else {
        w->closing_head = slot->closing_next;
    }
    if (slot->closing_next != UINT32_MAX) {
        w->conns[slot->closing_next].closing_prev = slot->closing_prev;
    } else {
        w->closing_tail = slot->closing_prev;
    }
    slot->closing_prev = UINT32_MAX;
    slot->closing_next = UINT32_MAX;
    slot->in_closing_list = false;
}

static void destroy_conn_slot(tr_worker_t *w, tr_conn_slot_t *slot)
{
    if (slot->state == TR_CONN_FREE) {
        return;
    }

    closing_list_remove(w, slot);
    timer_heap_remove(w, slot);
    if (slot->has_odcid) {
        odcid_remove(w, &slot->odcid);
        slot->has_odcid = false;
    }
    release_all_conn_streams(w, slot);

    if (slot->close_buf_idx >= 0) {
        release_close_buf(w, slot->close_buf_idx);
        slot->close_buf_idx = -1;
    }
    if (slot->httpconn != NULL) {
        nghttp3_conn_del(slot->httpconn);
        slot->httpconn = NULL;
    }
    if (slot->conn != NULL) {
        ngtcp2_conn_del(slot->conn);
        slot->conn = NULL;
    }
    if (slot->ssl != NULL) {
        wolfSSL_free(slot->ssl);
        slot->ssl = NULL;
    }

    slot->state = TR_CONN_FREE;
    slot->dirty = false;
    slot->cur_rx_stream = NULL;
    slot->gen++;
    if (slot->gen == 0u) {
        slot->gen = 1u;
    }
    slot->next_free = w->conn_free_head;
    w->conn_free_head = slot->slot_idx;
    if (w->active_conn_count > 0u) {
        w->active_conn_count--;
    }
}

static void evict_one_closing_slot(tr_worker_t *w)
{
    if (w->closing_head != UINT32_MAX) {
        destroy_conn_slot(w, &w->conns[w->closing_head]);
    }
}

static tr_conn_slot_t *acquire_conn_slot(tr_worker_t *w)
{
    uint32_t idx;
    if (w->conn_free_head != UINT32_MAX) {
        idx = w->conn_free_head;
        w->conn_free_head = w->conns[idx].next_free;
    } else if (w->conn_alloc_count < w->max_conns) {
        idx = w->conn_alloc_count;
        w->conn_alloc_count++;
        tr_conn_slot_t *fresh = &w->conns[idx];
        fresh->worker = w;
        fresh->slot_idx = idx;
        fresh->gen = 1u;
    } else {
        evict_one_closing_slot(w);
        if (w->conn_free_head == UINT32_MAX) {
            return NULL;
        }
        idx = w->conn_free_head;
        w->conn_free_head = w->conns[idx].next_free;
    }

    tr_conn_slot_t *slot = &w->conns[idx];

    slot->conn = NULL;
    slot->httpconn = NULL;
    slot->ssl = NULL;
    ngtcp2_ccerr_default(&slot->last_error);
    slot->streams_head = NULL;
    slot->cur_rx_stream = NULL;
    slot->cur_rx_data_consumed = 0u;
    slot->rx_conn_consumed = 0u;
    slot->expiry_ns = UINT64_MAX;
    slot->close_pkts_recv = 0u;
    slot->close_next_pkts = 1u;
    slot->close_bytes_recv = 0u;
    slot->close_bytes_sent = 0u;
    slot->heap_idx = UINT32_MAX;
    slot->closing_prev = UINT32_MAX;
    slot->closing_next = UINT32_MAX;
    slot->close_buf_idx = -1;
    slot->close_pkt_len = 0u;
    slot->closed_bidi_streams = 0u;
    slot->pending_tx_streams = 0u;
    slot->state = TR_CONN_ACTIVE;
    slot->scid_seq = 0u;
    slot->has_odcid = false;
    slot->dirty = false;
    slot->in_closing_list = false;
    slot->cur_rx_fin = false;
    slot->in_rx_read = false;
    slot->h3_ready = false;
    w->active_conn_count++;
    return slot;
}

static void enter_draining_period(tr_worker_t *w, tr_conn_slot_t *slot, uint64_t now)
{
    if (slot->state == TR_CONN_FREE || slot->state == TR_CONN_DRAINING) {
        return;
    }
    if (slot->has_odcid) {
        odcid_remove(w, &slot->odcid);
        slot->has_odcid = false;
    }
    release_all_conn_streams(w, slot);
    if (slot->httpconn != NULL) {
        nghttp3_conn_del(slot->httpconn);
        slot->httpconn = NULL;
    }

    uint64_t dur = ngtcp2_conn_get_pto2(slot->conn) * 3u;
    if (dur > NGTCP2_SECONDS) {
        dur = NGTCP2_SECONDS;
    }
    slot->state = TR_CONN_DRAINING;
    slot->dirty = false;
    closing_list_add(w, slot);
    timer_heap_update(w, slot, now + dur);
}

static void enter_closing_period(tr_worker_t *w, tr_conn_slot_t *slot, uint64_t now)
{
    if (slot->state == TR_CONN_FREE || slot->state == TR_CONN_CLOSING ||
        slot->state == TR_CONN_DRAINING) {
        return;
    }
    if (ngtcp2_conn_in_draining_period2(slot->conn) != 0) {
        enter_draining_period(w, slot, now);
        return;
    }

    if (slot->has_odcid) {
        odcid_remove(w, &slot->odcid);
        slot->has_odcid = false;
    }
    release_all_conn_streams(w, slot);
    if (slot->httpconn != NULL) {
        nghttp3_conn_del(slot->httpconn);
        slot->httpconn = NULL;
    }

    if (slot->last_error.type == NGTCP2_CCERR_TYPE_IDLE_CLOSE) {
        destroy_conn_slot(w, slot);
        return;
    }

    int32_t cbuf_idx = acquire_close_buf(w);
    uint8_t *cbuf = (cbuf_idx >= 0) ? close_buf_ptr(w, cbuf_idx) : w->scratch_close_buf;

    ngtcp2_path_storage ps;
    ngtcp2_path_storage_zero(&ps);
    ngtcp2_pkt_info pi;
    ngtcp2_ssize n = ngtcp2_conn_write_connection_close(
        slot->conn, &ps.path, &pi, cbuf, TR_CLOSE_BUF_CAP, &slot->last_error, now);
    if (n <= 0) {
        if (cbuf_idx >= 0) {
            release_close_buf(w, cbuf_idx);
        }
        destroy_conn_slot(w, slot);
        return;
    }

    queue_tx_packet(w, ps.path.remote.addr, ps.path.remote.addrlen, cbuf, (size_t)n);

    if (cbuf_idx < 0) {
        destroy_conn_slot(w, slot);
        return;
    }

    slot->close_buf_idx = cbuf_idx;
    slot->close_pkt_len = (uint16_t)n;
    slot->close_bytes_sent = (uint64_t)n;
    slot->close_bytes_recv = 0u;
    slot->close_pkts_recv = 0u;
    slot->close_next_pkts = 1u;

    uint64_t dur = ngtcp2_conn_get_pto2(slot->conn) * 3u;
    if (dur > NGTCP2_SECONDS) {
        dur = NGTCP2_SECONDS;
    }
    slot->state = TR_CONN_CLOSING;
    slot->dirty = false;
    closing_list_add(w, slot);
    timer_heap_update(w, slot, now + dur);
}

static void handle_closing_rx(tr_worker_t *w, tr_conn_slot_t *slot,
                              const struct sockaddr *remote_addr,
                              socklen_t remote_addrlen, size_t pktlen)
{
    if (slot->close_buf_idx < 0 || slot->close_pkt_len == 0u) {
        return;
    }
    slot->close_bytes_recv += pktlen;
    slot->close_pkts_recv++;
    if (slot->close_pkts_recv < slot->close_next_pkts ||
        slot->close_bytes_recv * 3u < slot->close_bytes_sent + TR_CLOSE_BUF_CAP) {
        return;
    }
    const uint8_t *cbuf = close_buf_ptr(w, slot->close_buf_idx);
    queue_tx_packet(w, remote_addr, remote_addrlen, cbuf, (size_t)slot->close_pkt_len);
    slot->close_bytes_sent += (uint64_t)slot->close_pkt_len;
    slot->close_next_pkts *= 2u;
}

static void encode_scid(tr_worker_t *w, tr_conn_slot_t *slot,
                        uint8_t *out, size_t len)
{
    if (len == 0u) {
        return;
    }
    if (w->worker_count > 1u && w->worker_count <= 256u) {
        uint32_t n = w->worker_count;
        uint32_t max_q = 256u / n;
        uint32_t q = (uint32_t)(worker_rand64(w) % (uint64_t)max_q);
        out[0] = (uint8_t)((q * n) + w->worker_id);
    } else {
        out[0] = (uint8_t)(worker_rand64(w) & 0xffu);
    }

    if (len >= 7u) {
        uint32_t obf = (slot->slot_idx & 0xffffu) ^ (uint32_t)w->scid_xor;
        out[1] = (uint8_t)(obf & 0xffu);
        out[2] = (uint8_t)((obf >> 8) & 0xffu);
        uint32_t g = slot->gen;
        out[3] = (uint8_t)(g & 0xffu);
        out[4] = (uint8_t)((g >> 8) & 0xffu);
        out[5] = (uint8_t)((g >> 16) & 0xffu);
        out[6] = (uint8_t)((g >> 24) & 0xffu);
        uint8_t seq = slot->scid_seq++;
        for (size_t i = 7u; i < len; i++) {
            out[i] = (i == 7u) ? seq : (uint8_t)(worker_rand64(w) & 0xffu);
        }
    } else {
        for (size_t i = 1u; i < len; i++) {
            out[i] = (uint8_t)(worker_rand64(w) & 0xffu);
        }
    }
}

static inline uint32_t fastmod_u8(uint8_t x, uint32_t d, uint32_t fastmod_c)
{
    uint32_t q = (uint32_t)(((uint64_t)x * (uint64_t)fastmod_c) >> 32u);
    return (uint32_t)x - (q * d);
}

static tr_conn_slot_t *lookup_slot_by_scid(tr_worker_t *w, const uint8_t *dcid, size_t dcidlen)
{
    if (dcidlen != TR_SERVER_SCIDLEN) {
        return NULL;
    }
    if (w->worker_count > 1u && w->worker_count <= 256u &&
        fastmod_u8(dcid[0], w->worker_count, w->worker_fastmod_c) != w->worker_id) {
        return NULL;
    }
    uint32_t obf = (uint32_t)dcid[1] | ((uint32_t)dcid[2] << 8);
    uint32_t slot_idx = obf ^ (uint32_t)w->scid_xor;
    if (slot_idx >= w->conn_alloc_count) {
        return NULL;
    }
    tr_conn_slot_t *slot = &w->conns[slot_idx];
    if (slot->state == TR_CONN_FREE) {
        return NULL;
    }
    uint32_t gen = (uint32_t)dcid[3] | ((uint32_t)dcid[4] << 8) |
                   ((uint32_t)dcid[5] << 16) | ((uint32_t)dcid[6] << 24);
    if (gen != slot->gen) {
        return NULL;
    }
    return slot;
}

/* ------------------------------------------------------------------------- */
/* HTTP/3 Request Processing & Response Submission                           */
/* ------------------------------------------------------------------------- */

static nghttp3_nv make_nv(const char *name, size_t namelen,
                          const char *val, size_t vallen, uint8_t flags)
{
    nghttp3_nv nv;
    nv.name = (const uint8_t *)name;
    nv.value = (const uint8_t *)val;
    nv.namelen = namelen;
    nv.valuelen = vallen;
    nv.flags = flags;
    return nv;
}

static size_t format_size_dec(char *dst, size_t v)
{
    static const char k_dec2[200] =
        "0001020304050607080910111213141516171819"
        "2021222324252627282930313233343536373839"
        "4041424344454647484950515253545556575859"
        "6061626364656667686970717273747576777879"
        "8081828384858687888990919293949596979899";

    if (v < 100u) {
        if (v < 10u) {
            dst[0] = (char)('0' + (int)v);
            dst[1] = '\0';
            return 1u;
        }
        size_t o = v * 2u;
        dst[0] = k_dec2[o];
        dst[1] = k_dec2[o + 1u];
        dst[2] = '\0';
        return 2u;
    }
    if (v < 10000u) {
        size_t hi = v / 100u;
        size_t lo = (v - hi * 100u) * 2u;
        if (hi < 10u) {
            dst[0] = (char)('0' + (int)hi);
            dst[1] = k_dec2[lo];
            dst[2] = k_dec2[lo + 1u];
            dst[3] = '\0';
            return 3u;
        }
        size_t ho = hi * 2u;
        dst[0] = k_dec2[ho];
        dst[1] = k_dec2[ho + 1u];
        dst[2] = k_dec2[lo];
        dst[3] = k_dec2[lo + 1u];
        dst[4] = '\0';
        return 4u;
    }
    char tmp[24];
    size_t n = 0u;
    size_t cur = v;
    do {
        tmp[n++] = (char)('0' + (int)(cur % 10u));
        cur /= 10u;
    } while (cur > 0u);
    for (size_t i = 0u; i < n; i++) {
        dst[i] = tmp[n - 1u - i];
    }
    dst[n] = '\0';
    return n;
}

static nghttp3_ssize h3_read_data_cb(nghttp3_conn *conn, int64_t stream_id,
                                     nghttp3_vec *vec, size_t veccnt,
                                     uint32_t *pflags, void *conn_user_data,
                                     void *stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)conn_user_data;
    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;
    if (st == NULL || veccnt == 0u) {
        return NGHTTP3_ERR_CALLBACK_FAILURE;
    }
    *pflags |= NGHTTP3_DATA_FLAG_EOF;
    if (st->resp_len == 0u) {
        return 0;
    }
    vec[0].base = st->resp_buf;
    vec[0].len = st->resp_len;
    return 1;
}

static int submit_stream_response(tr_conn_slot_t *slot, tr_stream_ctx_t *st)
{
    if (slot->httpconn == NULL || st == NULL || st->resp_submitted) {
        return 0;
    }

    const char *status_p = st->status_str;
    size_t slen = 3u;
    switch (st->resp_status) {
        case 200u:
            status_p = "200";
            break;
        case 400u:
            status_p = "400";
            break;
        case 404u:
            status_p = "404";
            break;
        case 405u:
            status_p = "405";
            break;
        case 413u:
            status_p = "413";
            break;
        case 500u:
            status_p = "500";
            break;
        case 503u:
            status_p = "503";
            break;
        default:
            slen = format_size_dec(st->status_str, (size_t)st->resp_status);
            break;
    }
    size_t cllen = format_size_dec(st->cl_str, st->resp_len);

    nghttp3_nv nva[3];
    nva[0] = make_nv(":status", 7u, status_p, slen,
                     NGHTTP3_NV_FLAG_NO_COPY_NAME | NGHTTP3_NV_FLAG_NO_COPY_VALUE);
    nva[1] = make_nv("content-type", 12u, "application/json", 16u,
                     NGHTTP3_NV_FLAG_NO_COPY_NAME | NGHTTP3_NV_FLAG_NO_COPY_VALUE);
    nva[2] = make_nv("content-length", 14u, st->cl_str, cllen,
                     NGHTTP3_NV_FLAG_NO_COPY_NAME | NGHTTP3_NV_FLAG_NO_COPY_VALUE);

    nghttp3_data_reader dr;
    dr.read_data = h3_read_data_cb;

    int rv = nghttp3_conn_submit_response(slot->httpconn, st->stream_id, nva, 3u, &dr);
    if (rv != 0) {
        return -1;
    }
    st->resp_submitted = true;
    slot->pending_tx_streams++;
    return 0;
}

static void prepare_static_json(tr_stream_ctx_t *st, uint16_t status,
                                const char *json, size_t len)
{
    st->resp_status = status;
    st->resp_buf = st->small_resp_buf;
    if (len > sizeof(st->small_resp_buf)) {
        len = sizeof(st->small_resp_buf);
    }
    (void)memcpy(st->resp_buf, json, len);
    st->resp_len = len;
}

static int ensure_resp_buf_capacity(tr_worker_t *w, tr_stream_ctx_t *st, size_t needed)
{
    if (needed <= sizeof(st->small_resp_buf)) {
        st->resp_buf = st->small_resp_buf;
        return 0;
    }
    if (needed > TR_LARGE_SLAB_CAP) {
        return -1;
    }
    if (st->resp_large_slab_idx < 0) {
        int32_t idx = acquire_large_slab(w);
        if (idx < 0) {
            return -1;
        }
        st->resp_large_slab_idx = idx;
    }
    st->resp_buf = large_slab_ptr(w, st->resp_large_slab_idx);
    return 0;
}

static void release_req_large_slab(tr_worker_t *w, tr_stream_ctx_t *st)
{
    st->req_zero_copy = false;
    st->req_zc_ptr = NULL;
    if (st->req_large_slab_idx >= 0) {
        release_large_slab(w, st->req_large_slab_idx);
        st->req_large_slab_idx = -1;
        st->req_buf = st->small_req_buf;
        st->req_cap = TR_SMALL_REQ_CAP;
    }
}

static int materialize_req_zero_copy(tr_worker_t *w, tr_stream_ctx_t *st, size_t min_cap)
{
    if (!st->req_zero_copy) {
        return 0;
    }
    size_t need = (min_cap > st->req_len) ? min_cap : st->req_len;
    if (need > st->req_cap) {
        int32_t slab_idx = acquire_large_slab(w);
        if (slab_idx < 0) {
            st->req_zero_copy = false;
            st->req_zc_ptr = NULL;
            st->req_len = 0u;
            return -1;
        }
        st->req_buf = large_slab_ptr(w, slab_idx);
        st->req_cap = (size_t)INFER_BODY_MAX_BYTES;
        st->req_large_slab_idx = slab_idx;
    }
    if (st->req_len > 0u && st->req_zc_ptr != NULL) {
        (void)memcpy(st->req_buf, st->req_zc_ptr, st->req_len);
    }
    st->req_zero_copy = false;
    st->req_zc_ptr = NULL;
    return 0;
}

static inline uint64_t worker_refresh_now(tr_worker_t *w)
{
    uint64_t ts = monotonic_ns();
    if (ts > w->cur_now_ns) {
        w->cur_now_ns = ts;
    }
    return w->cur_now_ns;
}

static void flush_all_dirty(tr_worker_t *w, uint64_t now);
static void submit_current_async_sink_batch(tr_worker_t *w, bool allow_tx_flush);

static inline void maybe_submit_async_sink_batch(tr_worker_t *w, bool force)
{
    if (!w->async_sinks || w->sink_batches == NULL) {
        return;
    }
    tr_sink_batch_t *b = &w->sink_batches[w->cur_sink_batch];
    if (b->resp_count == 0u) {
        return;
    }
    uint32_t in_flight_cnt = (uint32_t)__builtin_popcount(w->in_flight_batch_mask);
    /*
     * Pure ping-pong double-buffering (1 in-flight batch per worker):
     * - Zero added latency at idle/low concurrency (in_flight_cnt == 0 submits immediately).
     * - Under load, coalesces all arrivals during an in-flight write() in L1 cache,
     *   halving closed-loop queue depth (1-2 write cycles instead of 3+) and eliminating
     *   cross-sink queue amplification and poll() stalls.
     */
    if (force || in_flight_cnt == 0u || b->resp_count >= 256u) {
        submit_current_async_sink_batch(w, false);
    }
}

static void submit_pending_resp_array(tr_worker_t *w,
                                      const tr_pending_resp_t *resps,
                                      uint32_t count,
                                      bool sink_ok,
                                      bool mark_dirty)
{
    for (uint32_t i = 0u; i < count; i++) {
        const tr_pending_resp_t *pr = &resps[i];
        if (pr->slot_idx >= w->conn_alloc_count) {
            continue;
        }
        tr_conn_slot_t *slot = &w->conns[pr->slot_idx];
        if (slot->state != TR_CONN_ACTIVE || slot->gen != pr->gen || slot->httpconn == NULL) {
            continue;
        }
        tr_stream_ctx_t *st = (pr->stream_idx < w->stream_alloc_count)
                                  ? &w->streams[pr->stream_idx]
                                  : NULL;
        if (st == NULL || !st->in_use || st->owner != slot ||
            st->stream_gen != pr->stream_gen || st->resp_submitted) {
            continue;
        }
        if (!sink_ok) {
            static const char msg_500[] = "{\"request_id\":null,\"error\":\"sink error\"}";
            if (st->resp_large_slab_idx >= 0) {
                release_large_slab(w, st->resp_large_slab_idx);
                st->resp_large_slab_idx = -1;
            }
            prepare_static_json(st, 500u, msg_500, sizeof(msg_500) - 1u);
        }
        if (submit_stream_response(slot, st) != 0) {
            ngtcp2_ccerr_set_application_error(&slot->last_error,
                                               NGHTTP3_H3_INTERNAL_ERROR, NULL, 0);
            mark_conn_dirty(w, slot);
        } else if (mark_dirty) {
            mark_conn_dirty(w, slot);
        }
    }
}

static bool reap_completed_sink_batches(tr_worker_t *w, uint64_t now, bool flush_tx)
{
    if (!w->async_sinks ||
        __atomic_load_n(&w->done_batch_mask, __ATOMIC_ACQUIRE) == 0u) {
        return false;
    }
    uint32_t done = __atomic_exchange_n(&w->done_batch_mask, 0u, __ATOMIC_ACQ_REL);
    if (done == 0u) {
        return false;
    }

    while (done != 0u) {
        uint32_t bi = (uint32_t)__builtin_ctz(done);
        done &= done - 1u;
        if (bi >= w->sink_batch_count) {
            continue;
        }
        tr_sink_batch_t *b = &w->sink_batches[bi];
        bool sink_ok = (__atomic_load_n(&b->err_flag, __ATOMIC_ACQUIRE) == 0);
        if (!sink_ok) {
            (void)fprintf(stderr, "transport: async sink flush failed\n");
        }
        submit_pending_resp_array(w, b->resps, b->resp_count, sink_ok, true);
        b->resp_count = 0u;
        b->dirty_mask = 0u;
        for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
            b->lens[k] = 0u;
        }
        b->in_flight = false;
        w->in_flight_batch_mask &= ~(1u << bi);
    }

    /* Immediately feed any coalesced staging batch now that an in-flight slot freed up. */
    maybe_submit_async_sink_batch(w, false);

    if (flush_tx && w->dirty_count > 0u) {
        TRACE_BEGIN(t_tx_reap);
        TRACE_SAVE_U32(tx_dirty_reap, w->dirty_count);
        flush_all_dirty(w, now);
        TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx_reap, tx_dirty_reap);
    }
    return true;
}

static void drain_sink_wake_efd(int efd)
{
    if (efd < 0) {
        return;
    }
    uint64_t val = 0u;
    while (read(efd, &val, sizeof(val)) > 0) {
    }
}

static void wait_for_any_sink_batch_done(tr_worker_t *w, bool allow_tx_flush)
{
    while (w->in_flight_batch_mask != 0u) {
        uint64_t now = worker_refresh_now(w);
        if (reap_completed_sink_batches(w, now, allow_tx_flush)) {
            return;
        }
        if (w->sink_wake_efd >= 0) {
            __atomic_store_n(&w->in_epoll, 1u, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&w->done_batch_mask, __ATOMIC_SEQ_CST) != 0u) {
                __atomic_store_n(&w->in_epoll, 0u, __ATOMIC_RELAXED);
                if (reap_completed_sink_batches(w, worker_refresh_now(w), allow_tx_flush)) {
                    return;
                }
                continue;
            }
            struct pollfd pfd;
            pfd.fd = w->sink_wake_efd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            (void)poll(&pfd, 1, 5);
            __atomic_store_n(&w->in_epoll, 0u, __ATOMIC_RELAXED);
            drain_sink_wake_efd(w->sink_wake_efd);
        } else {
            (void)sched_yield();
        }
    }
}

static void acquire_free_sink_batch(tr_worker_t *w, bool allow_tx_flush)
{
    uint32_t all_mask = (w->sink_batch_count >= 32u) ? UINT32_MAX : ((1u << w->sink_batch_count) - 1u);
    while ((w->in_flight_batch_mask & all_mask) == all_mask) {
        if (!reap_completed_sink_batches(w, worker_refresh_now(w), allow_tx_flush)) {
            wait_for_any_sink_batch_done(w, allow_tx_flush);
        }
    }
    uint32_t free_mask = all_mask & ~w->in_flight_batch_mask;
    w->cur_sink_batch = (uint32_t)__builtin_ctz(free_mask);
}

static void submit_current_async_sink_batch(tr_worker_t *w, bool allow_tx_flush)
{
    if (!w->async_sinks || w->sink_batches == NULL) {
        return;
    }
    uint32_t bi = w->cur_sink_batch;
    tr_sink_batch_t *b = &w->sink_batches[bi];
    if (b->resp_count == 0u) {
        return;
    }
    uint8_t mask = b->dirty_mask;
    if (mask == 0u) {
        submit_pending_resp_array(w, b->resps, b->resp_count, true, true);
        b->resp_count = 0u;
        return;
    }

    TRACE_BEGIN(t_sflush);
    uint32_t n_dirty = (uint32_t)__builtin_popcount((unsigned int)mask);
    __atomic_store_n(&b->remaining_sinks, n_dirty, __ATOMIC_RELAXED);
    __atomic_store_n(&b->err_flag, 0, __ATOMIC_RELAXED);
    b->in_flight = true;
    w->in_flight_batch_mask |= (1u << bi);

    uint32_t bit = 1u << bi;
    for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
        if ((mask & (uint8_t)(1u << k)) == 0u) {
            continue;
        }
        sink_async_req_t *r = &b->reqs[k];
        r->next = NULL;
        r->buf = b->bufs[k];
        r->len = b->lens[k];
        r->remaining_sinks = &b->remaining_sinks;
        r->err_flag = &b->err_flag;
        r->done_mask = &w->done_batch_mask;
        r->batch_bit = bit;
        r->worker_in_epoll = &w->in_epoll;
        r->worker_wake_efd = w->sink_wake_efd;
        sink_async_submit(k, r);
    }
    TRACE_END(TRACE_STAGE_SINK_FLUSH, t_sflush, b->resp_count);

    acquire_free_sink_batch(w, allow_tx_flush);
}

static void flush_pending_responses(tr_worker_t *w)
{
    if (w->async_sinks) {
        submit_current_async_sink_batch(w, false);
        return;
    }
    if (w->pending_resp_count == 0u) {
        return;
    }

    TRACE_BEGIN(t_sflush);
    bool sink_ok = (sink_flush_all(&w->sinks) == 0);
    TRACE_END(TRACE_STAGE_SINK_FLUSH, t_sflush, w->pending_resp_count);
    if (!sink_ok) {
        (void)fprintf(stderr, "transport: sink_flush_all failed\n");
    }

    submit_pending_resp_array(w, w->pending_resps, w->pending_resp_count, sink_ok, true);
    w->pending_resp_count = 0u;
}

static int queue_pending_response(tr_worker_t *w, tr_conn_slot_t *slot, tr_stream_ctx_t *st)
{
    if (w->async_sinks) {
        tr_sink_batch_t *b = &w->sink_batches[w->cur_sink_batch];
        tr_pending_resp_t *pr = &b->resps[b->resp_count];
        pr->slot_idx = slot->slot_idx;
        pr->gen = slot->gen;
        pr->stream_idx = st->stream_idx;
        pr->stream_gen = st->stream_gen;
        b->resp_count++;
        if (b->resp_count >= TR_PENDING_RESP_CAP) {
            submit_current_async_sink_batch(w, false);
        }
        return 0;
    }
    if (w->pending_resp_count >= TR_PENDING_RESP_CAP) {
        flush_pending_responses(w);
    }
    tr_pending_resp_t *pr = &w->pending_resps[w->pending_resp_count];
    pr->slot_idx = slot->slot_idx;
    pr->gen = slot->gen;
    pr->stream_idx = st->stream_idx;
    pr->stream_gen = st->stream_gen;
    w->pending_resp_count++;
    return 0;
}

static int send_early_413(tr_worker_t *w, tr_conn_slot_t *slot, tr_stream_ctx_t *st)
{
    static const char msg_413[] = "{\"request_id\":null,\"error\":\"payload too large\"}";
    st->body_too_large = true;
    release_req_large_slab(w, st);
    prepare_static_json(st, 413u, msg_413, sizeof(msg_413) - 1u);
    if (submit_stream_response(slot, st) != 0) {
        return -1;
    }
    (void)ngtcp2_conn_shutdown_stream_read(slot->conn, 0u, st->stream_id, NGHTTP3_H3_NO_ERROR);
    return 0;
}

static int finish_infer_ok_response(tr_worker_t *w,
                                    tr_conn_slot_t *slot,
                                    tr_stream_ctx_t *st,
                                    const parsed_request_t *parsed,
                                    double score,
                                    bool mark_dirty)
{
    size_t need = parsed->request_id_raw.len + parsed->model_family_raw.len +
                  parsed->model_version_raw.len + 256u;
    if (ensure_resp_buf_capacity(w, st, need) != 0) {
        static const char msg_503[] = "{\"request_id\":null,\"error\":\"server busy\"}";
        prepare_static_json(st, 503u, msg_503, sizeof(msg_503) - 1u);
        int rc = submit_stream_response(slot, st);
        if (mark_dirty) {
            mark_conn_dirty(w, slot);
        }
        return rc;
    }
    size_t rcap = (st->resp_large_slab_idx >= 0) ? TR_LARGE_SLAB_CAP : sizeof(st->small_resp_buf);
    TRACE_BEGIN(t_fmt);
    st->resp_len = format_infer_ok_json((char *)st->resp_buf, rcap, parsed, score);
    TRACE_END(TRACE_STAGE_RESP_FORMAT, t_fmt, (uint32_t)st->resp_len);
    st->resp_status = 200u;

    if (parsed->match_count > 0u) {
        TRACE_BEGIN(t_sink);
        int sink_rc;
        if (w->async_sinks) {
            tr_sink_batch_t *b = &w->sink_batches[w->cur_sink_batch];
            if (b->resp_count >= TR_PENDING_RESP_CAP) {
                submit_current_async_sink_batch(w, false);
                b = &w->sink_batches[w->cur_sink_batch];
            }
            sink_rc = sink_stage_matches_bufs(b->bufs, w->sink_batch_cap, b->lens,
                                              &b->dirty_mask, parsed->request_id_raw,
                                              parsed->body_base, parsed->matches,
                                              parsed->match_count);
            if (sink_rc == 1) {
                submit_current_async_sink_batch(w, false);
                b = &w->sink_batches[w->cur_sink_batch];
                sink_rc = sink_stage_matches_bufs(b->bufs, w->sink_batch_cap, b->lens,
                                                  &b->dirty_mask, parsed->request_id_raw,
                                                  parsed->body_base, parsed->matches,
                                                  parsed->match_count);
            }
        } else {
            sink_rc = sink_stage_matches(&w->sinks, parsed->request_id_raw, parsed->body_base,
                                         parsed->matches, parsed->match_count);
        }
        TRACE_END(TRACE_STAGE_SINK_STAGE, t_sink, (uint32_t)parsed->match_count);
        if (sink_rc != 0) {
            static const char msg_500[] = "{\"request_id\":null,\"error\":\"sink error\"}";
            prepare_static_json(st, 500u, msg_500, sizeof(msg_500) - 1u);
            int rc = submit_stream_response(slot, st);
            if (mark_dirty) {
                mark_conn_dirty(w, slot);
            }
            return rc;
        }
        return queue_pending_response(w, slot, st);
    }

    int rc = submit_stream_response(slot, st);
    if (mark_dirty) {
        mark_conn_dirty(w, slot);
    }
    return rc;
}

static bool try_submit_async_store_job(tr_worker_t *w,
                                       tr_conn_slot_t *slot,
                                       tr_stream_ctx_t *st,
                                       const parsed_request_t *parsed,
                                       uint64_t record_offset)
{
    if (w->store_jobs == NULL || w->store_job_free_head < 0) {
        return false;
    }

    size_t total_text = parsed->request_id_raw.len + parsed->model_family_raw.len +
                        parsed->model_version_raw.len;
    for (size_t i = 0u; i < parsed->match_count; i++) {
        total_text += (size_t)parsed->matches[i].val_len;
    }
    if (total_text > (size_t)TR_ASYNC_STORE_TEXT_CAP) {
        return false;
    }

    int32_t job_idx = w->store_job_free_head;
    tr_store_job_t *job = &w->store_jobs[(uint32_t)job_idx];
    job->slot_idx = slot->slot_idx;
    job->conn_gen = slot->gen;
    job->stream_idx = st->stream_idx;
    job->stream_gen = st->stream_gen;
    job->stub_output = parsed->stub_output;
    job->match_count = (uint32_t)parsed->match_count;

    uint32_t pos = 0u;
    job->rid_off = pos;
    job->rid_len = (uint32_t)parsed->request_id_raw.len;
    if (job->rid_len > 0u) {
        (void)memcpy(job->text + pos, parsed->request_id_raw.data, (size_t)job->rid_len);
        pos += job->rid_len;
    }
    job->fam_off = pos;
    job->fam_len = (uint32_t)parsed->model_family_raw.len;
    if (job->fam_len > 0u) {
        (void)memcpy(job->text + pos, parsed->model_family_raw.data, (size_t)job->fam_len);
        pos += job->fam_len;
    }
    job->ver_off = pos;
    job->ver_len = (uint32_t)parsed->model_version_raw.len;
    if (job->ver_len > 0u) {
        (void)memcpy(job->text + pos, parsed->model_version_raw.data, (size_t)job->ver_len);
        pos += job->ver_len;
    }
    for (size_t i = 0u; i < parsed->match_count; i++) {
        sink_match_t m = parsed->matches[i];
        if (m.val_len > 0u) {
            (void)memcpy(job->text + pos, parsed->body_base + m.val_off, (size_t)m.val_len);
        }
        m.val_off = pos;
        job->matches[i] = m;
        pos += (uint32_t)m.val_len;
    }

    if (store_io_submit(w->store, w->worker_id, (uint32_t)job_idx,
                        parsed->entity_key, record_offset) != 0) {
        return false;
    }

    w->store_job_free_head = w->store_job_next[(uint32_t)job_idx];
    w->pending_store_jobs++;
    return true;
}

static bool reap_completed_store_jobs(tr_worker_t *w, uint64_t now, bool flush_tx)
{
    if (w->store_jobs == NULL || w->pending_store_jobs == 0u) {
        return false;
    }
    store_io_comp_t comps[64];
    bool reaped_any = false;
    for (;;) {
        uint32_t n = store_io_drain(w->store, w->worker_id, comps, 64u);
        if (n == 0u) {
            break;
        }
        reaped_any = true;
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t jidx = comps[i].job_idx;
            if (jidx >= TR_ASYNC_STORE_CAP) {
                continue;
            }
            tr_store_job_t *job = &w->store_jobs[jidx];
            if (job->slot_idx < w->conn_alloc_count) {
                tr_conn_slot_t *slot = &w->conns[job->slot_idx];
                tr_stream_ctx_t *st = (job->stream_idx < w->stream_alloc_count)
                                          ? &w->streams[job->stream_idx]
                                          : NULL;
                if (slot->state == TR_CONN_ACTIVE && slot->gen == job->conn_gen &&
                    slot->httpconn != NULL && st != NULL && st->in_use &&
                    st->owner == slot && st->stream_gen == job->stream_gen &&
                    !st->resp_submitted) {
                    if (comps[i].rc != 0) {
                        static const char msg_500[] = "{\"request_id\":null,\"error\":\"internal error\"}";
                        prepare_static_json(st, 500u, msg_500, sizeof(msg_500) - 1u);
                        if (submit_stream_response(slot, st) != 0) {
                            ngtcp2_ccerr_set_application_error(&slot->last_error,
                                                               NGHTTP3_H3_INTERNAL_ERROR, NULL, 0);
                        }
                        mark_conn_dirty(w, slot);
                    } else {
                        parsed_request_t rebuilt;
                        rebuilt.body_base = job->text;
                        rebuilt.request_id_raw.data = job->text + job->rid_off;
                        rebuilt.request_id_raw.len = (size_t)job->rid_len;
                        rebuilt.model_family_raw.data = job->text + job->fam_off;
                        rebuilt.model_family_raw.len = (size_t)job->fam_len;
                        rebuilt.model_version_raw.data = job->text + job->ver_off;
                        rebuilt.model_version_raw.len = (size_t)job->ver_len;
                        rebuilt.entity_key = 0u;
                        rebuilt.stub_output = job->stub_output;
                        rebuilt.ok_prefix_len = 0u;
                        rebuilt.has_request_id = true;
                        rebuilt.match_count = (size_t)job->match_count;
                        if (job->match_count > 0u) {
                            (void)memcpy(rebuilt.matches, job->matches,
                                         (size_t)job->match_count * sizeof(sink_match_t));
                        }
                        if (finish_infer_ok_response(w, slot, st, &rebuilt,
                                                     comps[i].score, true) != 0) {
                            ngtcp2_ccerr_set_application_error(&slot->last_error,
                                                               NGHTTP3_H3_INTERNAL_ERROR, NULL, 0);
                            mark_conn_dirty(w, slot);
                        }
                    }
                }
            }
            w->store_job_next[jidx] = w->store_job_free_head;
            w->store_job_free_head = (int32_t)jidx;
            if (w->pending_store_jobs > 0u) {
                w->pending_store_jobs--;
            }
        }
        if (n < 64u) {
            break;
        }
    }

    if (!reaped_any) {
        return false;
    }

    if (w->async_sinks) {
        maybe_submit_async_sink_batch(w, false);
    } else if (w->pending_resp_count > 0u) {
        flush_pending_responses(w);
    }

    if (flush_tx && w->dirty_count > 0u) {
        TRACE_BEGIN(t_tx_store);
        TRACE_SAVE_U32(tx_dirty_store, w->dirty_count);
        flush_all_dirty(w, now);
        TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx_store, tx_dirty_store);
    }
    return true;
}

static int handle_infer_request(tr_worker_t *w, tr_conn_slot_t *slot, tr_stream_ctx_t *st)
{
    TRACE_BEGIN(t_req);
    parsed_request_t *parsed = &w->scratch_parsed;

    bool custom_ct = st->has_content_type && !st->content_type_exact_json;
    const char *ct = custom_ct ? st->content_type : NULL;
    size_t ct_len = custom_ct ? st->content_type_len : 0u;

    const char *req_data = st->req_zero_copy
                               ? (const char *)st->req_zc_ptr
                               : (const char *)st->req_buf;
    TRACE_BEGIN(t_parse);
    infer_err_t err = parse_infer_request(req_data, st->req_len,
                                          ct, ct_len, w->manifest, w->store, parsed);
    TRACE_END(TRACE_STAGE_JSON_PARSE, t_parse, (uint32_t)st->req_len);
    if (err == INFER_OK) {
        double score = 0.0;
        uint64_t rec_off = 0u;
        store_probe_res_t pr = store_probe_or_locate(w->store, parsed->entity_key,
                                                     &score, &rec_off);
        if (pr == STORE_PROBE_ERR) {
            static const char msg_500[] = "{\"request_id\":null,\"error\":\"internal error\"}";
            release_req_large_slab(w, st);
            prepare_static_json(st, 500u, msg_500, sizeof(msg_500) - 1u);
            TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, 500u);
            return submit_stream_response(slot, st);
        }
        if (pr == STORE_PROBE_NOT_FOUND) {
            err = INFER_ERR_ENTITY;
        } else {
            if (pr == STORE_PROBE_MISS) {
                if (try_submit_async_store_job(w, slot, st, parsed, rec_off)) {
                    TRACE_MODEL_KEY(parsed->model_family_raw.data, parsed->model_family_raw.len,
                                    parsed->model_version_raw.data, parsed->model_version_raw.len,
                                    t_req);
                    TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, 200u);
                    release_req_large_slab(w, st);
                    return 0;
                }
                if (store_read_and_eval_at(w->store, parsed->entity_key, rec_off, &score) != 0) {
                    static const char msg_500[] = "{\"request_id\":null,\"error\":\"internal error\"}";
                    release_req_large_slab(w, st);
                    prepare_static_json(st, 500u, msg_500, sizeof(msg_500) - 1u);
                    TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, 500u);
                    return submit_stream_response(slot, st);
                }
            }
            TRACE_MODEL_KEY(parsed->model_family_raw.data, parsed->model_family_raw.len,
                            parsed->model_version_raw.data, parsed->model_version_raw.len,
                            t_req);
            int rc = finish_infer_ok_response(w, slot, st, parsed, score, false);
            TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, st->resp_status);
            release_req_large_slab(w, st);
            return rc;
        }
    }

    size_t err_need = (parsed->has_request_id ? parsed->request_id_raw.len : 0u) + 192u;
    if (ensure_resp_buf_capacity(w, st, err_need) != 0) {
        static const char msg_400[] = "{\"request_id\":null,\"error\":\"bad request\"}";
        release_req_large_slab(w, st);
        prepare_static_json(st, infer_err_status(err), msg_400, sizeof(msg_400) - 1u);
        TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, infer_err_status(err));
        return submit_stream_response(slot, st);
    }
    size_t ecap = (st->resp_large_slab_idx >= 0) ? TR_LARGE_SLAB_CAP : sizeof(st->small_resp_buf);
    st->resp_len = format_infer_err_json((char *)st->resp_buf, ecap,
                                         parsed->has_request_id, parsed->request_id_raw, err);
    st->resp_status = infer_err_status(err);
    TRACE_END(TRACE_STAGE_REQ_TOTAL, t_req, st->resp_status);
    release_req_large_slab(w, st);
    return submit_stream_response(slot, st);
}

/* ------------------------------------------------------------------------- */
/* nghttp3 Callbacks                                                         */
/* ------------------------------------------------------------------------- */

static int h3_acked_stream_data_cb(nghttp3_conn *conn, int64_t stream_id,
                                   uint64_t datalen, void *conn_user_data,
                                   void *stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)datalen;
    (void)conn_user_data;
    (void)stream_user_data;
    return 0;
}

static int h3_recv_data_cb(nghttp3_conn *conn, int64_t stream_id,
                           const uint8_t *data, size_t datalen,
                           void *conn_user_data, void *stream_user_data)
{
    (void)conn;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    tr_worker_t *w = slot->worker;
    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;

    if (__builtin_expect(slot->in_rx_read, 1)) {
        slot->cur_rx_data_consumed += datalen;
    } else {
        (void)ngtcp2_conn_extend_max_stream_offset(slot->conn, stream_id, datalen);
        ngtcp2_conn_extend_max_offset(slot->conn, datalen);
    }

    if (st == NULL || st->resp_submitted || st->body_too_large) {
        return 0;
    }
    if (st->method != TR_METHOD_POST || st->path_kind != TR_PATH_INFER) {
        return 0;
    }
    if (datalen == 0u) {
        return 0;
    }
    if (datalen > (size_t)INFER_BODY_MAX_BYTES ||
        st->req_len > (size_t)INFER_BODY_MAX_BYTES - datalen) {
        if (send_early_413(w, slot, st) != 0) {
            return NGHTTP3_ERR_CALLBACK_FAILURE;
        }
        return 0;
    }

    /* Zero-copy single-frame fast path: FIN arrived in this QUIC STREAM frame,
     * so h3_end_stream_cb will parse and consume `data` synchronously before
     * nghttp3_conn_read_stream2 returns. */
    if (__builtin_expect(st->req_len == 0u && slot->cur_rx_fin &&
                         slot->cur_rx_stream == st && !st->req_zero_copy, 1)) {
        st->req_zc_ptr = data;
        st->req_len = datalen;
        st->req_zero_copy = true;
        return 0;
    }

    size_t needed = st->req_len + datalen;
    size_t reserve = needed;
    if (st->req_len == 0u && st->has_cl &&
        st->content_length > (uint64_t)TR_SMALL_REQ_CAP &&
        st->content_length <= (uint64_t)INFER_BODY_MAX_BYTES) {
        reserve = (size_t)st->content_length;
    }
    if (__builtin_expect(st->req_zero_copy, 0)) {
        if (materialize_req_zero_copy(w, st, reserve) != 0) {
            static const char msg_503[] = "{\"request_id\":null,\"error\":\"server busy\"}";
            prepare_static_json(st, 503u, msg_503, sizeof(msg_503) - 1u);
            if (submit_stream_response(slot, st) != 0) {
                return NGHTTP3_ERR_CALLBACK_FAILURE;
            }
            (void)ngtcp2_conn_shutdown_stream_read(slot->conn, 0u, stream_id, NGHTTP3_H3_NO_ERROR);
            return 0;
        }
    }
    if (reserve > st->req_cap) {
        int32_t slab_idx = acquire_large_slab(w);
        if (slab_idx < 0) {
            static const char msg_503[] = "{\"request_id\":null,\"error\":\"server busy\"}";
            prepare_static_json(st, 503u, msg_503, sizeof(msg_503) - 1u);
            if (submit_stream_response(slot, st) != 0) {
                return NGHTTP3_ERR_CALLBACK_FAILURE;
            }
            (void)ngtcp2_conn_shutdown_stream_read(slot->conn, 0u, stream_id, NGHTTP3_H3_NO_ERROR);
            return 0;
        }
        uint8_t *slab = large_slab_ptr(w, slab_idx);
        if (st->req_len > 0u) {
            (void)memcpy(slab, st->req_buf, st->req_len);
        }
        st->req_buf = slab;
        st->req_cap = (size_t)INFER_BODY_MAX_BYTES;
        st->req_large_slab_idx = slab_idx;
    }

    (void)memcpy(st->req_buf + st->req_len, data, datalen);
    st->req_len += datalen;
    return 0;
}

static int h3_deferred_consume_cb(nghttp3_conn *conn, int64_t stream_id,
                                  size_t consumed, void *conn_user_data,
                                  void *stream_user_data)
{
    (void)conn;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    (void)ngtcp2_conn_extend_max_stream_offset(slot->conn, stream_id, consumed);
    ngtcp2_conn_extend_max_offset(slot->conn, consumed);
    return 0;
}

static tr_stream_ctx_t *find_conn_stream(const tr_conn_slot_t *slot, int64_t stream_id)
{
    tr_stream_ctx_t *st = slot->streams_head;
    while (st != NULL && st->stream_id != stream_id) {
        st = st->conn_next;
    }
    return st;
}

static int h3_begin_headers_cb(nghttp3_conn *conn, int64_t stream_id,
                               void *conn_user_data, void *stream_user_data)
{
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    tr_stream_ctx_t *st = slot->cur_rx_stream;
    if (st == NULL || st->stream_id != stream_id) {
        st = find_conn_stream(slot, stream_id);
    }
    if (st != NULL) {
        (void)nghttp3_conn_set_stream_user_data(conn, stream_id, st);
    }
    return 0;
}

static int parse_decimal_u64(const uint8_t *s, size_t len, uint64_t *out)
{
    if (len == 0u) {
        return -1;
    }
    uint64_t val = 0u;
    for (size_t i = 0u; i < len; i++) {
        uint8_t c = s[i];
        if (c < '0' || c > '9') {
            return -1;
        }
        uint64_t d = (uint64_t)(c - '0');
        if (val > (UINT64_MAX - d) / 10u) {
            *out = UINT64_MAX;
            return 0;
        }
        val = val * 10u + d;
    }
    *out = val;
    return 0;
}

static int h3_recv_header_cb(nghttp3_conn *conn, int64_t stream_id,
                             int32_t token, nghttp3_rcbuf *name,
                             nghttp3_rcbuf *value, uint8_t flags,
                             void *conn_user_data, void *stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)name;
    (void)flags;
    (void)conn_user_data;
    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;
    if (st == NULL) {
        return 0;
    }

    nghttp3_vec v = nghttp3_rcbuf_get_buf(value);
    switch (token) {
        case NGHTTP3_QPACK_TOKEN__METHOD:
            if (__builtin_expect(v.len == 4u && memcmp(v.base, "POST", 4u) == 0, 1)) {
                st->method = TR_METHOD_POST;
            } else if (v.len == 3u && memcmp(v.base, "GET", 3u) == 0) {
                st->method = TR_METHOD_GET;
            } else {
                st->method = TR_METHOD_OTHER;
            }
            break;
        case NGHTTP3_QPACK_TOKEN__PATH:
            if (__builtin_expect(v.len == 9u && memcmp(v.base, "/v1/infer", 9u) == 0, 1)) {
                st->path_kind = TR_PATH_INFER;
            } else if (v.len == 8u && memcmp(v.base, "/healthz", 8u) == 0) {
                st->path_kind = TR_PATH_HEALTHZ;
            } else {
                st->path_kind = TR_PATH_OTHER;
            }
            break;
        case NGHTTP3_QPACK_TOKEN_CONTENT_TYPE:
            st->has_content_type = true;
            if (__builtin_expect(v.len == 16u && memcmp(v.base, "application/json", 16u) == 0, 1)) {
                st->content_type_exact_json = true;
                st->content_type_len = 0u;
            } else if (v.len <= sizeof(st->content_type)) {
                st->content_type_exact_json = false;
                if (v.len > 0u) {
                    (void)memcpy(st->content_type, v.base, v.len);
                }
                st->content_type_len = v.len;
            } else {
                st->content_type_exact_json = false;
                (void)memcpy(st->content_type, "invalid", 7u);
                st->content_type_len = 7u;
            }
            break;
        case NGHTTP3_QPACK_TOKEN_CONTENT_LENGTH: {
            uint64_t cl = 0u;
            if (parse_decimal_u64(v.base, v.len, &cl) == 0) {
                st->has_cl = true;
                st->content_length = cl;
                if (cl > (uint64_t)INFER_BODY_MAX_BYTES) {
                    st->body_too_large = true;
                }
            }
            break;
        }
        default:
            break;
    }
    return 0;
}

static int h3_end_headers_cb(nghttp3_conn *conn, int64_t stream_id, int fin,
                             void *conn_user_data, void *stream_user_data)
{
    (void)conn;
    (void)stream_id;
    (void)fin;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;
    if (st == NULL) {
        return 0;
    }
    if (st->method == TR_METHOD_POST && st->path_kind == TR_PATH_INFER && st->body_too_large) {
        if (send_early_413(slot->worker, slot, st) != 0) {
            return NGHTTP3_ERR_CALLBACK_FAILURE;
        }
    }
    return 0;
}

static int h3_end_stream_cb(nghttp3_conn *conn, int64_t stream_id,
                            void *conn_user_data, void *stream_user_data)
{
    (void)conn;
    (void)stream_id;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    tr_worker_t *w = slot->worker;
    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;
    if (st == NULL || st->resp_submitted) {
        return 0;
    }

    if (st->path_kind == TR_PATH_HEALTHZ) {
        if (st->method == TR_METHOD_GET) {
            static const char ok_body[] = "{\"status\":\"ok\"}";
            prepare_static_json(st, 200u, ok_body, sizeof(ok_body) - 1u);
        } else {
            static const char method_body[] = "{\"error\":\"method not allowed\"}";
            prepare_static_json(st, 405u, method_body, sizeof(method_body) - 1u);
        }
        return (submit_stream_response(slot, st) == 0) ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE;
    }

    if (st->path_kind == TR_PATH_OTHER) {
        static const char nf_body[] = "{\"error\":\"not found\"}";
        prepare_static_json(st, 404u, nf_body, sizeof(nf_body) - 1u);
        return (submit_stream_response(slot, st) == 0) ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE;
    }

    if (st->method != TR_METHOD_POST) {
        static const char method_body[] = "{\"error\":\"method not allowed\"}";
        prepare_static_json(st, 405u, method_body, sizeof(method_body) - 1u);
        return (submit_stream_response(slot, st) == 0) ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE;
    }

    return (handle_infer_request(w, slot, st) == 0) ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE;
}

static int h3_stop_sending_cb(nghttp3_conn *conn, int64_t stream_id,
                              uint64_t app_error_code, void *conn_user_data,
                              void *stream_user_data)
{
    (void)conn;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    if (ngtcp2_conn_shutdown_stream_read(slot->conn, 0u, stream_id, app_error_code) != 0) {
        return NGHTTP3_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int h3_reset_stream_cb(nghttp3_conn *conn, int64_t stream_id,
                              uint64_t app_error_code, void *conn_user_data,
                              void *stream_user_data)
{
    (void)conn;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_user_data;
    if (ngtcp2_conn_shutdown_stream_write(slot->conn, 0u, stream_id, app_error_code) != 0) {
        return NGHTTP3_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static void h3_rand_cb(uint8_t *dest, size_t destlen)
{
    (void)fill_secure_random(dest, destlen);
}

static int h3_recv_settings2_cb(nghttp3_conn *conn,
                                const nghttp3_proto_settings *settings,
                                void *conn_user_data)
{
    (void)conn;
    (void)settings;
    (void)conn_user_data;
    return 0;
}

static const nghttp3_callbacks g_h3_callbacks = {
    .acked_stream_data = h3_acked_stream_data_cb,
    .recv_data = h3_recv_data_cb,
    .deferred_consume = h3_deferred_consume_cb,
    .begin_headers = h3_begin_headers_cb,
    .recv_header = h3_recv_header_cb,
    .end_headers = h3_end_headers_cb,
    .stop_sending = h3_stop_sending_cb,
    .end_stream = h3_end_stream_cb,
    .reset_stream = h3_reset_stream_cb,
    .rand = h3_rand_cb,
    .recv_settings2 = h3_recv_settings2_cb,
};

static int setup_httpconn(tr_conn_slot_t *slot)
{
    if (slot->httpconn != NULL) {
        return 0;
    }
    if (ngtcp2_conn_get_streams_uni_left2(slot->conn) < 3u) {
        return -1;
    }

    nghttp3_settings settings;
    nghttp3_settings_default(&settings);
    settings.qpack_max_dtable_capacity = 0u;
    settings.qpack_blocked_streams = 0u;

    if (nghttp3_conn_server_new(&slot->httpconn, &g_h3_callbacks, &settings,
                                &g_nghttp3_mem, slot) != 0) {
        return -1;
    }

    const ngtcp2_transport_params *params = ngtcp2_conn_get_local_transport_params2(slot->conn);
    nghttp3_conn_set_max_client_streams_bidi(slot->httpconn, params->initial_max_streams_bidi);

    int64_t ctrl_id = -1;
    if (ngtcp2_conn_open_uni_stream(slot->conn, &ctrl_id, NULL) != 0 ||
        nghttp3_conn_bind_control_stream(slot->httpconn, ctrl_id) != 0) {
        return -1;
    }

    int64_t qenc_id = -1;
    int64_t qdec_id = -1;
    if (ngtcp2_conn_open_uni_stream(slot->conn, &qenc_id, NULL) != 0 ||
        ngtcp2_conn_open_uni_stream(slot->conn, &qdec_id, NULL) != 0 ||
        nghttp3_conn_bind_qpack_streams(slot->httpconn, qenc_id, qdec_id) != 0) {
        return -1;
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* ngtcp2 & wolfSSL Callbacks                                                */
/* ------------------------------------------------------------------------- */

static ngtcp2_conn *get_conn_from_ref(ngtcp2_crypto_conn_ref *conn_ref)
{
    tr_conn_slot_t *slot = (tr_conn_slot_t *)conn_ref->user_data;
    return slot->conn;
}

static int q_handshake_completed_cb(ngtcp2_conn *conn, void *user_data)
{
    (void)conn;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->has_odcid) {
        odcid_remove(slot->worker, &slot->odcid);
        slot->has_odcid = false;
    }
    return 0;
}

static int q_recv_stream_data_cb(ngtcp2_conn *conn, uint32_t flags,
                                 int64_t stream_id, uint64_t offset,
                                 const uint8_t *data, size_t datalen,
                                 void *user_data, void *stream_user_data)
{
    (void)offset;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn == NULL) {
        return 0;
    }

    int fin = ((flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0u) ? 1 : 0;
    slot->cur_rx_stream = (tr_stream_ctx_t *)stream_user_data;
    slot->cur_rx_fin = (fin != 0);
    slot->cur_rx_data_consumed = 0u;
    slot->in_rx_read = true;
    nghttp3_ssize nconsumed = nghttp3_conn_read_stream2(
        slot->httpconn, stream_id, data, datalen, fin, slot->worker->cur_now_ns);
    slot->in_rx_read = false;
    size_t extra_consumed = slot->cur_rx_data_consumed;
    slot->cur_rx_data_consumed = 0u;
    tr_stream_ctx_t *rem_st = slot->cur_rx_stream;
    slot->cur_rx_stream = NULL;
    slot->cur_rx_fin = false;
    if (__builtin_expect(rem_st != NULL && rem_st->req_zero_copy, 0)) {
        if (materialize_req_zero_copy(slot->worker, rem_st, rem_st->req_len) != 0) {
            return NGTCP2_ERR_CALLBACK_FAILURE;
        }
    }
    if (nconsumed < 0) {
        ngtcp2_ccerr_set_application_error(
            &slot->last_error, nghttp3_err_infer_quic_app_error_code((int)nconsumed), NULL, 0);
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }

    uint64_t total_consumed = (uint64_t)nconsumed + (uint64_t)extra_consumed;
    if (total_consumed > 0u) {
        /*
         * Client-initiated bidi streams start with a 256 KiB stream window
         * (4x the 64 KiB max request body), so only non-bidi streams ever need
         * per-stream MAX_STREAM_DATA extension. Batch connection-level MAX_DATA
         * updates every 64 KiB against the 16 MiB connection window.
         */
        if (__builtin_expect(((uint64_t)stream_id & 3u) != 0u, 0)) {
            (void)ngtcp2_conn_extend_max_stream_offset(conn, stream_id, total_consumed);
        }
        slot->rx_conn_consumed += total_consumed;
        if (__builtin_expect(slot->rx_conn_consumed >= 65536u, 0)) {
            ngtcp2_conn_extend_max_offset(conn, slot->rx_conn_consumed);
            slot->rx_conn_consumed = 0u;
        }
    }
    return 0;
}

static int q_acked_stream_data_offset_cb(ngtcp2_conn *conn, int64_t stream_id,
                                         uint64_t offset, uint64_t datalen,
                                         void *user_data, void *stream_user_data)
{
    (void)conn;
    (void)offset;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn == NULL) {
        return 0;
    }
    if (nghttp3_conn_add_ack_offset(slot->httpconn, stream_id, datalen) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_stream_open_cb(ngtcp2_conn *conn, int64_t stream_id, void *user_data)
{
    if (!ngtcp2_is_bidi_stream(stream_id)) {
        return 0;
    }
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    tr_stream_ctx_t *st = acquire_stream(slot->worker, slot, stream_id);
    if (st == NULL) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    (void)ngtcp2_conn_set_stream_user_data(conn, stream_id, st);
    return 0;
}

static int q_stream_close2_cb(ngtcp2_conn *conn, uint32_t flags,
                              int64_t stream_id, uint64_t rx_app_error_code,
                              uint64_t tx_app_error_code, void *user_data,
                              void *stream_user_data)
{
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    tr_worker_t *w = slot->worker;

    if (slot->httpconn != NULL) {
        uint32_t h3_flags = NGHTTP3_STREAM_CLOSE_FLAG_NONE;
        if ((flags & NGTCP2_STREAM_CLOSE2_FLAG_RX_APP_ERROR_CODE_SET) != 0u) {
            h3_flags |= NGHTTP3_STREAM_CLOSE_FLAG_RX_APP_ERROR_CODE_SET;
        }
        if ((flags & NGTCP2_STREAM_CLOSE2_FLAG_TX_APP_ERROR_CODE_SET) != 0u) {
            h3_flags |= NGHTTP3_STREAM_CLOSE_FLAG_TX_APP_ERROR_CODE_SET;
        }
        int rv = nghttp3_conn_close_stream2(slot->httpconn, h3_flags, stream_id,
                                            rx_app_error_code, tx_app_error_code);
        if (rv != 0 && rv != NGHTTP3_ERR_STREAM_NOT_FOUND) {
            ngtcp2_ccerr_set_application_error(
                &slot->last_error, nghttp3_err_infer_quic_app_error_code(rv), NULL, 0);
            return NGTCP2_ERR_CALLBACK_FAILURE;
        }
    }

    if (ngtcp2_conn_is_local_stream2(conn, stream_id) == 0 &&
        ngtcp2_is_bidi_stream(stream_id) != 0) {
        slot->closed_bidi_streams++;
        if (slot->closed_bidi_streams >= 64u) {
            ngtcp2_conn_extend_max_streams_bidi(conn, (size_t)slot->closed_bidi_streams);
            slot->closed_bidi_streams = 0u;
        }
    }

    tr_stream_ctx_t *st = (tr_stream_ctx_t *)stream_user_data;
    if (st == NULL && ngtcp2_is_bidi_stream(stream_id) != 0) {
        st = find_conn_stream(slot, stream_id);
    }
    if (st != NULL) {
        release_stream(w, slot, st);
    }
    return 0;
}

static int q_stream_reset_cb(ngtcp2_conn *conn, int64_t stream_id,
                             uint64_t final_size, uint64_t app_error_code,
                             void *user_data, void *stream_user_data)
{
    (void)conn;
    (void)final_size;
    (void)app_error_code;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn == NULL) {
        return 0;
    }
    if (nghttp3_conn_shutdown_stream_read(slot->httpconn, stream_id) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_stream_stop_sending_cb(ngtcp2_conn *conn, int64_t stream_id,
                                    uint64_t app_error_code, void *user_data,
                                    void *stream_user_data)
{
    (void)conn;
    (void)app_error_code;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn == NULL) {
        return 0;
    }
    if (nghttp3_conn_shutdown_stream_read(slot->httpconn, stream_id) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static void q_rand_cb(uint8_t *dest, size_t destlen, const ngtcp2_rand_ctx *rand_ctx)
{
    (void)rand_ctx;
    (void)tr_csprng_fill(dest, destlen);
}

static int q_get_path_challenge_data2_cb(ngtcp2_conn *conn,
                                         ngtcp2_path_challenge_data *data,
                                         void *user_data)
{
    (void)conn;
    (void)user_data;
    if (tr_csprng_fill(data->data, NGTCP2_PATH_CHALLENGE_DATALEN) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_get_new_cid2_cb(ngtcp2_conn *conn, ngtcp2_cid *cid,
                             ngtcp2_stateless_reset_token *token,
                             size_t cidlen, void *user_data)
{
    (void)conn;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    tr_worker_t *w = slot->worker;

    if (cidlen < 2u || cidlen > NGTCP2_MAX_CIDLEN) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    encode_scid(w, slot, cid->data, cidlen);
    cid->datalen = cidlen;

    if (ngtcp2_crypto_generate_stateless_reset_token(
            token->data, w->static_secret, sizeof(w->static_secret), cid) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_remove_cid_cb(ngtcp2_conn *conn, const ngtcp2_cid *cid, void *user_data)
{
    (void)conn;
    (void)cid;
    (void)user_data;
    return 0;
}

static int q_update_key_cb(ngtcp2_conn *conn, uint8_t *rx_secret, uint8_t *tx_secret,
                           ngtcp2_crypto_aead_ctx *rx_aead_ctx, uint8_t *rx_iv,
                           ngtcp2_crypto_aead_ctx *tx_aead_ctx, uint8_t *tx_iv,
                           const uint8_t *current_rx_secret,
                           const uint8_t *current_tx_secret, size_t secretlen,
                           void *user_data)
{
    (void)user_data;
    uint8_t rx_key[64];
    uint8_t tx_key[64];
    if (ngtcp2_crypto_update_key(conn, rx_secret, tx_secret, rx_aead_ctx, rx_key,
                                 rx_iv, tx_aead_ctx, tx_key, tx_iv,
                                 current_rx_secret, current_tx_secret, secretlen) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_extend_max_remote_streams_bidi_cb(ngtcp2_conn *conn, uint64_t max_streams,
                                               void *user_data)
{
    (void)conn;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn != NULL) {
        nghttp3_conn_set_max_client_streams_bidi(slot->httpconn, max_streams);
    }
    return 0;
}

static int q_extend_max_stream_data_cb(ngtcp2_conn *conn, int64_t stream_id,
                                       uint64_t max_data, void *user_data,
                                       void *stream_user_data)
{
    (void)conn;
    (void)max_data;
    (void)stream_user_data;
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot->httpconn != NULL) {
        if (nghttp3_conn_unblock_stream(slot->httpconn, stream_id) != 0) {
            return NGTCP2_ERR_CALLBACK_FAILURE;
        }
    }
    return 0;
}

static int q_recv_tx_key_cb(ngtcp2_conn *conn, ngtcp2_encryption_level level,
                            void *user_data)
{
    (void)conn;
    if (level != NGTCP2_ENCRYPTION_LEVEL_1RTT) {
        return 0;
    }
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (setup_httpconn(slot) != 0) {
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
    return 0;
}

static int q_encrypt_cb(uint8_t *dest, const ngtcp2_crypto_aead *aead,
                        const ngtcp2_crypto_aead_ctx *aead_ctx,
                        const uint8_t *plaintext, size_t plaintextlen,
                        const uint8_t *nonce, size_t noncelen,
                        const uint8_t *aad, size_t aadlen)
{
#if defined(HAVE_AESGCM) && !defined(NO_AES)
    WOLFSSL_EVP_CIPHER_CTX *ctx =
        (aead_ctx != NULL) ? (WOLFSSL_EVP_CIPHER_CTX *)aead_ctx->native_handle : NULL;
    if (ctx != NULL &&
        (ctx->cipherType == WC_AES_128_GCM_TYPE || ctx->cipherType == WC_AES_256_GCM_TYPE) &&
        ctx->authTagSz == 16 &&
        noncelen <= (size_t)UINT32_MAX &&
        plaintextlen <= (size_t)UINT32_MAX &&
        aadlen <= (size_t)UINT32_MAX) {
        int rc = wc_AesGcmEncrypt(&ctx->cipher.aes, dest, plaintext, (word32)plaintextlen,
                                  nonce, (word32)noncelen, dest + plaintextlen, (word32)16u,
                                  aad, (word32)aadlen);
        return (rc == 0) ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
    }
#endif
    return ngtcp2_crypto_encrypt_cb(dest, aead, aead_ctx, plaintext, plaintextlen,
                                    nonce, noncelen, aad, aadlen);
}

static int q_decrypt_cb(uint8_t *dest, const ngtcp2_crypto_aead *aead,
                        const ngtcp2_crypto_aead_ctx *aead_ctx,
                        const uint8_t *ciphertext, size_t ciphertextlen,
                        const uint8_t *nonce, size_t noncelen,
                        const uint8_t *aad, size_t aadlen)
{
#if defined(HAVE_AESGCM) && !defined(NO_AES)
    WOLFSSL_EVP_CIPHER_CTX *ctx =
        (aead_ctx != NULL) ? (WOLFSSL_EVP_CIPHER_CTX *)aead_ctx->native_handle : NULL;
    if (ctx != NULL &&
        (ctx->cipherType == WC_AES_128_GCM_TYPE || ctx->cipherType == WC_AES_256_GCM_TYPE) &&
        ctx->authTagSz == 16 &&
        ciphertextlen >= 16u &&
        noncelen <= (size_t)UINT32_MAX &&
        (ciphertextlen - 16u) <= (size_t)UINT32_MAX &&
        aadlen <= (size_t)UINT32_MAX) {
        size_t ct_len = ciphertextlen - 16u;
        int rc = wc_AesGcmDecrypt(&ctx->cipher.aes, dest, ciphertext, (word32)ct_len,
                                  nonce, (word32)noncelen, ciphertext + ct_len, (word32)16u,
                                  aad, (word32)aadlen);
        return (rc == 0) ? 0 : NGTCP2_ERR_DECRYPT;
    }
#endif
    return ngtcp2_crypto_decrypt_cb(dest, aead, aead_ctx, ciphertext, ciphertextlen,
                                    nonce, noncelen, aad, aadlen);
}

static int q_hp_mask_cb(uint8_t *dest, const ngtcp2_crypto_cipher *hp,
                        const ngtcp2_crypto_cipher_ctx *hp_ctx,
                        const uint8_t *sample)
{
#if !defined(NO_AES)
    WOLFSSL_EVP_CIPHER_CTX *ctx =
        (hp_ctx != NULL) ? (WOLFSSL_EVP_CIPHER_CTX *)hp_ctx->native_handle : NULL;
    if (ctx != NULL &&
        (ctx->cipherType == WC_AES_128_ECB_TYPE || ctx->cipherType == WC_AES_256_ECB_TYPE)) {
        /*
         * wolfSSL's wc_AesEncryptDirect checks ((uintptr_t)inBlock % 16) and calls
         * XMALLOC/XFREE on every unaligned input (~94% of QUIC packets). Copy to a
         * 16-byte aligned stack block to eliminate per-packet allocator traffic.
         */
        _Alignas(16) uint8_t sample_aligned[16];
        _Alignas(16) uint8_t mask_aligned[16];
        (void)memcpy(sample_aligned, sample, 16u);
        int rc = wc_AesEncryptDirect(&ctx->cipher.aes, mask_aligned, sample_aligned);
        if (rc == 0) {
            (void)memcpy(dest, mask_aligned, 16u);
            return 0;
        }
        return NGTCP2_ERR_CALLBACK_FAILURE;
    }
#endif
    return ngtcp2_crypto_hp_mask_cb(dest, hp, hp_ctx, sample);
}

static int q_recv_crypto_data_cb(ngtcp2_conn *conn,
                                 ngtcp2_encryption_level encryption_level,
                                 uint64_t offset, const uint8_t *data,
                                 size_t datalen, void *user_data)
{
    tr_conn_slot_t *slot = (tr_conn_slot_t *)user_data;
    if (slot == NULL || slot->ssl == NULL) {
        /* Unexpected post-handshake client CRYPTO data after TLS teardown (RFC 9001). */
        ngtcp2_conn_set_tls_alert(conn, 10u);
        return NGTCP2_ERR_CRYPTO;
    }
    return ngtcp2_crypto_recv_crypto_data_cb(conn, encryption_level, offset,
                                              data, datalen, user_data);
}

static const ngtcp2_callbacks g_q_callbacks = {
    .recv_client_initial = ngtcp2_crypto_recv_client_initial_cb,
    .recv_crypto_data = q_recv_crypto_data_cb,
    .handshake_completed = q_handshake_completed_cb,
    .encrypt = q_encrypt_cb,
    .decrypt = q_decrypt_cb,
    .hp_mask = q_hp_mask_cb,
    .recv_stream_data = q_recv_stream_data_cb,
    .acked_stream_data_offset = q_acked_stream_data_offset_cb,
    .stream_open = q_stream_open_cb,
    .remove_connection_id = q_remove_cid_cb,
    .update_key = q_update_key_cb,
    .stream_reset = q_stream_reset_cb,
    .extend_max_remote_streams_bidi = q_extend_max_remote_streams_bidi_cb,
    .extend_max_stream_data = q_extend_max_stream_data_cb,
    .delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb,
    .delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb,
    .stream_stop_sending = q_stream_stop_sending_cb,
    .version_negotiation = ngtcp2_crypto_version_negotiation_cb,
    .recv_tx_key = q_recv_tx_key_cb,
    .get_new_connection_id2 = q_get_new_cid2_cb,
    .get_path_challenge_data2 = q_get_path_challenge_data2_cb,
    .stream_close2 = q_stream_close2_cb,
    .rand = q_rand_cb,
};

/* ------------------------------------------------------------------------- */
/* Packet Reception, Connection Creation & TX Flushing                       */
/* ------------------------------------------------------------------------- */

static void send_version_negotiation(tr_worker_t *w, const ngtcp2_version_cid *vc,
                                     const struct sockaddr *remote_addr,
                                     socklen_t remote_addrlen)
{
    uint32_t sv[1] = { NGTCP2_PROTO_VER_V1 };
    uint8_t unused_rand = (uint8_t)(worker_rand64(w) & 0xffu);
    ngtcp2_ssize n = ngtcp2_pkt_write_version_negotiation(
        w->vn_buf, sizeof(w->vn_buf), unused_rand,
        vc->scid, vc->scidlen, vc->dcid, vc->dcidlen, sv, 1u);
    if (n > 0) {
        queue_tx_packet(w, remote_addr, remote_addrlen, w->vn_buf, (size_t)n);
    }
}

#ifdef PROFILE_QLOG
static int g_qlog_fd = -1;
static uint32_t g_qlog_claimed = 0u;

static void qlog_write_cb(void *user_data, uint32_t flags, const void *data, size_t datalen)
{
    (void)user_data;
    if (g_qlog_fd >= 0 && data != NULL && datalen > 0u) {
        const char *p = (const char *)data;
        size_t off = 0u;
        while (off < datalen) {
            ssize_t n = write(g_qlog_fd, p + off, datalen - off);
            if (n <= 0) {
                break;
            }
            off += (size_t)n;
        }
    }
    if ((flags & NGTCP2_QLOG_WRITE_FLAG_FIN) != 0u && g_qlog_fd >= 0) {
        (void)close(g_qlog_fd);
        g_qlog_fd = -1;
    }
}
#endif

static tr_conn_slot_t *create_new_conn(tr_worker_t *w, const ngtcp2_pkt_hd *hd,
                                       const struct sockaddr *remote_addr,
                                       socklen_t remote_addrlen, uint64_t now)
{
    tr_conn_slot_t *slot = acquire_conn_slot(w);
    if (slot == NULL) {
        return NULL;
    }

    if ((size_t)remote_addrlen > sizeof(slot->peer_addr)) {
        destroy_conn_slot(w, slot);
        return NULL;
    }
    (void)memcpy(&slot->peer_addr, remote_addr, (size_t)remote_addrlen);
    slot->peer_addrlen = remote_addrlen;

    ngtcp2_cid scid;
    scid.datalen = TR_SERVER_SCIDLEN;
    encode_scid(w, slot, scid.data, scid.datalen);

    ngtcp2_settings settings;
    ngtcp2_settings_default(&settings);
    settings.initial_ts = now;
    settings.initial_rtt = 1u * NGTCP2_MILLISECONDS;
    settings.cc_algo = NGTCP2_CC_ALGO_CUBIC;
    settings.no_pmtud = 1u;
    settings.max_tx_udp_payload_size = NGTCP2_MAX_TX_UDP_PAYLOAD_SIZE;
    settings.no_tx_udp_payload_size_shaping = 1u;
    settings.handshake_timeout = 15u * NGTCP2_SECONDS;
    settings.initial_pkt_num = (uint32_t)(worker_rand64(w) & 0x7fffffffu);
#ifdef PROFILE_QLOG
    if (w->worker_id == 0u && slot->slot_idx == 0u &&
        __atomic_exchange_n(&g_qlog_claimed, 1u, __ATOMIC_ACQ_REL) == 0u) {
        const char *qp = getenv("QLOG_OUT_FILE");
        if (qp == NULL || qp[0] == '\0') {
            qp = "/tmp/conn0.sqlog";
        }
        g_qlog_fd = open(qp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, (mode_t)0644);
        if (g_qlog_fd >= 0) {
            settings.qlog_write = qlog_write_cb;
        }
    }
#endif

    ngtcp2_transport_params params;
    ngtcp2_transport_params_default(&params);
    params.initial_max_stream_data_bidi_local = 262144u;
    params.initial_max_stream_data_bidi_remote = 262144u;
    params.initial_max_stream_data_uni = 65536u;
    params.initial_max_data = 16u * 1024u * 1024u;
    params.initial_max_streams_bidi = 512u;
    params.initial_max_streams_uni = 16u;
    params.max_idle_timeout = 60u * NGTCP2_SECONDS;
    params.max_ack_delay = 1u * NGTCP2_MILLISECONDS;
    params.active_connection_id_limit = 2u;
    params.grease_quic_bit = 0u;
    params.original_dcid = hd->dcid;
    params.original_dcid_present = 1u;
    params.stateless_reset_token_present = 1u;

    if (ngtcp2_crypto_generate_stateless_reset_token(
            params.stateless_reset_token, w->static_secret,
            sizeof(w->static_secret), &scid) != 0) {
        destroy_conn_slot(w, slot);
        return NULL;
    }

    ngtcp2_path path;
    (void)ngtcp2_addr_init(&path.local, (const ngtcp2_sockaddr *)&w->local_addr,
                           (ngtcp2_socklen)sizeof(w->local_addr));
    (void)ngtcp2_addr_init(&path.remote, (const ngtcp2_sockaddr *)remote_addr,
                           (ngtcp2_socklen)remote_addrlen);
    path.user_data = w;

    if (ngtcp2_conn_server_new(&slot->conn, &hd->scid, &scid, &path, hd->version,
                               &g_q_callbacks, &settings, &params, &g_ngtcp2_mem, slot) != 0) {
        destroy_conn_slot(w, slot);
        return NULL;
    }

    slot->conn_ref.get_conn = get_conn_from_ref;
    slot->conn_ref.user_data = slot;

    slot->ssl = wolfSSL_new(w->ssl_ctx);
    if (slot->ssl == NULL) {
        destroy_conn_slot(w, slot);
        return NULL;
    }
    if (wolfSSL_set_app_data(slot->ssl, &slot->conn_ref) != 1) {
        destroy_conn_slot(w, slot);
        return NULL;
    }
    wolfSSL_set_accept_state(slot->ssl);
    char alpn_h3[] = "h3";
    if (wolfSSL_UseALPN(slot->ssl, alpn_h3, 2u, (unsigned char)WOLFSSL_ALPN_FAILED_ON_MISMATCH) !=
        WOLFSSL_SUCCESS) {
        destroy_conn_slot(w, slot);
        return NULL;
    }
    wolfSSL_set_quic_transport_version(slot->ssl, 0x39);
    ngtcp2_conn_set_tls_native_handle(slot->conn, slot->ssl);

    slot->odcid = hd->dcid;
    if (odcid_insert(w, &hd->dcid, slot->slot_idx) == 0) {
        slot->has_odcid = true;
    }

    return slot;
}

static void feed_packet_to_conn(tr_worker_t *w, tr_conn_slot_t *slot,
                                const struct sockaddr *remote_addr,
                                socklen_t remote_addrlen,
                                const uint8_t *pkt, size_t pktlen, uint64_t now)
{
    if (slot->state == TR_CONN_CLOSING) {
        handle_closing_rx(w, slot, remote_addr, remote_addrlen, pktlen);
        return;
    }
    if (slot->state == TR_CONN_DRAINING) {
        return;
    }

    ngtcp2_path path;
    (void)ngtcp2_addr_init(&path.local, (const ngtcp2_sockaddr *)&w->local_addr,
                           (ngtcp2_socklen)sizeof(w->local_addr));
    (void)ngtcp2_addr_init(&path.remote, (const ngtcp2_sockaddr *)remote_addr,
                           (ngtcp2_socklen)remote_addrlen);
    path.user_data = w;

    ngtcp2_pkt_info pi;
    pi.ecn = NGTCP2_ECN_NOT_ECT;

    int rv = ngtcp2_conn_read_pkt(slot->conn, &path, &pi, pkt, pktlen, now);
    if (rv != 0) {
        if (rv == NGTCP2_ERR_DRAINING) {
            enter_draining_period(w, slot, now);
            return;
        }
        if (rv == NGTCP2_ERR_DROP_CONN || rv == NGTCP2_ERR_RETRY) {
            destroy_conn_slot(w, slot);
            return;
        }
        if (rv == NGTCP2_ERR_CRYPTO) {
            if (slot->last_error.error_code == 0u) {
                ngtcp2_ccerr_set_tls_alert(&slot->last_error,
                                           ngtcp2_conn_get_tls_alert2(slot->conn),
                                           NULL, 0);
            }
        } else if (slot->last_error.error_code == 0u) {
            ngtcp2_ccerr_set_liberr(&slot->last_error, rv, NULL, 0);
        }
        enter_closing_period(w, slot, now);
        return;
    }

    if (slot->ssl != NULL && ngtcp2_conn_get_handshake_completed2(slot->conn) != 0) {
        ngtcp2_conn_set_tls_native_handle(slot->conn, NULL);
        wolfSSL_free(slot->ssl);
        slot->ssl = NULL;
    }

    mark_conn_dirty(w, slot);
}

static void process_rx_packet(tr_worker_t *w, const struct sockaddr *remote_addr,
                              socklen_t remote_addrlen, const uint8_t *pkt,
                              size_t pktlen, uint64_t now)
{
    if (__builtin_expect(pktlen < 21u, 0)) {
        return;
    }

    /* Fast path for QUIC v1 1-RTT short-header packets (DCID sits at pkt+1). */
    if (__builtin_expect((pkt[0] & 0xC0u) == 0x40u, 1)) {
        tr_conn_slot_t *fast_slot = lookup_slot_by_scid(w, pkt + 1, TR_SERVER_SCIDLEN);
        if (__builtin_expect(fast_slot != NULL, 1)) {
            feed_packet_to_conn(w, fast_slot, remote_addr, remote_addrlen, pkt, pktlen, now);
            return;
        }
    }

    ngtcp2_version_cid vc;
    int vrv = ngtcp2_pkt_decode_version_cid(&vc, pkt, pktlen, TR_SERVER_SCIDLEN);
    if (vrv == NGTCP2_ERR_VERSION_NEGOTIATION) {
        send_version_negotiation(w, &vc, remote_addr, remote_addrlen);
        return;
    }
    if (vrv != 0) {
        return;
    }

    if ((pkt[0] & 0x80u) != 0u) {
        if (vc.version == 0u) {
            return;
        }
        if (vc.version != NGTCP2_PROTO_VER_V1) {
            send_version_negotiation(w, &vc, remote_addr, remote_addrlen);
            return;
        }
    }

    tr_conn_slot_t *slot = lookup_slot_by_scid(w, vc.dcid, vc.dcidlen);
    if (slot == NULL && (pkt[0] & 0x80u) != 0u) {
        uint32_t existing = odcid_find(w, vc.dcid, vc.dcidlen);
        if (existing != UINT32_MAX) {
            slot = &w->conns[existing];
        }
    }

    if (slot == NULL) {
        ngtcp2_pkt_hd hd;
        if (ngtcp2_accept(&hd, pkt, pktlen) != 0) {
            return;
        }
        if (hd.version != NGTCP2_PROTO_VER_V1) {
            return;
        }
        slot = create_new_conn(w, &hd, remote_addr, remote_addrlen, now);
        if (slot == NULL) {
            return;
        }
        feed_packet_to_conn(w, slot, remote_addr, remote_addrlen, pkt, pktlen, now);
        return;
    }

    feed_packet_to_conn(w, slot, remote_addr, remote_addrlen, pkt, pktlen, now);
}

static void flush_dirty_conn(tr_worker_t *w, tr_conn_slot_t *slot, uint64_t now)
{
    if (slot->state != TR_CONN_ACTIVE || slot->conn == NULL) {
        slot->dirty = false;
        return;
    }

    ngtcp2_path_storage ps;
    ps.path.local.addr = (ngtcp2_sockaddr *)&ps.local_addrbuf;
    ps.path.local.addrlen = 0u;
    ps.path.remote.addr = (ngtcp2_sockaddr *)&ps.remote_addrbuf;
    ps.path.remote.addrlen = 0u;
    ps.path.user_data = NULL;

    bool h3_empty = false;
    for (uint32_t iter = 0u; iter < TR_MAX_TX_PER_CONN; iter++) {
        nghttp3_vec vec[16];
        int64_t stream_id = -1;
        int fin = 0;
        nghttp3_ssize sveccnt = 0;

        if (!h3_empty && slot->httpconn != NULL && ngtcp2_conn_get_max_data_left2(slot->conn) > 0u) {
            sveccnt = nghttp3_conn_writev_stream(slot->httpconn, &stream_id, &fin, vec, 16u);
            if (sveccnt < 0) {
                ngtcp2_ccerr_set_application_error(
                    &slot->last_error,
                    nghttp3_err_infer_quic_app_error_code((int)sveccnt), NULL, 0);
                enter_closing_period(w, slot, now);
                return;
            }
            if (sveccnt == 0 && stream_id < 0) {
                h3_empty = true;
                slot->h3_ready = true;
            }
        }

        ngtcp2_ssize ndatalen = -1;
        bool single_final_resp =
            (slot->h3_ready && slot->ssl == NULL && slot->pending_tx_streams <= 1u &&
             fin != 0 && stream_id >= 0 && ((uint64_t)stream_id & 3u) == 0u);
        uint32_t flags = single_final_resp ? 0u : NGTCP2_WRITE_STREAM_FLAG_MORE;
        if (fin != 0) {
            flags |= NGTCP2_WRITE_STREAM_FLAG_FIN;
        }

        ps.path.remote.addrlen = 0u;
        ngtcp2_pkt_info pi;

        ngtcp2_vec qvec[16];
        size_t qvcnt = 0u;
        size_t total_vec_len = 0u;
        if (sveccnt > 0) {
            qvcnt = (size_t)sveccnt;
            for (size_t vi = 0u; vi < qvcnt; vi++) {
                qvec[vi].base = vec[vi].base;
                qvec[vi].len = vec[vi].len;
                total_vec_len += vec[vi].len;
            }
        }
        const ngtcp2_vec *qv = (qvcnt > 0u) ? qvec : NULL;

        if (w->tx_count >= TR_IO_BATCH) {
            flush_tx_batch(w);
        }
        uint8_t *dst_pkt = w->tx_bufs + ((size_t)w->tx_count * TR_TX_PKT_CAP);

        ngtcp2_ssize nwrite = ngtcp2_conn_writev_stream(
            slot->conn, &ps.path, &pi, dst_pkt, TR_TX_PKT_CAP,
            &ndatalen, flags, stream_id, qv, qvcnt, now);
        if (nwrite < 0) {
            if (nwrite == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
                nghttp3_conn_block_stream(slot->httpconn, stream_id);
                continue;
            }
            if (nwrite == NGTCP2_ERR_STREAM_SHUT_WR) {
                nghttp3_conn_shutdown_stream_write(slot->httpconn, stream_id);
                continue;
            }
            if (nwrite == NGTCP2_ERR_WRITE_MORE) {
                if (nghttp3_conn_add_write_offset(slot->httpconn, stream_id,
                                                  (size_t)ndatalen) != 0) {
                    ngtcp2_ccerr_set_application_error(&slot->last_error,
                                                       NGHTTP3_H3_INTERNAL_ERROR, NULL, 0);
                    enter_closing_period(w, slot, now);
                    return;
                }
                if (fin != 0 && stream_id >= 0 && ((uint64_t)stream_id & 3u) == 0u &&
                    (size_t)ndatalen == total_vec_len && slot->pending_tx_streams > 0u) {
                    slot->pending_tx_streams--;
                }
                continue;
            }
            ngtcp2_ccerr_set_liberr(&slot->last_error, (int)nwrite, NULL, 0);
            enter_closing_period(w, slot, now);
            return;
        }

        if (ndatalen >= 0 && slot->httpconn != NULL) {
            if (nghttp3_conn_add_write_offset(slot->httpconn, stream_id,
                                              (size_t)ndatalen) != 0) {
                ngtcp2_ccerr_set_application_error(&slot->last_error,
                                                   NGHTTP3_H3_INTERNAL_ERROR, NULL, 0);
                enter_closing_period(w, slot, now);
                return;
            }
            if (fin != 0 && stream_id >= 0 && ((uint64_t)stream_id & 3u) == 0u &&
                (size_t)ndatalen == total_vec_len && slot->pending_tx_streams > 0u) {
                slot->pending_tx_streams--;
            }
        }

        if (nwrite == 0) {
            break;
        }

        if (ps.path.remote.addrlen > 0u &&
            (size_t)ps.path.remote.addrlen <= sizeof(struct sockaddr_in)) {
            commit_tx_slot(w, ps.path.remote.addr, ps.path.remote.addrlen, (size_t)nwrite);
        }
        /* Post-handshake single-packet response or pure-ACK (<1100B) needs no second probe. */
        if ((h3_empty || (single_final_resp && slot->pending_tx_streams == 0u)) &&
            slot->ssl == NULL && nwrite < 1100) {
            break;
        }
    }

    slot->dirty = false;
    timer_heap_update(w, slot, ngtcp2_conn_get_expiry2(slot->conn));
}

static void flush_all_dirty(tr_worker_t *w, uint64_t now)
{
    for (uint32_t i = 0u; i < w->dirty_count; i++) {
        uint32_t idx = w->dirty_conns[i];
        if (idx < w->max_conns) {
            flush_dirty_conn(w, &w->conns[idx], now);
        }
    }
    w->dirty_count = 0u;
    flush_tx_batch(w);
}

static void process_expired_timers(tr_worker_t *w, uint64_t now)
{
    uint32_t processed = 0u;
    while (w->timer_heap_len > 0u && w->timer_heap[0].expiry_ns <= now && processed < 512u) {
        processed++;
        tr_conn_slot_t *slot = &w->conns[w->timer_heap[0].slot_idx];
        if (slot->state == TR_CONN_FREE) {
            timer_heap_remove(w, slot);
            continue;
        }
        if (slot->state == TR_CONN_CLOSING || slot->state == TR_CONN_DRAINING) {
            destroy_conn_slot(w, slot);
            continue;
        }

        int rv = ngtcp2_conn_handle_expiry(slot->conn, now);
        if (rv == 0) {
            mark_conn_dirty(w, slot);
            timer_heap_update(w, slot, ngtcp2_conn_get_expiry2(slot->conn));
        } else if (rv == NGTCP2_ERR_IDLE_CLOSE || rv == NGTCP2_ERR_DROP_CONN) {
            destroy_conn_slot(w, slot);
        } else {
            ngtcp2_ccerr_set_liberr(&slot->last_error, rv, NULL, 0);
            enter_closing_period(w, slot, now);
        }
    }
}

static uint64_t compute_epoll_timeout_ns(const tr_worker_t *w, uint64_t now)
{
    static const uint64_t k_max_ns = 25000000ULL;
    if (w->timer_heap_len == 0u) {
        return k_max_ns;
    }
    uint64_t target = w->timer_heap[0].expiry_ns;
    if (target <= now) {
        return 0u;
    }
    uint64_t diff = target - now;
    return (diff > k_max_ns) ? k_max_ns : diff;
}

static int worker_epoll_wait(tr_worker_t *w, struct epoll_event *events,
                             int maxevents, uint64_t timeout_ns)
{
#if defined(__linux__) && defined(SYS_epoll_pwait2)
    if (!w->epoll_pwait2_unsupported) {
        struct timespec ts;
        ts.tv_sec = (time_t)(timeout_ns / 1000000000ULL);
        ts.tv_nsec = (long)(timeout_ns % 1000000000ULL);
        long rc = syscall((long)SYS_epoll_pwait2, w->epoll_fd, events, maxevents,
                          &ts, NULL, (size_t)0u);
        if (rc >= 0L || errno != ENOSYS) {
            return (int)rc;
        }
        w->epoll_pwait2_unsupported = true;
    }
#endif
    int timeout_ms = (timeout_ns == 0u) ? 0 : (int)((timeout_ns + 999999ULL) / 1000000ULL);
    return epoll_wait(w->epoll_fd, events, maxevents, timeout_ms);
}

static inline void refresh_worker_manifest(tr_worker_t *w)
{
    if (__builtin_expect(w->reload_flag != NULL &&
                         __atomic_load_n(w->reload_flag, __ATOMIC_RELAXED) != 0, 0)) {
        if (w->reload_fn != NULL) {
            w->manifest = w->reload_fn(w->reload_ctx);
        }
        return;
    }
    if (w->active_manifest != NULL) {
        const manifest_t *cur = __atomic_load_n(w->active_manifest, __ATOMIC_ACQUIRE);
        if (__builtin_expect(cur != w->manifest, 0)) {
            w->manifest = cur;
        }
    }
}

static bool drain_rx_socket(tr_worker_t *w, uint64_t *now_io, bool refresh_clock)
{
    refresh_worker_manifest(w);
    uint64_t now = *now_io;
    bool did_work = false;
    const int max_rounds = (w->worker_count > 1u) ? 4 : 8;
    const uint32_t resp_flush_thresh = (w->worker_count > 1u) ? 64u : (TR_PENDING_RESP_CAP / 2u);
    const uint32_t dirty_flush_thresh = (w->worker_count > 1u) ? 64u : 128u;
    for (int round = 0; round < max_rounds; round++) {
        TRACE_BEGIN(t_recv);
        int nmsgs = recvmmsg(w->udp_fd, w->rx_msgs, (unsigned int)TR_IO_BATCH, MSG_DONTWAIT, NULL);
        if (nmsgs < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (nmsgs == 0) {
            break;
        }
        TRACE_END(TRACE_STAGE_RX_RECVMMSG, t_recv, (uint32_t)nmsgs);
        if (!did_work && refresh_clock) {
            now = worker_refresh_now(w);
        }
        did_work = true;

        TRACE_BEGIN(t_quic);
        size_t rx_cap = w->rx_pkt_cap;
        size_t cmsg_reset = w->gro_enabled ? TR_RX_CMSG_CAP : 0u;
        for (int i = 0; i < nmsgs; i++) {
            if (i + 1 < nmsgs) {
                __builtin_prefetch(w->rx_bufs + ((size_t)(i + 1) * rx_cap), 0, 1);
            }
            const uint8_t *pkt = w->rx_bufs + ((size_t)i * rx_cap);
            size_t pktlen = (size_t)w->rx_msgs[i].msg_len;
            const struct sockaddr *ra = (const struct sockaddr *)&w->rx_addrs[i];
            socklen_t rlen = w->rx_msgs[i].msg_hdr.msg_namelen;

            uint16_t gso_size = 0u;
            if (__builtin_expect(w->gro_enabled && w->rx_msgs[i].msg_hdr.msg_controllen > 0u, 0)) {
                struct msghdr *mh = &w->rx_msgs[i].msg_hdr;
                for (struct cmsghdr *cm = CMSG_FIRSTHDR(mh); cm != NULL; cm = CMSG_NXTHDR(mh, cm)) {
                    if ((cm->cmsg_level == SOL_UDP || cm->cmsg_level == IPPROTO_UDP) &&
                        cm->cmsg_type == UDP_GRO &&
                        cm->cmsg_len >= CMSG_LEN(sizeof(uint16_t))) {
                        (void)memcpy(&gso_size, CMSG_DATA(cm), sizeof(gso_size));
                        break;
                    }
                }
            }

            if (__builtin_expect(gso_size > 0u && pktlen > (size_t)gso_size, 0)) {
                for (size_t off = 0u; off < pktlen; off += (size_t)gso_size) {
                    size_t seg_len = pktlen - off;
                    if (seg_len > (size_t)gso_size) {
                        seg_len = (size_t)gso_size;
                    }
                    if (w->cur_now_ns > now) {
                        now = w->cur_now_ns;
                    }
                    process_rx_packet(w, ra, rlen, pkt + off, seg_len, now);
                }
            } else {
                if (w->cur_now_ns > now) {
                    now = w->cur_now_ns;
                }
                process_rx_packet(w, ra, rlen, pkt, pktlen, now);
            }

            w->rx_iovs[i].iov_len = rx_cap;
            w->rx_msgs[i].msg_hdr.msg_namelen = (socklen_t)sizeof(w->rx_addrs[i]);
            w->rx_msgs[i].msg_hdr.msg_controllen = cmsg_reset;
            w->rx_msgs[i].msg_len = 0u;
        }
        TRACE_END(TRACE_STAGE_RX_QUIC_H3, t_quic, (uint32_t)nmsgs);

        uint32_t cur_pending = w->async_sinks
                                   ? w->sink_batches[w->cur_sink_batch].resp_count
                                   : w->pending_resp_count;
        if (cur_pending >= resp_flush_thresh) {
            if (w->async_sinks) {
                (void)reap_completed_sink_batches(w, now, false);
                maybe_submit_async_sink_batch(w, false);
            } else {
                flush_pending_responses(w);
            }
            now = worker_refresh_now(w);
            TRACE_BEGIN(t_tx);
            TRACE_SAVE_U32(tx_dirty, w->dirty_count);
            flush_all_dirty(w, now);
            TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx, tx_dirty);
            now = worker_refresh_now(w);
        } else if (cur_pending == 0u && w->dirty_count >= dirty_flush_thresh) {
            /* Pure handshake/ACK burst: flush ServerHello/ACKs without touching sinks. */
            now = worker_refresh_now(w);
            TRACE_BEGIN(t_tx);
            TRACE_SAVE_U32(tx_dirty, w->dirty_count);
            flush_all_dirty(w, now);
            TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx, tx_dirty);
            now = worker_refresh_now(w);
        }

        if (nmsgs < (int)TR_IO_BATCH) {
            break;
        }
    }

    if (did_work) {
        (void)reap_completed_store_jobs(w, now, false);
        if (w->async_sinks) {
            (void)reap_completed_sink_batches(w, now, false);
            maybe_submit_async_sink_batch(w, false);
        } else {
            flush_pending_responses(w);
        }
        if (w->dirty_count > 0u || w->tx_count > 0u) {
            now = worker_refresh_now(w);
            TRACE_BEGIN(t_tx_end);
            TRACE_SAVE_U32(tx_dirty_end, w->dirty_count);
            flush_all_dirty(w, now);
            TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx_end, tx_dirty_end);
        }
    }
    *now_io = now;
    return did_work;
}

/* ------------------------------------------------------------------------- */
/* Worker Setup & Event Loop                                                 */
/* ------------------------------------------------------------------------- */

static WOLFSSL_CTX *create_ssl_ctx(const server_config_t *cfg)
{
    static const unsigned char sid_ctx[] = "infer-h3-v1";
    static const char ciphers[] =
        "TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384:"
        "TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_CCM_SHA256";
    static const char groups[] = "X25519:P-256:P-384:P-521";

    WOLFSSL_CTX *ctx = wolfSSL_CTX_new(wolfTLSv1_3_server_method());
    if (ctx == NULL) {
        return NULL;
    }

    if (ngtcp2_crypto_wolfssl_configure_server_context(ctx) != 0) {
        wolfSSL_CTX_free(ctx);
        return NULL;
    }

    long opts = (long)WOLFSSL_OP_ALL;
#ifdef WOLFSSL_OP_DONT_INSERT_EMPTY_FRAGMENTS
    opts &= ~(long)WOLFSSL_OP_DONT_INSERT_EMPTY_FRAGMENTS;
#endif
    opts |= (long)WOLFSSL_OP_SINGLE_ECDH_USE | (long)WOLFSSL_OP_CIPHER_SERVER_PREFERENCE |
            (long)WOLFSSL_OP_NO_TICKET;
    (void)wolfSSL_CTX_set_options(ctx, opts);
    (void)wolfSSL_CTX_set_session_cache_mode(ctx, WOLFSSL_SESS_CACHE_OFF);
#ifdef HAVE_SESSION_TICKET
    (void)wolfSSL_CTX_set_num_tickets(ctx, 0u);
#endif

    if (wolfSSL_CTX_set_cipher_list(ctx, ciphers) != 1) {
        wolfSSL_CTX_free(ctx);
        return NULL;
    }
    if (wolfSSL_CTX_set1_groups_list(ctx, groups) != 1) {
        wolfSSL_CTX_free(ctx);
        return NULL;
    }
    (void)wolfSSL_CTX_set_mode(ctx, (long)SSL_MODE_RELEASE_BUFFERS);

    if (wolfSSL_CTX_use_certificate_chain_file(ctx, cfg->tls_cert_file) != 1) {
        (void)fprintf(stderr, "transport: failed to load cert %s\n", cfg->tls_cert_file);
        wolfSSL_CTX_free(ctx);
        return NULL;
    }
    if (wolfSSL_CTX_use_PrivateKey_file(ctx, cfg->tls_key_file, SSL_FILETYPE_PEM) != 1) {
        (void)fprintf(stderr, "transport: failed to load key %s\n", cfg->tls_key_file);
        wolfSSL_CTX_free(ctx);
        return NULL;
    }
    if (wolfSSL_CTX_check_private_key(ctx) != 1) {
        (void)fprintf(stderr, "transport: private key check failed\n");
        wolfSSL_CTX_free(ctx);
        return NULL;
    }
    (void)wolfSSL_CTX_set_session_id_context(ctx, sid_ctx, (unsigned int)(sizeof(sid_ctx) - 1u));
    return ctx;
}

static int create_udp_socket(uint16_t port, struct sockaddr_in *out_local)
{
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof(one));
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, (socklen_t)sizeof(one)) != 0) {
        (void)close(fd);
        return -1;
    }

    int buf_sz = TR_SOCK_BUF_BYTES;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_sz, (socklen_t)sizeof(buf_sz));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_sz, (socklen_t)sizeof(buf_sz));

#ifdef __linux__
    /* Best-effort NAPI busy polling for lower p50/p99 wakeup latency on bare metal. */
    int busy_us = 50;
    int prefer_busy = 1;
    int busy_budget = (int)TR_IO_BATCH;
    (void)setsockopt(fd, SOL_SOCKET, SO_BUSY_POLL, &busy_us, (socklen_t)sizeof(busy_us));
    (void)setsockopt(fd, SOL_SOCKET, SO_PREFER_BUSY_POLL, &prefer_busy, (socklen_t)sizeof(prefer_busy));
    (void)setsockopt(fd, SOL_SOCKET, SO_BUSY_POLL_BUDGET, &busy_budget, (socklen_t)sizeof(busy_budget));
#endif

    struct sockaddr_in addr;
    (void)memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }

    socklen_t len = (socklen_t)sizeof(*out_local);
    (void)memset(out_local, 0, sizeof(*out_local));
    if (getsockname(fd, (struct sockaddr *)out_local, &len) != 0) {
        *out_local = addr;
    }
    return fd;
}

static int init_worker_pools(tr_worker_t *w, size_t budget_bytes)
{
    size_t sink_bytes_used = 0u;
    if (w->async_sinks) {
        uint32_t n_batches = (budget_bytes < 20u * 1024u * 1024u) ? 4u : TR_SINK_BATCH_MAX;
        size_t bcap = TR_SINK_ASYNC_BUF_CAP;
        w->sink_batches = (tr_sink_batch_t *)alloc_aligned(
            (size_t)n_batches * sizeof(tr_sink_batch_t), 64u);
        if (w->sink_batches == NULL) {
            return -1;
        }
        (void)memset(w->sink_batches, 0, (size_t)n_batches * sizeof(tr_sink_batch_t));
        for (uint32_t bi = 0u; bi < n_batches; bi++) {
            for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
                w->sink_batches[bi].bufs[k] = (char *)alloc_aligned(bcap, 64u);
                if (w->sink_batches[bi].bufs[k] == NULL) {
                    return -1;
                }
            }
        }
        w->sink_batch_count = n_batches;
        w->sink_batch_cap = bcap;
        w->cur_sink_batch = 0u;
        w->in_flight_batch_mask = 0u;
        w->done_batch_mask = 0u;
        w->in_epoll = 0u;
        sink_bytes_used = (size_t)n_batches * (sizeof(tr_sink_batch_t) + (bcap * SINK_FILE_COUNT));
    } else {
        size_t sink_cap = 262144u;
        if (budget_bytes < 10u * 1024u * 1024u) {
            sink_cap = 65536u;
        }
        if (sink_writer_init(&w->sinks, w->cfg->sink_dir, sink_cap,
                             w->worker_id, w->worker_count) != 0) {
            return -1;
        }
        sink_bytes_used = sink_cap * SINK_FILE_COUNT;
    }

    size_t rx_cap = (w->gro_enabled && budget_bytes >= 24u * 1024u * 1024u)
                        ? TR_RX_GRO_PKT_CAP
                        : TR_RX_PKT_CAP;
    w->rx_pkt_cap = rx_cap;
    size_t fixed = (TR_IO_BATCH * rx_cap) + (TR_IO_BATCH * TR_TX_PKT_CAP) +
                   sink_bytes_used;
    size_t rem = (budget_bytes > fixed) ? (budget_bytes - fixed) : 0u;

    uint32_t target_conns = (w->cfg->worker_count == 1u) ? 8192u : 4096u;
    size_t per_conn_bytes = sizeof(tr_conn_slot_t) + sizeof(tr_heap_node_t) + sizeof(uint32_t) +
                            (2u * sizeof(tr_odcid_bucket_t));
    while (target_conns > 64u && (size_t)target_conns * per_conn_bytes > rem / 5u) {
        target_conns /= 2u;
    }
    w->max_conns = target_conns;
    w->odcid_ht_cap = next_pow2_u32(target_conns * 2u);

    size_t conn_bytes = (size_t)w->max_conns * per_conn_bytes;
    rem = (rem > conn_bytes) ? (rem - conn_bytes) : 0u;

    w->max_close_bufs = (rem > 2u * 1024u * 1024u) ? 256u : 32u;
    size_t close_bytes = (size_t)w->max_close_bufs * (TR_CLOSE_BUF_CAP + sizeof(int32_t));
    rem = (rem > close_bytes) ? (rem - close_bytes) : 0u;

    uint32_t target_streams = (w->cfg->worker_count == 1u) ? 4096u : 2048u;
    size_t per_stream_bytes = sizeof(tr_stream_ctx_t);
    while (target_streams > 64u && (size_t)target_streams * per_stream_bytes > (rem * 4u) / 10u) {
        target_streams /= 2u;
    }
    w->max_streams = target_streams;

    size_t stream_bytes = (size_t)w->max_streams * per_stream_bytes;
    rem = (rem > stream_bytes) ? (rem - stream_bytes) : 0u;

    uint32_t target_slabs = (w->cfg->worker_count == 1u) ? 256u : 128u;
    size_t per_slab_bytes = TR_LARGE_SLAB_CAP + sizeof(int32_t);
    while (target_slabs > 4u && (size_t)target_slabs * per_slab_bytes > (rem * 85u) / 100u) {
        target_slabs /= 2u;
    }
    w->max_large_slabs = target_slabs;

    w->conns = (tr_conn_slot_t *)alloc_aligned((size_t)w->max_conns * sizeof(tr_conn_slot_t), 64u);
    w->odcid_ht = (tr_odcid_bucket_t *)alloc_aligned(
        (size_t)w->odcid_ht_cap * sizeof(tr_odcid_bucket_t), 64u);
    w->streams = (tr_stream_ctx_t *)alloc_aligned(
        (size_t)w->max_streams * sizeof(tr_stream_ctx_t), 64u);
    w->large_slabs = (uint8_t *)alloc_aligned((size_t)w->max_large_slabs * TR_LARGE_SLAB_CAP, 64u);
    w->large_slab_next = (int32_t *)alloc_aligned(
        (size_t)w->max_large_slabs * sizeof(int32_t), 64u);
    w->close_bufs = (uint8_t *)alloc_aligned((size_t)w->max_close_bufs * TR_CLOSE_BUF_CAP, 64u);
    w->close_buf_next = (int32_t *)alloc_aligned(
        (size_t)w->max_close_bufs * sizeof(int32_t), 64u);
    w->timer_heap = (tr_heap_node_t *)alloc_aligned(
        (size_t)w->max_conns * sizeof(tr_heap_node_t), 64u);
    w->dirty_conns = (uint32_t *)alloc_aligned((size_t)w->max_conns * sizeof(uint32_t), 64u);
    w->rx_bufs = (uint8_t *)alloc_aligned((size_t)TR_IO_BATCH * rx_cap, 64u);
    w->tx_bufs = (uint8_t *)alloc_aligned((size_t)TR_IO_BATCH * TR_TX_PKT_CAP, 64u);
    w->store_jobs = (tr_store_job_t *)alloc_aligned(
        (size_t)TR_ASYNC_STORE_CAP * sizeof(tr_store_job_t), 64u);
    w->store_job_next = (int32_t *)alloc_aligned(
        (size_t)TR_ASYNC_STORE_CAP * sizeof(int32_t), 64u);

    if (w->conns == NULL || w->odcid_ht == NULL || w->streams == NULL ||
        w->large_slabs == NULL || w->large_slab_next == NULL ||
        w->close_bufs == NULL || w->close_buf_next == NULL || w->timer_heap == NULL ||
        w->dirty_conns == NULL || w->rx_bufs == NULL || w->tx_bufs == NULL ||
        w->store_jobs == NULL || w->store_job_next == NULL) {
        return -1;
    }

    for (uint32_t i = 0u; i < TR_ASYNC_STORE_CAP; i++) {
        w->store_job_next[i] = (i + 1u < TR_ASYNC_STORE_CAP) ? (int32_t)(i + 1u) : -1;
    }
    w->store_job_free_head = 0;
    w->pending_store_jobs = 0u;

    (void)memset(w->odcid_ht, 0, (size_t)w->odcid_ht_cap * sizeof(tr_odcid_bucket_t));

    w->conn_alloc_count = 0u;
    w->conn_free_head = UINT32_MAX;
    w->closing_head = UINT32_MAX;
    w->closing_tail = UINT32_MAX;

    w->stream_alloc_count = 0u;
    w->stream_free_head = UINT32_MAX;

    for (uint32_t i = 0u; i < w->max_large_slabs; i++) {
        w->large_slab_next[i] = (i + 1u < w->max_large_slabs) ? (int32_t)(i + 1u) : -1;
    }
    w->large_slab_free_head = 0;

    for (uint32_t i = 0u; i < w->max_close_bufs; i++) {
        w->close_buf_next[i] = (i + 1u < w->max_close_bufs) ? (int32_t)(i + 1u) : -1;
    }
    w->close_buf_free_head = 0;

    for (uint32_t i = 0u; i < TR_IO_BATCH; i++) {
        w->rx_iovs[i].iov_base = w->rx_bufs + ((size_t)i * rx_cap);
        w->rx_iovs[i].iov_len = rx_cap;
        (void)memset(&w->rx_msgs[i], 0, sizeof(w->rx_msgs[i]));
        w->rx_msgs[i].msg_hdr.msg_name = &w->rx_addrs[i];
        w->rx_msgs[i].msg_hdr.msg_namelen = (socklen_t)sizeof(w->rx_addrs[i]);
        w->rx_msgs[i].msg_hdr.msg_iov = &w->rx_iovs[i];
        w->rx_msgs[i].msg_hdr.msg_iovlen = 1u;
        if (w->gro_enabled) {
            w->rx_msgs[i].msg_hdr.msg_control = w->rx_cmsgs[i];
            w->rx_msgs[i].msg_hdr.msg_controllen = TR_RX_CMSG_CAP;
        }

        w->tx_iovs[i].iov_base = w->tx_bufs + ((size_t)i * TR_TX_PKT_CAP);
        w->tx_iovs[i].iov_len = 0u;
        (void)memset(&w->tx_msgs[i], 0, sizeof(w->tx_msgs[i]));
        w->tx_msgs[i].msg_hdr.msg_name = &w->tx_addrs[i];
        w->tx_msgs[i].msg_hdr.msg_namelen = 0u;
        w->tx_msgs[i].msg_hdr.msg_iov = &w->tx_iovs[i];
        w->tx_msgs[i].msg_hdr.msg_iovlen = 1u;
    }

    return 0;
}

static void *worker_thread_main(void *arg)
{
    tr_worker_t *w = (tr_worker_t *)arg;

#ifdef __linux__
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    CPU_SET((size_t)w->cpu_id, &cpuset);
    (void)pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
    {
        char tname[16];
        (void)snprintf(tname, sizeof(tname), "worker-%u", (unsigned int)w->worker_id);
        (void)pthread_setname_np(pthread_self(), tname);
    }
#endif

#ifdef PROFILE_TRACE
    {
        char tname[32];
        (void)snprintf(tname, sizeof(tname), "worker-%u", (unsigned int)w->worker_id);
        TRACE_REGISTER_THREAD(w->worker_id + 1u, tname);
    }
#endif

    struct epoll_event events[8];
    store_io_register_worker(w->store, w->worker_id, w->store_wake_efd, &w->in_epoll);

    while (*w->stop_flag == 0) {
        refresh_worker_manifest(w);
        uint64_t now = worker_refresh_now(w);
        (void)reap_completed_store_jobs(w, now, false);
        if (w->async_sinks) {
            (void)reap_completed_sink_batches(w, now, false);
        }
        TRACE_BEGIN(t_tmr);
        process_expired_timers(w, now);
        TRACE_END(TRACE_STAGE_TIMER_EXPIRE, t_tmr, w->timer_heap_len);
        if (w->dirty_count > 0u) {
            TRACE_BEGIN(t_tx_tmr);
            TRACE_SAVE_U32(tx_dirty_tmr, w->dirty_count);
            flush_all_dirty(w, now);
            TRACE_END(TRACE_STAGE_TX_FLUSH_DIRTY, t_tx_tmr, tx_dirty_tmr);
        }

        __atomic_store_n(&w->in_epoll, 1u, __ATOMIC_SEQ_CST);
        bool sink_ready = w->async_sinks &&
                          (__atomic_load_n(&w->done_batch_mask, __ATOMIC_SEQ_CST) != 0u);
        bool store_ready = store_io_has_completions(w->store, w->worker_id);
        if (sink_ready || store_ready) {
            __atomic_store_n(&w->in_epoll, 0u, __ATOMIC_RELAXED);
            now = worker_refresh_now(w);
            if (store_ready) {
                (void)reap_completed_store_jobs(w, now, true);
            }
            if (sink_ready) {
                (void)reap_completed_sink_batches(w, worker_refresh_now(w), true);
            }
            continue;
        }

        uint64_t timeout_ns = compute_epoll_timeout_ns(w, now);
        TRACE_BEGIN(t_ep);
        int nfds = worker_epoll_wait(w, events, 8, timeout_ns);
        TRACE_END(TRACE_STAGE_EPOLL_WAIT, t_ep, (nfds > 0) ? (uint32_t)nfds : 0u);
        __atomic_store_n(&w->in_epoll, 0u, __ATOMIC_RELAXED);
        if (nfds < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (nfds == 0) {
            continue;
        }

        bool has_udp = false;
        bool has_sink_done = false;
        bool has_store_done = false;
        for (int ei = 0; ei < nfds; ei++) {
            if (w->reload_wake_fd >= 0 && events[ei].data.fd == w->reload_wake_fd) {
                char drain_buf[64];
                while (read(w->reload_wake_fd, drain_buf, sizeof(drain_buf)) > 0) {
                }
                refresh_worker_manifest(w);
            } else if (w->sink_wake_efd >= 0 && events[ei].data.fd == w->sink_wake_efd) {
                drain_sink_wake_efd(w->sink_wake_efd);
                has_sink_done = true;
            } else if (w->store_wake_efd >= 0 && events[ei].data.fd == w->store_wake_efd) {
                drain_sink_wake_efd(w->store_wake_efd);
                has_store_done = true;
            } else if (events[ei].data.fd == w->udp_fd) {
                has_udp = true;
            }
        }

        now = worker_refresh_now(w);
        if (has_store_done) {
            (void)reap_completed_store_jobs(w, now, !has_udp && !has_sink_done);
        }
        if (has_sink_done) {
            (void)reap_completed_sink_batches(w, now, !has_udp);
        }
        if (!has_udp) {
            continue;
        }

        for (uint32_t pass = 0u; pass < 16u && *w->stop_flag == 0; pass++) {
            if (!drain_rx_socket(w, &now, pass > 0u)) {
                break;
            }
            if (w->timer_heap_len > 0u && w->timer_heap[0].expiry_ns <= now) {
                now = worker_refresh_now(w);
                process_expired_timers(w, now);
                if (w->dirty_count > 0u) {
                    flush_all_dirty(w, now);
                }
            }
        }
        (void)reap_completed_store_jobs(w, worker_refresh_now(w), true);
        if (w->async_sinks) {
            (void)reap_completed_sink_batches(w, worker_refresh_now(w), true);
        }
    }

    store_io_unregister_worker(w->store, w->worker_id);
    if (w->store_wake_efd >= 0) {
        (void)close(w->store_wake_efd);
        w->store_wake_efd = -1;
    }

    if (w->async_sinks) {
        submit_current_async_sink_batch(w, true);
        while (w->in_flight_batch_mask != 0u) {
            wait_for_any_sink_batch_done(w, true);
        }
        if (w->sink_wake_efd >= 0) {
            (void)close(w->sink_wake_efd);
            w->sink_wake_efd = -1;
        }
    } else {
        (void)sink_flush_all(&w->sinks);
        sink_writer_close(&w->sinks);
    }

    for (uint32_t i = 0u; i < w->conn_alloc_count; i++) {
        if (w->conns[i].state != TR_CONN_FREE) {
            destroy_conn_slot(w, &w->conns[i]);
        }
    }

    if (w->ssl_ctx != NULL) {
        wolfSSL_CTX_free(w->ssl_ctx);
        w->ssl_ctx = NULL;
    }
    if (w->epoll_fd >= 0) {
        (void)close(w->epoll_fd);
        w->epoll_fd = -1;
    }
    if (w->udp_fd >= 0) {
        (void)close(w->udp_fd);
        w->udp_fd = -1;
    }

    return NULL;
}

static bool probe_udp_gso(int fd)
{
#ifdef __linux__
    int val = 0;
    socklen_t len = (socklen_t)sizeof(val);
    return getsockopt(fd, SOL_UDP, UDP_SEGMENT, &val, &len) == 0;
#else
    (void)fd;
    return false;
#endif
}

static bool attach_reuseport_cbpf(int fd, uint32_t worker_count)
{
#ifdef __linux__
    if (worker_count <= 1u || worker_count > 256u) {
        return false;
    }
    /*
     * Classic BPF QUIC DCID router (base offset 0 = UDP payload):
     * - Long Header (pkt[0] & 0x80): if dcid_len (pkt[5]) > 0, route pkt[6] % N
     * - Short Header (!(pkt[0] & 0x80)): route pkt[1] % N (server SCID[0])
     * - Short/malformed (< 7 bytes) or zero-len DCID: route worker 0
     */
    struct sock_filter code[] = {
        BPF_STMT((uint16_t)(BPF_LD | BPF_W | BPF_LEN), 0u),
        BPF_JUMP((uint16_t)(BPF_JMP | BPF_JGE | BPF_K), 7u, 0u, 9u),
        BPF_STMT((uint16_t)(BPF_LD | BPF_B | BPF_ABS), 0u),
        BPF_JUMP((uint16_t)(BPF_JMP | BPF_JSET | BPF_K), 0x80u, 0u, 4u),
        BPF_STMT((uint16_t)(BPF_LD | BPF_B | BPF_ABS), 5u),
        BPF_JUMP((uint16_t)(BPF_JMP | BPF_JEQ | BPF_K), 0u, 5u, 0u),
        BPF_STMT((uint16_t)(BPF_LD | BPF_B | BPF_ABS), 6u),
        BPF_STMT((uint16_t)(BPF_JMP | BPF_JA), 1u),
        BPF_STMT((uint16_t)(BPF_LD | BPF_B | BPF_ABS), 1u),
        BPF_STMT((uint16_t)(BPF_ALU | BPF_MOD | BPF_K), worker_count),
        BPF_STMT((uint16_t)(BPF_RET | BPF_A), 0u),
        BPF_STMT((uint16_t)(BPF_RET | BPF_K), 0u),
    };
    struct sock_fprog prog;
    prog.len = (unsigned short)(sizeof(code) / sizeof(code[0]));
    prog.filter = code;
    return setsockopt(fd, SOL_SOCKET, SO_ATTACH_REUSEPORT_CBPF,
                      &prog, (socklen_t)sizeof(prog)) == 0;
#else
    (void)fd;
    (void)worker_count;
    return false;
#endif
}

static void cleanup_workers_before_run(tr_worker_t *workers, uint32_t count)
{
    for (uint32_t i = 0u; i < count; i++) {
        tr_worker_t *w = &workers[i];
        if (!w->async_sinks) {
            sink_writer_close(&w->sinks);
        }
        if (w->sink_wake_efd >= 0) {
            (void)close(w->sink_wake_efd);
            w->sink_wake_efd = -1;
        }
        if (w->store_wake_efd >= 0) {
            (void)close(w->store_wake_efd);
            w->store_wake_efd = -1;
        }
        if (w->ssl_ctx != NULL) {
            wolfSSL_CTX_free(w->ssl_ctx);
            w->ssl_ctx = NULL;
        }
        if (w->epoll_fd >= 0) {
            (void)close(w->epoll_fd);
            w->epoll_fd = -1;
        }
        if (w->udp_fd >= 0) {
            (void)close(w->udp_fd);
            w->udp_fd = -1;
        }
    }
}

int transport_run(const transport_deps_t *deps)
{
    if (deps == NULL || deps->cfg == NULL || deps->manifest == NULL ||
        deps->store == NULL || deps->stop_flag == NULL) {
        return -1;
    }

    const server_config_t *cfg = deps->cfg;
    uint32_t worker_count = cfg->worker_count;
    if (worker_count == 0u || worker_count > TR_MAX_WORKERS) {
        return -1;
    }

    (void)wolfSSL_SetAllocators(alloc_pool_malloc, alloc_pool_free, alloc_pool_realloc);

    if (wolfSSL_Init() != WOLFSSL_SUCCESS) {
        (void)fprintf(stderr, "transport: wolfSSL_Init failed\n");
        return -1;
    }

#ifdef WC_RNG_SEED_CB
    /* wolfSSL_Init() resets seedCb to wc_GenerateSeed; install ours after init. */
    (void)wc_SetSeed_Cb(tr_wolfssl_seed_cb);
#endif

    bool async_sinks = false;
    if (sink_async_start(cfg->sink_dir, worker_count, &async_sinks) != 0) {
        (void)fprintf(stderr, "transport: failed to initialize async sink writers in %s\n",
                      cfg->sink_dir);
        (void)wolfSSL_Cleanup();
        return -1;
    }

    uint32_t fallback_cpu = 0u;
    const uint32_t *cpu_ids = (cfg->cpu_ids != NULL && cfg->cpu_count > 0u)
                                  ? cfg->cpu_ids
                                  : &fallback_cpu;
    uint32_t cpu_count = (cfg->cpu_ids != NULL && cfg->cpu_count > 0u)
                             ? cfg->cpu_count
                             : 1u;

    tr_worker_t *workers = (tr_worker_t *)alloc_aligned(
        (size_t)worker_count * sizeof(tr_worker_t), 64u);
    pthread_t *threads = (pthread_t *)alloc_aligned(
        (size_t)worker_count * sizeof(pthread_t), 64u);
    if (workers == NULL || threads == NULL) {
        (void)fprintf(stderr, "transport: failed to allocate worker descriptors\n");
        sink_async_stop();
        (void)wolfSSL_Cleanup();
        return -1;
    }
    (void)memset(workers, 0, (size_t)worker_count * sizeof(tr_worker_t));

    size_t cap = alloc_capacity_bytes();
    size_t used = alloc_used_bytes();
    size_t avail = (cap > used) ? (cap - used) : 0u;
    size_t budget_per_worker = ((avail * 3u) / 4u) / (size_t)worker_count;

    for (uint32_t i = 0u; i < worker_count; i++) {
        tr_worker_t *w = &workers[i];
        w->worker_id = i;
        w->worker_count = worker_count;
        w->async_sinks = async_sinks;
        w->worker_fastmod_c = (worker_count > 1u)
                                  ? (uint32_t)((UINT64_C(0x100000000) / (uint64_t)worker_count) + 1u)
                                  : 0u;
        w->cpu_id = cpu_ids[i % cpu_count];
        w->cfg = cfg;
        w->manifest = deps->manifest;
        w->store = deps->store;
        w->stop_flag = deps->stop_flag;
        w->reload_flag = deps->reload_flag;
        w->active_manifest = deps->active_manifest;
        w->reload_fn = deps->reload_fn;
        w->reload_ctx = deps->reload_ctx;
        w->udp_fd = -1;
        w->epoll_fd = -1;
        w->reload_wake_fd = (i == 0u) ? deps->reload_wake_fd : -1;
        w->sink_wake_efd = -1;
        w->store_wake_efd = -1;

        uint8_t seed_bytes[16];
        if (fill_secure_random(seed_bytes, sizeof(seed_bytes)) != 0 ||
            fill_secure_random(w->static_secret, sizeof(w->static_secret)) != 0) {
            cleanup_workers_before_run(workers, i + 1u);
            sink_async_stop();
            (void)wolfSSL_Cleanup();
            return -1;
        }
        (void)memcpy(&w->rng_state, seed_bytes, sizeof(w->rng_state));
        if (w->rng_state == 0u) {
            w->rng_state = (uint64_t)i + 0x9e3779b97f4a7c15ULL;
        }
        w->scid_xor = (uint16_t)(((uint32_t)seed_bytes[8] | ((uint32_t)seed_bytes[9] << 8)) ^
                                 (i * 0x9e37u));

        w->ssl_ctx = create_ssl_ctx(cfg);
        if (w->ssl_ctx == NULL) {
            cleanup_workers_before_run(workers, i + 1u);
            sink_async_stop();
            (void)wolfSSL_Cleanup();
            return -1;
        }

        w->udp_fd = create_udp_socket(cfg->port, &w->local_addr);
        w->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
        if (w->udp_fd < 0 || w->epoll_fd < 0) {
            cleanup_workers_before_run(workers, i + 1u);
            sink_async_stop();
            (void)wolfSSL_Cleanup();
            return -1;
        }
        w->gso_enabled = probe_udp_gso(w->udp_fd);
#if defined(__linux__) && defined(UDP_GRO)
        {
            int gro_on = 1;
            w->gro_enabled = (setsockopt(w->udp_fd, IPPROTO_UDP, UDP_GRO,
                                         &gro_on, (socklen_t)sizeof(gro_on)) == 0);
        }
#else
        w->gro_enabled = false;
#endif

        struct epoll_event ev;
        (void)memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.fd = w->udp_fd;
        if (epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->udp_fd, &ev) != 0) {
            cleanup_workers_before_run(workers, i + 1u);
            sink_async_stop();
            (void)wolfSSL_Cleanup();
            return -1;
        }
        if (w->reload_wake_fd >= 0) {
            struct epoll_event rev;
            (void)memset(&rev, 0, sizeof(rev));
            rev.events = EPOLLIN;
            rev.data.fd = w->reload_wake_fd;
            (void)epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->reload_wake_fd, &rev);
        }
#ifdef __linux__
        w->store_wake_efd = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
        if (w->store_wake_efd >= 0) {
            struct epoll_event stev;
            (void)memset(&stev, 0, sizeof(stev));
            stev.events = EPOLLIN;
            stev.data.fd = w->store_wake_efd;
            if (epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->store_wake_efd, &stev) != 0) {
                (void)close(w->store_wake_efd);
                w->store_wake_efd = -1;
            }
        }
        if (w->async_sinks) {
            w->sink_wake_efd = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
            if (w->sink_wake_efd < 0) {
                cleanup_workers_before_run(workers, i + 1u);
                sink_async_stop();
                (void)wolfSSL_Cleanup();
                return -1;
            }
            struct epoll_event sev;
            (void)memset(&sev, 0, sizeof(sev));
            sev.events = EPOLLIN;
            sev.data.fd = w->sink_wake_efd;
            if (epoll_ctl(w->epoll_fd, EPOLL_CTL_ADD, w->sink_wake_efd, &sev) != 0) {
                cleanup_workers_before_run(workers, i + 1u);
                sink_async_stop();
                (void)wolfSSL_Cleanup();
                return -1;
            }
        }
#endif

        if (init_worker_pools(w, budget_per_worker) != 0) {
            (void)fprintf(stderr, "transport: failed to init worker %u pools\n",
                          (unsigned int)i);
            cleanup_workers_before_run(workers, i + 1u);
            sink_async_stop();
            (void)wolfSSL_Cleanup();
            return -1;
        }
    }

    bool cbpf_ok = attach_reuseport_cbpf(workers[0].udp_fd, worker_count);

    (void)fprintf(stderr,
                  "transport: listening udp 0.0.0.0:%u workers=%u cbpf=%s gso=%s async_sinks=%s arena_used_mib=%zu/%zu\n",
                  (unsigned int)cfg->port,
                  (unsigned int)worker_count,
                  cbpf_ok ? "on" : "off",
                  workers[0].gso_enabled ? "on" : "off",
                  async_sinks ? "on" : "off",
                  alloc_used_bytes() / (1024u * 1024u),
                  alloc_capacity_bytes() / (1024u * 1024u));

    uint32_t spawned = 0u;
    for (uint32_t i = 0u; i < worker_count; i++) {
        if (pthread_create(&threads[i], NULL, worker_thread_main, &workers[i]) != 0) {
            *deps->stop_flag = 1;
            break;
        }
        spawned++;
    }

    for (uint32_t i = 0u; i < spawned; i++) {
        (void)pthread_join(threads[i], NULL);
    }

    if (spawned < worker_count) {
        cleanup_workers_before_run(workers + spawned, worker_count - spawned);
    }

    sink_async_stop();
    (void)wolfSSL_Cleanup();
    return (spawned == worker_count) ? 0 : -1;
}
