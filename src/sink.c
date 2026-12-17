#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sink.h"
#include "alloc.h"
#include "trace.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif

#define SINK_MIN_BATCH_CAP ((size_t)65536u)
#define SINK_DEFAULT_BATCH_CAP ((size_t)262144u)

#define SINK_MAX_SLOTS 1024u
#define SINK_BATCH_CAP (SINK_MAX_SLOTS + 1u)
#define SINK_IOV_BATCH 128u
#define SINK_SPIN_ITERS 128u

/* Sequence states offset from slot->ticket (monotonic multiple of 4). */
#define SINK_SEQ_PENDING 0u
#define SINK_SEQ_SLEEPING 1u
#define SINK_SEQ_DONE 2u
#define SINK_SEQ_PROMOTED 3u

typedef struct sink_slot {
    _Alignas(64) uint32_t seq;
    uint32_t ticket;
    struct sink_slot *next;
    struct sink_slot *handoff;
    char *buf;
    uint64_t dev;
    uint64_t ino;
    uint32_t len;
    int32_t fd;
    int8_t rc;
    uint8_t pad[7];
} sink_slot_t;

_Static_assert(sizeof(sink_slot_t) == 64u, "sink_slot_t must be 64 bytes (1 cache line)");

typedef struct sink_combiner {
    _Alignas(64) sink_slot_t *head;
    _Alignas(64) sink_slot_t *batch[SINK_BATCH_CAP];
    _Alignas(64) struct iovec iovs[SINK_IOV_BATCH];
} sink_combiner_t;

/*
 * Static BSS storage prevents futex wake UAF if a waiting thread exits early
 * while obeying rulecheck R3 (no heap allocation outside alloc.c).
 */
static sink_combiner_t g_sink_comb[SINK_FILE_COUNT];
static sink_slot_t g_sink_sentinels[SINK_FILE_COUNT];
static sink_slot_t g_sink_slots[SINK_BATCH_CAP];
static uint32_t g_sink_slot_count = 0u;
static pthread_mutex_t g_sink_overflow_mu = PTHREAD_MUTEX_INITIALIZER;

static _Thread_local int32_t tls_sink_slot_id = -1;
static _Thread_local uint32_t tls_sink_ticket = 0u;

static inline void sink_cpu_relax(void) {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#else
    (void)sched_yield();
#endif
}

static inline void sink_futex_wait(uint32_t *addr, uint32_t expected) {
#if defined(__linux__) && defined(SYS_futex) && defined(FUTEX_WAIT_PRIVATE)
    (void)syscall((long)SYS_futex, (void *)addr, (int)FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
#else
    (void)addr;
    (void)expected;
    (void)sched_yield();
#endif
}

static inline void sink_futex_wake(uint32_t *addr, int count) {
#if defined(__linux__) && defined(SYS_futex) && defined(FUTEX_WAKE_PRIVATE)
    (void)syscall((long)SYS_futex, (void *)addr, (int)FUTEX_WAKE_PRIVATE, count, NULL, NULL, 0);
#else
    (void)addr;
    (void)count;
#endif
}

static inline void sink_futex_wait_ns(uint32_t *addr, uint32_t expected, uint64_t timeout_ns) {
#if defined(__linux__) && defined(SYS_futex) && defined(FUTEX_WAIT_PRIVATE)
    struct timespec ts;
    ts.tv_sec = (time_t)(timeout_ns / UINT64_C(1000000000));
    ts.tv_nsec = (long)(timeout_ns % UINT64_C(1000000000));
    (void)syscall((long)SYS_futex, (void *)addr, (int)FUTEX_WAIT_PRIVATE, expected, &ts, NULL, 0);
#else
    (void)addr;
    (void)expected;
    (void)timeout_ns;
    (void)sched_yield();
#endif
}

static inline uint64_t sink_monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return ((uint64_t)ts.tv_sec * UINT64_C(1000000000)) + (uint64_t)ts.tv_nsec;
}

static int write_all_fd(int fd, const char *buf, size_t len) {
    TRACE_BEGIN(t_io);
    size_t off = 0u;
    while (off < len) {
        ssize_t rc = write(fd, buf + off, len - off);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            TRACE_END(TRACE_STAGE_SINK_WRITE_IO, t_io, (uint32_t)off);
            return -1;
        }
        if (rc == 0) {
            TRACE_END(TRACE_STAGE_SINK_WRITE_IO, t_io, (uint32_t)off);
            return -1;
        }
        off += (size_t)rc;
    }
    TRACE_END(TRACE_STAGE_SINK_WRITE_IO, t_io, (uint32_t)len);
    return 0;
}

