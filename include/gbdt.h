#ifndef INFER_GBDT_H
#define INFER_GBDT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__SSE4_2__)
#include <nmmintrin.h>
#endif

#define GBDT_MAX_CLASSES 256u
#define GBDT_QS_BLOCK_TREES 64u
#define GBDT_QS_MAX_LEAVES 32u

typedef enum gbdt_library {
    GBDT_LIB_XGBOOST = 0,
    GBDT_LIB_LIGHTGBM = 1
} gbdt_library_t;

typedef enum gbdt_objective {
    GBDT_OBJ_REGRESSION = 0,
    GBDT_OBJ_BINARY = 1,
    GBDT_OBJ_MULTICLASS = 2,
    GBDT_OBJ_POISSON = 3
} gbdt_objective_t;

typedef enum gbdt_missing_type {
    GBDT_MISS_NONE = 0,
    GBDT_MISS_ZERO = 1,
    GBDT_MISS_NAN = 2
} gbdt_missing_type_t;

/* Compact 32-byte tree node (2 nodes per 64-byte cache line). */
typedef struct gbdt_node {
    double threshold;       /* exact f64 threshold (or leaf value when is_leaf != 0) */
    uint32_t left_child;    /* child index in tree's node array */
    uint32_t right_child;   /* child index in tree's node array */
    uint32_t feature_idx;   /* dense feature index 0..num_features-1 */
    uint32_t cat_offset;    /* offset into model->cat_bitsets (in uint32_t words) */
    uint16_t cat_words;     /* number of uint32_t words in categorical bitset */
    uint8_t flags;          /* bit0: is_leaf, bit1: is_cat, bit2: default_left, bit3: cat_match_right */
    uint8_t missing_type;   /* gbdt_missing_type_t (LightGBM); XGBoost always GBDT_MISS_NAN */
} gbdt_node_t;

_Static_assert(sizeof(gbdt_node_t) == 32u, "gbdt_node_t must be 32 bytes (2 per cache line)");

#define GBDT_NODE_LEAF            ((uint8_t)0x01u)
#define GBDT_NODE_CAT             ((uint8_t)0x02u)
#define GBDT_NODE_DEFAULT_LEFT    ((uint8_t)0x04u)
#define GBDT_NODE_CAT_MATCH_RIGHT ((uint8_t)0x08u)

/* 8-byte XGBoost numeric node (8 nodes per 64B cache line; BFS guarantees right = left + 1). */
typedef struct gbdt_xgb_node {
    float threshold;        /* internal: exact f32 split threshold; leaf: exact f32 leaf val */
    uint16_t left_child;    /* internal: BFS left child; leaf: self (self-looping branchless) */
    uint16_t feat_flags;    /* bits[13:0]=feat_idx (<=16383), bit14=default_left, bit15=is_internal */
} gbdt_xgb_node_t;

_Static_assert(sizeof(gbdt_xgb_node_t) == 8u, "gbdt_xgb_node_t must be 8 bytes (8 per cache line)");

typedef struct gbdt_xgb_tree {
    const gbdt_xgb_node_t *nodes;
    uint16_t num_nodes;
    uint16_t class_idx;
    uint8_t max_depth;
    uint8_t pad[3];
} gbdt_xgb_tree_t;

_Static_assert(sizeof(gbdt_xgb_tree_t) == 16u, "gbdt_xgb_tree_t must be 16 bytes (4 per cache line)");

/* Compact 16-byte numeric-only node (4 nodes per 64B cache line) for LightGBM f64 8-way traversal. */
typedef struct gbdt_num_node {
    double threshold;       /* exact f64 threshold (or leaf value when leaf self-loops) */
    uint16_t left_child;    /* internal: BFS left child; leaf: self */
    uint16_t right_child;   /* internal: BFS right child; leaf: self */
    uint16_t feature_idx;   /* dense feature index 0..65535 */
    uint8_t flags;          /* GBDT_NODE_DEFAULT_LEFT | bit7: is_internal */
    uint8_t missing_type;   /* gbdt_missing_type_t */
} gbdt_num_node_t;

_Static_assert(sizeof(gbdt_num_node_t) == 16u, "gbdt_num_node_t must be 16 bytes (4 per cache line)");

#define GBDT_NUM_INTERNAL ((uint8_t)0x80u)

