#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"
#include "config.h"
#include "gbdt.h"
#include "protocol.h"
#include "store.h"
#include "transport.h"

#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>
#endif

#define MAIN_MAX_CPUS 1024u
#define MAIN_MANIFEST_ARENA_BYTES ((size_t)262144u)
#define MAIN_MANIFEST_SLOTS 4u

static _Alignas(64) volatile sig_atomic_t g_stop_flag = 0;
static _Alignas(64) volatile sig_atomic_t g_reload_flag = 0;
static int g_reload_pipe[2] = { -1, -1 };

static void handle_signal(int sig)
{
    (void)sig;
    g_stop_flag = 1;
}

static void handle_sighup(int sig)
{
    (void)sig;
    __atomic_store_n(&g_reload_flag, 1, __ATOMIC_RELEASE);
#ifdef __linux__
    int wfd = g_reload_pipe[1];
    if (wfd >= 0) {
        char b = 1;
        ssize_t ignored = write(wfd, &b, 1u);
        (void)ignored;
    }
#endif
}

typedef struct manifest_reloader {
    pthread_mutex_t mu;
    const char *models_dir;
    manifest_t *slots[MAIN_MANIFEST_SLOTS];
    void *arenas[MAIN_MANIFEST_SLOTS];
    uint32_t current_idx;
    _Alignas(64) const manifest_t *active;
} manifest_reloader_t;

static const manifest_t *reload_manifest_cb(void *ctx)
{
    manifest_reloader_t *r = (manifest_reloader_t *)ctx;
    (void)pthread_mutex_lock(&r->mu);
    if (__atomic_exchange_n(&g_reload_flag, 0, __ATOMIC_ACQ_REL) != 0) {
        uint32_t next_idx = (r->current_idx + 1u) % MAIN_MANIFEST_SLOTS;
        manifest_t *next_m = r->slots[next_idx];
        (void)memset(next_m, 0, sizeof(*next_m));
        if (manifest_load(next_m, r->models_dir, r->arenas[next_idx],
                          MAIN_MANIFEST_ARENA_BYTES) == 0) {
            r->current_idx = next_idx;
            __atomic_store_n(&r->active, next_m, __ATOMIC_RELEASE);
            (void)fprintf(stderr, "main: hot-reloaded manifest from %s (models=%zu sinks=%zu)\n",
                          r->models_dir, next_m->model_count, next_m->sink_count);
        } else {
            (void)fprintf(stderr, "main: hot-reload manifest from %s failed; keeping previous\n",
                          r->models_dir);
        }
    }
    const manifest_t *cur = __atomic_load_n(&r->active, __ATOMIC_ACQUIRE);
    (void)pthread_mutex_unlock(&r->mu);
    return cur;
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

#ifdef SIGHUP
    (void)memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sighup;
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGHUP, &sa, NULL) != 0) {
        return -1;
    }
