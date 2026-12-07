#ifndef INFER_TRANSPORT_H
#define INFER_TRANSPORT_H

#include <signal.h>
#include <stdint.h>

#include "config.h"

typedef struct worker_ctx {
    uint32_t worker_id;
    const server_config_t *cfg;
    volatile sig_atomic_t *stop_flag;
    int udp_fd;
} worker_ctx_t;

int transport_run(const server_config_t *cfg, volatile sig_atomic_t *stop_flag);

#endif /* INFER_TRANSPORT_H */
