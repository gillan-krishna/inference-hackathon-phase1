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
                go_left = use_f32_cmp ? ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u) : false;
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
    t.class_idx = (uint16_t)class_idx;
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

static int test_lightgbm_file_load(void)
{
    static const char k_lgb_txt[] =
        "tree\n"
        "version=v4\n"
        "num_class=1\n"
        "num_tree_per_iteration=1\n"
        "max_feature_idx=1\n"
        "objective=binary sigmoid:1\n"
        "feature_names=amount merchant_cat\n"
        "Tree=0\n"
        "num_leaves=2\n"
        "split_feature=0\n"
        "threshold=100.5\n"
        "decision_type=2\n"
        "left_child=-1\n"
        "right_child=-2\n"
        "leaf_value=-0.4 0.8\n"
        "Tree=1\n"
        "num_leaves=2\n"
        "split_feature=1\n"
        "threshold=0\n"
        "decision_type=11\n"
        "left_child=-1\n"
        "right_child=-2\n"
        "leaf_value=0.6 -0.2\n"
        "cat_boundaries=0 1\n"
        "cat_threshold=5\n"
        "end of trees\n"
        "pandas_categorical:[[\"grocery\",\"travel\",\"fuel\"]]\n";

    FILE *fp = fopen("/tmp/test_lgb.txt", "wb");
    if (fp == NULL) {
        return -1;
    }
    (void)fwrite(k_lgb_txt, 1u, sizeof(k_lgb_txt) - 1u, fp);
    (void)fclose(fp);

    gbdt_model_t m;
    if (gbdt_model_load(&m, "/tmp/test_lgb.txt", GBDT_LIB_LIGHTGBM) != 0) {
        (void)fprintf(stderr, "FAIL: gbdt_model_load(lightgbm) failed\n");
        return -1;
    }

    uint32_t f_amt = gbdt_lookup_feature(&m, "amount", 6u);
    uint32_t f_cat = gbdt_lookup_feature(&m, "merchant_cat", 12u);
    int32_t c_groc = gbdt_lookup_category(&m, f_cat, "grocery", 7u);
    int32_t c_trav = gbdt_lookup_category(&m, f_cat, "travel", 6u);
    int32_t c_fuel = gbdt_lookup_category(&m, f_cat, "fuel", 4u);
    int32_t c_unk = gbdt_lookup_category(&m, f_cat, "other", 5u);
    if (f_amt != 0u || f_cat != 1u || c_groc != 0 || c_trav != 1 || c_fuel != 2 || c_unk != -1) {
        (void)fprintf(stderr, "FAIL: lightgbm feature/category lookup mismatch\n");
        return -1;
    }

    /* amount=200 (>100.5 -> +0.8), merchant_cat="fuel" (code 2, bit 2 set in 5 -> left -> +0.6) */
    double feats[2] = { 200.0, (double)c_fuel };
    double out = 0.0;
    gbdt_predict(&m, feats, &out);
    double exp1 = 1.0 / (1.0 + exp(-(0.8 + 0.6)));
    if (fabs(out - exp1) > 1e-12) {
        (void)fprintf(stderr, "FAIL: lgb file pred1 got=%.12g exp=%.12g\n", out, exp1);
        return -1;
    }

    /* amount=50 (<=100.5 -> -0.4), merchant_cat="travel" (code 1, bit 1 unset in 5 -> right -> -0.2) */
    feats[0] = 50.0;
    feats[1] = (double)c_trav;
    gbdt_predict(&m, feats, &out);
    double exp2 = 1.0 / (1.0 + exp(-(-0.4 - 0.2)));
    if (fabs(out - exp2) > 1e-12) {
        (void)fprintf(stderr, "FAIL: lgb file pred2 got=%.12g exp=%.12g\n", out, exp2);
        return -1;
    }

    (void)printf("PASS lightgbm model.txt file load + categorical + QS/FB hybrid\n");
    return 0;
}

