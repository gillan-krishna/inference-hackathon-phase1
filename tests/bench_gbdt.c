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
    t.class_idx = (uint16_t)cls;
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
                           uint32_t iters,
                           gbdt_shard_pool_t *pool)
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
        if (force_fb && (f % 4u) == 0u) {
            feats[f] = 0.0; /* 25% zeros -> NaN under missing_type=ZERO */
        } else {
            feats[f] = ((f % 20u) == 0u) ? (double)NAN : rand_u(-10.0, 10.0);
        }
    }

    double out[GBDT_MAX_CLASSES];
    /* Warmup */
    for (uint32_t i = 0u; i < 200u; i++) {
        uint32_t fi = i % nfeat;
        if (!(force_fb && (fi % 4u) == 0u)) {
            feats[fi] = rand_u(-10.0, 10.0);
        }
        if (pool != NULL) {
            gbdt_predict_sharded(&m, feats, out, pool);
        } else {
            gbdt_predict(&m, feats, out);
        }
    }

    double sink = 0.0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0u; i < iters; i++) {
        uint32_t fi = i % nfeat;
        if (!(force_fb && (fi % 4u) == 0u)) {
            feats[fi] = rand_u(-10.0, 10.0);
        }
        if (pool != NULL) {
            gbdt_predict_sharded(&m, feats, out, pool);
        } else {
            gbdt_predict(&m, feats, out);
        }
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

static void bench_json_2000(void)
{
    /* Build a synthetic 200-feature model + 2000-feature (~28 KB) JSON payload (90% unused). */
    const uint32_t n_used = 200u;
    const uint32_t n_total = 2000u;
    char *json_buf = (char *)alloc_aligned(65536u, 64u);
    char *names_buf = (char *)alloc_aligned((size_t)n_used * 32u, 64u);
    gbdt_str_slot_t *slots = (gbdt_str_slot_t *)alloc_aligned(512u * sizeof(gbdt_str_slot_t), 64u);
    uint8_t *is_cat = (uint8_t *)alloc_aligned(n_used, 64u);
    (void)memset(slots, 0, 512u * sizeof(gbdt_str_slot_t));
    (void)memset(is_cat, 0, n_used);

    gbdt_model_t m;
    (void)memset(&m, 0, sizeof(m));
    m.num_features = n_used;
    m.feat_ht = slots;
    m.feat_ht_mask = 511u;
    m.feat_is_cat = is_cat;
    m.objective = GBDT_OBJ_MULTICLASS;
    m.num_classes = 32u;

    for (uint32_t i = 0u; i < n_used; i++) {
        char *nm = names_buf + ((size_t)i * 32u);
        int nlen = snprintf(nm, 32u, "feat_num_%04u", i * 10u);
        uint64_t h = gbdt_hash_str(nm, (size_t)nlen);
        uint32_t idx = (uint32_t)h & 511u;
        while (slots[idx].used != 0u) { idx = (idx + 1u) & 511u; }
        slots[idx].key = nm;
        slots[idx].hash = h;
        slots[idx].key_len = (uint32_t)nlen;
        slots[idx].value = i;
        slots[idx].used = 1u;

        uint32_t fp = gbdt_feature_fp(nm, (size_t)nlen);
        uint32_t w = (fp >> 26u) & 63u;
        m.feat_bloom[w] |= (UINT64_C(1) << ((fp >> 20u) & 63u)) |
                           (UINT64_C(1) << ((fp >> 14u) & 63u)) |
                           (UINT64_C(1) << ((fp >> 8u)  & 63u));
    }

    size_t pos = 0u;
    json_buf[pos++] = '{';
    for (uint32_t i = 0u; i < n_total; i++) {
        if (i > 0u) { json_buf[pos++] = ','; }
        int n = snprintf(json_buf + pos, 65536u - pos, "\"feat_num_%04u\":%.4f", i, rand_u(-500.0, 500.0));
        pos += (size_t)n;
    }
    json_buf[pos++] = '}';
    json_buf[pos] = '\0';

    double out_f[256];
    for (uint32_t i = 0u; i < 200u; i++) {
        (void)gbdt_extract_json_features(&m, json_buf, pos, out_f, 256u);
    }

    const uint32_t iters = 5000u;
    double sink = 0.0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0u; i < iters; i++) {
        if (gbdt_extract_json_features(&m, json_buf, pos, out_f, 256u) != GBDT_JSON_OK) {
            (void)fprintf(stderr, "json bench extract failed\n");
            exit(1);
        }
        sink += out_f[0];
    }
    uint64_t t1 = now_ns();
    double avg_us = (double)(t1 - t0) / ((double)iters * 1000.0);

    double preds[32];
    for (uint32_t c = 0u; c < 32u; c++) { preds[c] = 0.03125 + (double)c * 0.0001; }
    char rbuf[2048];
    uint64_t f0 = now_ns();
    size_t rlen_acc = 0u;
    for (uint32_t i = 0u; i < 20000u; i++) {
        rlen_acc += gbdt_format_response_json(rbuf, sizeof(rbuf), "req-0001", 8u, "fraud", 5u, "v3", 2u, &m, preds);
    }
    uint64_t f1 = now_ns();
    double fmt_us = (double)(f1 - f0) / (20000.0 * 1000.0);

    (void)printf("%-28s  bytes=%5zu feats=%4u/%4u  extract=%6.2f us  fmt32c=%5.2f us  (sink=%.2f, r=%zu)\n",
                 "json-2000f-90pct-unused", pos, n_used, n_total, avg_us, fmt_us, sink, rlen_acc);
}

