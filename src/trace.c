#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "trace.h"

#ifdef PROFILE_TRACE

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TRACE_MAX_WORKERS 64u
#define TRACE_RING_CAP 16384u
#define TRACE_RING_MASK (TRACE_RING_CAP - 1u)
#define TRACE_STARTUP_RING_CAP 256u
#define TRACE_HIST_BUCKETS 160u
#define TRACE_MAX_MODELS 128u
#define TRACE_OUT_BUF_CAP 8192u

#define TRACE_MODEL_EMPTY 0u
#define TRACE_MODEL_CLAIMING 1u
#define TRACE_MODEL_READY 2u

typedef struct trace_event {
    uint64_t ts_ns;
    uint64_t dur_ns;
    uint16_t stage;
    uint16_t reserved;
    uint32_t arg;
} trace_event_t;

typedef struct trace_startup_event {
    uint64_t ts_ns;
    uint64_t dur_ns;
    uint32_t tid_label_id;
    uint32_t arg;
    uint32_t stage;
    uint32_t ready;
} trace_startup_event_t;

typedef struct trace_hist {
    uint64_t count;
    uint64_t total_ns;
    uint64_t max_ns;
    uint64_t arg_sum;
    uint32_t arg_max;
    uint32_t reserved;
    uint64_t buckets[TRACE_HIST_BUCKETS];
} trace_hist_t;

typedef struct trace_worker_state {
    uint32_t active;
    uint32_t tid_label_id;
    char thread_name[32];
    uint64_t write_idx;
    trace_hist_t stages[TRACE_STAGE_COUNT];
    trace_hist_t models[TRACE_MAX_MODELS];
    trace_event_t ring[TRACE_RING_CAP];
} trace_worker_state_t;

typedef struct trace_model_meta {
    uint32_t state;
    uint32_t name_len;
    char name[64];
} trace_model_meta_t;

static const char *const k_stage_names[TRACE_STAGE_COUNT] = {
    "startup_manifest",
    "startup_store",
    "startup_model_load",
    "startup_model_compile",
    "epoll_wait",
    "rx_recvmmsg",
    "rx_quic_h3",
    "json_parse",
    "store_hit",
    "store_precomp",
    "store_cold_pread",
    "gbdt_infer",
    "resp_format",
    "sink_stage",
    "sink_flush",
    "sink_futex_wait",
    "sink_write_io",
    "sink_writev_io",
    "tx_flush_dirty",
    "timer_expire",
    "req_total"
};

static const char *const k_stage_cats[TRACE_STAGE_COUNT] = {
    "startup",
    "startup",
    "startup",
    "startup",
    "offcpu",
    "net",
    "quic",
    "cpu",
    "store",
    "store",
    "offcpu",
    "infer",
    "cpu",
    "sink",
    "sink",
    "offcpu",
    "offcpu",
    "offcpu",
    "net",
    "quic",
    "req"
};

/* Pure static BSS storage: zero heap allocations, lazily paged per active worker. */
static _Alignas(64) trace_worker_state_t g_trace_workers[TRACE_MAX_WORKERS];
static _Alignas(64) trace_model_meta_t g_trace_models[TRACE_MAX_MODELS];
static _Alignas(64) trace_startup_event_t g_startup_events[TRACE_STARTUP_RING_CAP];
static uint32_t g_startup_count = 0u;
static uint32_t g_trace_next_slot = 0u;
static uint64_t g_trace_t0_ns = 0u;
static _Thread_local int32_t tls_trace_slot = -1;

static uint64_t raw_mono_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static bool is_startup_stage(uint32_t stage)
{
    return stage <= (uint32_t)TRACE_STAGE_STARTUP_MODEL_COMPILE;
}

