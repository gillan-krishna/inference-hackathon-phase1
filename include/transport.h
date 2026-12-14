#ifndef INFER_TRANSPORT_H
#define INFER_TRANSPORT_H

#include <signal.h>

#include "config.h"
#include "gbdt.h"
#include "protocol.h"
#include "store.h"

typedef const manifest_t *(*transport_reload_fn)(void *ctx);

typedef struct transport_deps {
    const server_config_t *cfg;
    const manifest_t *manifest;
    const entity_store_t *store;
    const gbdt_model_set_t *models;
    volatile sig_atomic_t *stop_flag;
    volatile sig_atomic_t *reload_flag;
    const manifest_t *const *active_manifest;
    transport_reload_fn reload_fn;
    void *reload_ctx;
    int reload_wake_fd;
} transport_deps_t;

int transport_run(const transport_deps_t *deps);

#endif /* INFER_TRANSPORT_H */
