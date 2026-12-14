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

int sink_writer_init(sink_writer_t *w, const char *sink_dir, size_t batch_cap,
                     uint32_t worker_id, uint32_t worker_count);
void sink_writer_close(sink_writer_t *w);
int sink_stage_matches(sink_writer_t *w, bytes_view_t request_id_raw,
                       const char *body_base,
                       const sink_match_t *matches, size_t match_count);
int sink_flush_all(sink_writer_t *w);

#endif /* INFER_SINK_H */