static uint32_t hist_bucket_index(uint64_t dur_ns)
{
    /*
     * 4 linear sub-buckets per power of two:
     *   0..15 ns -> buckets 0..15 (1 ns resolution)
     *   2^k .. 2^(k+1)-1 -> 4 sub-buckets starting at 16 + 4*(k-4)
     * With 160 buckets, bucket 159 covers 2^39..2^40 ns (~1,099.5 seconds),
     * handling Phase 1 100ms p99 SLOs and Phase 2 120s startup spans without clamping.
     */
    if (dur_ns < 16u) {
        return (uint32_t)dur_ns;
    }
    unsigned int lz = (unsigned int)__builtin_clzll(dur_ns);
    uint32_t msb = 63u - lz;
    uint32_t shift = msb - 2u;
    uint32_t sub = (uint32_t)((dur_ns >> shift) & 3u);
    uint32_t idx = 16u + ((msb - 4u) * 4u) + sub;
    if (idx >= TRACE_HIST_BUCKETS) {
        idx = TRACE_HIST_BUCKETS - 1u;
    }
    return idx;
}

static uint64_t hist_bucket_upper_ns(uint32_t idx)
{
    if (idx < 16u) {
        return (uint64_t)idx + 1u;
    }
    uint32_t off = idx - 16u;
    uint32_t msb = 4u + (off / 4u);
    uint32_t sub = off & 3u;
    uint32_t shift = msb - 2u;
    uint64_t base = ((uint64_t)4u + (uint64_t)sub) << shift;
    uint64_t step = 1ULL << shift;
    return base + step;
}

static void hist_add(trace_hist_t *h, uint64_t dur_ns, uint32_t arg)
{
    h->count++;
    h->total_ns += dur_ns;
    if (dur_ns > h->max_ns) {
        h->max_ns = dur_ns;
    }
    h->arg_sum += (uint64_t)arg;
    if (arg > h->arg_max) {
        h->arg_max = arg;
    }
    h->buckets[hist_bucket_index(dur_ns)]++;
}

static void hist_merge(trace_hist_t *dst, const trace_hist_t *src)
{
    dst->count += src->count;
    dst->total_ns += src->total_ns;
    if (src->max_ns > dst->max_ns) {
        dst->max_ns = src->max_ns;
    }
    dst->arg_sum += src->arg_sum;
    if (src->arg_max > dst->arg_max) {
        dst->arg_max = src->arg_max;
    }
    for (uint32_t i = 0u; i < TRACE_HIST_BUCKETS; i++) {
        dst->buckets[i] += src->buckets[i];
    }
}

static double hist_quantile_us(const trace_hist_t *h, double q)
{
    if (h->count == 0u) {
        return 0.0;
    }
    if (h->count == 1u) {
        return (double)h->max_ns / 1000.0;
    }
    double target_f = q * (double)h->count;
    uint64_t target = (target_f < 1.0) ? 1u : (uint64_t)target_f;
    if (target > h->count) {
        target = h->count;
    }
    uint64_t acc = 0u;
    for (uint32_t i = 0u; i < TRACE_HIST_BUCKETS; i++) {
        acc += h->buckets[i];
        if (acc >= target) {
            if (i == TRACE_HIST_BUCKETS - 1u) {
                return (double)h->max_ns / 1000.0;
            }
            uint64_t up = hist_bucket_upper_ns(i);
            if (up > h->max_ns && h->max_ns > 0u) {
                up = h->max_ns;
            }
            return (double)up / 1000.0;
        }
    }
    return (double)h->max_ns / 1000.0;
}

static trace_worker_state_t *trace_get_slot(void)
{
    int32_t slot = tls_trace_slot;
    if (slot < 0) {
        uint32_t claimed = __atomic_fetch_add(&g_trace_next_slot, 1u, __ATOMIC_RELAXED);
        if (claimed >= TRACE_MAX_WORKERS) {
            tls_trace_slot = (int32_t)TRACE_MAX_WORKERS;
            return NULL;
        }
        slot = (int32_t)claimed;
        tls_trace_slot = slot;
        trace_worker_state_t *ws = &g_trace_workers[(uint32_t)slot];
        ws->tid_label_id = (uint32_t)slot + 1u;
        if (ws->thread_name[0] == '\0') {
            (void)snprintf(ws->thread_name, sizeof(ws->thread_name), "thread-%u",
                           (unsigned int)slot);
        }
        __atomic_store_n(&ws->active, 1u, __ATOMIC_RELEASE);
        return ws;
    }
    if ((uint32_t)slot >= TRACE_MAX_WORKERS) {
        return NULL;
    }
    return &g_trace_workers[(uint32_t)slot];
}

