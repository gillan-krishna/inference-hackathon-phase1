#include "alloc.h"
#include "gbdt.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng_state = UINT64_C(0x123456789abcdef0);

static uint64_t xorshift64(void)
{
    uint64_t x = rng_state;
    x ^= x << 13u;
    x ^= x >> 7u;
    x ^= x << 17u;
    rng_state = x;
    return x;
}

static double rand_uniform(double lo, double hi)
{
    double u = (double)(xorshift64() >> 11u) * (1.0 / 9007199254740992.0);
    return lo + u * (hi - lo);
}

static double ref_eval_tree(const gbdt_tree_t *tree,
                            const uint32_t *cat_bitsets,
                            const double *features,
                            bool use_f32_cmp)
{
    uint32_t idx = 0u;
    for (;;) {
        const gbdt_node_t *nd = &tree->nodes[idx];
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            return nd->threshold;
        }
        double val = features[nd->feature_idx];
        bool go_left;
        if ((nd->flags & GBDT_NODE_CAT) != 0u) {
            if (isnan(val) || val < 0.0) {
                go_left = ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u);
            } else {
                uint32_t u = (uint32_t)(int32_t)val;
                uint32_t w = u >> 5u;
                bool matched = (w < (uint32_t)nd->cat_words) &&
                               (((cat_bitsets[nd->cat_offset + w] >> (u & 31u)) & 1u) != 0u);
                go_left = ((nd->flags & GBDT_NODE_CAT_MATCH_RIGHT) != 0u) ? !matched : matched;
            }
        } else {
            bool is_miss = isnan(val);
            if (!use_f32_cmp) {
                if (nd->missing_type == (uint8_t)GBDT_MISS_NONE && is_miss) {
                    val = 0.0;
                    is_miss = false;
                } else if (nd->missing_type == (uint8_t)GBDT_MISS_ZERO && !is_miss && val == 0.0) {
                    is_miss = true;
                }
            }
            if (is_miss) {
                go_left = ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u);
            } else if (use_f32_cmp) {
                go_left = ((float)val < (float)nd->threshold);
            } else {
                go_left = (val <= nd->threshold);
            }
        }
        idx = go_left ? nd->left_child : nd->right_child;
    }
}

static gbdt_tree_t build_random_tree(uint32_t num_features,
                                     uint32_t class_idx,
                                     uint32_t depth,
                                     bool use_f32_cmp,
                                     bool allow_cat,
                                     uint32_t *cat_bitsets,
                                     uint32_t *cat_len)
{
    uint32_t num_nodes = (1u << (depth + 1u)) - 1u;
    gbdt_node_t *nodes = (gbdt_node_t *)alloc_aligned((size_t)num_nodes * sizeof(gbdt_node_t), 64u);
    (void)memset(nodes, 0, (size_t)num_nodes * sizeof(gbdt_node_t));

    uint32_t first_leaf = (1u << depth) - 1u;
    for (uint32_t i = 0u; i < first_leaf; i++) {
        nodes[i].left_child = (2u * i) + 1u;
        nodes[i].right_child = (2u * i) + 2u;
        nodes[i].feature_idx = (uint32_t)(xorshift64() % num_features);
        uint8_t def_left = ((xorshift64() & 1u) != 0u) ? GBDT_NODE_DEFAULT_LEFT : 0u;

        if (allow_cat && (xorshift64() % 5u) == 0u) {
            nodes[i].flags = GBDT_NODE_CAT | def_left |
                             (use_f32_cmp ? GBDT_NODE_CAT_MATCH_RIGHT : 0u);
            nodes[i].cat_offset = *cat_len;
            nodes[i].cat_words = 1u;
            cat_bitsets[*cat_len] = (uint32_t)(xorshift64() & 0xFFFFu);
            (*cat_len)++;
            nodes[i].missing_type = (uint8_t)GBDT_MISS_NAN;
        } else {
            nodes[i].flags = def_left;
            nodes[i].threshold = rand_uniform(-10.0, 10.0);
            if (use_f32_cmp) {
                nodes[i].missing_type = (uint8_t)GBDT_MISS_NAN;
            } else {
                uint64_t r = xorshift64() % 3u;
                nodes[i].missing_type = (r == 0u) ? (uint8_t)GBDT_MISS_NONE
                                      : (r == 1u) ? (uint8_t)GBDT_MISS_NAN
                                                  : (uint8_t)GBDT_MISS_ZERO;
            }
        }
    }
    for (uint32_t i = first_leaf; i < num_nodes; i++) {
        nodes[i].flags = GBDT_NODE_LEAF;
        nodes[i].threshold = rand_uniform(-0.5, 0.5);
    }

    gbdt_tree_t t;
    t.nodes = nodes;
    t.num_nodes = num_nodes;
    t.class_idx = class_idx;
    return t;
}