#endif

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

    manifest_reloader_t reloader;
    (void)memset(&reloader, 0, sizeof(reloader));
    if (pthread_mutex_init(&reloader.mu, NULL) != 0) {
        (void)fprintf(stderr, "main: failed to init reload mutex\n");
        alloc_shutdown();
        return EXIT_FAILURE;
    }
    reloader.models_dir = cfg.models_dir;
    for (uint32_t i = 0u; i < MAIN_MANIFEST_SLOTS; i++) {
        reloader.slots[i] = (manifest_t *)alloc_aligned(sizeof(manifest_t), 64u);
        reloader.arenas[i] = alloc_aligned(MAIN_MANIFEST_ARENA_BYTES, 64u);
        if (reloader.slots[i] == NULL || reloader.arenas[i] == NULL) {
            (void)fprintf(stderr, "main: failed to allocate manifest slot %u\n", (unsigned int)i);
            (void)pthread_mutex_destroy(&reloader.mu);
            alloc_shutdown();
            return EXIT_FAILURE;
        }
        (void)memset(reloader.slots[i], 0, sizeof(*reloader.slots[i]));
    }

    entity_store_t *store = (entity_store_t *)alloc_aligned(sizeof(entity_store_t), 64u);
    if (store == NULL) {
        (void)fprintf(stderr, "main: failed to allocate startup structures\n");
        (void)pthread_mutex_destroy(&reloader.mu);
        alloc_shutdown();
        return EXIT_FAILURE;
    }
    (void)memset(store, 0, sizeof(*store));

    if (manifest_load(reloader.slots[0], cfg.models_dir, reloader.arenas[0],
                      MAIN_MANIFEST_ARENA_BYTES) != 0) {
        (void)fprintf(stderr, "main: failed to load manifest from %s\n", cfg.models_dir);
        (void)pthread_mutex_destroy(&reloader.mu);
        alloc_shutdown();
        return EXIT_FAILURE;
    }
    reloader.current_idx = 0u;
    __atomic_store_n(&reloader.active, reloader.slots[0], __ATOMIC_RELEASE);

    gbdt_model_set_t *model_set = (gbdt_model_set_t *)alloc_aligned(sizeof(gbdt_model_set_t), 64u);
    if (model_set == NULL) {
        (void)fprintf(stderr, "main: failed to allocate model_set\n");
        (void)pthread_mutex_destroy(&reloader.mu);
        alloc_shutdown();
        return EXIT_FAILURE;
    }
    (void)memset(model_set, 0, sizeof(*model_set));

    const manifest_t *init_m = reloader.slots[0];
    if (init_m->model_count > 0u) {
        gbdt_model_spec_t specs[MANIFEST_MAX_MODELS];
        char *path_arena = (char *)alloc_aligned(init_m->model_count * (size_t)1024u, 64u);
        if (path_arena != NULL) {
            for (size_t i = 0u; i < init_m->model_count; i++) {
                const model_route_t *mr = &init_m->models[i];
                specs[i].path = NULL;
                specs[i].library = GBDT_LIB_XGBOOST;
                if (mr->path.data != NULL && mr->path.len > 0u) {
                    char *dst_p = path_arena + (i * (size_t)1024u);
                    int pn = snprintf(dst_p, (size_t)1024u, "%s/%.*s",
                                      cfg.models_dir, (int)mr->path.len, mr->path.data);
                    if (pn > 0 && (size_t)pn < (size_t)1024u) {
                        specs[i].path = dst_p;
                    }
                }
                if (mr->library.data != NULL && mr->library.len == 8u &&
                    memcmp(mr->library.data, "lightgbm", 8u) == 0) {
                    specs[i].library = GBDT_LIB_LIGHTGBM;
                }
            }
            (void)gbdt_model_set_load(model_set, specs, (uint32_t)init_m->model_count, cfg.worker_count);
        }
    }

    bool store_opened = false;
    if (model_set->loaded_count > 0u) {
        (void)fprintf(stderr, "main: Phase 2 GBDT engine active (loaded=%u/%u models)\n",
                      (unsigned int)model_set->loaded_count, (unsigned int)model_set->count);
    } else {
        if (store_open(store, cfg.data_dir, cfg.worker_count) != 0) {
            (void)fprintf(stderr, "main: failed to open entity store from %s\n", cfg.data_dir);
            (void)pthread_mutex_destroy(&reloader.mu);
            alloc_shutdown();
            return EXIT_FAILURE;
        }
        store_opened = true;
    }

#ifdef __linux__
    if (pipe2(g_reload_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        g_reload_pipe[0] = -1;
        g_reload_pipe[1] = -1;
    }
#endif

    transport_deps_t deps;
    deps.cfg = &cfg;
    deps.manifest = reloader.slots[0];
    deps.store = store;
    deps.models = model_set;
    deps.stop_flag = &g_stop_flag;
    deps.reload_flag = &g_reload_flag;
    deps.active_manifest = &reloader.active;
    deps.reload_fn = reload_manifest_cb;
    deps.reload_ctx = &reloader;
    deps.reload_wake_fd = g_reload_pipe[0];

    int rc = transport_run(&deps);

#ifdef __linux__
    if (g_reload_pipe[0] >= 0) {
        (void)close(g_reload_pipe[0]);
        g_reload_pipe[0] = -1;
    }
    if (g_reload_pipe[1] >= 0) {
        (void)close(g_reload_pipe[1]);
        g_reload_pipe[1] = -1;
    }
#endif

    if (store_opened) {
        store_close(store);
    }
    (void)pthread_mutex_destroy(&reloader.mu);
    alloc_shutdown();

    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