static int test_xgboost_file_load(void)
{
    static const char k_xgb_json[] =
        "{\"learner\":{"
        "\"feature_names\":[\"amount\",\"merchant_cat\"],"
        "\"feature_types\":[\"float\",\"c\"],"
        "\"attributes\":{\"categories\":\"{\\\"merchant_cat\\\":[\\\"grocery\\\",\\\"travel\\\",\\\"fuel\\\"]}\"},"
        "\"learner_model_param\":{\"base_score\":\"[0.25]\",\"num_class\":\"0\",\"num_feature\":\"2\"},"
        "\"objective\":{\"name\":\"binary:logistic\"},"
        "\"gradient_booster\":{\"model\":{\"tree_info\":[0,0],\"trees\":["
        "{\"left_children\":[1,-1,-1],\"right_children\":[2,-1,-1],"
        "\"split_indices\":[0,0,0],\"split_conditions\":[100.0,-0.3,0.9],"
        "\"default_left\":[1,0,0],\"split_type\":[0,0,0]},"
        "{\"left_children\":[1,-1,-1],\"right_children\":[2,-1,-1],"
        "\"split_indices\":[1,0,0],\"split_conditions\":[0.0,0.5,-0.7],"
        "\"default_left\":[0,0,0],\"split_type\":[1,0,0],"
        "\"categories_nodes\":[0],\"categories_segments\":[0],\"categories_sizes\":[1],\"categories\":[2]}"
        "]}}}}";

    FILE *fp = fopen("/tmp/test_xgb.json", "wb");
    if (fp == NULL) {
        return -1;
    }
    (void)fwrite(k_xgb_json, 1u, sizeof(k_xgb_json) - 1u, fp);
    (void)fclose(fp);

    gbdt_model_t m;
    if (gbdt_model_load(&m, "/tmp/test_xgb.json", GBDT_LIB_XGBOOST) != 0) {
        (void)fprintf(stderr, "FAIL: gbdt_model_load(xgboost) failed\n");
        return -1;
    }

    if (gbdt_lookup_feature(&m, "amount", 6u) != 0u ||
        gbdt_lookup_feature(&m, "merchant_cat", 12u) != 1u ||
        gbdt_lookup_feature(&m, "unused", 6u) != UINT32_MAX ||
        gbdt_lookup_category(&m, 1u, "grocery", 7u) != 0 ||
        gbdt_lookup_category(&m, 1u, "travel", 6u) != 1 ||
        gbdt_lookup_category(&m, 1u, "fuel", 4u) != 2 ||
        gbdt_lookup_category(&m, 1u, "oov", 3u) != -1) {
        (void)fprintf(stderr, "FAIL: xgboost feature/category lookup mismatch\n");
        return -1;
    }

    /* Test selective JSON extraction + end-to-end prediction + response formatting. */
    static const char k_req_feats[] =
        "{\"unused_a\":999999.123456,\"amount\":100.0,\"unused_b\":\"skip_me\",\"merchant_cat\":\"fuel\"}";
    double jfeats[2];
    if (gbdt_extract_json_features(&m, k_req_feats, sizeof(k_req_feats) - 1u, jfeats, 2u) != GBDT_JSON_OK ||
        jfeats[0] != 100.0 || jfeats[1] != 2.0) {
        (void)fprintf(stderr, "FAIL: selective JSON extraction mismatch\n");
        return -1;
    }

    /* Type validation: number where categorical string is required -> GBDT_JSON_ERR_FEATURE_VALUE. */
    static const char k_bad_cat[] = "{\"amount\":10.0,\"merchant_cat\":123}";
    if (gbdt_extract_json_features(&m, k_bad_cat, sizeof(k_bad_cat) - 1u, jfeats, 2u) != GBDT_JSON_ERR_FEATURE_VALUE) {
        (void)fprintf(stderr, "FAIL: expected GBDT_JSON_ERR_FEATURE_VALUE for numeric cat\n");
        return -1;
    }
    /* Type validation: string where numeric is required -> GBDT_JSON_ERR_FEATURE_VALUE. */
    static const char k_bad_num[] = "{\"amount\":\"oops\",\"merchant_cat\":\"fuel\"}";
    if (gbdt_extract_json_features(&m, k_bad_num, sizeof(k_bad_num) - 1u, jfeats, 2u) != GBDT_JSON_ERR_FEATURE_VALUE) {
        (void)fprintf(stderr, "FAIL: expected GBDT_JSON_ERR_FEATURE_VALUE for string num\n");
        return -1;
    }
    /* OOV category -> NAN, null -> NAN. */
    static const char k_oov_null[] = "{\"amount\":null,\"merchant_cat\":\"unseen\"}";
    if (gbdt_extract_json_features(&m, k_oov_null, sizeof(k_oov_null) - 1u, jfeats, 2u) != GBDT_JSON_OK ||
        !isnan(jfeats[0]) || !isnan(jfeats[1])) {
        (void)fprintf(stderr, "FAIL: expected NAN for null/OOV\n");
        return -1;
    }

    char resp[256];
    double dummy_pred = 0.5;
    size_t rlen = gbdt_format_response_json(resp, sizeof(resp), "r1", 2u, "fraud", 5u, "v3", 2u, &m, &dummy_pred);
    if (rlen == 0u || strcmp(resp, "{\"request_id\":\"r1\",\"model_family\":\"fraud\",\"model_version\":\"v3\",\"output\":0.5}") != 0) {
        (void)fprintf(stderr, "FAIL: scalar response format got=%s\n", resp);
        return -1;
    }

    gbdt_model_t mc_dummy;
    (void)memset(&mc_dummy, 0, sizeof(mc_dummy));
    mc_dummy.objective = GBDT_OBJ_MULTICLASS;
    mc_dummy.num_classes = 3u;
    double mc_preds[3] = { 0.25, 0.5, 0.25 };
    size_t mlen = gbdt_format_response_json(resp, sizeof(resp), "r2", 2u, "clf", 3u, "v1", 2u, &mc_dummy, mc_preds);
    if (mlen == 0u || strcmp(resp, "{\"request_id\":\"r2\",\"model_family\":\"clf\",\"model_version\":\"v1\",\"output\":[0.25,0.5,0.25]}") != 0) {
        (void)fprintf(stderr, "FAIL: multiclass response format got=%s\n", resp);
        return -1;
    }

    /* base_margin = logit(0.25) = log(1/3).
     * amount=100.0 (not < 100.0 -> right -> +0.9), cat=2 (in categories -> right -> -0.7). */
    double feats[2] = { 100.0, 2.0 };
    double out = 0.0;
    gbdt_predict(&m, feats, &out);
    double margin = log(0.25 / 0.75) + 0.9 - 0.7;
    double exp1 = 1.0 / (1.0 + exp(-margin));
    if (fabs(out - exp1) > 1e-12) {
        (void)fprintf(stderr, "FAIL: xgb file pred1 got=%.12g exp=%.12g\n", out, exp1);
        return -1;
    }

    /* amount=NAN (default_left=1 -> -0.3), cat=1 (not in categories -> left -> +0.5). */
    feats[0] = (double)NAN;
    feats[1] = 1.0;
    gbdt_predict(&m, feats, &out);
    double margin2 = log(0.25 / 0.75) - 0.3 + 0.5;
    double exp2 = 1.0 / (1.0 + exp(-margin2));
    if (fabs(out - exp2) > 1e-12) {
        (void)fprintf(stderr, "FAIL: xgb file pred2 got=%.12g exp=%.12g\n", out, exp2);
        return -1;
    }

    (void)printf("PASS xgboost model.json file load + base_score logit + categorical + QS/FB hybrid\n");
    return 0;
}

