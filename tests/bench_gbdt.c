#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"
#include "gbdt.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t g_rng = UINT64_C(0x9e3779b97f4a7c15);

static uint64_t xorshift64(void)
{
    uint64_t x = g_rng;
    x ^= x << 13u;
    x ^= x >> 7u;
    x ^= x << 17u;
    g_rng = x;
    return x;
}

static double rand_u(double lo, double hi)
{
    double u = (double)(xorshift64() >> 11u) * (1.0 / 9007199254740992.0);
    return lo + u * (hi - lo);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static gbdt_tree_t make_tree(uint32_t nfeat, uint32_t cls, uint32_t depth, bool use_f32, bool force_fb)
{
    uint32_t nnodes = (1u << (depth + 1u)) - 1u;
    gbdt_node_t *nodes = (gbdt_node_t *)alloc_aligned((size_t)nnodes * sizeof(gbdt_node_t), 64u);
    (void)memset(nodes, 0, (size_t)nnodes * sizeof(gbdt_node_t));

    uint32_t first_leaf = (1u << depth) - 1u;
    for (uint32_t i = 0u; i < first_leaf; i++) {
        nodes[i].left_child = (2u * i) + 1u;
        nodes[i].right_child = (2u * i) + 2u;
        nodes[i].feature_idx = (uint32_t)(xorshift64() % nfeat);
        nodes[i].threshold = rand_u(-10.0, 10.0);
        nodes[i].flags = ((xorshift64() & 1u) != 0u) ? GBDT_NODE_DEFAULT_LEFT : 0u;
        nodes[i].missing_type = force_fb ? (uint8_t)GBDT_MISS_ZERO
                              : (use_f32 ? (uint8_t)GBDT_MISS_NAN : (uint8_t)GBDT_MISS_NONE);
    }
    for (uint32_t i = first_leaf; i < nnodes; i++) {
        nodes[i].flags = GBDT_NODE_LEAF;
        nodes[i].threshold = rand_u(-0.1, 0.1);
    }

    gbdt_tree_t t;
    t.nodes = nodes;
    t.num_nodes = nnodes;
    t.class_idx = cls;
    return t;
}

static void bench_workload(const char *label,
                           gbdt_library_t lib,
                           gbdt_objective_t obj,
                           uint32_t nclasses,
                           uint32_t ntrees,
                           uint32_t depth,
                           uint32_t nfeat,
                           bool force_fb,
                           uint32_t iters)
{
    bool use_f32 = (lib == GBDT_LIB_XGBOOST);
    gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)ntrees * sizeof(gbdt_tree_t), 64u);
    double *base_m = (double *)alloc_aligned((size_t)nclasses * sizeof(double), 64u);
    for (uint32_t c = 0u; c < nclasses; c++) {
        base_m[c] = 0.0;
    }
    for (uint32_t i = 0u; i < ntrees; i++) {
        trees[i] = make_tree(nfeat, i % nclasses, depth, use_f32, force_fb);
    }

    gbdt_model_t m;
    (void)memset(&m, 0, sizeof(m));
    m.library = lib;
    m.objective = obj;
    m.num_classes = nclasses;
    m.num_features = nfeat;
    m.use_f32_cmp = use_f32;
    m.base_margins = base_m;

    uint64_t t_c0 = now_ns();
    if (gbdt_compile_trees(&m, trees, ntrees) != 0) {
        (void)fprintf(stderr, "compile failed for %s\n", label);
        exit(1);
    }
    uint64_t t_c1 = now_ns();

    double *feats = (double *)alloc_aligned((size_t)nfeat * sizeof(double), 64u);
    for (uint32_t f = 0u; f < nfeat; f++) {
        feats[f] = ((f % 20u) == 0u) ? (double)NAN : rand_u(-10.0, 10.0);
    }

    double out[GBDT_MAX_CLASSES];
    /* Warmup */
    for (uint32_t i = 0u; i < 200u; i++) {
        feats[i % nfeat] = rand_u(-10.0, 10.0);
        gbdt_predict(&m, feats, out);
    }

    double sink = 0.0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0u; i < iters; i++) {
        feats[i % nfeat] = rand_u(-10.0, 10.0);
        gbdt_predict(&m, feats, out);
        sink += out[0];
    }
    uint64_t t1 = now_ns();

    double avg_us = (double)(t1 - t0) / ((double)iters * 1000.0);
    double rps_1c = 1e6 / avg_us;
    double compile_ms = (double)(t_c1 - t_c0) / 1e6;
    (void)printf("%-28s  trees=%4u depth=%u  qs_blk=%2u fb=%4u  compile=%6.2f ms  lat=%7.2f us  1c_rps=%9.0f  (sink=%.3f)\n",
                 label, ntrees, depth, m.num_qs_blocks, m.num_fallback_trees,
                 compile_ms, avg_us, rps_1c, sink);
}

int main(void)
{
    alloc_init();
    bench_workload("xgb-small-100t-d5-qs",   GBDT_LIB_XGBOOST,  GBDT_OBJ_BINARY,     1u,  100u, 5u,  64u, false, 20000u);
    bench_workload("xgb-med-500t-d6-qs",     GBDT_LIB_XGBOOST,  GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, false,  5000u);
    bench_workload("xgb-heavy-3000t-d6-qs",  GBDT_LIB_XGBOOST,  GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u);
    bench_workload("lgb-med-500t-d6-qs",     GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, false,  5000u);
    bench_workload("lgb-heavy-3000t-d6-qs",  GBDT_LIB_LIGHTGBM, GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u);
    bench_workload("lgb-deep-500t-d8-fb",    GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 8u, 128u, false,  5000u);
    bench_workload("lgb-zero-500t-d6-fb",    GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, true,   5000u);
    alloc_shutdown();
    return 0;
}
