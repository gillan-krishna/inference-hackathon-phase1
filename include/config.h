#ifndef INFER_CONFIG_H
#define INFER_CONFIG_H

#include <stdint.h>

typedef struct server_config {
    uint16_t port;
    uint32_t worker_count;
    const uint32_t *cpu_ids;
    uint32_t cpu_count;
    const char *models_dir;
    const char *data_dir;
    const char *sink_dir;
    const char *tls_cert_file;
    const char *tls_key_file;
} server_config_t;

#endif /* INFER_CONFIG_H */
