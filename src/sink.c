#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sink.h"
#include "alloc.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SINK_DEFAULT_BATCH_CAP ((size_t)262144u)
#define SINK_DIRECT_STACK_CAP ((size_t)8192u)

typedef struct {
    _Alignas(64) pthread_mutex_t mu;
} sink_file_lock_t;

static sink_file_lock_t g_sink_locks[SINK_FILE_COUNT] = {
    { PTHREAD_MUTEX_INITIALIZER },
    { PTHREAD_MUTEX_INITIALIZER },
    { PTHREAD_MUTEX_INITIALIZER },
    { PTHREAD_MUTEX_INITIALIZER },
};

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

static int write_all_fd_locked(size_t sink_idx, int fd, const char *buf, size_t len) {
    (void)pthread_mutex_lock(&g_sink_locks[sink_idx].mu);
    int rc = write_all_fd(fd, buf, len);
    (void)pthread_mutex_unlock(&g_sink_locks[sink_idx].mu);
    return rc;
}

static int write_oversized_line_pieces(size_t sink_idx,
                                       int fd,
                                       bytes_view_t req_id,
                                       const char *rule_buf,
                                       size_t rule_len,
                                       bytes_view_t raw_val) {
    int rc = 0;
    (void)pthread_mutex_lock(&g_sink_locks[sink_idx].mu);
    if (req_id.len > 0u && write_all_fd(fd, req_id.data, req_id.len) != 0) {
        rc = -1;
    } else if (write_all_fd(fd, "\t", (size_t)1u) != 0) {
        rc = -1;
    } else if (write_all_fd(fd, rule_buf, rule_len) != 0) {
        rc = -1;
    } else if (write_all_fd(fd, "\t", (size_t)1u) != 0) {
        rc = -1;
    } else if (raw_val.len > 0u && write_all_fd(fd, raw_val.data, raw_val.len) != 0) {
        rc = -1;
    } else if (write_all_fd(fd, "\n", (size_t)1u) != 0) {
        rc = -1;
    }
    (void)pthread_mutex_unlock(&g_sink_locks[sink_idx].mu);
    return rc;
}

int sink_writer_init(sink_writer_t *w, const char *sink_dir, size_t batch_cap) {
    if (w == NULL || sink_dir == NULL) {
        return -1;
    }

    for (size_t k = 0u; k < (size_t)SINK_FILE_COUNT; k++) {
        w->fds[k] = -1;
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
                if (write_all_fd_locked((size_t)s, w->fds[s], w->batch_bufs[s], w->batch_len[s]) != 0) {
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
                if (write_all_fd_locked((size_t)s, w->fds[s], line_buf, written) != 0) {
                    return -1;
                }
            } else {
                if (write_oversized_line_pieces((size_t)s,
                                                w->fds[s],
                                                request_id_raw,
                                                rule_buf,
                                                rule_len,
                                                matches[i].raw_value) != 0) {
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
            if (write_all_fd_locked(k, w->fds[k], w->batch_bufs[k], w->batch_len[k]) != 0) {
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
