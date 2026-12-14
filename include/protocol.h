#ifndef INFER_PROTOCOL_H
#define INFER_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INFER_BODY_MAX_BYTES 65536u
#define MANIFEST_MAX_MODELS 128u
#define MANIFEST_MAX_SINKS 128u
#define REQUEST_MAX_SINK_MATCHES 128u
#define MANIFEST_HASH_BUCKETS 256u

typedef struct bytes_view {
    const char *data;
    size_t len;
} bytes_view_t;

typedef enum infer_err {
    INFER_OK = 0,
    INFER_ERR_TOO_LARGE,
    INFER_ERR_CONTENT_TYPE,
    INFER_ERR_MALFORMED,
    INFER_ERR_ROUTING,
    INFER_ERR_FEATURES,
    INFER_ERR_FEATURE_VALUE,
    INFER_ERR_MODEL,
    INFER_ERR_ENTITY,
    INFER_ERR_NOT_FOUND
} infer_err_t;

typedef struct model_route {
    bytes_view_t family;
    bytes_view_t version;
    bytes_view_t library;
    bytes_view_t path;
    uint32_t model_index;
} model_route_t;

typedef struct sink_rule {
    bytes_view_t feature;
    double min_val;
    double max_val;
    uint8_t sink_idx;
    uint32_t rule_idx;
} sink_rule_t;

typedef struct manifest {
    model_route_t models[MANIFEST_MAX_MODELS];
    size_t model_count;
    sink_rule_t sinks[MANIFEST_MAX_SINKS];
    size_t sink_count;
    int16_t route_buckets[MANIFEST_HASH_BUCKETS];
    int16_t route_next[MANIFEST_MAX_MODELS];
    uint64_t route_hashes[MANIFEST_MAX_MODELS];
    int16_t sink_buckets[MANIFEST_HASH_BUCKETS];
    int16_t sink_next[MANIFEST_MAX_SINKS];
    uint32_t sink_fps[MANIFEST_MAX_SINKS];
    uint64_t sink_bloom[64];
    uint8_t sink_has_empty;
    uint8_t has_sinks;
    uint8_t use_avx2;
} manifest_t;

typedef struct sink_match {
    uint32_t val_off;
    uint16_t val_len;
    uint8_t sink_idx;
    uint8_t rule_idx;
} sink_match_t;

_Static_assert(sizeof(sink_match_t) == 8u, "sink_match_t must be 8 bytes");

typedef struct parsed_request {
    const char *body_base;
    bytes_view_t request_id_raw;
    bytes_view_t model_family_raw;
    bytes_view_t model_version_raw;
    uint64_t entity_key;
    uint16_t ok_prefix_len;
    bool has_request_id;
    double stub_output;
    sink_match_t matches[REQUEST_MAX_SINK_MATCHES];
    size_t match_count;
} parsed_request_t;

int manifest_load(manifest_t *out, const char *models_dir, void *arena_buf, size_t arena_cap);

infer_err_t parse_infer_request(const char *body,
                                size_t body_len,
                                const char *content_type,
                                size_t content_type_len,
                                const manifest_t *manifest,
                                parsed_request_t *out);

typedef struct parsed_phase2_request {
    const char *body_base;
    bytes_view_t request_id_raw;
    bytes_view_t model_family_raw;
    bytes_view_t model_version_raw;
    bytes_view_t features_obj_raw;
    uint32_t model_index;
    uint16_t ok_prefix_len;
    bool has_request_id;
    bool fast_path;
} parsed_phase2_request_t;

infer_err_t parse_infer_request_phase2(const char *body,
                                       size_t body_len,
                                       const char *content_type,
                                       size_t content_type_len,
                                       const manifest_t *manifest,
                                       parsed_phase2_request_t *out);

infer_err_t parse_infer_request_phase2_general(const char *body,
                                               size_t body_len,
                                               const char *content_type,
                                               size_t content_type_len,
                                               const manifest_t *manifest,
                                               parsed_phase2_request_t *out);

const char *infer_err_message(infer_err_t err);

uint16_t infer_err_status(infer_err_t err);

size_t format_double_fast(char *dst, size_t cap, double val);

size_t format_infer_ok_json(char *dst, size_t cap, const parsed_request_t *req, double entity_score);

size_t format_infer_err_json(char *dst,
                             size_t cap,
                             bool has_request_id,
                             bytes_view_t request_id_raw,
                             infer_err_t err);

#endif /* INFER_PROTOCOL_H */
