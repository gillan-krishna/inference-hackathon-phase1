#ifndef INFER_TRANSPORT_H
#define INFER_TRANSPORT_H

#include <signal.h>

#include "config.h"
#include "protocol.h"
#include "store.h"

typedef struct transport_deps {
    const server_config_t *cfg;
    const manifest_t *manifest;
    const entity_store_t *store;
    volatile sig_atomic_t *stop_flag;
} transport_deps_t;

int transport_run(const transport_deps_t *deps);

#endif /* INFER_TRANSPORT_H */