static int writev_all_fd(int fd, struct iovec *iov, int iovcnt) {
    TRACE_BEGIN(t_io);
    int idx = 0;
#ifdef PROFILE_TRACE
    size_t total_written = 0u;
#endif
    while (idx < iovcnt) {
        ssize_t rc = writev(fd, iov + idx, iovcnt - idx);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            TRACE_END(TRACE_STAGE_SINK_WRITEV_IO, t_io, (uint32_t)total_written);
            return -1;
        }
        if (rc == 0) {
            TRACE_END(TRACE_STAGE_SINK_WRITEV_IO, t_io, (uint32_t)total_written);
            return -1;
        }
        size_t adv = (size_t)rc;
#ifdef PROFILE_TRACE
        total_written += adv;
#endif
        while (idx < iovcnt && adv >= iov[idx].iov_len) {
            adv -= iov[idx].iov_len;
            idx++;
        }
        if (idx < iovcnt && adv > 0u) {
            iov[idx].iov_base = (char *)iov[idx].iov_base + adv;
            iov[idx].iov_len -= adv;
        }
    }
    TRACE_END(TRACE_STAGE_SINK_WRITEV_IO, t_io, (uint32_t)total_written);
    return 0;
}

static size_t sink_collect_chain_fifo(sink_slot_t *node,
                                      sink_slot_t *stop,
                                      sink_slot_t **dst,
                                      size_t dst_cap) {
    size_t cnt = 0u;
    while (node != NULL && node != stop && cnt < dst_cap) {
        dst[cnt] = node;
        cnt++;
        node = node->next;
    }
    for (size_t lo = 0u, hi = (cnt > 0u) ? (cnt - 1u) : 0u; lo < hi; lo++, hi--) {
        sink_slot_t *tmp = dst[lo];
        dst[lo] = dst[hi];
        dst[hi] = tmp;
    }
    return cnt;
}

static bool sink_entry_coalescible(const sink_slot_t *entry) {
    return entry != NULL &&
           entry->len > 0u &&
           (entry->dev != 0u || entry->ino != 0u);
}

static void sink_flush_run(sink_combiner_t *comb,
                           size_t run_start,
                           size_t run_end,
                           int run_fd) {
    if (run_end <= run_start) {
        return;
    }
    size_t n = run_end - run_start;
    int8_t run_rc = 0;
    if (n == 1u) {
        sink_slot_t *only = comb->batch[run_start];
        run_rc = (write_all_fd(run_fd, only->buf, (size_t)only->len) == 0) ? (int8_t)0 : (int8_t)-1;
    } else {
        for (size_t k = 0u; k < n; k++) {
            sink_slot_t *e = comb->batch[run_start + k];
            comb->iovs[k].iov_base = e->buf;
            comb->iovs[k].iov_len = (size_t)e->len;
        }
        run_rc = (writev_all_fd(run_fd, comb->iovs, (int)n) == 0) ? (int8_t)0 : (int8_t)-1;
    }
    for (size_t k = run_start; k < run_end; k++) {
        comb->batch[k]->rc = run_rc;
    }
}

static void sink_exec_batch(sink_combiner_t *comb, size_t count) {
    if (count == 1u) {
        sink_slot_t *only = comb->batch[0];
        only->rc = (write_all_fd((int)only->fd, only->buf, (size_t)only->len) == 0)
                       ? (int8_t)0 : (int8_t)-1;
        return;
    }

    size_t run_start = 0u;
    size_t run_end = 0u;
    uint64_t run_dev = 0u;
    uint64_t run_ino = 0u;
    int run_fd = -1;

    for (size_t idx = 0u; idx < count; idx++) {
        sink_slot_t *entry = comb->batch[idx];
        bool can_coal = sink_entry_coalescible(entry);

        if (run_end > run_start) {
            if (can_coal &&
                entry->dev == run_dev &&
                entry->ino == run_ino &&
                (run_end - run_start) < (size_t)SINK_IOV_BATCH) {
                run_end = idx + 1u;
                continue;
            }
            sink_flush_run(comb, run_start, run_end, run_fd);
            run_start = 0u;
            run_end = 0u;
        }

        if (can_coal) {
            run_start = idx;
            run_end = idx + 1u;
            run_dev = entry->dev;
            run_ino = entry->ino;
            run_fd = (int)entry->fd;
        } else {
            entry->rc = (write_all_fd((int)entry->fd, entry->buf, (size_t)entry->len) == 0)
                            ? (int8_t)0 : (int8_t)-1;
        }
    }

    if (run_end > run_start) {
        sink_flush_run(comb, run_start, run_end, run_fd);
    }
}

static sink_slot_t *sink_acquire_thread_slot(bool *out_overflow) {
    int32_t sid = tls_sink_slot_id;
    if (sid < 0) {
        uint32_t allocated = __atomic_fetch_add(&g_sink_slot_count, 1u, __ATOMIC_RELAXED);
        sid = (allocated < SINK_MAX_SLOTS) ? (int32_t)allocated : (int32_t)SINK_MAX_SLOTS;
        tls_sink_slot_id = sid;
    }
    if ((uint32_t)sid >= SINK_MAX_SLOTS) {
        *out_overflow = true;
        (void)pthread_mutex_lock(&g_sink_overflow_mu);
        return &g_sink_slots[SINK_MAX_SLOTS];
    }
    *out_overflow = false;
    return &g_sink_slots[(uint32_t)sid];
}

