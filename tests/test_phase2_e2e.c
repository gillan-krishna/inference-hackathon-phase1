#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alloc.h"
#include "gbdt.h"
#include "protocol.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int write_text(const char *path, const char *txt)
{
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return -1;
    }
    size_t n = strlen(txt);
    size_t w = fwrite(txt, 1u, n, fp);
    (void)fclose(fp);
    return (w == n) ? 0 : -1;
}

static int run_request(const manifest_t *man,
                       const gbdt_model_set_t *mset,
                       gbdt_shard_pool_t *pool,
                       const char *body,
                       const char *ct,
                       infer_err_t *out_err,
                       char *resp_buf,
                       size_t resp_cap)
{
    parsed_phase2_request_t p2;
    infer_err_t err = parse_infer_request_phase2(body, strlen(body), ct, strlen(ct), man, &p2);
    if (err != INFER_OK) {
        *out_err = err;
        return 0;
    }
    if (p2.model_index >= mset->count || mset->loaded[p2.model_index] == 0u) {
        *out_err = INFER_ERR_MODEL;
        return 0;
    }
    const gbdt_model_t *gm = &mset->models[p2.model_index];
    double feats[64];
    gbdt_json_rc_t jrc = gbdt_extract_json_features(
        gm, p2.features_obj_raw.data, p2.features_obj_raw.len, feats, 64u);
    if (jrc == GBDT_JSON_ERR_MALFORMED && p2.fast_path) {
        err = parse_infer_request_phase2_general(body, strlen(body), ct, strlen(ct), man, &p2);
        if (err != INFER_OK) {
            *out_err = err;
            return 0;
        }
        gm = &mset->models[p2.model_index];
        jrc = gbdt_extract_json_features(
            gm, p2.features_obj_raw.data, p2.features_obj_raw.len, feats, 64u);
    }
    if (jrc == GBDT_JSON_ERR_MALFORMED) {
        *out_err = INFER_ERR_MALFORMED;
        return 0;
    }
    if (jrc == GBDT_JSON_ERR_FEATURE_VALUE) {
        *out_err = INFER_ERR_FEATURE_VALUE;
        return 0;
    }
    double preds[GBDT_MAX_CLASSES];
    gbdt_predict_sharded(gm, feats, preds, pool);
    size_t n = gbdt_format_response_json(
        resp_buf, resp_cap,
        p2.request_id_raw.data, p2.request_id_raw.len,
        p2.model_family_raw.data, p2.model_family_raw.len,
        p2.model_version_raw.data, p2.model_version_raw.len,
        gm, preds);
    if (n == 0u) {
        return -1;
    }
    *out_err = INFER_OK;
    return 0;
}

