#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"
#include "config.h"
#include "protocol.h"
#include "store.h"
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

#define MAIN_MAX_CPUS 1024u
#define MAIN_MANIFEST_ARENA_BYTES ((size_t)262144u)

static volatile sig_atomic_t g_stop_flag = 0;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop_flag = 1;
}

static uint32_t detect_cpus(uint32_t *cpu_ids, uint32_t max_cpus)
{
    uint32_t count = 0u;

#ifdef __linux__
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        for (size_t cpu = 0u; cpu < (size_t)CPU_SETSIZE && count < max_cpus; cpu++) {
            if (CPU_ISSET(cpu, &set)) {
                cpu_ids[count] = (uint32_t)cpu;
                count++;
            }
        }
    }
    long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
    if (nprocs > 0L && count > (uint32_t)nprocs) {
        count = (uint32_t)nprocs;
    }
#else
    (void)cpu_ids;
    (void)max_cpus;
#endif

    if (count == 0u) {
        cpu_ids[0] = 0u;
        count = 1u;
    }

    const char *max_env = getenv("SERVER_MAX_WORKERS");
    if (max_env != NULL && max_env[0] != '\0') {
        char *end = NULL;
        long parsed = strtol(max_env, &end, 10);
        if (end != max_env && *end == '\0' && parsed > 0L) {
            uint32_t cap = (parsed > (long)max_cpus) ? max_cpus : (uint32_t)parsed;
            if (count > cap) {
                count = cap;
            }
        }
    }

    return count;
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

static int install_signal_handlers(void)
{
#if defined(__linux__) || defined(__unix__)
    struct sigaction sa;
    (void)memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) {
        return -1;
    }

    (void)memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGPIPE, &sa, NULL) != 0) {
        return -1;
    }
#else
    if (signal(SIGTERM, handle_signal) == SIG_ERR ||
        signal(SIGINT, handle_signal) == SIG_ERR ||
        signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        return -1;
    }
#endif
    return 0;
}

int main(void)
{
    alloc_init();

    if (install_signal_handlers() != 0) {
        (void)fprintf(stderr, "main: failed to install signal handlers\n");
        alloc_shutdown();
        return EXIT_FAILURE;
    }

    uint32_t cpu_ids[MAIN_MAX_CPUS];
    (void)memset(cpu_ids, 0, sizeof(cpu_ids));

    server_config_t cfg;
    cfg.port = parse_port(getenv("PORT"));
    cfg.worker_count = detect_cpus(cpu_ids, MAIN_MAX_CPUS);
    cfg.cpu_ids = cpu_ids;
    cfg.cpu_count = cfg.worker_count;
    cfg.models_dir = env_or_default("MODELS_DIR", "/models");
    cfg.data_dir = env_or_default("DATA_DIR", "/data");
    cfg.sink_dir = env_or_default("SINK_DIR", "/sinks");
    cfg.tls_cert_file = env_or_default("TLS_CERT_FILE", "/certs/server.crt");
    cfg.tls_key_file = env_or_default("TLS_KEY_FILE", "/certs/server.key");

    manifest_t *manifest = (manifest_t *)alloc_aligned(sizeof(manifest_t), 64u);
    void *manifest_arena = alloc_aligned(MAIN_MANIFEST_ARENA_BYTES, 64u);
    entity_store_t *store = (entity_store_t *)alloc_aligned(sizeof(entity_store_t), 64u);
    if (manifest == NULL || manifest_arena == NULL || store == NULL) {
        (void)fprintf(stderr, "main: failed to allocate startup structures\n");
        alloc_shutdown();
        return EXIT_FAILURE;
    }
    (void)memset(manifest, 0, sizeof(*manifest));
    (void)memset(store, 0, sizeof(*store));

    if (manifest_load(manifest, cfg.models_dir, manifest_arena, MAIN_MANIFEST_ARENA_BYTES) != 0) {
        (void)fprintf(stderr, "main: failed to load manifest from %s\n", cfg.models_dir);
        alloc_shutdown();
        return EXIT_FAILURE;
    }

    if (store_open(store, cfg.data_dir, cfg.worker_count) != 0) {
        (void)fprintf(stderr, "main: failed to open entity store from %s\n", cfg.data_dir);
        alloc_shutdown();
        return EXIT_FAILURE;
    }

    transport_deps_t deps;
    deps.cfg = &cfg;
    deps.manifest = manifest;
    deps.store = store;
    deps.stop_flag = &g_stop_flag;

    int rc = transport_run(&deps);

    store_close(store);
    alloc_shutdown();

    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