typedef struct fd_writer {
    int fd;
    size_t len;
    char buf[TRACE_OUT_BUF_CAP];
} fd_writer_t;

static void writer_flush(fd_writer_t *w)
{
    size_t off = 0u;
    while (off < w->len) {
        ssize_t n = write(w->fd, w->buf + off, w->len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
    w->len = 0u;
}

static void writer_append(fd_writer_t *w, const char *s, size_t n)
{
    if (n >= TRACE_OUT_BUF_CAP) {
        writer_flush(w);
        size_t off = 0u;
        while (off < n) {
            ssize_t r = write(w->fd, s + off, n - off);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (r == 0) {
                break;
            }
            off += (size_t)r;
        }
        return;
    }
    if (w->len + n > TRACE_OUT_BUF_CAP) {
        writer_flush(w);
    }
    (void)memcpy(w->buf + w->len, s, n);
    w->len += n;
}

static void writer_cstr(fd_writer_t *w, const char *s)
{
    writer_append(w, s, strlen(s));
}

void trace_init(void)
{
    g_trace_t0_ns = raw_mono_ns();
    __atomic_store_n(&g_trace_next_slot, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_startup_count, 0u, __ATOMIC_RELAXED);
    tls_trace_slot = -1;
    trace_register_thread(0u, "main");
}

void trace_register_thread(uint32_t slot_hint, const char *name)
{
    (void)slot_hint;
    trace_worker_state_t *ws = trace_get_slot();
    if (ws == NULL || name == NULL) {
        return;
    }
    (void)snprintf(ws->thread_name, sizeof(ws->thread_name), "%s", name);
}

uint64_t trace_now_ns(void)
{
    uint64_t now = raw_mono_ns();
    if (g_trace_t0_ns == 0u) {
        g_trace_t0_ns = now;
    }
    return (now >= g_trace_t0_ns) ? (now - g_trace_t0_ns) : 0u;
}

void trace_record_span(trace_stage_t stage, uint64_t start_ns, uint64_t end_ns, uint32_t arg)
{
    if ((uint32_t)stage >= (uint32_t)TRACE_STAGE_COUNT) {
        return;
    }
    trace_worker_state_t *ws = trace_get_slot();
    if (ws == NULL) {
        return;
    }
    uint64_t dur = (end_ns >= start_ns) ? (end_ns - start_ns) : 0u;
    hist_add(&ws->stages[(uint32_t)stage], dur, arg);

    if (is_startup_stage((uint32_t)stage)) {
        uint32_t sidx = __atomic_fetch_add(&g_startup_count, 1u, __ATOMIC_RELAXED);
        if (sidx < TRACE_STARTUP_RING_CAP) {
            trace_startup_event_t *sev = &g_startup_events[sidx];
            sev->ts_ns = start_ns;
            sev->dur_ns = dur;
            sev->tid_label_id = ws->tid_label_id;
            sev->arg = arg;
            sev->stage = (uint32_t)stage;
            __atomic_store_n(&sev->ready, 1u, __ATOMIC_RELEASE);
        }
        return;
    }

    uint64_t idx = ws->write_idx;
    ws->write_idx = idx + 1u;
    trace_event_t *ev = &ws->ring[idx & TRACE_RING_MASK];
    ev->ts_ns = start_ns;
    ev->dur_ns = dur;
    ev->stage = (uint16_t)stage;
    ev->reserved = 0u;
    ev->arg = arg;
}

void trace_record_model(uint32_t model_idx, const char *model_name, size_t name_len,
                        uint64_t dur_ns)
{
    if (model_idx >= TRACE_MAX_MODELS) {
        return;
    }
    trace_worker_state_t *ws = trace_get_slot();
    if (ws == NULL) {
        return;
    }
    trace_model_meta_t *meta = &g_trace_models[model_idx];
    if (__atomic_load_n(&meta->state, __ATOMIC_ACQUIRE) == TRACE_MODEL_EMPTY &&
        model_name != NULL) {
        uint32_t expected = TRACE_MODEL_EMPTY;
        if (__atomic_compare_exchange_n(&meta->state, &expected, TRACE_MODEL_CLAIMING,
                                        false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            size_t copy_len = (name_len < sizeof(meta->name) - 1u)
                                  ? name_len
                                  : (sizeof(meta->name) - 1u);
            (void)memcpy(meta->name, model_name, copy_len);
            meta->name[copy_len] = '\0';
            meta->name_len = (uint32_t)copy_len;
            __atomic_store_n(&meta->state, TRACE_MODEL_READY, __ATOMIC_RELEASE);
        }
    }
    hist_add(&ws->models[model_idx], dur_ns, 0u);
}

void trace_record_model_key(const char *family, size_t family_len,
                            const char *version, size_t version_len,
                            uint64_t dur_ns)
{
    if (family == NULL || version == NULL) {
        return;
    }
    trace_worker_state_t *ws = trace_get_slot();
    if (ws == NULL) {
        return;
    }

    char key[64];
    size_t pos = 0u;
    size_t max_len = sizeof(key) - 1u;
    size_t flen = (family_len < max_len) ? family_len : max_len;
    if (flen > 0u) {
        (void)memcpy(key, family, flen);
        pos = flen;
    }
    if (pos < max_len) {
        key[pos] = '/';
        pos++;
    }
    size_t rem = max_len - pos;
    size_t vlen = (version_len < rem) ? version_len : rem;
    if (vlen > 0u) {
        (void)memcpy(key + pos, version, vlen);
        pos += vlen;
    }
    key[pos] = '\0';

    uint32_t h = 2166136261u;
    for (size_t i = 0u; i < pos; i++) {
        h ^= (uint8_t)key[i];
        h *= 16777619u;
    }

    uint32_t base = h & (TRACE_MAX_MODELS - 1u);
    for (uint32_t probe = 0u; probe < TRACE_MAX_MODELS; probe++) {
        uint32_t slot = (base + probe) & (TRACE_MAX_MODELS - 1u);
        trace_model_meta_t *meta = &g_trace_models[slot];
        uint32_t st = __atomic_load_n(&meta->state, __ATOMIC_ACQUIRE);
        if (st == TRACE_MODEL_READY) {
            if ((size_t)meta->name_len == pos && memcmp(meta->name, key, pos) == 0) {
                hist_add(&ws->models[slot], dur_ns, 0u);
                return;
            }
            continue;
        }
        if (st == TRACE_MODEL_EMPTY) {
            uint32_t expected = TRACE_MODEL_EMPTY;
            if (__atomic_compare_exchange_n(&meta->state, &expected, TRACE_MODEL_CLAIMING,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                (void)memcpy(meta->name, key, pos + 1u);
                meta->name_len = (uint32_t)pos;
                __atomic_store_n(&meta->state, TRACE_MODEL_READY, __ATOMIC_RELEASE);
                hist_add(&ws->models[slot], dur_ns, 0u);
                return;
            }
            st = expected;
        }
        while (st == TRACE_MODEL_CLAIMING) {
            st = __atomic_load_n(&meta->state, __ATOMIC_ACQUIRE);
        }
        if (st == TRACE_MODEL_READY &&
            (size_t)meta->name_len == pos && memcmp(meta->name, key, pos) == 0) {
            hist_add(&ws->models[slot], dur_ns, 0u);
            return;
        }
    }
}

static void dump_perfetto_json(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return;
    }
    fd_writer_t w;
    w.fd = fd;
    w.len = 0u;

    writer_cstr(&w, "{\"traceEvents\":[\n");
    bool first = true;
    char line[384];

    for (uint32_t s = 0u; s < TRACE_MAX_WORKERS; s++) {
        trace_worker_state_t *ws = &g_trace_workers[s];
        if (__atomic_load_n(&ws->active, __ATOMIC_ACQUIRE) == 0u) {
            continue;
        }
        int n = snprintf(line, sizeof(line),
                         "%s{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":%u,"
                         "\"args\":{\"name\":\"%s\"}}\n",
                         first ? "" : ",",
                         (unsigned int)ws->tid_label_id,
                         ws->thread_name);
        if (n > 0) {
            writer_append(&w, line, (size_t)n);
            first = false;
        }
    }

    uint32_t scount = __atomic_load_n(&g_startup_count, __ATOMIC_ACQUIRE);
    if (scount > TRACE_STARTUP_RING_CAP) {
        scount = TRACE_STARTUP_RING_CAP;
    }
    for (uint32_t i = 0u; i < scount; i++) {
        const trace_startup_event_t *sev = &g_startup_events[i];
        if (__atomic_load_n(&sev->ready, __ATOMIC_ACQUIRE) == 0u ||
            sev->stage >= (uint32_t)TRACE_STAGE_COUNT) {
            continue;
        }
        double ts_us = (double)sev->ts_ns / 1000.0;
        double dur_us = (double)sev->dur_ns / 1000.0;
        int n = snprintf(line, sizeof(line),
                         "%s{\"name\":\"%s\",\"cat\":\"%s\",\"ph\":\"X\",\"pid\":1,"
                         "\"tid\":%u,\"ts\":%.3f,\"dur\":%.3f,\"args\":{\"arg\":%u}}\n",
                         first ? "" : ",",
                         k_stage_names[sev->stage],
                         k_stage_cats[sev->stage],
                         (unsigned int)sev->tid_label_id,
                         ts_us,
                         dur_us,
                         (unsigned int)sev->arg);
        if (n > 0) {
            writer_append(&w, line, (size_t)n);
            first = false;
        }
    }

    for (uint32_t s = 0u; s < TRACE_MAX_WORKERS; s++) {
        trace_worker_state_t *ws = &g_trace_workers[s];
        if (__atomic_load_n(&ws->active, __ATOMIC_ACQUIRE) == 0u) {
            continue;
        }
        uint64_t total_written = ws->write_idx;
        uint64_t count = (total_written < TRACE_RING_CAP) ? total_written : TRACE_RING_CAP;
        uint64_t start_idx = total_written - count;
        for (uint64_t i = 0u; i < count; i++) {
            const trace_event_t *ev = &ws->ring[(start_idx + i) & TRACE_RING_MASK];
            if (ev->stage >= (uint16_t)TRACE_STAGE_COUNT) {
                continue;
            }
            double ts_us = (double)ev->ts_ns / 1000.0;
            double dur_us = (double)ev->dur_ns / 1000.0;
            int n = snprintf(line, sizeof(line),
                             "%s{\"name\":\"%s\",\"cat\":\"%s\",\"ph\":\"X\",\"pid\":1,"
                             "\"tid\":%u,\"ts\":%.3f,\"dur\":%.3f,\"args\":{\"arg\":%u}}\n",
                             first ? "" : ",",
                             k_stage_names[ev->stage],
                             k_stage_cats[ev->stage],
                             (unsigned int)ws->tid_label_id,
                             ts_us,
                             dur_us,
                             (unsigned int)ev->arg);
            if (n > 0) {
                writer_append(&w, line, (size_t)n);
                first = false;
            }
        }
    }

    writer_cstr(&w, "],\"displayTimeUnit\":\"us\"}\n");
    writer_flush(&w);
    (void)close(fd);
}

static void dump_summary_json(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return;
    }
    fd_writer_t w;
    w.fd = fd;
    w.len = 0u;

    static trace_hist_t merged_stages[TRACE_STAGE_COUNT];
    (void)memset(merged_stages, 0, sizeof(merged_stages));
    static trace_hist_t merged_models[TRACE_MAX_MODELS];
    (void)memset(merged_models, 0, sizeof(merged_models));

    uint32_t active_threads = 0u;
    for (uint32_t s = 0u; s < TRACE_MAX_WORKERS; s++) {
        trace_worker_state_t *ws = &g_trace_workers[s];
        if (__atomic_load_n(&ws->active, __ATOMIC_ACQUIRE) == 0u) {
            continue;
        }
        active_threads++;
        for (uint32_t st = 0u; st < (uint32_t)TRACE_STAGE_COUNT; st++) {
            hist_merge(&merged_stages[st], &ws->stages[st]);
        }
        for (uint32_t mi = 0u; mi < TRACE_MAX_MODELS; mi++) {
            hist_merge(&merged_models[mi], &ws->models[mi]);
        }
    }

    char line[512];
    int n = snprintf(line, sizeof(line),
                     "{\n  \"active_threads\": %u,\n  \"stages\": [\n",
                     (unsigned int)active_threads);
    if (n > 0) {
        writer_append(&w, line, (size_t)n);
    }

    bool first_st = true;
    for (uint32_t st = 0u; st < (uint32_t)TRACE_STAGE_COUNT; st++) {
        const trace_hist_t *h = &merged_stages[st];
        if (h->count == 0u) {
            continue;
        }
        double total_us = (double)h->total_ns / 1000.0;
        double avg_us = total_us / (double)h->count;
        double p50 = hist_quantile_us(h, 0.50);
        double p95 = hist_quantile_us(h, 0.95);
        double p99 = hist_quantile_us(h, 0.99);
        double max_us = (double)h->max_ns / 1000.0;
        double arg_avg = (double)h->arg_sum / (double)h->count;
        n = snprintf(line, sizeof(line),
                     "    %s{\"name\":\"%s\",\"cat\":\"%s\",\"count\":%llu,"
                     "\"total_us\":%.3f,\"avg_us\":%.3f,\"p50_us\":%.3f,"
                     "\"p95_us\":%.3f,\"p99_us\":%.3f,\"max_us\":%.3f,"
                     "\"arg_avg\":%.2f,\"arg_max\":%u}\n",
                     first_st ? "" : ",",
                     k_stage_names[st],
                     k_stage_cats[st],
                     (unsigned long long)h->count,
                     total_us,
                     avg_us,
                     p50,
                     p95,
                     p99,
                     max_us,
                     arg_avg,
                     (unsigned int)h->arg_max);
        if (n > 0) {
            writer_append(&w, line, (size_t)n);
            first_st = false;
        }
    }

    writer_cstr(&w, "  ],\n  \"workers\": [\n");
    bool first_w = true;
    for (uint32_t s = 0u; s < TRACE_MAX_WORKERS; s++) {
        const trace_worker_state_t *ws = &g_trace_workers[s];
        if (__atomic_load_n(&ws->active, __ATOMIC_ACQUIRE) == 0u) {
            continue;
        }
        /* Disjoint top-level worker loop stages: active vs epoll_wait idle. */
        uint64_t active_ns = ws->stages[TRACE_STAGE_RX_RECVMMSG].total_ns +
                             ws->stages[TRACE_STAGE_RX_QUIC_H3].total_ns +
                             ws->stages[TRACE_STAGE_SINK_FLUSH].total_ns +
                             ws->stages[TRACE_STAGE_TX_FLUSH_DIRTY].total_ns +
                             ws->stages[TRACE_STAGE_TIMER_EXPIRE].total_ns;
        uint64_t idle_ns = ws->stages[TRACE_STAGE_EPOLL_WAIT].total_ns;
        uint64_t total_ns = active_ns + idle_ns;
        uint64_t req_cnt = ws->stages[TRACE_STAGE_REQ_TOTAL].count;
        if (total_ns == 0u && req_cnt == 0u) {
            continue;
        }
        double active_us = (double)active_ns / 1000.0;
        double idle_us = (double)idle_ns / 1000.0;
        double total_us = (double)total_ns / 1000.0;
        double active_pct = (total_ns > 0u) ? (100.0 * (double)active_ns / (double)total_ns) : 0.0;
        double req_us = (double)ws->stages[TRACE_STAGE_REQ_TOTAL].total_ns / 1000.0;
        double rx_quic_us = (double)ws->stages[TRACE_STAGE_RX_QUIC_H3].total_ns / 1000.0;
        double sink_flush_us = (double)ws->stages[TRACE_STAGE_SINK_FLUSH].total_ns / 1000.0;
        double tx_flush_us = (double)ws->stages[TRACE_STAGE_TX_FLUSH_DIRTY].total_ns / 1000.0;
        double gbdt_us = (double)ws->stages[TRACE_STAGE_GBDT_INFER].total_ns / 1000.0;
        double cold_us = (double)ws->stages[TRACE_STAGE_STORE_COLD_PREAD].total_ns / 1000.0;
        n = snprintf(line, sizeof(line),
                     "    %s{\"tid\":%u,\"name\":\"%s\",\"active_us\":%.3f,"
                     "\"idle_us\":%.3f,\"total_us\":%.3f,\"active_pct\":%.2f,"
                     "\"req_count\":%llu,\"req_us\":%.3f,\"rx_quic_us\":%.3f,"
                     "\"sink_flush_us\":%.3f,\"tx_flush_us\":%.3f,"
                     "\"gbdt_us\":%.3f,\"store_cold_us\":%.3f}\n",
                     first_w ? "" : ",",
                     (unsigned int)ws->tid_label_id,
                     ws->thread_name,
                     active_us,
                     idle_us,
                     total_us,
                     active_pct,
                     (unsigned long long)req_cnt,
                     req_us,
                     rx_quic_us,
                     sink_flush_us,
                     tx_flush_us,
                     gbdt_us,
                     cold_us);
        if (n > 0) {
            writer_append(&w, line, (size_t)n);
            first_w = false;
        }
    }

    writer_cstr(&w, "  ],\n  \"models\": [\n");
    bool first_m = true;
    for (uint32_t mi = 0u; mi < TRACE_MAX_MODELS; mi++) {
        const trace_hist_t *h = &merged_models[mi];
        if (h->count == 0u) {
            continue;
        }
        const char *mname = g_trace_models[mi].name[0] != '\0' ? g_trace_models[mi].name : "unknown";
        double total_us = (double)h->total_ns / 1000.0;
        double avg_us = total_us / (double)h->count;
        double p50 = hist_quantile_us(h, 0.50);
        double p99 = hist_quantile_us(h, 0.99);
        double max_us = (double)h->max_ns / 1000.0;
        n = snprintf(line, sizeof(line),
                     "    %s{\"id\":%u,\"name\":\"%s\",\"count\":%llu,"
                     "\"total_us\":%.3f,\"avg_us\":%.3f,\"p50_us\":%.3f,"
                     "\"p99_us\":%.3f,\"max_us\":%.3f}\n",
                     first_m ? "" : ",",
                     (unsigned int)mi,
                     mname,
                     (unsigned long long)h->count,
                     total_us,
                     avg_us,
                     p50,
                     p99,
                     max_us);
        if (n > 0) {
            writer_append(&w, line, (size_t)n);
            first_m = false;
        }
    }

    writer_cstr(&w, "  ]\n}\n");
    writer_flush(&w);
    (void)close(fd);
}

void trace_dump(void)
{
    const char *perfetto_path = getenv("TRACE_OUT_FILE");
    if (perfetto_path == NULL || perfetto_path[0] == '\0') {
        perfetto_path = "/tmp/trace_perfetto.json";
    }
    const char *summary_path = getenv("TRACE_SUMMARY_FILE");
    if (summary_path == NULL || summary_path[0] == '\0') {
        summary_path = "/tmp/trace_summary.json";
    }
    dump_perfetto_json(perfetto_path);
    dump_summary_json(summary_path);
}

#else

void trace_init(void) {}

void trace_register_thread(uint32_t slot_hint, const char *name)
{
    (void)slot_hint;
    (void)name;
}

uint64_t trace_now_ns(void)
{
    return 0u;
}

void trace_record_span(trace_stage_t stage, uint64_t start_ns, uint64_t end_ns, uint32_t arg)
{
    (void)stage;
    (void)start_ns;
    (void)end_ns;
    (void)arg;
}

void trace_record_model(uint32_t model_idx, const char *model_name, size_t name_len,
                        uint64_t dur_ns)
{
    (void)model_idx;
    (void)model_name;
    (void)name_len;
    (void)dur_ns;
}

void trace_record_model_key(const char *family, size_t family_len,
                            const char *version, size_t version_len,
                            uint64_t dur_ns)
{
    (void)family;
    (void)family_len;
    (void)version;
    (void)version_len;
    (void)dur_ns;
}

void trace_dump(void) {}

#endif /* PROFILE_TRACE */