int main(void)
{
    alloc_init();

    const char *dir = "/tmp/p2_e2e_models";
    (void)mkdir(dir, 0755);

    const char *lgb_txt =
        "tree\n"
        "version=v4\n"
        "num_class=1\n"
        "num_tree_per_iteration=1\n"
        "max_feature_idx=1\n"
        "objective=binary sigmoid:1\n"
        "feature_names=amount country\n"
        "feature_infos=[0:1000] 0:1:2\n"
        "pandas_categorical:[[\"US\",\"IN\",\"DE\"]]\n"
        "\n"
        "Tree=0\n"
        "num_leaves=2\n"
        "split_feature=0\n"
        "threshold=100.0\n"
        "decision_type=2\n"
        "left_child=-1\n"
        "right_child=-2\n"
        "leaf_value=-0.5 0.8\n"
        "\n"
        "Tree=1\n"
        "num_leaves=2\n"
        "split_feature=1\n"
        "threshold=0\n"
        "decision_type=1\n"
        "cat_boundaries=0 1\n"
        "cat_threshold=5\n"
        "left_child=-1\n"
        "right_child=-2\n"
        "leaf_value=0.6 -0.4\n"
        "\n"
        "end of trees\n";

    const char *xgb_json =
        "{"
        "\"learner\":{"
        "\"feature_names\":[\"x0\",\"cat0\"],"
        "\"feature_types\":[\"float\",\"c\"],"
        "\"attributes\":{\"categories\":\"{\\\"cat0\\\":[\\\"a\\\",\\\"b\\\",\\\"c\\\"]}\"},"
        "\"learner_model_param\":{\"base_score\":\"[2.5E-1]\",\"num_class\":\"0\",\"num_feature\":\"2\"},"
        "\"objective\":{\"name\":\"binary:logistic\"},"
        "\"gradient_booster\":{\"model\":{\"gbtree_model_param\":{\"num_trees\":\"1\"},"
        "\"tree_info\":[0],"
        "\"trees\":[{"
        "\"tree_param\":{\"num_nodes\":\"3\"},"
        "\"left_children\":[1,-1,-1],"
        "\"right_children\":[2,-1,-1],"
        "\"split_indices\":[0,0,0],"
        "\"split_conditions\":[50.0,-0.2,0.9],"
        "\"default_left\":[1,0,0],"
        "\"split_type\":[0,0,0],"
        "\"categories\":[],\"categories_nodes\":[],\"categories_segments\":[],\"categories_sizes\":[]"
        "}]}}}"
        "}";

    const char *manifest_json =
        "{"
        "\"models\":["
        "{\"model_family\":\"fraud\",\"model_version\":\"v1\",\"library\":\"lightgbm\",\"path\":\"/tmp/p2_e2e_models/lgb.txt\"},"
        "{\"model_family\":\"credit\",\"model_version\":\"v2\",\"library\":\"xgboost\",\"path\":\"/tmp/p2_e2e_models/xgb.json\"}"
        "]"
        "}";

    if (write_text("/tmp/p2_e2e_models/lgb.txt", lgb_txt) != 0 ||
        write_text("/tmp/p2_e2e_models/xgb.json", xgb_json) != 0 ||
        write_text("/tmp/p2_e2e_models/manifest.json", manifest_json) != 0) {
        (void)fprintf(stderr, "FAIL: could not write e2e fixtures\n");
        return 1;
    }

    void *man_arena = alloc_aligned(1024u * 1024u, 64u);
    manifest_t man;
    if (manifest_load(&man, dir, man_arena, 1024u * 1024u) != 0 || man.model_count != 2u) {
        (void)fprintf(stderr, "FAIL: manifest_load failed (count=%zu)\n", man.model_count);
        return 1;
    }

    gbdt_model_spec_t specs[2];
    char path_bufs[2][256];
    for (uint32_t i = 0u; i < 2u; i++) {
        size_t plen = man.models[i].path.len;
        if (plen >= sizeof(path_bufs[i])) {
            return 1;
        }
        (void)memcpy(path_bufs[i], man.models[i].path.data, plen);
        path_bufs[i][plen] = '\0';
        specs[i].path = path_bufs[i];
        specs[i].library = (man.models[i].library.len == 8u &&
                            memcmp(man.models[i].library.data, "lightgbm", 8u) == 0)
                               ? GBDT_LIB_LIGHTGBM : GBDT_LIB_XGBOOST;
    }
    gbdt_model_set_t mset;
    if (gbdt_model_set_load(&mset, specs, 2u, 2u) != 0 || mset.loaded_count != 2u) {
        (void)fprintf(stderr, "FAIL: gbdt_model_set_load failed\n");
        return 1;
    }

    gbdt_shard_pool_t *pool = gbdt_shard_pool_create(3u);
    infer_err_t err = INFER_OK;
    char resp[1024];

    /* 1. Compact fast path (LightGBM categorical + numeric + unused feature + trailing newline). */
    const char *req1 =
        "{\"request_id\":\"req-1\",\"model_family\":\"fraud\",\"model_version\":\"v1\","
        "\"features\":{\"unused_f\":999.5,\"amount\":200.0,\"country\":\"DE\"}}\n";
    if (run_request(&man, &mset, pool, req1, "application/json", &err, resp, sizeof(resp)) != 0 ||
        err != INFER_OK || strstr(resp, "\"request_id\":\"req-1\"") == NULL ||
        strstr(resp, "\"model_family\":\"fraud\"") == NULL) {
        (void)fprintf(stderr, "FAIL: req1 err=%d resp=%s\n", (int)err, resp);
        return 1;
    }
    /* Verify exact numeric output: sigmoid(0.8 + 0.6) = 0.8021838885585818 */
    const char *op = strstr(resp, "\"output\":");
    double got1 = (op != NULL) ? strtod(op + 9, NULL) : 0.0;
    double exp1 = 1.0 / (1.0 + exp(-(0.8 + 0.6)));
    if (fabs(got1 - exp1) > 1e-11) {
        (void)fprintf(stderr, "FAIL: req1 output %.15g != %.15g\n", got1, exp1);
        return 1;
    }

    /* 2. Extra top-level object after features (fast-path fallback test!). */
    const char *req2 =
        "{\"request_id\":\"req-2\",\"model_family\":\"credit\",\"model_version\":\"v2\","
        "\"features\":{\"x0\":100.0},\"extra\":{\"ignored\":true}}";
    if (run_request(&man, &mset, pool, req2, "application/json", &err, resp, sizeof(resp)) != 0 ||
        err != INFER_OK) {
        (void)fprintf(stderr, "FAIL: req2 extra-top-key err=%d\n", (int)err);
        return 1;
    }
    const char *op2 = strstr(resp, "\"output\":");
    double got2 = (op2 != NULL) ? strtod(op2 + 9, NULL) : 0.0;
    double exp2 = 1.0 / (1.0 + exp(-(log(0.25 / 0.75) + 0.9)));
    if (fabs(got2 - exp2) > 1e-11) {
        (void)fprintf(stderr, "FAIL: req2 output %.15g != %.15g\n", got2, exp2);
        return 1;
    }

    /* 3. §6.3 Error codes: 415 wrong content-type, 404 unknown model, 422 wrong feature type, 400 malformed. */
    (void)run_request(&man, &mset, pool, req1, "text/plain", &err, resp, sizeof(resp));
    if (err != INFER_ERR_CONTENT_TYPE) {
        (void)fprintf(stderr, "FAIL: expected 415, got %d\n", (int)err);
        return 1;
    }
    const char *req_404 =
        "{\"request_id\":\"r404\",\"model_family\":\"nope\",\"model_version\":\"v9\",\"features\":{}}";
    (void)run_request(&man, &mset, pool, req_404, "application/json", &err, resp, sizeof(resp));
    if (err != INFER_ERR_MODEL) {
        (void)fprintf(stderr, "FAIL: expected 404 (INFER_ERR_MODEL), got %d\n", (int)err);
        return 1;
    }
    const char *req_422 =
        "{\"request_id\":\"r422\",\"model_family\":\"fraud\",\"model_version\":\"v1\",\"features\":{\"amount\":\"bad\"}}";
    (void)run_request(&man, &mset, pool, req_422, "application/json", &err, resp, sizeof(resp));
    if (err != INFER_ERR_FEATURE_VALUE) {
        (void)fprintf(stderr, "FAIL: expected 422, got %d\n", (int)err);
        return 1;
    }
    const char *req_400 =
        "{\"request_id\":\"r400\",\"model_family\":\"fraud\",\"model_version\":\"v1\",\"features\":{\"amount\":[1,]}}";
    (void)run_request(&man, &mset, pool, req_400, "application/json", &err, resp, sizeof(resp));
    if (err != INFER_ERR_MALFORMED) {
        (void)fprintf(stderr, "FAIL: expected 400, got %d\n", (int)err);
        return 1;
    }

    gbdt_shard_pool_destroy(pool);
    alloc_shutdown();
    (void)printf("PASS phase2 end-to-end pipeline (manifest + parallel load + fast/general parse + extra-key fallback + exact parity + 400/404/415/422)\n");
    return 0;
}