static int sink_submit_and_flush(size_t sink_idx,
                                 int fd,
                                 uint64_t dev,
                                 uint64_t ino,
                                 char *buf,
                                 size_t len) {
    sink_combiner_t *comb = &g_sink_comb[sink_idx];
    sink_slot_t *sentinel = &g_sink_sentinels[sink_idx];

    if (len > (size_t)UINT32_MAX) {
        return write_all_fd(fd, buf, len);
    }

    bool overflow = false;
    sink_slot_t *slot = sink_acquire_thread_slot(&overflow);

    uint32_t ticket = tls_sink_ticket + 4u;
    if (ticket == 0u) {
        ticket = 4u;
    }
    tls_sink_ticket = ticket;

    slot->ticket = ticket;
    slot->next = NULL;
    slot->handoff = NULL;
    slot->buf = buf;
    slot->dev = dev;
    slot->ino = ino;
    slot->len = (uint32_t)len;
    slot->fd = (int32_t)fd;
    slot->rc = 0;
    __atomic_store_n(&slot->seq, ticket + SINK_SEQ_PENDING, __ATOMIC_RELAXED);

    bool is_leader = false;
    sink_slot_t *cur = __atomic_load_n(&comb->head, __ATOMIC_RELAXED);
    for (;;) {
        if (cur == NULL) {
            if (__atomic_compare_exchange_n(&comb->head,
                                            &cur,
                                            sentinel,
                                            false,
                                            __ATOMIC_ACQUIRE,
                                            __ATOMIC_RELAXED)) {
                is_leader = true;
                break;
            }
        } else {
            slot->next = cur;
            if (__atomic_compare_exchange_n(&comb->head,
                                            &cur,
                                            slot,
                                            false,
                                            __ATOMIC_RELEASE,
                                            __ATOMIC_RELAXED)) {
                is_leader = false;
                break;
            }
        }
    }

    if (!is_leader) {
        uint32_t st = ticket + SINK_SEQ_PENDING;
        for (uint32_t spin = 0u; spin < SINK_SPIN_ITERS; spin++) {
            st = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
            if (st != ticket + SINK_SEQ_PENDING) {
                break;
            }
            sink_cpu_relax();
        }
        if (st == ticket + SINK_SEQ_PENDING) {
            uint32_t expected_pending = ticket + SINK_SEQ_PENDING;
            if (__atomic_compare_exchange_n(&slot->seq,
                                            &expected_pending,
                                            ticket + SINK_SEQ_SLEEPING,
                                            false,
                                            __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                st = ticket + SINK_SEQ_SLEEPING;
                TRACE_BEGIN(t_futex);
                while (st == ticket + SINK_SEQ_SLEEPING) {
                    sink_futex_wait(&slot->seq, ticket + SINK_SEQ_SLEEPING);
                    st = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
                }
                TRACE_END(TRACE_STAGE_SINK_FUTEX_WAIT, t_futex, (uint32_t)sink_idx);
            } else {
                st = expected_pending;
            }
        }
        if (st == ticket + SINK_SEQ_DONE) {
            int done_rc = slot->rc;
            if (overflow) {
                (void)pthread_mutex_unlock(&g_sink_overflow_mu);
            }
            return done_rc;
        }
    }

    size_t batch_cnt = 0u;
    if (slot->handoff != NULL && slot->handoff != sentinel) {
        batch_cnt += sink_collect_chain_fifo(slot->handoff,
                                             sentinel,
                                             comb->batch,
                                             SINK_BATCH_CAP - 1u);
        slot->handoff = NULL;
    }
    comb->batch[batch_cnt] = slot;
    batch_cnt++;

    if (__atomic_load_n(&comb->head, __ATOMIC_RELAXED) != sentinel) {
        sink_slot_t *extra = __atomic_exchange_n(&comb->head, sentinel, __ATOMIC_ACQ_REL);
        if (extra != NULL && extra != sentinel && batch_cnt < SINK_BATCH_CAP) {
            batch_cnt += sink_collect_chain_fifo(extra,
                                                 sentinel,
                                                 comb->batch + batch_cnt,
                                                 SINK_BATCH_CAP - batch_cnt);
        }
    }

    sink_exec_batch(comb, batch_cnt);
    int self_rc = slot->rc;

    for (size_t idx = 0u; idx < batch_cnt; idx++) {
        sink_slot_t *peer = comb->batch[idx];
        if (peer == NULL || peer == slot) {
            continue;
        }
        uint32_t pt = peer->ticket;
        uint32_t prev_st = __atomic_exchange_n(&peer->seq,
                                               pt + SINK_SEQ_DONE,
                                               __ATOMIC_RELEASE);
        if (prev_st == pt + SINK_SEQ_SLEEPING) {
            sink_futex_wake(&peer->seq, 1);
        }
    }

    sink_slot_t *expected_head = sentinel;
    if (!__atomic_compare_exchange_n(&comb->head,
                                     &expected_head,
                                     NULL,
                                     false,
                                     __ATOMIC_RELEASE,
                                     __ATOMIC_ACQUIRE)) {
        sink_slot_t *stolen = __atomic_exchange_n(&comb->head, sentinel, __ATOMIC_ACQ_REL);
        if (stolen != NULL && stolen != sentinel) {
            stolen->handoff = stolen->next;
            uint32_t nt = stolen->ticket;
            uint32_t prev_st = __atomic_exchange_n(&stolen->seq,
                                                   nt + SINK_SEQ_PROMOTED,
                                                   __ATOMIC_RELEASE);
            if (prev_st == nt + SINK_SEQ_SLEEPING) {
                sink_futex_wake(&stolen->seq, 1);
            }
        } else {
            sink_slot_t *cleanup_expected = sentinel;
            (void)__atomic_compare_exchange_n(&comb->head,
                                              &cleanup_expected,
                                              NULL,
                                              false,
                                              __ATOMIC_RELEASE,
                                              __ATOMIC_RELAXED);
        }
    }

    if (overflow) {
        (void)pthread_mutex_unlock(&g_sink_overflow_mu);
    }
    return self_rc;
}

static int sink_write_dispatch(const sink_writer_t *w, size_t sink_idx, char *buf, size_t len) {
    if (!w->use_lock) {
        return write_all_fd(w->fds[sink_idx], buf, len);
    }
    return sink_submit_and_flush(sink_idx, w->fds[sink_idx],
                                 w->devs[sink_idx], w->inos[sink_idx], buf, len);
}

static const char k_sink_dec2[200] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

static inline size_t format_rule_tabbed(uint8_t rule_idx, char out[8]) {
    out[0] = '\t';
    if (rule_idx < 10u) {
        out[1] = (char)('0' + (int)rule_idx);
        out[2] = '\t';
        return 3u;
    }
    if (rule_idx < 100u) {
        size_t off = (size_t)rule_idx * 2u;
        out[1] = k_sink_dec2[off];
        out[2] = k_sink_dec2[off + 1u];
        out[3] = '\t';
        return 4u;
    }
    unsigned int h = (rule_idx >= 200u) ? 2u : 1u;
    size_t off = (size_t)(rule_idx - (uint8_t)(h * 100u)) * 2u;
    out[1] = (char)('0' + (int)h);
    out[2] = k_sink_dec2[off];
    out[3] = k_sink_dec2[off + 1u];
    out[4] = '\t';
    return 5u;
}

static bool sink_dir_has_atomic_append(const char *sink_dir) {
#ifdef __linux__
    struct statfs st;
    if (statfs(sink_dir, &st) != 0) {
        return false;
    }
    unsigned long ftype = (unsigned long)st.f_type;
    /* Local Linux filesystems serialize O_APPEND writes via kernel inode_lock. */
    return (ftype == 0x01021994ul /* TMPFS_MAGIC */ ||
            ftype == 0xEF53ul     /* EXT4_SUPER_MAGIC */ ||
            ftype == 0x58465342ul /* XFS_SUPER_MAGIC */ ||
            ftype == 0x9123683Eul /* BTRFS_SUPER_MAGIC */ ||
            ftype == 0x794C7630ul /* OVERLAYFS_SUPER_MAGIC */);
#else
    (void)sink_dir;
    return false;
#endif
}

int sink_writer_init(sink_writer_t *w, const char *sink_dir, size_t batch_cap,
                     uint32_t worker_id, uint32_t worker_count) {
    if (w == NULL || sink_dir == NULL) {
        return -1;
    }

    for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
        w->fds[k] = -1;
        w->devs[k] = 0u;
        w->inos[k] = 0u;
        w->batch_bufs[k] = NULL;
        w->batch_len[k] = 0u;
    }
    w->dirty_mask = 0u;
    w->flush_start = (uint8_t)(worker_id & 3u);
    w->use_lock = (worker_count > 1u) && !sink_dir_has_atomic_append(sink_dir);

    size_t cap = (batch_cap == 0u) ? SINK_DEFAULT_BATCH_CAP : batch_cap;
    if (cap < SINK_MIN_BATCH_CAP) {
        cap = SINK_MIN_BATCH_CAP;
    }
    w->batch_cap = cap;

    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        char path[1024];
        int path_len = snprintf(path, sizeof(path), "%s/sink-%u.log", sink_dir, k);
        if (path_len < 0 || (size_t)path_len >= sizeof(path)) {
            sink_writer_close(w);
            return -1;
        }

        int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, (mode_t)0644);
        if (fd < 0) {
            sink_writer_close(w);
            return -1;
        }
        w->fds[k] = fd;

        struct stat st;
        if (fstat(fd, &st) == 0) {
            w->devs[k] = (uint64_t)st.st_dev;
            w->inos[k] = (uint64_t)st.st_ino;
        }

        char *buf = (char *)alloc_aligned(cap, (size_t)64u);
        if (buf == NULL) {
            sink_writer_close(w);
            return -1;
        }
        w->batch_bufs[k] = buf;
    }

    return 0;
}