static void bench_cat_workload(const char *label,
                               uint32_t ntrees,
                               uint32_t depth,
                               uint32_t nfeat,
                               uint32_t iters,
                               gbdt_shard_pool_t *pool)
{
    uint32_t *bitsets = (uint32_t *)alloc_aligned(64u * sizeof(uint32_t), 64u);
    for (uint32_t i = 0u; i < 64u; i++) {
        bitsets[i] = 0x55AA33CCu ^ (i * 0x9E3779B9u);
    }
    gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)ntrees * sizeof(gbdt_tree_t), 64u);
    double *base_m = (double *)alloc_aligned(sizeof(double), 64u);
    base_m[0] = 0.0;
    for (uint32_t t = 0u; t < ntrees; t++) {
        trees[t] = make_tree(nfeat, 0u, depth, false, false);
        /* Make root and depth-1 left node categorical splits. */
        gbdt_node_t *nd = (gbdt_node_t *)(uintptr_t)trees[t].nodes;
        nd[0].flags |= GBDT_NODE_CAT;
        nd[0].cat_offset = t & 63u;
        nd[0].cat_words = 1u;
        nd[1].flags |= GBDT_NODE_CAT;
        nd[1].cat_offset = (t + 7u) & 63u;
        nd[1].cat_words = 1u;
    }

    gbdt_model_t m;
    (void)memset(&m, 0, sizeof(m));
    m.library = GBDT_LIB_LIGHTGBM;
    m.objective = GBDT_OBJ_BINARY;
    m.num_classes = 1u;
    m.num_features = nfeat;
    m.use_f32_cmp = false;
    m.base_margins = base_m;
    m.cat_bitsets = bitsets;
    m.cat_bitsets_len = 64u;

    uint64_t t_c0 = now_ns();
    if (gbdt_compile_trees(&m, trees, ntrees) != 0) {
        (void)fprintf(stderr, "compile failed for %s\n", label);
        exit(1);
    }
    uint64_t t_c1 = now_ns();

    double *feats = (double *)alloc_aligned((size_t)nfeat * sizeof(double), 64u);
    for (uint32_t f = 0u; f < nfeat; f++) {
        feats[f] = (double)(f & 31u);
    }
    double out[1] = {0.0};
    for (uint32_t i = 0u; i < 100u; i++) {
        if (pool != NULL) {
            gbdt_predict_sharded(&m, feats, out, pool);
        } else {
            gbdt_predict(&m, feats, out);
        }
    }
    double sink = 0.0;
    uint64_t t0 = now_ns();
    for (uint32_t i = 0u; i < iters; i++) {
        feats[i % nfeat] = (double)((i * 7u) & 31u);
        if (pool != NULL) {
            gbdt_predict_sharded(&m, feats, out, pool);
        } else {
            gbdt_predict(&m, feats, out);
        }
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
    gbdt_shard_pool_t *pool = gbdt_shard_pool_create(3u);
    bench_workload("xgb-small-100t-d5-qs",   GBDT_LIB_XGBOOST,  GBDT_OBJ_BINARY,     1u,  100u, 5u,  64u, false, 20000u, NULL);
    bench_workload("xgb-med-500t-d6-qs",     GBDT_LIB_XGBOOST,  GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, false,  5000u, NULL);
    bench_workload("xgb-heavy-3000t-d6-qs",  GBDT_LIB_XGBOOST,  GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u, NULL);
    bench_workload("xgb-heavy-3000t-d6-4t",  GBDT_LIB_XGBOOST,  GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u, pool);
    bench_workload("lgb-3000t-d5-qs-1c",     GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u, 3000u, 5u, 128u, false,  1000u, NULL);
    bench_workload("lgb-3000t-d5-qs-4t",     GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u, 3000u, 5u, 128u, false,  1000u, pool);
    bench_workload("lgb-med-500t-d6-qs",     GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, false,  5000u, NULL);
    bench_workload("lgb-heavy-3000t-d6-qs",  GBDT_LIB_LIGHTGBM, GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u, NULL);
    bench_workload("lgb-heavy-3000t-d6-4t",  GBDT_LIB_LIGHTGBM, GBDT_OBJ_MULTICLASS, 5u, 3000u, 6u, 256u, false,  1000u, pool);
    bench_workload("lgb-deep-500t-d8-fb",    GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 8u, 128u, false,  5000u, NULL);
    bench_workload("lgb-zero-500t-d6-sp25",  GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY,     1u,  500u, 6u, 128u, true,   5000u, NULL);
    bench_cat_workload("lgb-cat-2000t-d6-1c", 2000u, 6u, 128u, 1000u, NULL);
    bench_cat_workload("lgb-cat-2000t-d6-4t", 2000u, 6u, 128u, 1000u, pool);
    bench_json_2000();
    gbdt_shard_pool_destroy(pool);
    alloc_shutdown();
    return 0;
}
