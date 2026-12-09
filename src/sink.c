#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sink.h"
#include "alloc.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
#endif

#define SINK_DEFAULT_BATCH_CAP ((size_t)262144u)
#define SINK_DIRECT_STACK_CAP ((size_t)8192u)

#define SINK_MAX_SLOTS 1024u
#define SINK_BATCH_CAP (SINK_MAX_SLOTS + 1u)
#define SINK_COALESCE_CAP ((size_t)65536u)
#define SINK_SPIN_ITERS 128u

/* Sequence states offset from slot->ticket (monotonic multiple of 4). */
#define SINK_SEQ_PENDING 0u
#define SINK_SEQ_SLEEPING 1u
#define SINK_SEQ_DONE 2u
#define SINK_SEQ_PROMOTED 3u

typedef struct sink_oversized {
    bytes_view_t req_id;
    const char *rule_buf;
    size_t rule_len;
    bytes_view_t raw_val;
} sink_oversized_t;

typedef struct sink_slot {
    _Alignas(64) uint32_t seq;
    uint32_t ticket;
    struct sink_slot *next;
    struct sink_slot *handoff;
    const char *buf;
    size_t len;
    const sink_oversized_t *oversized;
    uint64_t dev;
    uint64_t ino;
    int fd;
    int rc;
} sink_slot_t;

typedef struct sink_combiner {
    _Alignas(64) sink_slot_t *head;
    _Alignas(64) sink_slot_t *batch[SINK_BATCH_CAP];
    _Alignas(64) char coalesce_buf[SINK_COALESCE_CAP];
} sink_combiner_t;

/*
 * Static BSS storage prevents futex wake UAF if a waiting thread exits early
 * or returns cleanly before an uncontended/contended wakeup completes, while
 * obeying rulecheck R3 (no heap allocation outside alloc.c).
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

static int write_all_fd(int fd, const char *buf, size_t len) {
    size_t off = 0u;
    while (off < len) {
        ssize_t rc = write(fd, buf + off, len - off);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (rc == 0) {
            return -1;
        }
        off += (size_t)rc;
    }
    return 0;
}

static int write_oversized_pieces_unlocked(int fd, const sink_oversized_t *ov) {
    if (ov == NULL) {
        return -1;
    }
    if (ov->req_id.len > 0u && write_all_fd(fd, ov->req_id.data, ov->req_id.len) != 0) {
        return -1;
    }
    if (write_all_fd(fd, "\t", (size_t)1u) != 0) {
        return -1;
    }
    if (write_all_fd(fd, ov->rule_buf, ov->rule_len) != 0) {
        return -1;
    }
    if (write_all_fd(fd, "\t", (size_t)1u) != 0) {
        return -1;
    }
    if (ov->raw_val.len > 0u && write_all_fd(fd, ov->raw_val.data, ov->raw_val.len) != 0) {
        return -1;
    }
    if (write_all_fd(fd, "\n", (size_t)1u) != 0) {
        return -1;
    }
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
           entry->oversized == NULL &&
           entry->len > 0u &&
           entry->len <= SINK_COALESCE_CAP &&
           (entry->dev != 0u || entry->ino != 0u);
}

static void sink_flush_run(sink_combiner_t *comb,
                           size_t run_start,
                           size_t run_end,
                           size_t run_len,
                           int run_fd) {
    if (run_end <= run_start) {
        return;
    }
    int run_rc = 0;
    if (run_end - run_start == 1u) {
        sink_slot_t *only = comb->batch[run_start];
        run_rc = write_all_fd(run_fd, only->buf, only->len);
    } else {
        run_rc = write_all_fd(run_fd, comb->coalesce_buf, run_len);
    }
    for (size_t k = run_start; k < run_end; k++) {
        comb->batch[k]->rc = run_rc;
    }
}

static void sink_exec_single_entry(sink_slot_t *entry) {
    if (entry->oversized != NULL) {
        entry->rc = write_oversized_pieces_unlocked(entry->fd, entry->oversized);
    } else {
        entry->rc = write_all_fd(entry->fd, entry->buf, entry->len);
    }
}

static void sink_exec_batch(sink_combiner_t *comb, size_t count) {
    if (count == 1u) {
        sink_exec_single_entry(comb->batch[0]);
        return;
    }

    size_t run_start = 0u;
    size_t run_end = 0u;
    size_t run_len = 0u;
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
                run_len <= SINK_COALESCE_CAP - entry->len) {
                if (run_end - run_start == 1u) {
                    const sink_slot_t *first = comb->batch[run_start];
                    (void)memcpy(comb->coalesce_buf, first->buf, first->len);
                }
                (void)memcpy(comb->coalesce_buf + run_len, entry->buf, entry->len);
                run_len += entry->len;
                run_end = idx + 1u;
                continue;
            }
            sink_flush_run(comb, run_start, run_end, run_len, run_fd);
            run_start = 0u;
            run_end = 0u;
            run_len = 0u;
        }

        if (can_coal) {
            run_start = idx;
            run_end = idx + 1u;
            run_len = entry->len;
            run_dev = entry->dev;
            run_ino = entry->ino;
            run_fd = entry->fd;
        } else {
            sink_exec_single_entry(entry);
        }
    }

    if (run_end > run_start) {
        sink_flush_run(comb, run_start, run_end, run_len, run_fd);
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
                                 const char *buf,
                                 size_t len,
                                 const sink_oversized_t *oversized) {
    sink_combiner_t *comb = &g_sink_comb[sink_idx];
    sink_slot_t *sentinel = &g_sink_sentinels[sink_idx];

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
    slot->len = len;
    slot->oversized = oversized;
    slot->dev = dev;
    slot->ino = ino;
    slot->fd = fd;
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
                while (st == ticket + SINK_SEQ_SLEEPING) {
                    sink_futex_wait(&slot->seq, ticket + SINK_SEQ_SLEEPING);
                    st = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
                }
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

    /* Active combiner leader path: collect handed-off followers + self + new arrivals. */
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

    /* Wake / complete all followers AFTER capturing self_rc and finishing I/O. */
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

    /* Release combiner role if queue empty, or hand off to top waiting follower. */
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