void sink_writer_close(sink_writer_t *w) {
    if (w == NULL) {
        return;
    }
    (void)sink_flush_all(w);
    for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
        if (w->fds[k] >= 0) {
            (void)close(w->fds[k]);
            w->fds[k] = -1;
        }
        w->devs[k] = 0u;
        w->inos[k] = 0u;
        w->batch_bufs[k] = NULL;
        w->batch_len[k] = 0u;
    }
    w->batch_cap = 0u;
    w->dirty_mask = 0u;
}

int sink_stage_matches(sink_writer_t *w,
                       bytes_view_t request_id_raw,
                       const char *body_base,
                       const sink_match_t *matches,
                       size_t match_count) {
    if (__builtin_expect(w == NULL, 0)) {
        return -1;
    }
    if (match_count == 0u) {
        return 0;
    }
    if (__builtin_expect(matches == NULL || body_base == NULL, 0)) {
        return -1;
    }
    size_t rid_len = request_id_raw.len;
    const char *rid_data = request_id_raw.data;
    if (__builtin_expect(rid_len > 0u && rid_data == NULL, 0)) {
        return -1;
    }
    size_t cap = w->batch_cap;
    if (__builtin_expect(rid_len + 6u > cap, 0)) {
        return -1;
    }
    uint8_t dirty = w->dirty_mask;

    for (size_t i = 0u; i < match_count; i++) {
        uint8_t s = matches[i].sink_idx;
        if (__builtin_expect((size_t)s >= (size_t)SINK_FILE_COUNT, 0)) {
            w->dirty_mask = dirty;
            return -1;
        }
        char *bbuf = w->batch_bufs[s];
        if (__builtin_expect(w->fds[s] < 0 || bbuf == NULL, 0)) {
            w->dirty_mask = dirty;
            return -1;
        }
        const char *val_data = body_base + matches[i].val_off;
        size_t val_len = (size_t)matches[i].val_len;

        char rule_tab[8];
        size_t rule_tab_len = format_rule_tabbed(matches[i].rule_idx, rule_tab);
        size_t line_len = rid_len + rule_tab_len + val_len + (size_t)1u;
        if (__builtin_expect(line_len > cap, 0)) {
            w->dirty_mask = dirty;
            return -1;
        }

        size_t cur_len = w->batch_len[s];
        if (__builtin_expect(cur_len > cap - line_len, 0)) {
            if (sink_write_dispatch(w, (size_t)s, bbuf, cur_len) != 0) {
                w->dirty_mask = dirty;
                return -1;
            }
            cur_len = 0u;
            dirty &= (uint8_t)~(1u << s);
        }

        char *dst = bbuf + cur_len;
        if (rid_len > 0u) {
            (void)memcpy(dst, rid_data, rid_len);
            dst += rid_len;
        }
        (void)memcpy(dst, rule_tab, rule_tab_len);
        dst += rule_tab_len;
        if (val_len > 0u) {
            (void)memcpy(dst, val_data, val_len);
            dst += val_len;
        }
        *dst = '\n';

        w->batch_len[s] = cur_len + line_len;
        dirty |= (uint8_t)(1u << s);
    }

    w->dirty_mask = dirty;
    return 0;
}