typedef struct gbdt_num_tree {
    const gbdt_num_node_t *nodes;
    uint16_t num_nodes;
    uint16_t class_idx;
    uint8_t max_depth;
    uint8_t pad[3];
} gbdt_num_tree_t;

_Static_assert(sizeof(gbdt_num_tree_t) == 16u, "gbdt_num_tree_t must be 16 bytes (4 per cache line)");

typedef struct gbdt_tree {
    const gbdt_node_t *nodes;
    uint32_t num_nodes;
    uint16_t class_idx;
    uint8_t max_depth;
    uint8_t pad;
} gbdt_tree_t;

_Static_assert(sizeof(gbdt_tree_t) == 16u, "gbdt_tree_t must be 16 bytes (4 per cache line)");

typedef struct gbdt_qs_feat_slice {
    uint32_t feature_idx;
    uint32_t entry_start;
    uint32_t entry_count;
    uint32_t miss_start;
    uint32_t miss_count;
} gbdt_qs_feat_slice_t;

/*
 * BlockWise QuickScorer block (SoA, <=32 leaves per tree, up to 64 trees/block):
 * - XGBoost:  4B f32 threshold + 4B u32 mask + 1B u8 local_tree = 9B/entry
 * - LightGBM: 8B f64 threshold + 4B u32 mask + 1B u8 local_tree = 13B/entry
 * Threshold arrays are padded with +INFINITY sentinels (8 f32 / 4 f64) for safe AVX2 loads.
 */
typedef struct gbdt_qs_block {
    uint32_t num_trees;
    uint32_t num_feat_slices;
    const gbdt_qs_feat_slice_t *feat_slices;
    const float *thresholds_f32;    /* XGBoost: [e_cnt + 8] */
    const double *thresholds_f64;   /* LightGBM: [e_cnt + 4] */
    const uint32_t *masks;          /* [e_cnt] bitmask clearing left subtree leaves */
    const uint8_t *local_trees;     /* [e_cnt] 0..GBDT_QS_BLOCK_TREES-1 */
    const uint32_t *miss_masks;     /* [m_cnt] */
    const uint8_t *miss_trees;      /* [m_cnt] */
    const double *leaf_values;      /* flat [num_trees * GBDT_QS_MAX_LEAVES] */
    const uint32_t *tree_classes;   /* [num_trees] class index per tree */
} gbdt_qs_block_t;

/* Open-addressed string -> uint32_t hash table entry (R3 arena-backed). */
typedef struct gbdt_str_slot {
    const char *key;
    uint64_t hash;
    uint32_t key_len;
    uint32_t value;
    uint8_t used;
    uint8_t pad[7];
} gbdt_str_slot_t;

typedef struct gbdt_cat_map {
    const gbdt_str_slot_t *slots;
    uint32_t mask;
    uint32_t num_categories;
} gbdt_cat_map_t;

typedef struct gbdt_model {
    gbdt_library_t library;
    gbdt_objective_t objective;
    uint32_t num_classes;       /* 1 for regression/binary/poisson; K for multiclass */
    uint32_t num_features;
    bool average_output;        /* LightGBM average_output flag */
    bool use_f32_cmp;           /* true for XGBoost (f32 <), false for LightGBM (f64 <=) */
    uint32_t total_trees;

    /* Per-class initial margin (already transformed to margin space). */
    const double *base_margins; /* [num_classes] */

    /* O(1) feature name lookup, L1-hot 4096-bit Bloom filter & per-feature type metadata. */
    uint64_t feat_bloom[64];
    uint8_t feat_has_empty;
    uint8_t uniform_missing_type;       /* 0=NONE, 1=ZERO, 2=NAN, 3=MIXED (for LightGBM hoisting) */
    uint8_t pad_m[6];
    const gbdt_str_slot_t *feat_ht;
    uint32_t feat_ht_mask;
    const uint8_t *feat_is_cat;         /* [num_features] */
    const gbdt_cat_map_t *feat_cat_maps;/* [num_features] */

    /* Categorical split bitsets referenced by gbdt_node_t::cat_offset. */
    const uint32_t *cat_bitsets;
    uint32_t cat_bitsets_len;

    /* Backend A: BlockWise QuickScorer (<=32 leaves, numeric splits, L1/L2-hot). */
    const gbdt_qs_block_t *qs_blocks;
    uint32_t num_qs_blocks;

    /* Backend B1: 8-byte XGBoost BFS self-looping branchless trees (>32 leaves, <=16383 feats). */
    const gbdt_xgb_tree_t *xgb_trees;
    uint32_t num_xgb_trees;

    /* Backend B2: 16-byte BFS 8-way interleaved branchless numeric trees (>32 leaves). */
    const gbdt_num_tree_t *num_trees;
    uint32_t num_num_trees;

    /* Backend C: Full 32-byte fallback trees (categorical splits or >65535 nodes/features). */
    const gbdt_tree_t *fallback_trees;
    uint32_t num_fallback_trees;
} gbdt_model_t;

