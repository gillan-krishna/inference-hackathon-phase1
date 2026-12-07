#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"
#include "config.h"
#include "transport.h"

#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <sched.h>
#include <unistd.h>
#endif

static volatile sig_atomic_t g_stop_flag = 0;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop_flag = 1;
}

static uint32_t detect_worker_count(void)
{
    uint32_t workers = 1u;

#ifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        int count = CPU_COUNT(&set);
        if (count > 0) {
            workers = (uint32_t)count;
        }
    }
#endif

    const char *max_env = getenv("SERVER_MAX_WORKERS");
    if (max_env != NULL && max_env[0] != '\0') {
        char *end = NULL;
        long parsed = strtol(max_env, &end, 10);
        if (end != max_env && *end == '\0' && parsed > 0L) {
            uint32_t cap = (parsed > 1024L) ? 1024u : (uint32_t)parsed;
            if (workers > cap) {
                workers = cap;
            }
        }
    }

    if (workers < 1u) {
        workers = 1u;
    } else if (workers > 1024u) {
        workers = 1024u;
    }

    return workers;
}

static uint16_t parse_port(const char *val)
{
    if (val == NULL || val[0] == '\0') {
        return 8443u;
    }

    char *end = NULL;
    long parsed = strtol(val, &end, 10);
    if (end == val || *end != '\0' || parsed < 1L || parsed > 65535L) {
        return 8443u;
    }

    return (uint16_t)parsed;
}

static const char *env_or_default(const char *name, const char *fallback)
{
    const char *val = getenv(name);
    if (val == NULL || val[0] == '\0') {
        return fallback;
    }
    return val;
}

int main(void)
{
    alloc_init();

#if defined(__linux__) || defined(__unix__)
    struct sigaction sa;
    (void)memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) {
        (void)fprintf(stderr, "main: failed to install signal handlers\n");
        alloc_shutdown();
        return EXIT_FAILURE;
    }
#else
    if (signal(SIGTERM, handle_signal) == SIG_ERR ||
        signal(SIGINT, handle_signal) == SIG_ERR) {
        (void)fprintf(stderr, "main: failed to install signal handlers\n");
        alloc_shutdown();
        return EXIT_FAILURE;
    }
#endif

    server_config_t cfg;
    cfg.port = parse_port(getenv("PORT"));
    cfg.worker_count = detect_worker_count();
    cfg.models_dir = env_or_default("MODELS_DIR", "/models");
    cfg.data_dir = env_or_default("DATA_DIR", "/data");
    cfg.sink_dir = env_or_default("SINK_DIR", "/sinks");
    cfg.tls_cert_file = env_or_default("TLS_CERT_FILE", "/certs/server.crt");
    cfg.tls_key_file = env_or_default("TLS_KEY_FILE", "/certs/server.key");

    int rc = transport_run(&cfg, &g_stop_flag);
    alloc_shutdown();

    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