static size_t format_u32_dec(uint32_t val, char *out) {
    if (val < 10u) {
        out[0] = (char)('0' + (int)val);
        return 1u;
    }
    if (val < 100u) {
        out[0] = (char)('0' + (int)(val / 10u));
        out[1] = (char)('0' + (int)(val % 10u));
        return 2u;
    }
    if (val < 1000u) {
        out[0] = (char)('0' + (int)(val / 100u));
        out[1] = (char)('0' + (int)((val / 10u) % 10u));
        out[2] = (char)('0' + (int)(val % 10u));
        return 3u;
    }
    char tmp[16];
    size_t n = 0u;
    do {
        tmp[n] = (char)('0' + (int)(val % 10u));
        n++;
        val /= 10u;
    } while (val != 0u);

    for (size_t i = 0u; i < n; i++) {
        out[i] = tmp[n - 1u - i];
    }
    return n;
}

static size_t format_line_into(char *dst,
                               bytes_view_t req_id,
                               const char *rule_buf,
                               size_t rule_len,
                               bytes_view_t raw_val) {
    size_t pos = 0u;
    if (req_id.len > 0u) {
        (void)memcpy(dst + pos, req_id.data, req_id.len);
        pos += req_id.len;
    }
    dst[pos] = '\t';
    pos++;
    (void)memcpy(dst + pos, rule_buf, rule_len);
    pos += rule_len;
    dst[pos] = '\t';
    pos++;
    if (raw_val.len > 0u) {
        (void)memcpy(dst + pos, raw_val.data, raw_val.len);
        pos += raw_val.len;
    }
    dst[pos] = '\n';
    pos++;
    return pos;
}

