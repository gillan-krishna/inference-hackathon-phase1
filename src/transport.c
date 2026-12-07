#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "transport.h"
#include "alloc.h"

#include <stdio.h>
#include <time.h>

int transport_run(const server_config_t *cfg, volatile sig_atomic_t *stop_flag)
{
    if (cfg == NULL || stop_flag == NULL) {
        return -1;
    }

    void *scratch = alloc_aligned((size_t)4096u, (size_t)64u);
    if (scratch == NULL) {
        return -1;
    }
    (void)scratch;

    size_t cap_mib = alloc_capacity_bytes() / ((size_t)1024u * (size_t)1024u);
    (void)fprintf(stderr,
                  "transport: ready on udp port=%u workers=%u arena_mib=%zu\n",
                  (unsigned int)cfg->port,
                  (unsigned int)cfg->worker_count,
                  cap_mib);

    struct timespec req;
    req.tv_sec = 0;
    req.tv_nsec = 50000000L;

    while (*stop_flag == 0) {
        (void)nanosleep(&req, NULL);
    }

    return 0;
}