static int run_parity_suite(gbdt_library_t lib, gbdt_objective_t obj, uint32_t num_classes, bool allow_cat)
{
    const uint32_t num_features = 16u;
    const uint32_t num_trees = 140u * num_classes;
    bool use_f32 = (lib == GBDT_LIB_XGBOOST);

    uint32_t *cat_bitsets = (uint32_t *)alloc_aligned(65536u * sizeof(uint32_t), 64u);
    uint32_t cat_len = 0u;
    gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)num_trees * sizeof(gbdt_tree_t), 64u);
    double *base_margins = (double *)alloc_aligned((size_t)num_classes * sizeof(double), 64u);
    for (uint32_t c = 0u; c < num_classes; c++) {
        base_margins[c] = rand_uniform(-0.3, 0.3);
    }

    for (uint32_t i = 0u; i < num_trees; i++) {
        uint32_t depth = (uint32_t)(3u + (xorshift64() % 4u)); /* 8..64 leaves */
        trees[i] = build_random_tree(num_features, i % num_classes, depth, use_f32, allow_cat,
                                     cat_bitsets, &cat_len);
    }

    gbdt_model_t m;
    (void)memset(&m, 0, sizeof(m));
    m.library = lib;
    m.objective = obj;
    m.num_classes = num_classes;
    m.num_features = num_features;
    m.use_f32_cmp = use_f32;
    m.base_margins = base_margins;
    m.cat_bitsets = cat_bitsets;
    m.cat_bitsets_len = cat_len;

    if (gbdt_compile_trees(&m, trees, num_trees) != 0) {
        (void)fprintf(stderr, "FAIL: gbdt_compile_trees returned -1\n");
        return -1;
    }

    double feats[16];
    double got[GBDT_MAX_CLASSES];
    double ref[GBDT_MAX_CLASSES];

    for (uint32_t sample = 0u; sample < 500u; sample++) {
        for (uint32_t f = 0u; f < num_features; f++) {
            uint64_t r = xorshift64() % 10u;
            if (r == 0u) {
                feats[f] = (double)NAN;
            } else if (r == 1u) {
                feats[f] = 0.0;
            } else if (allow_cat && (r == 2u || r == 3u)) {
                feats[f] = (double)(xorshift64() % 16u);
            } else {
                feats[f] = rand_uniform(-12.0, 12.0);
            }
        }

        gbdt_predict(&m, feats, got);

        for (uint32_t c = 0u; c < num_classes; c++) {
            ref[c] = base_margins[c];
        }
        for (uint32_t i = 0u; i < num_trees; i++) {
            ref[trees[i].class_idx] += ref_eval_tree(&trees[i], cat_bitsets, feats, use_f32);
        }
        if (obj == GBDT_OBJ_BINARY) {
            ref[0] = 1.0 / (1.0 + exp(-ref[0]));
        } else if (obj == GBDT_OBJ_POISSON) {
            ref[0] = exp(ref[0]);
        } else if (obj == GBDT_OBJ_MULTICLASS) {
            double mx = ref[0];
            for (uint32_t c = 1u; c < num_classes; c++) {
                if (ref[c] > mx) {
                    mx = ref[c];
                }
            }
            double se = 0.0;
            for (uint32_t c = 0u; c < num_classes; c++) {
                ref[c] = exp(ref[c] - mx);
                se += ref[c];
            }
            for (uint32_t c = 0u; c < num_classes; c++) {
                ref[c] /= se;
            }
        }

        for (uint32_t c = 0u; c < num_classes; c++) {
            double diff = fabs(got[c] - ref[c]);
            double tol = 1e-11 * (1.0 + fabs(ref[c]));
            if (diff > tol || isnan(got[c])) {
                (void)fprintf(stderr,
                              "FAIL lib=%d obj=%d sample=%u class=%u got=%.15g ref=%.15g diff=%.3e\n",
                              (int)lib, (int)obj, sample, c, got[c], ref[c], diff);
                return -1;
            }
        }
    }

    (void)printf("PASS lib=%s obj=%d classes=%u cat=%d qs_blocks=%u fb_trees=%u (500 samples, err < 1e-11)\n",
                 (lib == GBDT_LIB_XGBOOST) ? "xgb" : "lgb",
                 (int)obj, num_classes, (int)allow_cat, m.num_qs_blocks, m.num_fallback_trees);
    return 0;
}

int main(void)
{
    alloc_init();
    int rc = 0;
    rc |= run_parity_suite(GBDT_LIB_XGBOOST, GBDT_OBJ_REGRESSION, 1u, false);
    rc |= run_parity_suite(GBDT_LIB_XGBOOST, GBDT_OBJ_BINARY, 1u, true);
    rc |= run_parity_suite(GBDT_LIB_XGBOOST, GBDT_OBJ_MULTICLASS, 5u, true);
    rc |= run_parity_suite(GBDT_LIB_XGBOOST, GBDT_OBJ_POISSON, 1u, false);
    rc |= run_parity_suite(GBDT_LIB_LIGHTGBM, GBDT_OBJ_REGRESSION, 1u, false);
    rc |= run_parity_suite(GBDT_LIB_LIGHTGBM, GBDT_OBJ_BINARY, 1u, true);
    rc |= run_parity_suite(GBDT_LIB_LIGHTGBM, GBDT_OBJ_MULTICLASS, 4u, true);
    rc |= run_parity_suite(GBDT_LIB_LIGHTGBM, GBDT_OBJ_POISSON, 1u, false);
    alloc_shutdown();
    return (rc == 0) ? 0 : 1;
}