/* 2-cycle feature fingerprint & 4096-bit 3-bit blocked Bloom filter (L1-hot). */
static inline uint32_t gbdt_feature_fp(const char *data, size_t len)
{
    if (len == 0u) {
        return 2246822519u;
    }
    uint32_t tail4 = 0u;
    if (len >= 4u) {
        (void)memcpy(&tail4, data + len - 4u, 4u);
    } else {
        tail4 = (uint32_t)(unsigned char)data[len - 1u] |
                ((len >= 2u) ? ((uint32_t)(unsigned char)data[len - 2u] << 8u) : 0u);
    }
    uint32_t mid4 = 0u;
    if (len >= 8u) {
        (void)memcpy(&mid4, data + (len >> 1u) - 2u, 4u);
    }
    uint32_t h = tail4 ^ (mid4 * 2246822519u) ^
                 ((uint32_t)(unsigned char)data[0] * 2654435761u) ^
                 ((uint32_t)len * 3266489917u);
    h ^= h >> 16u;
    h *= 2246822519u;
    h ^= h >> 13u;
    return h;
}

static inline bool gbdt_feat_bloom_may_contain(const gbdt_model_t *m,
                                               const char *data,
                                               size_t len)
{
    if (len == 0u) {
        return m->feat_has_empty != 0u;
    }
    uint32_t h = gbdt_feature_fp(data, len);
    uint32_t w = (h >> 26u) & 63u;
    uint64_t bmask = (UINT64_C(1) << ((h >> 20u) & 63u)) |
                     (UINT64_C(1) << ((h >> 14u) & 63u)) |
                     (UINT64_C(1) << ((h >> 8u) & 63u));
    return (m->feat_bloom[w] & bmask) == bmask;
}

/* Hardware CRC32 string hash (SSE4.2) with FNV-1a fallback. */
static inline uint64_t gbdt_hash_str(const char *data, size_t len)
{
#if defined(__SSE4_2__)
    uint64_t h1 = UINT64_C(0x9E3779B97F4A7C15) ^ (uint64_t)len;
    uint64_t h2 = UINT64_C(0xBF58476D1CE4E5B9);
    size_t i = 0u;
    while (i + 8u <= len) {
        uint64_t w;
        (void)memcpy(&w, data + i, 8u);
        h1 = _mm_crc32_u64(h1, w);
        h2 = _mm_crc32_u64(h2, w ^ UINT64_C(0x5555555555555555));
        i += 8u;
    }
    while (i < len) {
        unsigned char b = (unsigned char)data[i++];
        h1 = _mm_crc32_u8((uint32_t)h1, b);
        h2 = _mm_crc32_u8((uint32_t)h2, (unsigned char)(b ^ 0x5Au));
    }
    return (h1 & UINT64_C(0xFFFFFFFF)) | (h2 << 32u);
#else
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)(unsigned char)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
#endif
}

/* Feature lookup helpers (O(1) open-addressed hash). Returns UINT32_MAX if unused. */
uint32_t gbdt_lookup_feature(const gbdt_model_t *m, const char *name, size_t len);
uint32_t gbdt_lookup_feature_hashed(const gbdt_model_t *m, const char *name, size_t len, uint64_t h);

/* Categorical label lookup helper. Returns -1 (missing) if label not in model schema. */
int32_t gbdt_lookup_category(const gbdt_model_t *m, uint32_t feat_idx,
                             const char *label, size_t len);

/*
 * Compile an array of parsed trees into the dual-backend representation
 * (BlockWise QuickScorer for <=64-leaf numeric trees + fallback trees).
 * All output arrays are allocated via alloc_aligned() (R3 compliant).
 * Returns 0 on success, -1 on error.
 */
int gbdt_compile_trees(gbdt_model_t *m, const gbdt_tree_t *trees, uint32_t num_trees);

