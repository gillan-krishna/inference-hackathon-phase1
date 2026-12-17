#ifndef INFER_SINK_H
#define INFER_SINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "protocol.h"

#define SINK_FILE_COUNT 4u

typedef struct sink_writer {
    int fds[SINK_FILE_COUNT];
    uint64_t devs[SINK_FILE_COUNT];
    uint64_t inos[SINK_FILE_COUNT];
    char *batch_bufs[SINK_FILE_COUNT];
    size_t batch_cap;
    size_t batch_len[SINK_FILE_COUNT];
    uint8_t dirty_mask;
    uint8_t flush_start;
    bool use_lock;
} sink_writer_t;

typedef struct sink_async_req {
    struct sink_async_req *next;
    const char *buf;
    size_t len;
    uint32_t *remaining_sinks;
    int8_t *err_flag;
    uint32_t *done_mask;
    uint32_t batch_bit;
    uint32_t *worker_in_epoll;
    int worker_wake_efd;
} sink_async_req_t;

int sink_writer_init(sink_writer_t *w, const char *sink_dir, size_t batch_cap,
                     uint32_t worker_id, uint32_t worker_count);
void sink_writer_close(sink_writer_t *w);
int sink_stage_matches(sink_writer_t *w, bytes_view_t request_id_raw,
                       const char *body_base,
                       const sink_match_t *matches, size_t match_count);
int sink_flush_all(sink_writer_t *w);

/*
 * Async parallel per-sink writer engine (4 dedicated sink I/O threads):
 * Automatically enabled on non-atomic/slow filesystems (e.g. 9p/virtiofs/FUSE)
 * so worker event loops never block on sequential sink write() syscalls and
 * all 4 sink files flush in parallel with cross-worker coalescing.
 */
int sink_async_start(const char *sink_dir, uint32_t worker_count, bool *out_enabled);
void sink_async_stop(void);
void sink_async_submit(size_t sink_idx, sink_async_req_t *req);
int sink_stage_matches_bufs(char *const bufs[SINK_FILE_COUNT],
                            size_t cap,
                            size_t lens[SINK_FILE_COUNT],
                            uint8_t *dirty_mask,
                            bytes_view_t request_id_raw,
                            const char *body_base,
                            const sink_match_t *matches,
                            size_t match_count);

#endif /* INFER_SINK_H */