int sink_flush_all(sink_writer_t *w) {
    if (w == NULL) {
        return -1;
    }
    uint8_t mask = w->dirty_mask;
    if (mask == 0u) {
        return 0;
    }

    int rc = 0;
    for (size_t i = 0u; i < (size_t)SINK_FILE_COUNT; i++) {
        size_t k = ((size_t)w->flush_start + i) & 3u;
        if ((mask & (uint8_t)(1u << k)) == 0u) {
            continue;
        }
        if (w->batch_len[k] > 0u) {
            if (w->fds[k] < 0 || w->batch_bufs[k] == NULL) {
                rc = -1;
                continue;
            }
            if (sink_write_dispatch(w, k, w->batch_bufs[k], w->batch_len[k]) != 0) {
                rc = -1;
                continue;
            }
            w->batch_len[k] = 0u;
        }
        w->dirty_mask &= (uint8_t)~(1u << k);
    }
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Async Parallel Per-Sink Writer Engine (4 Dedicated Coalescing Threads)    */
/* ------------------------------------------------------------------------- */

#define SINK_ASYNC_COAL_CAP ((size_t)524288u)
#define SINK_ASYNC_MAX_BATCH 1024u
#define SINK_ASYNC_SLOW_WRITE_NS UINT64_C(150000)
#define SINK_ASYNC_COALESCE_WAIT_NS UINT64_C(200000)

typedef struct sink_async_queue {
    _Alignas(64) sink_async_req_t *head;
    _Alignas(64) uint32_t futex_word; /* 0 = awake/active, 1 = sleeping, 2 = stop */
    _Alignas(64) uint32_t coal_futex; /* 1 = waiting briefly for peer workers to coalesce */
    uint32_t coal_arrived;
    uint32_t coal_target;
    uint32_t target_workers;
    uint64_t last_write_ns;
    int fd;
    uint32_t sink_idx;
    bool running;
    char *coal_buf;
    size_t coal_cap;
    pthread_t thread;
    sink_async_req_t *batch[SINK_ASYNC_MAX_BATCH];
} sink_async_queue_t;

static _Alignas(64) sink_async_queue_t g_async_sinks[SINK_FILE_COUNT];
static bool g_async_started = false;

static void sink_async_complete_run(sink_async_req_t *const *reqs, size_t count, int8_t rc) {
    for (size_t i = 0u; i < count; i++) {
        sink_async_req_t *r = reqs[i];
        if (rc != 0) {
            __atomic_store_n(r->err_flag, -1, __ATOMIC_RELEASE);
        }
        if (__atomic_sub_fetch(r->remaining_sinks, 1u, __ATOMIC_ACQ_REL) == 0u) {
            (void)__atomic_fetch_or(r->done_mask, r->batch_bit, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(r->worker_in_epoll, __ATOMIC_SEQ_CST) != 0u &&
                r->worker_wake_efd >= 0) {
                uint64_t one = 1u;
                ssize_t wrc = write(r->worker_wake_efd, &one, sizeof(one));
                (void)wrc;
            }
        }
    }
}

static size_t sink_async_append_fifo(sink_async_queue_t *q,
                                     size_t count,
                                     sink_async_req_t *list_head,
                                     sink_async_req_t **out_overflow) {
    size_t start = count;
    sink_async_req_t *cur = list_head;
    while (cur != NULL && count < SINK_ASYNC_MAX_BATCH) {
        q->batch[count++] = cur;
        cur = cur->next;
    }
    for (size_t lo = start, hi = (count > start) ? (count - 1u) : start; lo < hi; lo++, hi--) {
        sink_async_req_t *tmp = q->batch[lo];
        q->batch[lo] = q->batch[hi];
        q->batch[hi] = tmp;
    }
    if (out_overflow != NULL) {
        *out_overflow = cur;
    }
    return count;
}

static void sink_async_drain_list(sink_async_queue_t *q, sink_async_req_t *list_head) {
    sink_async_req_t *overflow = NULL;
    size_t count = sink_async_append_fifo(q, 0u, list_head, &overflow);

    /*
     * Adaptive multi-worker group-commit coalescing on slow filesystems:
     * When write() latency is high (>= 150 us) and only a subset of workers
     * have submitted so far, wait up to 80 us (waking immediately as soon as
     * the remaining workers arrive) so all workers merge into one write().
     */
    if (overflow == NULL &&
        q->target_workers > 1u &&
        count < (size_t)q->target_workers &&
        q->last_write_ns >= SINK_ASYNC_SLOW_WRITE_NS &&
        __atomic_load_n(&q->futex_word, __ATOMIC_RELAXED) != 2u) {
        sink_async_req_t *more = __atomic_exchange_n(&q->head, NULL, __ATOMIC_ACQ_REL);
        if (more != NULL) {
            count = sink_async_append_fifo(q, count, more, &overflow);
        }
        if (overflow == NULL && count < (size_t)q->target_workers) {
            uint32_t want = q->target_workers - (uint32_t)count;
            __atomic_store_n(&q->coal_target, want, __ATOMIC_RELAXED);
            __atomic_store_n(&q->coal_arrived, 0u, __ATOMIC_RELAXED);
            __atomic_store_n(&q->coal_futex, 1u, __ATOMIC_SEQ_CST);
            if (__atomic_load_n(&q->head, __ATOMIC_SEQ_CST) == NULL &&
                __atomic_load_n(&q->futex_word, __ATOMIC_RELAXED) != 2u) {
                sink_futex_wait_ns(&q->coal_futex, 1u, SINK_ASYNC_COALESCE_WAIT_NS);
            }
            __atomic_store_n(&q->coal_futex, 0u, __ATOMIC_RELEASE);
            more = __atomic_exchange_n(&q->head, NULL, __ATOMIC_ACQ_REL);
            if (more != NULL) {
                count = sink_async_append_fifo(q, count, more, &overflow);
            }
        }
    }

    /* Coalesce contiguous runs into coal_buf -> 1 write() syscall per flush cycle. */
    size_t idx = 0u;
    while (idx < count) {
        size_t run_start = idx;
        size_t coal_len = 0u;

        if (q->coal_buf != NULL && q->batch[idx]->len <= q->coal_cap) {
            while (idx < count && q->batch[idx]->len <= (q->coal_cap - coal_len)) {
                size_t rlen = q->batch[idx]->len;
                if (rlen > 0u) {
                    (void)memcpy(q->coal_buf + coal_len, q->batch[idx]->buf, rlen);
                    coal_len += rlen;
                }
                idx++;
            }
            int8_t rc = 0;
            if (coal_len > 0u) {
                uint64_t t0 = sink_monotonic_ns();
                rc = (write_all_fd(q->fd, q->coal_buf, coal_len) == 0) ? (int8_t)0 : (int8_t)-1;
                uint64_t t1 = sink_monotonic_ns();
                if (t1 >= t0) {
                    q->last_write_ns = t1 - t0;
                }
            }
            sink_async_complete_run(q->batch + run_start, idx - run_start, rc);
        } else {
            sink_async_req_t *r = q->batch[idx++];
            int8_t rc = 0;
            if (r->len > 0u) {
                uint64_t t0 = sink_monotonic_ns();
                rc = (write_all_fd(q->fd, r->buf, r->len) == 0) ? (int8_t)0 : (int8_t)-1;
                uint64_t t1 = sink_monotonic_ns();
                if (t1 >= t0) {
                    q->last_write_ns = t1 - t0;
                }
            }
            sink_async_complete_run(&r, 1u, rc);
        }
    }

    /* Handle any overflow beyond SINK_ASYNC_MAX_BATCH (defensive). */
    sink_async_req_t *cur = overflow;
    while (cur != NULL) {
        sink_async_req_t *next = cur->next;
        int8_t rc = (cur->len == 0u || write_all_fd(q->fd, cur->buf, cur->len) == 0)
                        ? (int8_t)0
                        : (int8_t)-1;
        sink_async_complete_run(&cur, 1u, rc);
        cur = next;
    }
}

static void *sink_async_thread_main(void *arg) {
    sink_async_queue_t *q = (sink_async_queue_t *)arg;

#ifdef __linux__
    {
        char tname[16];
        (void)snprintf(tname, sizeof(tname), "sink-%u", (unsigned int)q->sink_idx);
        (void)pthread_setname_np(pthread_self(), tname);
    }
#endif
#ifdef PROFILE_TRACE
    {
        char tname[32];
        (void)snprintf(tname, sizeof(tname), "sink-%u", (unsigned int)q->sink_idx);
        TRACE_REGISTER_THREAD(100u + q->sink_idx, tname);
    }
#endif

    for (;;) {
        sink_async_req_t *list = __atomic_exchange_n(&q->head, NULL, __ATOMIC_ACQ_REL);
        if (list != NULL) {
            sink_async_drain_list(q, list);
            continue;
        }

        if (__atomic_load_n(&q->futex_word, __ATOMIC_ACQUIRE) == 2u) {
            list = __atomic_exchange_n(&q->head, NULL, __ATOMIC_ACQ_REL);
            if (list != NULL) {
                sink_async_drain_list(q, list);
            }
            break;
        }

        /* Brief pause spin to catch back-to-back submissions before futex sleep. */
        bool got_work = false;
        for (uint32_t sp = 0u; sp < 64u; sp++) {
            if (__atomic_load_n(&q->head, __ATOMIC_ACQUIRE) != NULL ||
                __atomic_load_n(&q->futex_word, __ATOMIC_ACQUIRE) == 2u) {
                got_work = true;
                break;
            }
            sink_cpu_relax();
        }
        if (got_work) {
            continue;
        }

        uint32_t expected_awake = 0u;
        if (!__atomic_compare_exchange_n(&q->futex_word, &expected_awake, 1u,
                                         false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
            if (expected_awake == 2u) {
                continue;
            }
        }

        /* Dekker re-check after publishing sleeping state (SEQ_CST). */
        if (__atomic_load_n(&q->head, __ATOMIC_SEQ_CST) != NULL) {
            uint32_t expected_sleep = 1u;
            (void)__atomic_compare_exchange_n(&q->futex_word, &expected_sleep, 0u,
                                              false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
            continue;
        }

        sink_futex_wait(&q->futex_word, 1u);
        uint32_t expected_sleep = 1u;
        (void)__atomic_compare_exchange_n(&q->futex_word, &expected_sleep, 0u,
                                          false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }

    return NULL;
}

int sink_async_start(const char *sink_dir, uint32_t worker_count, bool *out_enabled) {
    if (out_enabled != NULL) {
        *out_enabled = false;
    }
    if (sink_dir == NULL) {
        return -1;
    }
    if (g_async_started) {
        if (out_enabled != NULL) {
            *out_enabled = true;
        }
        return 0;
    }

    const char *force_env = getenv("SERVER_FORCE_ASYNC_SINKS");
    bool force_on = (force_env != NULL && force_env[0] == '1' && force_env[1] == '\0');
    bool force_off = (force_env != NULL && force_env[0] == '0' && force_env[1] == '\0');
    if (force_off || (!force_on && sink_dir_has_atomic_append(sink_dir))) {
        return 0;
    }

    uint32_t target_w = (worker_count > 0u) ? worker_count : 1u;
    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        sink_async_queue_t *q = &g_async_sinks[k];
        q->head = NULL;
        q->futex_word = 0u;
        q->coal_futex = 0u;
        q->coal_arrived = 0u;
        q->coal_target = 0u;
        q->target_workers = target_w;
        q->last_write_ns = 0u;
        q->fd = -1;
        q->sink_idx = k;
        q->running = false;
        q->coal_buf = NULL;
        q->coal_cap = 0u;
    }

    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        sink_async_queue_t *q = &g_async_sinks[k];
        char path[1024];
        int path_len = snprintf(path, sizeof(path), "%s/sink-%u.log", sink_dir, k);
        if (path_len < 0 || (size_t)path_len >= sizeof(path)) {
            sink_async_stop();
            return -1;
        }
        int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, (mode_t)0644);
        if (fd < 0) {
            sink_async_stop();
            return -1;
        }
        q->fd = fd;
        q->coal_buf = (char *)alloc_aligned(SINK_ASYNC_COAL_CAP, (size_t)64u);
        q->coal_cap = (q->coal_buf != NULL) ? SINK_ASYNC_COAL_CAP : 0u;
    }

    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        sink_async_queue_t *q = &g_async_sinks[k];
        if (pthread_create(&q->thread, NULL, sink_async_thread_main, q) != 0) {
            sink_async_stop();
            return -1;
        }
        q->running = true;
    }

    g_async_started = true;
    if (out_enabled != NULL) {
        *out_enabled = true;
    }
    return 0;
}