/*
 * Load and compile an XGBoost JSON or LightGBM native text model from disk.
 * All memory is allocated via alloc_aligned() (R3 compliant).
 * Returns 0 on success, -1 on error.
 */
int gbdt_model_load(gbdt_model_t *out, const char *model_path, gbdt_library_t library);

/*
 * Run exact lossless inference on a dense feature vector `features[num_features]`.
 * Missing values (numeric or categorical) are encoded as NAN (isnan(features[i]) != 0).
 * Valid categorical codes are encoded as their non-negative integer value cast to double.
 * Writes `m->num_classes` output values (post objective transform) into `out_preds`.
 */
void gbdt_predict(const gbdt_model_t *m, const double *features, double *out_preds);

/*
 * Adaptive lock-free intra-request tree-sharding pool (R3 compliant).
 * Automatically shards heavy models (>= 1024 numeric trees) across up to
 * (1 + num_helpers) threads when idle, and bypasses with 0 overhead under
 * high concurrency or for small/medium models.
 */
typedef struct gbdt_shard_pool gbdt_shard_pool_t;

gbdt_shard_pool_t *gbdt_shard_pool_create(uint32_t num_helpers);
void gbdt_shard_pool_destroy(gbdt_shard_pool_t *pool);
void gbdt_predict_sharded(const gbdt_model_t *m,
                          const double *features,
                          double *out_preds,
                          gbdt_shard_pool_t *pool);

/*
 * Zero-conversion direct-f32 sharded prediction for pure 8B XGBoost models
 * (m->use_f32_cmp && m->num_xgb_trees == m->total_trees). Halves cross-core
 * feature-vector bandwidth and eliminates the per-request f64->f32 copy.
 */
void gbdt_predict_sharded_f32(const gbdt_model_t *m,
                              const float *features_f32,
                              double *out_preds,
                              gbdt_shard_pool_t *pool);

typedef enum gbdt_json_rc {
    GBDT_JSON_OK = 0,
    GBDT_JSON_ERR_MALFORMED = 1,
    GBDT_JSON_ERR_FEATURE_VALUE = 2
} gbdt_json_rc_t;

/*
 * Selective single-pass JSON feature extractor for a Phase 2 `features` object `{...}`.
 * Initializes `out_features[0..m->num_features-1]` to NAN, skips unused features without
 * float parsing, enforces declared numeric vs categorical types, and maps categorical
 * strings to integer codes (OOV -> NAN). Zero heap allocation (R3 compliant).
 */
gbdt_json_rc_t gbdt_extract_json_features(const gbdt_model_t *m,
                                          const char *features_obj,
                                          size_t features_len,
                                          double *out_features,
                                          uint32_t out_cap);

gbdt_json_rc_t gbdt_extract_json_features_f32(const gbdt_model_t *m,
                                              const char *features_obj,
                                              size_t features_len,
                                              float *out_features,
                                              uint32_t out_cap);

/*
 * Format a Phase 2 200 OK JSON response with byte-identical echoed routing fields
 * and either a scalar `output` (regression/binary/poisson) or K-element array (multiclass).
 * Returns written byte length, or 0 on buffer overflow.
 */
size_t gbdt_format_response_json(char *dst,
                                 size_t cap,
                                 const char *req_id,
                                 size_t req_id_len,
                                 const char *family,
                                 size_t family_len,
                                 const char *version,
                                 size_t version_len,
                                 const gbdt_model_t *m,
                                 const double *preds);

size_t gbdt_format_response_json_prefix(char *dst,
                                        size_t cap,
                                        const char *ok_prefix,
                                        size_t ok_prefix_len,
                                        const gbdt_model_t *m,
                                        const double *preds);

typedef struct gbdt_model_spec {
    const char *path;
    gbdt_library_t library;
} gbdt_model_spec_t;

typedef struct gbdt_model_set {
    gbdt_model_t *models;
    uint8_t *loaded;
    uint32_t count;
    uint32_t loaded_count;
} gbdt_model_set_t;

/*
 * Load and compile an array of models in parallel across up to `num_threads`
 * pthreads (using atomic dynamic work stealing across models).
 * All allocations go through alloc_aligned() (R3 compliant).
 * Returns 0 on success (models that fail to parse have loaded[i] == 0).
 */
int gbdt_model_set_load(gbdt_model_set_t *out,
                        const gbdt_model_spec_t *specs,
                        uint32_t count,
                        uint32_t num_threads);

#endif /* INFER_GBDT_H */