static int test_parallel_model_set_load(void)
{
    gbdt_model_spec_t specs[2];
    specs[0].path = "/tmp/test_lgb.txt";
    specs[0].library = GBDT_LIB_LIGHTGBM;
    specs[1].path = "/tmp/test_xgb.json";
    specs[1].library = GBDT_LIB_XGBOOST;

    gbdt_model_set_t set;
    if (gbdt_model_set_load(&set, specs, 2u, 4u) != 0 ||
        set.count != 2u || set.loaded_count != 2u ||
        set.loaded[0] != 1u || set.loaded[1] != 1u) {
        (void)fprintf(stderr, "FAIL: parallel gbdt_model_set_load failed\n");
        return -1;
    }

    double f0[2] = { 200.0, 2.0 };
    double p0 = 0.0;
    gbdt_predict(&set.models[0], f0, &p0);
    double e0 = 1.0 / (1.0 + exp(-(0.8 + 0.6)));
    if (fabs(p0 - e0) > 1e-12) {
        (void)fprintf(stderr, "FAIL: parallel model 0 mismatch\n");
        return -1;
    }

    double f1[2] = { 100.0, 2.0 };
    double p1 = 0.0;
    gbdt_predict(&set.models[1], f1, &p1);
    double e1 = 1.0 / (1.0 + exp(-(log(0.25 / 0.75) + 0.9 - 0.7)));
    if (fabs(p1 - e1) > 1e-12) {
        (void)fprintf(stderr, "FAIL: parallel model 1 mismatch\n");
        return -1;
    }

    (void)printf("PASS parallel gbdt_model_set_load (2 models, 4 threads, exact parity)\n");
    return 0;
}