void sink_async_stop(void) {
    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        sink_async_queue_t *q = &g_async_sinks[k];
        if (q->running) {
            __atomic_store_n(&q->futex_word, 2u, __ATOMIC_SEQ_CST);
            sink_futex_wake(&q->futex_word, 1);
            if (__atomic_exchange_n(&q->coal_futex, 0u, __ATOMIC_SEQ_CST) != 0u) {
                sink_futex_wake(&q->coal_futex, 1);
            }
        }
    }
    for (unsigned int k = 0u; k < SINK_FILE_COUNT; k++) {
        sink_async_queue_t *q = &g_async_sinks[k];
        if (q->running) {
            (void)pthread_join(q->thread, NULL);
            q->running = false;
        }
        if (q->fd >= 0) {
            (void)close(q->fd);
            q->fd = -1;
        }
        q->coal_buf = NULL;
        q->coal_cap = 0u;
        q->head = NULL;
        q->futex_word = 0u;
    }
    g_async_started = false;
}

void sink_async_submit(size_t sink_idx, sink_async_req_t *req) {
    if (__builtin_expect(sink_idx >= (size_t)SINK_FILE_COUNT || req == NULL, 0)) {
        return;
    }
    sink_async_queue_t *q = &g_async_sinks[sink_idx];
    sink_async_req_t *cur = __atomic_load_n(&q->head, __ATOMIC_RELAXED);
    for (;;) {
        req->next = cur;
        if (__atomic_compare_exchange_n(&q->head, &cur, req, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            break;
        }
    }
    if (__builtin_expect(__atomic_load_n(&q->coal_futex, __ATOMIC_SEQ_CST) != 0u, 0)) {
        uint32_t got = __atomic_add_fetch(&q->coal_arrived, 1u, __ATOMIC_ACQ_REL);
        if (got >= __atomic_load_n(&q->coal_target, __ATOMIC_RELAXED)) {
            if (__atomic_exchange_n(&q->coal_futex, 0u, __ATOMIC_ACQ_REL) != 0u) {
                sink_futex_wake(&q->coal_futex, 1);
            }
        }
    }
    if (__atomic_load_n(&q->futex_word, __ATOMIC_SEQ_CST) == 1u) {
        uint32_t expected = 1u;
        if (__atomic_compare_exchange_n(&q->futex_word, &expected, 0u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            sink_futex_wake(&q->futex_word, 1);
        }
    }
}

int sink_stage_matches_bufs(char *const bufs[SINK_FILE_COUNT],
                            size_t cap,
                            size_t lens[SINK_FILE_COUNT],
                            uint8_t *dirty_mask,
                            bytes_view_t request_id_raw,
                            const char *body_base,
                            const sink_match_t *matches,
                            size_t match_count) {
    if (match_count == 0u) {
        return 0;
    }
    if (__builtin_expect(bufs == NULL || lens == NULL || dirty_mask == NULL ||
                         matches == NULL || body_base == NULL, 0)) {
        return -1;
    }
    size_t rid_len = request_id_raw.len;
    const char *rid_data = request_id_raw.data;
    if (__builtin_expect(rid_len > 0u && rid_data == NULL, 0)) {
        return -1;
    }
    if (__builtin_expect(rid_len + 6u > cap, 0)) {
        return -1;
    }

    /* Pre-check total space needed per sink so batch switches are atomic (no partial lines). */
    size_t need[SINK_FILE_COUNT] = {0u, 0u, 0u, 0u};
    for (size_t i = 0u; i < match_count; i++) {
        uint8_t s = matches[i].sink_idx;
        if (__builtin_expect((size_t)s >= (size_t)SINK_FILE_COUNT || bufs[s] == NULL, 0)) {
            return -1;
        }
        size_t rlen = (matches[i].rule_idx < 10u) ? 3u : ((matches[i].rule_idx < 100u) ? 4u : 5u);
        size_t line_len = rid_len + rlen + (size_t)matches[i].val_len + 1u;
        if (__builtin_expect(line_len > cap - need[s], 0)) {
            return -1;
        }
        need[s] += line_len;
    }
    for (size_t s = 0u; s < (size_t)SINK_FILE_COUNT; s++) {
        if (need[s] > 0u && lens[s] > cap - need[s]) {
            return 1; /* Caller must flush current batch and retry on a fresh batch. */
        }
    }

    uint8_t dirty = *dirty_mask;
    for (size_t i = 0u; i < match_count; i++) {
        uint8_t s = matches[i].sink_idx;
        char *bbuf = bufs[s];
        const char *val_data = body_base + matches[i].val_off;
        size_t val_len = (size_t)matches[i].val_len;

        char rule_tab[8];
        size_t rule_tab_len = format_rule_tabbed(matches[i].rule_idx, rule_tab);
        size_t cur_len = lens[s];
        char *dst = bbuf + cur_len;

        if (rid_len > 0u) {
            (void)memcpy(dst, rid_data, rid_len);
            dst += rid_len;
        }
        (void)memcpy(dst, rule_tab, rule_tab_len);
        dst += rule_tab_len;
        if (val_len > 0u) {
            (void)memcpy(dst, val_data, val_len);
            dst += val_len;
        }
        *dst = '\n';

        lens[s] = cur_len + rid_len + rule_tab_len + val_len + 1u;
        dirty |= (uint8_t)(1u << s);
    }

    *dirty_mask = dirty;
    return 0;
}