int sink_writer_init(sink_writer_t *w, const char *sink_dir, size_t batch_cap) {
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

    size_t cap = (batch_cap == 0u) ? SINK_DEFAULT_BATCH_CAP : batch_cap;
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

        struct stat st_file;
        if (fstat(fd, &st_file) == 0) {
            w->devs[k] = (uint64_t)st_file.st_dev;
            w->inos[k] = (uint64_t)st_file.st_ino;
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
                       const sink_match_t *matches,
                       size_t match_count) {
    if (w == NULL) {
        return -1;
    }
    if (match_count == 0u) {
        return 0;
    }
    if (matches == NULL) {
        return -1;
    }
    if (request_id_raw.len > 0u && request_id_raw.data == NULL) {
        return -1;
    }

    for (size_t i = 0u; i < match_count; i++) {
        uint8_t s = matches[i].sink_idx;
        if ((size_t)s >= (size_t)SINK_FILE_COUNT) {
            return -1;
        }
        if (w->fds[s] < 0 || w->batch_bufs[s] == NULL) {
            return -1;
        }
        if (matches[i].raw_value.len > 0u && matches[i].raw_value.data == NULL) {
            return -1;
        }

        char rule_buf[16];
        size_t rule_len = format_u32_dec(matches[i].rule_idx, rule_buf);
        if (request_id_raw.len > SIZE_MAX - (size_t)3u - rule_len ||
            matches[i].raw_value.len > SIZE_MAX - (size_t)3u - rule_len - request_id_raw.len) {
            return -1;
        }
        size_t line_len = request_id_raw.len + (size_t)1u + rule_len +
                          (size_t)1u + matches[i].raw_value.len + (size_t)1u;

        if (w->batch_len[s] > w->batch_cap || line_len > w->batch_cap - w->batch_len[s]) {
            if (w->batch_len[s] > 0u) {
                if (sink_submit_and_flush((size_t)s,
                                          w->fds[s],
                                          w->devs[s],
                                          w->inos[s],
                                          w->batch_bufs[s],
                                          w->batch_len[s],
                                          NULL) != 0) {
                    return -1;
                }
                w->batch_len[s] = 0u;
                w->dirty_mask &= (uint8_t)~(1u << s);
            }
        }

        if (line_len > w->batch_cap) {
            if (line_len <= SINK_DIRECT_STACK_CAP) {
                char line_buf[SINK_DIRECT_STACK_CAP];
                size_t written = format_line_into(line_buf,
                                                  request_id_raw,
                                                  rule_buf,
                                                  rule_len,
                                                  matches[i].raw_value);
                if (sink_submit_and_flush((size_t)s,
                                          w->fds[s],
                                          w->devs[s],
                                          w->inos[s],
                                          line_buf,
                                          written,
                                          NULL) != 0) {
                    return -1;
                }
            } else {
                sink_oversized_t ov;
                ov.req_id = request_id_raw;
                ov.rule_buf = rule_buf;
                ov.rule_len = rule_len;
                ov.raw_val = matches[i].raw_value;
                if (sink_submit_and_flush((size_t)s,
                                          w->fds[s],
                                          w->devs[s],
                                          w->inos[s],
                                          NULL,
                                          line_len,
                                          &ov) != 0) {
                    return -1;
                }
            }
            continue;
        }

        size_t written = format_line_into(w->batch_bufs[s] + w->batch_len[s],
                                          request_id_raw,
                                          rule_buf,
                                          rule_len,
                                          matches[i].raw_value);
        w->batch_len[s] += written;
        w->dirty_mask |= (uint8_t)(1u << s);
    }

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
    for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
        if ((mask & (uint8_t)(1u << k)) == 0u) {
            continue;
        }
        if (w->batch_len[k] > 0u) {
            if (w->fds[k] < 0 || w->batch_bufs[k] == NULL) {
                rc = -1;
                continue;
            }
            if (sink_submit_and_flush(k,
                                      w->fds[k],
                                      w->devs[k],
                                      w->inos[k],
                                      w->batch_bufs[k],
                                      w->batch_len[k],
                                      NULL) != 0) {
                rc = -1;
                continue;
            }
            w->batch_len[k] = 0u;
        }
        w->dirty_mask &= (uint8_t)~(1u << k);
    }
    return rc;
}

int sink_append_and_flush(sink_writer_t *w,
                          bytes_view_t request_id_raw,
                          const sink_match_t *matches,
                          size_t match_count) {
    if (sink_stage_matches(w, request_id_raw, matches, match_count) != 0) {
        return -1;
    }
    return sink_flush_all(w);
}