static int test_sharded_and_nested_json(void)
{
    gbdt_shard_pool_t *pool = gbdt_shard_pool_create(3u);
    if (pool == NULL) {
        (void)fprintf(stderr, "FAIL: gbdt_shard_pool_create returned NULL\n");
        return -1;
    }

    const uint32_t n_trees = 1200u;
    const uint32_t n_feats = 64u;
    const uint32_t n_classes = 5u;

    for (int lib_i = 0; lib_i < 2; lib_i++) {
        gbdt_library_t lib = (lib_i == 0) ? GBDT_LIB_XGBOOST : GBDT_LIB_LIGHTGBM;
        gbdt_model_t m;
        (void)memset(&m, 0, sizeof(m));
        m.library = lib;
        m.objective = GBDT_OBJ_MULTICLASS;
        m.num_classes = n_classes;
        m.num_features = n_feats;
        m.use_f32_cmp = (lib == GBDT_LIB_XGBOOST);
        double bm[5] = { 0.1, -0.2, 0.3, -0.1, 0.05 };
        m.base_margins = bm;

        gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)n_trees * sizeof(gbdt_tree_t), 64u);
        for (uint32_t t = 0u; t < n_trees; t++) {
            uint32_t n_nodes = 127u; /* depth 6 -> 64 leaves (>32 -> xgb_trees/num_trees) */
            gbdt_node_t *nodes = (gbdt_node_t *)alloc_aligned((size_t)n_nodes * sizeof(gbdt_node_t), 64u);
            for (uint32_t i = 0u; i < n_nodes; i++) {
                (void)memset(&nodes[i], 0, sizeof(nodes[i]));
                if (i < 63u) {
                    nodes[i].left_child = (2u * i) + 1u;
                    nodes[i].right_child = (2u * i) + 2u;
                    nodes[i].feature_idx = (uint32_t)(xorshift64() % n_feats);
                    nodes[i].threshold = (lib == GBDT_LIB_XGBOOST)
                                             ? (double)(float)rand_uniform(-2.0, 2.0)
                                             : rand_uniform(-2.0, 2.0);
                    nodes[i].flags = ((xorshift64() & 1u) != 0u) ? GBDT_NODE_DEFAULT_LEFT : 0u;
                    nodes[i].missing_type = (lib == GBDT_LIB_XGBOOST)
                                                ? (uint8_t)GBDT_MISS_NAN
                                                : (uint8_t)GBDT_MISS_NONE;
                } else {
                    nodes[i].flags = GBDT_NODE_LEAF;
                    nodes[i].threshold = (lib == GBDT_LIB_XGBOOST)
                                             ? (double)(float)rand_uniform(-0.1, 0.1)
                                             : rand_uniform(-0.1, 0.1);
                }
            }
            trees[t].nodes = nodes;
            trees[t].num_nodes = n_nodes;
            trees[t].class_idx = (uint16_t)(t % n_classes);
        }

        if (gbdt_compile_trees(&m, trees, n_trees) != 0) {
            (void)fprintf(stderr, "FAIL: compile sharded model lib=%d\n", lib_i);
            gbdt_shard_pool_destroy(pool);
            return -1;
        }

        double max_diff = 0.0;
        double feats[64];
        for (uint32_t s = 0u; s < 32u; s++) {
            for (uint32_t f = 0u; f < n_feats; f++) {
                feats[f] = ((xorshift64() % 10u) == 0u) ? (double)NAN : rand_uniform(-3.0, 3.0);
            }
            double p_ref[5] = {0};
            double p_shd[5] = {0};
            gbdt_predict(&m, feats, p_ref);
            gbdt_predict_sharded(&m, feats, p_shd, pool);
            for (uint32_t c = 0u; c < n_classes; c++) {
                double d = fabs(p_ref[c] - p_shd[c]);
                if (d > max_diff) { max_diff = d; }
            }
        }
        if (max_diff > 1e-12) {
            (void)fprintf(stderr, "FAIL: sharded parity lib=%d max_diff=%.3e\n", lib_i, max_diff);
            gbdt_shard_pool_destroy(pool);
            return -1;
        }
    }
    gbdt_shard_pool_destroy(pool);

    /* Strict RFC 8259 nested JSON validation. */
    gbdt_model_t jm;
    (void)memset(&jm, 0, sizeof(jm));
    jm.num_features = 1u;
    double out_f[1] = {0.0};

    const char *valid_nested = "{\"x\":{\"a\":[1,true,false,null,\"ok\"]}}";
    if (gbdt_extract_json_features(&jm, valid_nested, strlen(valid_nested), out_f, 1u) !=
        GBDT_JSON_ERR_FEATURE_VALUE) {
        (void)fprintf(stderr, "FAIL: valid nested JSON should return FEATURE_VALUE\n");
        return -1;
    }
    const char *bad_nested1 = "{\"x\":{\"a\":tru}}";
    if (gbdt_extract_json_features(&jm, bad_nested1, strlen(bad_nested1), out_f, 1u) !=
        GBDT_JSON_ERR_MALFORMED) {
        (void)fprintf(stderr, "FAIL: malformed nested token should return MALFORMED\n");
        return -1;
    }
    const char *bad_nested2 = "{\"x\":[1,]}";
    if (gbdt_extract_json_features(&jm, bad_nested2, strlen(bad_nested2), out_f, 1u) !=
        GBDT_JSON_ERR_MALFORMED) {
        (void)fprintf(stderr, "FAIL: malformed nested trailing comma should return MALFORMED\n");
        return -1;
    }

    (void)printf("PASS sharded 1200-tree parity (XGB+LGB, <1e-12) + RFC 8259 nested JSON\n");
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
    rc |= test_lightgbm_file_load();
    rc |= test_xgboost_file_load();
    rc |= test_parallel_model_set_load();
    rc |= test_sharded_and_nested_json();
    alloc_shutdown();
    return (rc == 0) ? 0 : 1;
}
