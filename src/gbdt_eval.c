#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gbdt.h"
#include "alloc.h"

#include <limits.h>
#include <linux/futex.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

static inline uint64_t gbdt_fnv1a(const char *data, size_t len)
{
    return gbdt_hash_str(data, len);
}

uint32_t gbdt_lookup_feature_hashed(const gbdt_model_t *m, const char *name, size_t len, uint64_t h)
{
    if (m == NULL || m->feat_ht == NULL || name == NULL) {
        return UINT32_MAX;
    }
    uint32_t mask = m->feat_ht_mask;
    uint32_t idx = (uint32_t)h & mask;
    for (uint32_t step = 0u; step <= mask; step++) {
        const gbdt_str_slot_t *s = &m->feat_ht[idx];
        if (s->used == 0u) {
            return UINT32_MAX;
        }
        if (s->hash == h && (size_t)s->key_len == len &&
            (len == 0u || memcmp(s->key, name, len) == 0)) {
            return s->value;
        }
        idx = (idx + 1u) & mask;
    }
    return UINT32_MAX;
}

uint32_t gbdt_lookup_feature(const gbdt_model_t *m, const char *name, size_t len)
{
    if (m == NULL || m->feat_ht == NULL || name == NULL) {
        return UINT32_MAX;
    }
    return gbdt_lookup_feature_hashed(m, name, len, gbdt_fnv1a(name, len));
}

int32_t gbdt_lookup_category(const gbdt_model_t *m, uint32_t feat_idx,
                             const char *label, size_t len)
{
    if (m == NULL || m->feat_cat_maps == NULL || feat_idx >= m->num_features || label == NULL) {
        return -1;
    }
    const gbdt_cat_map_t *cm = &m->feat_cat_maps[feat_idx];
    if (cm->slots == NULL || cm->num_categories == 0u) {
        return -1;
    }
    uint64_t h = gbdt_fnv1a(label, len);
    uint32_t mask = cm->mask;
    uint32_t idx = (uint32_t)h & mask;
    for (uint32_t step = 0u; step <= mask; step++) {
        const gbdt_str_slot_t *s = &cm->slots[idx];
        if (s->used == 0u) {
            return -1;
        }
        if (s->hash == h && (size_t)s->key_len == len &&
            (len == 0u || memcmp(s->key, label, len) == 0)) {
            return (int32_t)s->value;
        }
        idx = (idx + 1u) & mask;
    }
    return -1;
}

static void eval_qs_block(const gbdt_qs_block_t *blk,
                          const double *features,
                          bool use_f32_cmp,
                          bool single_class,
                          double *margins)
{
    uint32_t bv[GBDT_QS_BLOCK_TREES];
    uint32_t ntrees = blk->num_trees;
    (void)memset(bv, 0xFF, sizeof(bv));

    const gbdt_qs_feat_slice_t *slices = blk->feat_slices;
    const uint32_t *masks = blk->masks;
    const uint8_t *ltrees = blk->local_trees;
    const uint32_t *miss_masks = blk->miss_masks;
    const uint8_t *miss_trees = blk->miss_trees;
    uint32_t nslices = blk->num_feat_slices;

    if (use_f32_cmp) {
        /* XGBoost: left iff (float)x < (float)thr; right iff (float)x >= (float)thr. */
        const float *thr32 = blk->thresholds_f32;
        for (uint32_t s = 0u; s < nslices; s++) {
            double raw = features[slices[s].feature_idx];
            if (__builtin_expect(isnan(raw), 0)) {
                uint32_t ms = slices[s].miss_start;
                uint32_t me = ms + slices[s].miss_count;
                for (uint32_t i = ms; i < me; i++) {
                    bv[miss_trees[i]] &= miss_masks[i];
                }
            } else {
                float xf = (float)raw;
                uint32_t i = slices[s].entry_start;
                uint32_t ee = i + slices[s].entry_count;
#if defined(__AVX2__)
                __m256 vx = _mm256_set1_ps(xf);
                while (i < ee) {
                    uint32_t rem = ee - i;
                    __m256 vt = _mm256_loadu_ps(&thr32[i]);
                    int lt_mask = _mm256_movemask_ps(_mm256_cmp_ps(vx, vt, _CMP_LT_OQ));
                    if (lt_mask != 0) {
                        uint32_t cnt = (uint32_t)__builtin_ctz((unsigned int)lt_mask);
                        if (cnt > rem) {
                            cnt = rem;
                        }
                        for (uint32_t j = 0u; j < cnt; j++) {
                            bv[ltrees[i + j]] &= masks[i + j];
                        }
                        break;
                    }
                    if (rem >= 8u) {
                        bv[ltrees[i + 0u]] &= masks[i + 0u];
                        bv[ltrees[i + 1u]] &= masks[i + 1u];
                        bv[ltrees[i + 2u]] &= masks[i + 2u];
                        bv[ltrees[i + 3u]] &= masks[i + 3u];
                        bv[ltrees[i + 4u]] &= masks[i + 4u];
                        bv[ltrees[i + 5u]] &= masks[i + 5u];
                        bv[ltrees[i + 6u]] &= masks[i + 6u];
                        bv[ltrees[i + 7u]] &= masks[i + 7u];
                        i += 8u;
                    } else {
                        for (uint32_t j = 0u; j < rem; j++) {
                            bv[ltrees[i + j]] &= masks[i + j];
                        }
                        break;
                    }
                }
#else
                for (; i < ee; i++) {
                    if (xf < thr32[i]) {
                        break;
                    }
                    bv[ltrees[i]] &= masks[i];
                }
#endif
            }
        }
    } else {
        /* LightGBM: left iff x <= thr; right iff x > thr (exact float64). */
        const double *thr64 = blk->thresholds_f64;
        for (uint32_t s = 0u; s < nslices; s++) {
            double raw = features[slices[s].feature_idx];
            if (__builtin_expect(isnan(raw), 0)) {
                uint32_t ms = slices[s].miss_start;
                uint32_t me = ms + slices[s].miss_count;
                for (uint32_t i = ms; i < me; i++) {
                    bv[miss_trees[i]] &= miss_masks[i];
                }
            } else {
                uint32_t i = slices[s].entry_start;
                uint32_t ee = i + slices[s].entry_count;
#if defined(__AVX2__)
                __m256d vx = _mm256_set1_pd(raw);
                while (i < ee) {
                    uint32_t rem = ee - i;
                    __m256d vt = _mm256_loadu_pd(&thr64[i]);
                    int le_mask = _mm256_movemask_pd(_mm256_cmp_pd(vx, vt, _CMP_LE_OQ));
                    if (le_mask != 0) {
                        uint32_t cnt = (uint32_t)__builtin_ctz((unsigned int)le_mask);
                        if (cnt > rem) {
                            cnt = rem;
                        }
                        for (uint32_t j = 0u; j < cnt; j++) {
                            bv[ltrees[i + j]] &= masks[i + j];
                        }
                        break;
                    }
                    if (rem >= 4u) {
                        bv[ltrees[i + 0u]] &= masks[i + 0u];
                        bv[ltrees[i + 1u]] &= masks[i + 1u];
                        bv[ltrees[i + 2u]] &= masks[i + 2u];
                        bv[ltrees[i + 3u]] &= masks[i + 3u];
                        i += 4u;
                    } else {
                        for (uint32_t j = 0u; j < rem; j++) {
                            bv[ltrees[i + j]] &= masks[i + j];
                        }
                        break;
                    }
                }
#else
                for (; i < ee; i++) {
                    if (raw <= thr64[i]) {
                        break;
                    }
                    bv[ltrees[i]] &= masks[i];
                }
#endif
            }
        }
    }

    const double *leaves = blk->leaf_values;
    if (single_class) {
        double sum0 = 0.0;
        for (uint32_t t = 0u; t < ntrees; t++) {
            unsigned int leaf_idx = (unsigned int)__builtin_ctz(bv[t]);
            sum0 += leaves[((size_t)t * (size_t)GBDT_QS_MAX_LEAVES) + (size_t)leaf_idx];
        }
        margins[0] += sum0;
    } else {
        const uint32_t *classes = blk->tree_classes;
        for (uint32_t t = 0u; t < ntrees; t++) {
            unsigned int leaf_idx = (unsigned int)__builtin_ctz(bv[t]);
            margins[classes[t]] += leaves[((size_t)t * (size_t)GBDT_QS_MAX_LEAVES) + (size_t)leaf_idx];
        }
    }
}

static inline bool cat_bitset_test(const uint32_t *bitsets,
                                   uint32_t offset,
                                   uint16_t words,
                                   int32_t cat_code)
{
    if (cat_code < 0) {
        return false;
    }
    uint32_t u = (uint32_t)cat_code;
    uint32_t word_idx = u >> 5u;
    if (word_idx >= (uint32_t)words) {
        return false;
    }
    return ((bitsets[offset + word_idx] >> (u & 31u)) & 1u) != 0u;
}

static inline uint32_t step_fallback_node(const gbdt_node_t *nd,
                                          uint32_t self_idx,
                                          const uint32_t *cat_bitsets,
                                          const double *features,
                                          bool use_f32_cmp)
{
    if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
        return self_idx;
    }

    double val = features[nd->feature_idx];
    bool go_left;

    if ((nd->flags & GBDT_NODE_CAT) != 0u) {
        if (isnan(val) || val < 0.0) {
            go_left = use_f32_cmp ? ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u) : false;
        } else {
            int32_t code = (int32_t)val;
            bool matched = cat_bitset_test(cat_bitsets, nd->cat_offset, nd->cat_words, code);
            go_left = ((nd->flags & GBDT_NODE_CAT_MATCH_RIGHT) != 0u) ? !matched : matched;
        }
    } else {
        bool is_miss = isnan(val);
        if (!use_f32_cmp) {
            if (nd->missing_type == (uint8_t)GBDT_MISS_NONE) {
                if (is_miss) {
                    val = 0.0;
                    is_miss = false;
                }
            } else if (nd->missing_type == (uint8_t)GBDT_MISS_ZERO) {
                if (!is_miss && val == 0.0) {
                    is_miss = true;
                }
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

    return go_left ? nd->left_child : nd->right_child;
}

static inline __attribute__((always_inline)) void eval_fallback_trees_impl(
    const gbdt_tree_t *trees,
    uint32_t count,
    const uint32_t *cat_bitsets,
    const double *features,
    const bool use_f32_cmp,
    bool single_class,
    double *margins)
{
    double sum0 = 0.0;
    uint32_t t = 0u;
    for (; t + 8u <= count; t += 8u) {
        const gbdt_node_t *n0 = trees[t + 0u].nodes;
        const gbdt_node_t *n1 = trees[t + 1u].nodes;
        const gbdt_node_t *n2 = trees[t + 2u].nodes;
        const gbdt_node_t *n3 = trees[t + 3u].nodes;
        const gbdt_node_t *n4 = trees[t + 4u].nodes;
        const gbdt_node_t *n5 = trees[t + 5u].nodes;
        const gbdt_node_t *n6 = trees[t + 6u].nodes;
        const gbdt_node_t *n7 = trees[t + 7u].nodes;
        if (t + 15u < count) {
            __builtin_prefetch(trees[t + 8u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 9u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 10u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 11u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 12u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 13u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 14u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 15u].nodes, 0, 3);
        }
        uint32_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
        uint32_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
        uint32_t max_d = (uint32_t)trees[t + 7u].max_depth;
        if (max_d <= 12u) {
            for (uint32_t d = 0u; d < max_d; d++) {
                i0 = step_fallback_node(&n0[i0], i0, cat_bitsets, features, use_f32_cmp);
                i1 = step_fallback_node(&n1[i1], i1, cat_bitsets, features, use_f32_cmp);
                i2 = step_fallback_node(&n2[i2], i2, cat_bitsets, features, use_f32_cmp);
                i3 = step_fallback_node(&n3[i3], i3, cat_bitsets, features, use_f32_cmp);
                i4 = step_fallback_node(&n4[i4], i4, cat_bitsets, features, use_f32_cmp);
                i5 = step_fallback_node(&n5[i5], i5, cat_bitsets, features, use_f32_cmp);
                i6 = step_fallback_node(&n6[i6], i6, cat_bitsets, features, use_f32_cmp);
                i7 = step_fallback_node(&n7[i7], i7, cat_bitsets, features, use_f32_cmp);
            }
        } else {
            while (((n0[i0].flags & n1[i1].flags & n2[i2].flags & n3[i3].flags &
                     n4[i4].flags & n5[i5].flags & n6[i6].flags & n7[i7].flags) &
                    GBDT_NODE_LEAF) == 0u) {
                i0 = step_fallback_node(&n0[i0], i0, cat_bitsets, features, use_f32_cmp);
                i1 = step_fallback_node(&n1[i1], i1, cat_bitsets, features, use_f32_cmp);
                i2 = step_fallback_node(&n2[i2], i2, cat_bitsets, features, use_f32_cmp);
                i3 = step_fallback_node(&n3[i3], i3, cat_bitsets, features, use_f32_cmp);
                i4 = step_fallback_node(&n4[i4], i4, cat_bitsets, features, use_f32_cmp);
                i5 = step_fallback_node(&n5[i5], i5, cat_bitsets, features, use_f32_cmp);
                i6 = step_fallback_node(&n6[i6], i6, cat_bitsets, features, use_f32_cmp);
                i7 = step_fallback_node(&n7[i7], i7, cat_bitsets, features, use_f32_cmp);
            }
        }
        if (single_class) {
            sum0 += ((n0[i0].threshold + n1[i1].threshold) + (n2[i2].threshold + n3[i3].threshold)) +
                    ((n4[i4].threshold + n5[i5].threshold) + (n6[i6].threshold + n7[i7].threshold));
        } else {
            margins[trees[t + 0u].class_idx] += n0[i0].threshold;
            margins[trees[t + 1u].class_idx] += n1[i1].threshold;
            margins[trees[t + 2u].class_idx] += n2[i2].threshold;
            margins[trees[t + 3u].class_idx] += n3[i3].threshold;
            margins[trees[t + 4u].class_idx] += n4[i4].threshold;
            margins[trees[t + 5u].class_idx] += n5[i5].threshold;
            margins[trees[t + 6u].class_idx] += n6[i6].threshold;
            margins[trees[t + 7u].class_idx] += n7[i7].threshold;
        }
    }
    for (; t < count; t++) {
        const gbdt_node_t *n0 = trees[t].nodes;
        uint32_t i0 = 0u;
        while ((n0[i0].flags & GBDT_NODE_LEAF) == 0u) {
            i0 = step_fallback_node(&n0[i0], i0, cat_bitsets, features, use_f32_cmp);
        }
        if (single_class) {
            sum0 += n0[i0].threshold;
        } else {
            margins[trees[t].class_idx] += n0[i0].threshold;
        }
    }
    if (single_class) {
        margins[0] += sum0;
    }
}

static void eval_fallback_trees_8way(const gbdt_tree_t *trees,
                                     uint32_t count,
                                     const uint32_t *cat_bitsets,
                                     const double *features,
                                     bool use_f32_cmp,
                                     bool single_class,
                                     double *margins)
{
    if (use_f32_cmp) {
        eval_fallback_trees_impl(trees, count, cat_bitsets, features, true, single_class, margins);
    } else {
        eval_fallback_trees_impl(trees, count, cat_bitsets, features, false, single_class, margins);
    }
}

static inline uint16_t step_xgb_8b_nonan(const gbdt_xgb_node_t *nd, const float *f32)
{
    uint16_t ff = nd->feat_flags;
    uint32_t ge = (uint32_t)(f32[ff & 0x3FFFu] >= nd->threshold);
    uint32_t is_int = (uint32_t)(ff >> 15u);
    return (uint16_t)(nd->left_child + (ge & is_int));
}

static inline uint16_t step_xgb_8b(const gbdt_xgb_node_t *nd, const float *f32)
{
    uint16_t ff = nd->feat_flags;
    float x = f32[ff & 0x3FFFu];
    float thr = nd->threshold;
    uint32_t lt = (uint32_t)(x < thr);
    uint32_t is_nan = (uint32_t)(x != x);
    uint32_t def_l = (uint32_t)((ff >> 14u) & 1u);
    uint32_t go_left = lt | (is_nan & def_l);
    uint32_t is_int = (uint32_t)(ff >> 15u);
    uint32_t go_right = (go_left ^ 1u) & is_int;
    return (uint16_t)(nd->left_child + go_right);
}

static inline __attribute__((always_inline)) void eval_xgb_trees_8b_impl(
    const gbdt_xgb_tree_t *trees,
    uint32_t count,
    const float *f32,
    const bool has_nan,
    const bool single_class,
    double *margins)
{
    double sum0 = 0.0;
    uint32_t t = 0u;
    for (; t + 8u <= count; t += 8u) {
        const gbdt_xgb_node_t *n0 = trees[t + 0u].nodes;
        const gbdt_xgb_node_t *n1 = trees[t + 1u].nodes;
        const gbdt_xgb_node_t *n2 = trees[t + 2u].nodes;
        const gbdt_xgb_node_t *n3 = trees[t + 3u].nodes;
        const gbdt_xgb_node_t *n4 = trees[t + 4u].nodes;
        const gbdt_xgb_node_t *n5 = trees[t + 5u].nodes;
        const gbdt_xgb_node_t *n6 = trees[t + 6u].nodes;
        const gbdt_xgb_node_t *n7 = trees[t + 7u].nodes;
        if (t + 15u < count) {
            __builtin_prefetch(trees[t + 8u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 9u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 10u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 11u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 12u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 13u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 14u].nodes, 0, 3);
            __builtin_prefetch(trees[t + 15u].nodes, 0, 3);
        }
        uint16_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
        uint16_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
        uint32_t max_d = (uint32_t)trees[t + 7u].max_depth;
        if (max_d <= 10u) {
            for (uint32_t d = 0u; d < max_d; d++) {
                i0 = has_nan ? step_xgb_8b(&n0[i0], f32) : step_xgb_8b_nonan(&n0[i0], f32);
                i1 = has_nan ? step_xgb_8b(&n1[i1], f32) : step_xgb_8b_nonan(&n1[i1], f32);
                i2 = has_nan ? step_xgb_8b(&n2[i2], f32) : step_xgb_8b_nonan(&n2[i2], f32);
                i3 = has_nan ? step_xgb_8b(&n3[i3], f32) : step_xgb_8b_nonan(&n3[i3], f32);
                i4 = has_nan ? step_xgb_8b(&n4[i4], f32) : step_xgb_8b_nonan(&n4[i4], f32);
                i5 = has_nan ? step_xgb_8b(&n5[i5], f32) : step_xgb_8b_nonan(&n5[i5], f32);
                i6 = has_nan ? step_xgb_8b(&n6[i6], f32) : step_xgb_8b_nonan(&n6[i6], f32);
                i7 = has_nan ? step_xgb_8b(&n7[i7], f32) : step_xgb_8b_nonan(&n7[i7], f32);
            }
        } else {
            while (((n0[i0].feat_flags | n1[i1].feat_flags |
                     n2[i2].feat_flags | n3[i3].feat_flags |
                     n4[i4].feat_flags | n5[i5].feat_flags |
                     n6[i6].feat_flags | n7[i7].feat_flags) & 0x8000u) != 0u) {
                i0 = has_nan ? step_xgb_8b(&n0[i0], f32) : step_xgb_8b_nonan(&n0[i0], f32);
                i1 = has_nan ? step_xgb_8b(&n1[i1], f32) : step_xgb_8b_nonan(&n1[i1], f32);
                i2 = has_nan ? step_xgb_8b(&n2[i2], f32) : step_xgb_8b_nonan(&n2[i2], f32);
                i3 = has_nan ? step_xgb_8b(&n3[i3], f32) : step_xgb_8b_nonan(&n3[i3], f32);
                i4 = has_nan ? step_xgb_8b(&n4[i4], f32) : step_xgb_8b_nonan(&n4[i4], f32);
                i5 = has_nan ? step_xgb_8b(&n5[i5], f32) : step_xgb_8b_nonan(&n5[i5], f32);
                i6 = has_nan ? step_xgb_8b(&n6[i6], f32) : step_xgb_8b_nonan(&n6[i6], f32);
                i7 = has_nan ? step_xgb_8b(&n7[i7], f32) : step_xgb_8b_nonan(&n7[i7], f32);
            }
        }
        if (single_class) {
            sum0 += (((double)n0[i0].threshold + (double)n1[i1].threshold) +
                     ((double)n2[i2].threshold + (double)n3[i3].threshold)) +
                    (((double)n4[i4].threshold + (double)n5[i5].threshold) +
                     ((double)n6[i6].threshold + (double)n7[i7].threshold));
        } else {
            margins[trees[t + 0u].class_idx] += (double)n0[i0].threshold;
            margins[trees[t + 1u].class_idx] += (double)n1[i1].threshold;
            margins[trees[t + 2u].class_idx] += (double)n2[i2].threshold;
            margins[trees[t + 3u].class_idx] += (double)n3[i3].threshold;
            margins[trees[t + 4u].class_idx] += (double)n4[i4].threshold;
            margins[trees[t + 5u].class_idx] += (double)n5[i5].threshold;
            margins[trees[t + 6u].class_idx] += (double)n6[i6].threshold;
            margins[trees[t + 7u].class_idx] += (double)n7[i7].threshold;
        }
    }
    for (; t < count; t++) {
        const gbdt_xgb_node_t *n0 = trees[t].nodes;
        uint16_t i0 = 0u;
        while ((n0[i0].feat_flags & 0x8000u) != 0u) {
            i0 = has_nan ? step_xgb_8b(&n0[i0], f32) : step_xgb_8b_nonan(&n0[i0], f32);
        }
        if (single_class) {
            sum0 += (double)n0[i0].threshold;
        } else {
            margins[trees[t].class_idx] += (double)n0[i0].threshold;
        }
    }
    if (single_class) {
        margins[0] += sum0;
    }
}

static void eval_xgb_trees_8b(const gbdt_xgb_tree_t *trees,
                              uint32_t count,
                              const float *f32,
                              bool has_nan,
                              bool single_class,
                              double *margins)
{
    if (!has_nan) {
        if (single_class) {
            eval_xgb_trees_8b_impl(trees, count, f32, false, true, margins);
        } else {
            eval_xgb_trees_8b_impl(trees, count, f32, false, false, margins);
        }
    } else {
        if (single_class) {
            eval_xgb_trees_8b_impl(trees, count, f32, true, true, margins);
        } else {
            eval_xgb_trees_8b_impl(trees, count, f32, true, false, margins);
        }
    }
}

static inline uint16_t step_num_node_xgb(const gbdt_num_node_t *nd, const double *features)
{
    double val = features[nd->feature_idx];
    bool go_left = __builtin_expect(isnan(val), 0)
                       ? ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u)
                       : ((float)val < (float)nd->threshold);
    return go_left ? nd->left_child : nd->right_child;
}

static inline uint16_t step_num_node_lgb_fast_none(const gbdt_num_node_t *nd, const double *f64_nonan)
{
    return (f64_nonan[nd->feature_idx] <= nd->threshold) ? nd->left_child : nd->right_child;
}

static inline uint16_t step_num_node_lgb_fast_nan(const gbdt_num_node_t *nd, const double *f64)
{
    double val = f64[nd->feature_idx];
    uint32_t le = (uint32_t)(val <= nd->threshold);
    uint32_t is_nan = (uint32_t)(val != val);
    uint32_t def_l = (uint32_t)((nd->flags >> 2u) & 1u);
    uint32_t go_left = le | (is_nan & def_l);
    return go_left ? nd->left_child : nd->right_child;
}

static inline uint16_t step_num_node_lgb(const gbdt_num_node_t *nd, const double *features)
{
    double val = features[nd->feature_idx];
    bool is_miss = __builtin_expect(isnan(val), 0);
    if (nd->missing_type == (uint8_t)GBDT_MISS_NONE) {
        if (is_miss) {
            val = 0.0;
            is_miss = false;
        }
    } else if (nd->missing_type == (uint8_t)GBDT_MISS_ZERO) {
        if (!is_miss && val == 0.0) {
            is_miss = true;
        }
    }
    bool go_left = is_miss ? ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u)
                           : (val <= nd->threshold);
    return go_left ? nd->left_child : nd->right_child;
}

static inline bool f32_array_has_nan(const float *f32, uint32_t n)
{
    uint32_t i = 0u;
#if defined(__AVX2__)
    for (; i + 8u <= n; i += 8u) {
        __m256 v = _mm256_loadu_ps(f32 + i);
        if (_mm256_movemask_ps(_mm256_cmp_ps(v, v, _CMP_UNORD_Q)) != 0) {
            return true;
        }
    }
#endif
    for (; i < n; i++) {
        if (f32[i] != f32[i]) {
            return true;
        }
    }
    return false;
}

static inline bool f64_array_has_nan(const double *f64, uint32_t n)
{
    uint32_t i = 0u;
#if defined(__AVX2__)
    for (; i + 4u <= n; i += 4u) {
        __m256d v = _mm256_loadu_pd(f64 + i);
        if (_mm256_movemask_pd(_mm256_cmp_pd(v, v, _CMP_UNORD_Q)) != 0) {
            return true;
        }
    }
#endif
    for (; i < n; i++) {
        if (f64[i] != f64[i]) {
            return true;
        }
    }
    return false;
}

static void eval_num_trees(const gbdt_num_tree_t *trees,
                           uint32_t count,
                           const double *features,
                           bool use_f32_cmp,
                           uint8_t uniform_miss,
                           bool has_nan,
                           bool single_class,
                           double *margins)
{
    double sum0 = 0.0;
    uint32_t t = 0u;
    if (use_f32_cmp) {
        for (; t + 8u <= count; t += 8u) {
            const gbdt_num_node_t *n0 = trees[t + 0u].nodes;
            const gbdt_num_node_t *n1 = trees[t + 1u].nodes;
            const gbdt_num_node_t *n2 = trees[t + 2u].nodes;
            const gbdt_num_node_t *n3 = trees[t + 3u].nodes;
            const gbdt_num_node_t *n4 = trees[t + 4u].nodes;
            const gbdt_num_node_t *n5 = trees[t + 5u].nodes;
            const gbdt_num_node_t *n6 = trees[t + 6u].nodes;
            const gbdt_num_node_t *n7 = trees[t + 7u].nodes;
            if (t + 15u < count) {
                __builtin_prefetch(trees[t + 8u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 9u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 10u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 11u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 12u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 13u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 14u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 15u].nodes, 0, 3);
            }
            uint16_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
            uint16_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
            uint32_t max_d = (uint32_t)trees[t + 7u].max_depth;
            if (max_d <= 10u) {
                for (uint32_t d = 0u; d < max_d; d++) {
                    i0 = step_num_node_xgb(&n0[i0], features);
                    i1 = step_num_node_xgb(&n1[i1], features);
                    i2 = step_num_node_xgb(&n2[i2], features);
                    i3 = step_num_node_xgb(&n3[i3], features);
                    i4 = step_num_node_xgb(&n4[i4], features);
                    i5 = step_num_node_xgb(&n5[i5], features);
                    i6 = step_num_node_xgb(&n6[i6], features);
                    i7 = step_num_node_xgb(&n7[i7], features);
                }
            } else {
                while (((n0[i0].flags | n1[i1].flags | n2[i2].flags | n3[i3].flags |
                         n4[i4].flags | n5[i5].flags | n6[i6].flags | n7[i7].flags) &
                        GBDT_NUM_INTERNAL) != 0u) {
                    i0 = step_num_node_xgb(&n0[i0], features);
                    i1 = step_num_node_xgb(&n1[i1], features);
                    i2 = step_num_node_xgb(&n2[i2], features);
                    i3 = step_num_node_xgb(&n3[i3], features);
                    i4 = step_num_node_xgb(&n4[i4], features);
                    i5 = step_num_node_xgb(&n5[i5], features);
                    i6 = step_num_node_xgb(&n6[i6], features);
                    i7 = step_num_node_xgb(&n7[i7], features);
                }
            }
            if (single_class) {
                sum0 += ((n0[i0].threshold + n1[i1].threshold) + (n2[i2].threshold + n3[i3].threshold)) +
                        ((n4[i4].threshold + n5[i5].threshold) + (n6[i6].threshold + n7[i7].threshold));
            } else {
                margins[trees[t + 0u].class_idx] += n0[i0].threshold;
                margins[trees[t + 1u].class_idx] += n1[i1].threshold;
                margins[trees[t + 2u].class_idx] += n2[i2].threshold;
                margins[trees[t + 3u].class_idx] += n3[i3].threshold;
                margins[trees[t + 4u].class_idx] += n4[i4].threshold;
                margins[trees[t + 5u].class_idx] += n5[i5].threshold;
                margins[trees[t + 6u].class_idx] += n6[i6].threshold;
                margins[trees[t + 7u].class_idx] += n7[i7].threshold;
            }
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while ((n0[i0].flags & GBDT_NUM_INTERNAL) != 0u) {
                i0 = step_num_node_xgb(&n0[i0], features);
            }
            if (single_class) {
                sum0 += n0[i0].threshold;
            } else {
                margins[trees[t].class_idx] += n0[i0].threshold;
            }
        }
    } else if (uniform_miss == (uint8_t)GBDT_MISS_NONE ||
               (!has_nan && (uniform_miss == (uint8_t)GBDT_MISS_ZERO ||
                             uniform_miss == (uint8_t)GBDT_MISS_NAN))) {
        /* Hoisted LightGBM pure f64 <= (missing_type=NONE, or ZERO/NAN with no NaNs present). */
        for (; t + 8u <= count; t += 8u) {
            const gbdt_num_node_t *n0 = trees[t + 0u].nodes;
            const gbdt_num_node_t *n1 = trees[t + 1u].nodes;
            const gbdt_num_node_t *n2 = trees[t + 2u].nodes;
            const gbdt_num_node_t *n3 = trees[t + 3u].nodes;
            const gbdt_num_node_t *n4 = trees[t + 4u].nodes;
            const gbdt_num_node_t *n5 = trees[t + 5u].nodes;
            const gbdt_num_node_t *n6 = trees[t + 6u].nodes;
            const gbdt_num_node_t *n7 = trees[t + 7u].nodes;
            if (t + 15u < count) {
                __builtin_prefetch(trees[t + 8u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 9u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 10u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 11u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 12u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 13u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 14u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 15u].nodes, 0, 3);
            }
            uint16_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
            uint16_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
            uint32_t max_d = (uint32_t)trees[t + 7u].max_depth;
            if (max_d <= 10u) {
                for (uint32_t d = 0u; d < max_d; d++) {
                    i0 = step_num_node_lgb_fast_none(&n0[i0], features);
                    i1 = step_num_node_lgb_fast_none(&n1[i1], features);
                    i2 = step_num_node_lgb_fast_none(&n2[i2], features);
                    i3 = step_num_node_lgb_fast_none(&n3[i3], features);
                    i4 = step_num_node_lgb_fast_none(&n4[i4], features);
                    i5 = step_num_node_lgb_fast_none(&n5[i5], features);
                    i6 = step_num_node_lgb_fast_none(&n6[i6], features);
                    i7 = step_num_node_lgb_fast_none(&n7[i7], features);
                }
            } else {
                while (((n0[i0].flags | n1[i1].flags | n2[i2].flags | n3[i3].flags |
                         n4[i4].flags | n5[i5].flags | n6[i6].flags | n7[i7].flags) &
                        GBDT_NUM_INTERNAL) != 0u) {
                    i0 = step_num_node_lgb_fast_none(&n0[i0], features);
                    i1 = step_num_node_lgb_fast_none(&n1[i1], features);
                    i2 = step_num_node_lgb_fast_none(&n2[i2], features);
                    i3 = step_num_node_lgb_fast_none(&n3[i3], features);
                    i4 = step_num_node_lgb_fast_none(&n4[i4], features);
                    i5 = step_num_node_lgb_fast_none(&n5[i5], features);
                    i6 = step_num_node_lgb_fast_none(&n6[i6], features);
                    i7 = step_num_node_lgb_fast_none(&n7[i7], features);
                }
            }
            if (single_class) {
                sum0 += ((n0[i0].threshold + n1[i1].threshold) + (n2[i2].threshold + n3[i3].threshold)) +
                        ((n4[i4].threshold + n5[i5].threshold) + (n6[i6].threshold + n7[i7].threshold));
            } else {
                margins[trees[t + 0u].class_idx] += n0[i0].threshold;
                margins[trees[t + 1u].class_idx] += n1[i1].threshold;
                margins[trees[t + 2u].class_idx] += n2[i2].threshold;
                margins[trees[t + 3u].class_idx] += n3[i3].threshold;
                margins[trees[t + 4u].class_idx] += n4[i4].threshold;
                margins[trees[t + 5u].class_idx] += n5[i5].threshold;
                margins[trees[t + 6u].class_idx] += n6[i6].threshold;
                margins[trees[t + 7u].class_idx] += n7[i7].threshold;
            }
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while ((n0[i0].flags & GBDT_NUM_INTERNAL) != 0u) {
                i0 = step_num_node_lgb_fast_none(&n0[i0], features);
            }
            if (single_class) {
                sum0 += n0[i0].threshold;
            } else {
                margins[trees[t].class_idx] += n0[i0].threshold;
            }
        }
    } else if (uniform_miss == (uint8_t)GBDT_MISS_ZERO || uniform_miss == (uint8_t)GBDT_MISS_NAN) {
        /* Hoisted LightGBM missing_type=ZERO (0.0 pre-mapped to NAN) or NAN with NaNs present. */
        for (; t + 8u <= count; t += 8u) {
            const gbdt_num_node_t *n0 = trees[t + 0u].nodes;
            const gbdt_num_node_t *n1 = trees[t + 1u].nodes;
            const gbdt_num_node_t *n2 = trees[t + 2u].nodes;
            const gbdt_num_node_t *n3 = trees[t + 3u].nodes;
            const gbdt_num_node_t *n4 = trees[t + 4u].nodes;
            const gbdt_num_node_t *n5 = trees[t + 5u].nodes;
            const gbdt_num_node_t *n6 = trees[t + 6u].nodes;
            const gbdt_num_node_t *n7 = trees[t + 7u].nodes;
            if (t + 15u < count) {
                __builtin_prefetch(trees[t + 8u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 9u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 10u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 11u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 12u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 13u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 14u].nodes, 0, 3);
                __builtin_prefetch(trees[t + 15u].nodes, 0, 3);
            }
            uint16_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
            uint16_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
            uint32_t max_d = (uint32_t)trees[t + 7u].max_depth;
            if (max_d <= 10u) {
                for (uint32_t d = 0u; d < max_d; d++) {
                    i0 = step_num_node_lgb_fast_nan(&n0[i0], features);
                    i1 = step_num_node_lgb_fast_nan(&n1[i1], features);
                    i2 = step_num_node_lgb_fast_nan(&n2[i2], features);
                    i3 = step_num_node_lgb_fast_nan(&n3[i3], features);
                    i4 = step_num_node_lgb_fast_nan(&n4[i4], features);
                    i5 = step_num_node_lgb_fast_nan(&n5[i5], features);
                    i6 = step_num_node_lgb_fast_nan(&n6[i6], features);
                    i7 = step_num_node_lgb_fast_nan(&n7[i7], features);
                }
            } else {
                while (((n0[i0].flags | n1[i1].flags | n2[i2].flags | n3[i3].flags |
                         n4[i4].flags | n5[i5].flags | n6[i6].flags | n7[i7].flags) &
                        GBDT_NUM_INTERNAL) != 0u) {
                    i0 = step_num_node_lgb_fast_nan(&n0[i0], features);
                    i1 = step_num_node_lgb_fast_nan(&n1[i1], features);
                    i2 = step_num_node_lgb_fast_nan(&n2[i2], features);
                    i3 = step_num_node_lgb_fast_nan(&n3[i3], features);
                    i4 = step_num_node_lgb_fast_nan(&n4[i4], features);
                    i5 = step_num_node_lgb_fast_nan(&n5[i5], features);
                    i6 = step_num_node_lgb_fast_nan(&n6[i6], features);
                    i7 = step_num_node_lgb_fast_nan(&n7[i7], features);
                }
            }
            if (single_class) {
                sum0 += ((n0[i0].threshold + n1[i1].threshold) + (n2[i2].threshold + n3[i3].threshold)) +
                        ((n4[i4].threshold + n5[i5].threshold) + (n6[i6].threshold + n7[i7].threshold));
            } else {
                margins[trees[t + 0u].class_idx] += n0[i0].threshold;
                margins[trees[t + 1u].class_idx] += n1[i1].threshold;
                margins[trees[t + 2u].class_idx] += n2[i2].threshold;
                margins[trees[t + 3u].class_idx] += n3[i3].threshold;
                margins[trees[t + 4u].class_idx] += n4[i4].threshold;
                margins[trees[t + 5u].class_idx] += n5[i5].threshold;
                margins[trees[t + 6u].class_idx] += n6[i6].threshold;
                margins[trees[t + 7u].class_idx] += n7[i7].threshold;
            }
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while ((n0[i0].flags & GBDT_NUM_INTERNAL) != 0u) {
                i0 = step_num_node_lgb_fast_nan(&n0[i0], features);
            }
            if (single_class) {
                sum0 += n0[i0].threshold;
            } else {
                margins[trees[t].class_idx] += n0[i0].threshold;
            }
        }
    } else {
        for (; t + 8u <= count; t += 8u) {
            const gbdt_num_node_t *n0 = trees[t + 0u].nodes;
            const gbdt_num_node_t *n1 = trees[t + 1u].nodes;
            const gbdt_num_node_t *n2 = trees[t + 2u].nodes;
            const gbdt_num_node_t *n3 = trees[t + 3u].nodes;
            const gbdt_num_node_t *n4 = trees[t + 4u].nodes;
            const gbdt_num_node_t *n5 = trees[t + 5u].nodes;
            const gbdt_num_node_t *n6 = trees[t + 6u].nodes;
            const gbdt_num_node_t *n7 = trees[t + 7u].nodes;
            uint16_t i0 = 0u, i1 = 0u, i2 = 0u, i3 = 0u;
            uint16_t i4 = 0u, i5 = 0u, i6 = 0u, i7 = 0u;
            while (((n0[i0].flags | n1[i1].flags | n2[i2].flags | n3[i3].flags |
                     n4[i4].flags | n5[i5].flags | n6[i6].flags | n7[i7].flags) &
                    GBDT_NUM_INTERNAL) != 0u) {
                i0 = step_num_node_lgb(&n0[i0], features);
                i1 = step_num_node_lgb(&n1[i1], features);
                i2 = step_num_node_lgb(&n2[i2], features);
                i3 = step_num_node_lgb(&n3[i3], features);
                i4 = step_num_node_lgb(&n4[i4], features);
                i5 = step_num_node_lgb(&n5[i5], features);
                i6 = step_num_node_lgb(&n6[i6], features);
                i7 = step_num_node_lgb(&n7[i7], features);
            }
            if (single_class) {
                sum0 += ((n0[i0].threshold + n1[i1].threshold) + (n2[i2].threshold + n3[i3].threshold)) +
                        ((n4[i4].threshold + n5[i5].threshold) + (n6[i6].threshold + n7[i7].threshold));
            } else {
                margins[trees[t + 0u].class_idx] += n0[i0].threshold;
                margins[trees[t + 1u].class_idx] += n1[i1].threshold;
                margins[trees[t + 2u].class_idx] += n2[i2].threshold;
                margins[trees[t + 3u].class_idx] += n3[i3].threshold;
                margins[trees[t + 4u].class_idx] += n4[i4].threshold;
                margins[trees[t + 5u].class_idx] += n5[i5].threshold;
                margins[trees[t + 6u].class_idx] += n6[i6].threshold;
                margins[trees[t + 7u].class_idx] += n7[i7].threshold;
            }
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while ((n0[i0].flags & GBDT_NUM_INTERNAL) != 0u) {
                i0 = step_num_node_lgb(&n0[i0], features);
            }
            if (single_class) {
                sum0 += n0[i0].threshold;
            } else {
                margins[trees[t].class_idx] += n0[i0].threshold;
            }
        }
    }
    if (single_class) {
        margins[0] += sum0;
    }
}

static void gbdt_apply_objective(const gbdt_model_t *m,
                                 double *margins,
                                 uint32_t k,
                                 double *out_preds)
{
    if (m->average_output && m->total_trees > 0u) {
        double trees_per_class = (double)(m->total_trees / k);
        if (trees_per_class > 0.0) {
            for (uint32_t c = 0u; c < k; c++) {
                margins[c] /= trees_per_class;
            }
        }
    }

    switch (m->objective) {
        case GBDT_OBJ_REGRESSION:
            out_preds[0] = margins[0];
            break;
        case GBDT_OBJ_BINARY:
            out_preds[0] = 1.0 / (1.0 + exp(-margins[0]));
            break;
        case GBDT_OBJ_POISSON:
            out_preds[0] = exp(margins[0]);
            break;
        case GBDT_OBJ_MULTICLASS: {
            double max_m = margins[0];
            for (uint32_t c = 1u; c < k; c++) {
                if (margins[c] > max_m) {
                    max_m = margins[c];
                }
            }
            double sum_e = 0.0;
            for (uint32_t c = 0u; c < k; c++) {
                double e = exp(margins[c] - max_m);
                out_preds[c] = e;
                sum_e += e;
            }
            if (sum_e > 0.0) {
                double inv = 1.0 / sum_e;
                for (uint32_t c = 0u; c < k; c++) {
                    out_preds[c] *= inv;
                }
            }
            break;
        }
    }
}

void gbdt_predict(const gbdt_model_t *m, const double *features, double *out_preds)
{
    if (m == NULL || features == NULL || out_preds == NULL || m->num_classes == 0u) {
        return;
    }

    uint32_t k = m->num_classes;
    double margins[GBDT_MAX_CLASSES];
    if (k > GBDT_MAX_CLASSES) {
        k = GBDT_MAX_CLASSES;
    }

    for (uint32_t c = 0u; c < k; c++) {
        margins[c] = (m->base_margins != NULL) ? m->base_margins[c] : 0.0;
    }

    bool single_class = (k == 1u);
    for (uint32_t b = 0u; b < m->num_qs_blocks; b++) {
        eval_qs_block(&m->qs_blocks[b], features, m->use_f32_cmp, single_class, margins);
    }

    if (m->num_xgb_trees > 0u) {
        if (m->num_features <= 4096u) {
            float f32[4096];
            uint32_t nan_seen = 0u;
            for (uint32_t f = 0u; f < m->num_features; f++) {
                float v = (float)features[f];
                nan_seen |= (uint32_t)(v != v);
                f32[f] = v;
            }
            eval_xgb_trees_8b(m->xgb_trees, m->num_xgb_trees, f32, nan_seen != 0u, single_class, margins);
        } else {
            /* Rare >4096-feature XGBoost model: evaluate directly with f32 cast. */
            for (uint32_t t = 0u; t < m->num_xgb_trees; t++) {
                const gbdt_xgb_node_t *n0 = m->xgb_trees[t].nodes;
                uint16_t i0 = 0u;
                while ((n0[i0].feat_flags & 0x8000u) != 0u) {
                    uint16_t ff = n0[i0].feat_flags;
                    float x = (float)features[ff & 0x3FFFu];
                    uint32_t go_left = (uint32_t)(x < n0[i0].threshold) |
                                       ((uint32_t)(x != x) & (uint32_t)((ff >> 14u) & 1u));
                    i0 = (uint16_t)(n0[i0].left_child + (go_left ^ 1u));
                }
                margins[m->xgb_trees[t].class_idx] += (double)n0[i0].threshold;
            }
        }
    }

    if (m->num_num_trees > 0u) {
        uint8_t um = m->uniform_missing_type;
        if (!m->use_f32_cmp && m->num_features <= 4096u &&
            (um == (uint8_t)GBDT_MISS_NONE || um == (uint8_t)GBDT_MISS_ZERO)) {
            double f64_clean[4096];
            bool has_nan = false;
            if (um == (uint8_t)GBDT_MISS_NONE) {
                for (uint32_t f = 0u; f < m->num_features; f++) {
                    double v = features[f];
                    f64_clean[f] = isnan(v) ? 0.0 : v;
                }
            } else {
                uint32_t nan_seen = 0u;
                for (uint32_t f = 0u; f < m->num_features; f++) {
                    double v = features[f];
                    double c = (v == 0.0) ? (double)NAN : v;
                    nan_seen |= (uint32_t)(c != c);
                    f64_clean[f] = c;
                }
                has_nan = (nan_seen != 0u);
            }
            eval_num_trees(m->num_trees, m->num_num_trees, f64_clean, false, um, has_nan, single_class, margins);
        } else {
            bool has_nan = (!m->use_f32_cmp && um == (uint8_t)GBDT_MISS_NAN)
                               ? f64_array_has_nan(features, m->num_features)
                               : true;
            eval_num_trees(m->num_trees, m->num_num_trees, features, m->use_f32_cmp,
                           (um == (uint8_t)GBDT_MISS_NAN) ? um : 3u, has_nan, single_class, margins);
        }
    }

    if (m->num_fallback_trees > 0u) {
        eval_fallback_trees_8way(m->fallback_trees, m->num_fallback_trees,
                                 m->cat_bitsets, features, m->use_f32_cmp, single_class, margins);
    }

    gbdt_apply_objective(m, margins, k, out_preds);
}

/* ========================================================================= */
/* Adaptive Lock-Free Intra-Request Tree Sharding Pool (R3 Compliant)        */
/* ========================================================================= */

#define GBDT_MAX_SHARD_HELPERS 3u
#define GBDT_MAX_SHARDS        (GBDT_MAX_SHARD_HELPERS + 1u)
#define GBDT_SHARD_MIN_TREES   1024u
#define GBDT_SHARD_MIN_FB      512u
#define GBDT_SHARD_MIN_QS_BLKS 8u
#define GBDT_SHARD_SPIN_ITERS  2048u

#define GBDT_JOB_XGB 0u
#define GBDT_JOB_NUM 1u
#define GBDT_JOB_FB  2u
#define GBDT_JOB_QS  3u

/*
 * Per-helper completion + partial-sum slot (64B-aligned, zero false sharing).
 * Packing done_gen with partials[0..6] in the first 64B cache line delivers
 * both completion and scalar/<=7-class partial sums in a single L3 line transfer
 * with zero LOCK RMW contention between helpers.
 */
typedef struct gbdt_shard_slot {
    _Alignas(64) _Atomic uint32_t done_gen;
    uint32_t pad0;
    double partials[GBDT_MAX_CLASSES];
} gbdt_shard_slot_t;

_Static_assert((sizeof(gbdt_shard_slot_t) % 64u) == 0u,
               "gbdt_shard_slot_t must be 64-byte aligned to avoid false sharing");

struct gbdt_shard_pool {
    /* Cache line 0: contention-checked lease flag (read-only pre-check before CAS). */
    _Alignas(64) _Atomic uint32_t busy;

    /* Cache line 1: spun-on generation / futex word (isolated from job writes). */
    _Alignas(64) _Atomic uint32_t gen;

    /* Cache line 2: compact 32B job descriptor (fits in 1 line, written contention-free before gen++). */
    _Alignas(64) uint32_t job_chunk;
    uint32_t job_total;
    uint8_t job_kind;
    uint8_t job_uniform_miss;
    uint8_t stop_flag;
    uint8_t job_has_nan;
    const gbdt_model_t *job_model;
    const void *job_feats;

    /* Cache line 3: futex sleep counter (isolated from busy, gen & job descriptor). */
    _Alignas(64) _Atomic uint32_t sleeping;

    /* Cold init-only metadata. */
    _Alignas(64) uint32_t num_helpers;
    pthread_t threads[GBDT_MAX_SHARD_HELPERS];
    struct {
        gbdt_shard_pool_t *pool;
        uint32_t helper_idx;
    } args[GBDT_MAX_SHARD_HELPERS];

    /* Per-helper output slots (only helpers 0..GBDT_MAX_SHARD_HELPERS-1; no unused slot 0). */
    gbdt_shard_slot_t slots[GBDT_MAX_SHARD_HELPERS];
};

static inline void gbdt_cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

static inline void gbdt_futex_wait(_Atomic uint32_t *addr, uint32_t expected)
{
    (void)syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
}

static inline void gbdt_futex_wake_all(_Atomic uint32_t *addr)
{
    (void)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

static void *gbdt_shard_helper_main(void *arg)
{
    typedef struct {
        gbdt_shard_pool_t *pool;
        uint32_t helper_idx;
    } helper_arg_t;

    const helper_arg_t *ha = (const helper_arg_t *)arg;
    gbdt_shard_pool_t *pool = ha->pool;
    uint32_t hidx = ha->helper_idx;
    uint32_t sidx = hidx + 1u;
    gbdt_shard_slot_t *slot = &pool->slots[hidx];
    uint32_t local_gen = 0u;

    for (;;) {
        uint32_t g = atomic_load_explicit(&pool->gen, memory_order_acquire);
        if (g == local_gen) {
            for (uint32_t spin = 0u; spin < GBDT_SHARD_SPIN_ITERS; spin++) {
                gbdt_cpu_relax();
                g = atomic_load_explicit(&pool->gen, memory_order_acquire);
                if (g != local_gen) {
                    break;
                }
            }
            while (g == local_gen) {
                (void)atomic_fetch_add_explicit(&pool->sleeping, 1u, memory_order_acq_rel);
                g = atomic_load_explicit(&pool->gen, memory_order_acquire);
                if (g == local_gen) {
                    gbdt_futex_wait(&pool->gen, local_gen);
                }
                (void)atomic_fetch_sub_explicit(&pool->sleeping, 1u, memory_order_release);
                g = atomic_load_explicit(&pool->gen, memory_order_acquire);
            }
        }
        local_gen = g;

        if (pool->stop_flag != 0u) {
            break;
        }

        const gbdt_model_t *m = pool->job_model;
        uint32_t k = m->num_classes;
        if (k > GBDT_MAX_CLASSES) {
            k = GBDT_MAX_CLASSES;
        }
        double *pm = slot->partials;
        for (uint32_t c = 0u; c < k; c++) {
            pm[c] = 0.0;
        }

        uint32_t chunk = pool->job_chunk;
        uint32_t total = pool->job_total;
        uint32_t start = sidx * chunk;
        if (start > total) {
            start = total;
        }
        uint32_t end = (sidx == pool->num_helpers) ? total : (start + chunk);
        if (end > total) {
            end = total;
        }
        if (end > start) {
            uint32_t cnt = end - start;
            uint8_t kind = pool->job_kind;
            bool has_nan = (pool->job_has_nan != 0u);
            bool single_class = (k == 1u);
            if (kind == GBDT_JOB_XGB) {
                eval_xgb_trees_8b(&m->xgb_trees[start], cnt,
                                  (const float *)pool->job_feats, has_nan, single_class, pm);
            } else if (kind == GBDT_JOB_NUM) {
                eval_num_trees(&m->num_trees[start], cnt,
                               (const double *)pool->job_feats,
                               m->use_f32_cmp, pool->job_uniform_miss, has_nan, single_class, pm);
            } else if (kind == GBDT_JOB_FB) {
                eval_fallback_trees_8way(&m->fallback_trees[start], cnt,
                                         m->cat_bitsets,
                                         (const double *)pool->job_feats,
                                         m->use_f32_cmp, single_class, pm);
            } else {
                const double *f64 = (const double *)pool->job_feats;
                for (uint32_t b = start; b < end; b++) {
                    eval_qs_block(&m->qs_blocks[b], f64, m->use_f32_cmp, single_class, pm);
                }
            }
        }

        atomic_store_explicit(&slot->done_gen, local_gen, memory_order_release);
    }

    return NULL;
}

gbdt_shard_pool_t *gbdt_shard_pool_create(uint32_t num_helpers)
{
    if (num_helpers == 0u) {
        return NULL;
    }
    if (num_helpers > GBDT_MAX_SHARD_HELPERS) {
        num_helpers = GBDT_MAX_SHARD_HELPERS;
    }
    gbdt_shard_pool_t *pool = (gbdt_shard_pool_t *)alloc_aligned(sizeof(gbdt_shard_pool_t), 64u);
    if (pool == NULL) {
        return NULL;
    }
    (void)memset(pool, 0, sizeof(*pool));
    atomic_init(&pool->busy, 0u);
    atomic_init(&pool->gen, 0u);
    atomic_init(&pool->sleeping, 0u);
    for (uint32_t h = 0u; h < GBDT_MAX_SHARD_HELPERS; h++) {
        atomic_init(&pool->slots[h].done_gen, 0u);
    }

    pool->num_helpers = num_helpers;
    uint32_t started = 0u;
    for (uint32_t h = 0u; h < num_helpers; h++) {
        pool->args[h].pool = pool;
        pool->args[h].helper_idx = h;
        if (pthread_create(&pool->threads[h], NULL, gbdt_shard_helper_main, &pool->args[h]) != 0) {
            break;
        }
        started++;
    }
    pool->num_helpers = started;
    if (started == 0u) {
        return NULL;
    }
    return pool;
}

void gbdt_shard_pool_destroy(gbdt_shard_pool_t *pool)
{
    if (pool == NULL || pool->num_helpers == 0u) {
        return;
    }
    pool->stop_flag = 1u;
    (void)atomic_fetch_add_explicit(&pool->gen, 1u, memory_order_acq_rel);
    gbdt_futex_wake_all(&pool->gen);
    for (uint32_t h = 0u; h < pool->num_helpers; h++) {
        (void)pthread_join(pool->threads[h], NULL);
    }
    pool->num_helpers = 0u;
}

static inline bool gbdt_shard_try_acquire(gbdt_shard_pool_t *pool)
{
    /* Read-only pre-check prevents RFO cache-line bouncing when pool is already busy. */
    if (atomic_load_explicit(&pool->busy, memory_order_relaxed) != 0u) {
        return false;
    }
    uint32_t expected = 0u;
    return atomic_compare_exchange_strong_explicit(&pool->busy, &expected, 1u,
                                                   memory_order_acquire, memory_order_relaxed);
}

static inline void gbdt_shard_collect_and_release(gbdt_shard_pool_t *pool,
                                                  uint32_t target_gen,
                                                  uint32_t k,
                                                  double *margins)
{
    uint32_t nh = pool->num_helpers;
    for (uint32_t h = 0u; h < nh; h++) {
        gbdt_shard_slot_t *slot = &pool->slots[h];
        while (atomic_load_explicit(&slot->done_gen, memory_order_acquire) != target_gen) {
            gbdt_cpu_relax();
        }
        const double *pm = slot->partials;
        for (uint32_t c = 0u; c < k; c++) {
            margins[c] += pm[c];
        }
    }
    atomic_store_explicit(&pool->busy, 0u, memory_order_release);
}

void gbdt_predict_sharded_f32(const gbdt_model_t *m,
                              const float *features_f32,
                              double *out_preds,
                              gbdt_shard_pool_t *pool)
{
    if (m == NULL || features_f32 == NULL || out_preds == NULL || m->num_classes == 0u) {
        return;
    }

    uint32_t k = m->num_classes;
    if (k > GBDT_MAX_CLASSES) {
        k = GBDT_MAX_CLASSES;
    }
    double margins[GBDT_MAX_CLASSES];
    for (uint32_t c = 0u; c < k; c++) {
        margins[c] = (m->base_margins != NULL) ? m->base_margins[c] : 0.0;
    }

    uint32_t total = m->num_xgb_trees;
    bool has_nan = f32_array_has_nan(features_f32, m->num_features);
    bool single_class = (k == 1u);
    if (pool == NULL || pool->num_helpers == 0u || total < GBDT_SHARD_MIN_TREES ||
        !gbdt_shard_try_acquire(pool)) {
        eval_xgb_trees_8b(m->xgb_trees, total, features_f32, has_nan, single_class, margins);
        gbdt_apply_objective(m, margins, k, out_preds);
        return;
    }

    uint32_t nshards = pool->num_helpers + 1u;
    uint32_t chunk = ((total / nshards) + 7u) & ~7u;
    uint32_t s0_end = (chunk < total) ? chunk : total;

    pool->job_chunk = chunk;
    pool->job_total = total;
    pool->job_kind = GBDT_JOB_XGB;
    pool->job_uniform_miss = 3u;
    pool->job_has_nan = has_nan ? 1u : 0u;
    pool->job_model = m;
    pool->job_feats = features_f32;

    uint32_t target_gen = atomic_fetch_add_explicit(&pool->gen, 1u, memory_order_release) + 1u;
    if (atomic_load_explicit(&pool->sleeping, memory_order_acquire) > 0u) {
        gbdt_futex_wake_all(&pool->gen);
    }

    eval_xgb_trees_8b(m->xgb_trees, s0_end, features_f32, has_nan, single_class, margins);
    gbdt_shard_collect_and_release(pool, target_gen, k, margins);
    gbdt_apply_objective(m, margins, k, out_preds);
}

void gbdt_predict_sharded(const gbdt_model_t *m,
                          const double *features,
                          double *out_preds,
                          gbdt_shard_pool_t *pool)
{
    if (m == NULL || features == NULL || out_preds == NULL || m->num_classes == 0u) {
        return;
    }

    uint8_t kind = 255u;
    uint32_t total = 0u;
    if (m->num_xgb_trees >= GBDT_SHARD_MIN_TREES && m->num_features <= 4096u) {
        kind = GBDT_JOB_XGB;
        total = m->num_xgb_trees;
    } else if (m->num_num_trees >= GBDT_SHARD_MIN_TREES && m->num_features <= 4096u) {
        kind = GBDT_JOB_NUM;
        total = m->num_num_trees;
    } else if (m->num_fallback_trees >= GBDT_SHARD_MIN_FB) {
        kind = GBDT_JOB_FB;
        total = m->num_fallback_trees;
    } else if (m->num_qs_blocks >= GBDT_SHARD_MIN_QS_BLKS) {
        kind = GBDT_JOB_QS;
        total = m->num_qs_blocks;
    }

    if (pool == NULL || pool->num_helpers == 0u || kind == 255u) {
        gbdt_predict(m, features, out_preds);
        return;
    }

    if (!gbdt_shard_try_acquire(pool)) {
        /* Pool busy under high concurrency: zero-overhead single-core fallback. */
        gbdt_predict(m, features, out_preds);
        return;
    }

    uint32_t k = m->num_classes;
    if (k > GBDT_MAX_CLASSES) {
        k = GBDT_MAX_CLASSES;
    }
    double margins[GBDT_MAX_CLASSES];
    for (uint32_t c = 0u; c < k; c++) {
        margins[c] = (m->base_margins != NULL) ? m->base_margins[c] : 0.0;
    }

    uint32_t nshards = pool->num_helpers + 1u;
    uint32_t chunk = (kind == GBDT_JOB_QS)
                         ? ((total + nshards - 1u) / nshards)
                         : (((total / nshards) + 7u) & ~7u);
    uint32_t s0_end = (chunk < total) ? chunk : total;

    union {
        float f32[4096];
        double f64_clean[4096];
    } scratch;
    const double *f64_ptr = features;
    const void *job_feats = features;
    uint8_t um_eff = 3u;
    bool has_nan = true;
    bool single_class = (k == 1u);

    if (kind == GBDT_JOB_XGB) {
        uint32_t nan_seen = 0u;
        for (uint32_t f = 0u; f < m->num_features; f++) {
            float v = (float)features[f];
            nan_seen |= (uint32_t)(v != v);
            scratch.f32[f] = v;
        }
        has_nan = (nan_seen != 0u);
        job_feats = scratch.f32;
    } else if (kind == GBDT_JOB_NUM) {
        uint8_t um = m->uniform_missing_type;
        if (!m->use_f32_cmp && um == (uint8_t)GBDT_MISS_NONE) {
            for (uint32_t f = 0u; f < m->num_features; f++) {
                double v = features[f];
                scratch.f64_clean[f] = isnan(v) ? 0.0 : v;
            }
            f64_ptr = scratch.f64_clean;
            job_feats = scratch.f64_clean;
            um_eff = um;
            has_nan = false;
        } else if (!m->use_f32_cmp && um == (uint8_t)GBDT_MISS_ZERO) {
            uint32_t nan_seen = 0u;
            for (uint32_t f = 0u; f < m->num_features; f++) {
                double v = features[f];
                double c = (v == 0.0) ? (double)NAN : v;
                nan_seen |= (uint32_t)(c != c);
                scratch.f64_clean[f] = c;
            }
            f64_ptr = scratch.f64_clean;
            job_feats = scratch.f64_clean;
            um_eff = um;
            has_nan = (nan_seen != 0u);
        } else {
            um_eff = (um == (uint8_t)GBDT_MISS_NAN) ? um : 3u;
            if (!m->use_f32_cmp && um_eff == (uint8_t)GBDT_MISS_NAN) {
                has_nan = f64_array_has_nan(features, m->num_features);
            }
        }
    }

    pool->job_chunk = chunk;
    pool->job_total = total;
    pool->job_kind = kind;
    pool->job_uniform_miss = um_eff;
    pool->job_has_nan = has_nan ? 1u : 0u;
    pool->job_model = m;
    pool->job_feats = job_feats;

    uint32_t target_gen = atomic_fetch_add_explicit(&pool->gen, 1u, memory_order_release) + 1u;
    if (atomic_load_explicit(&pool->sleeping, memory_order_acquire) > 0u) {
        gbdt_futex_wake_all(&pool->gen);
    }

    /* Evaluate shard 0 plus any non-sharded backends on the calling core. */
    if (kind == GBDT_JOB_XGB) {
        eval_xgb_trees_8b(m->xgb_trees, s0_end, scratch.f32, has_nan, single_class, margins);
    } else if (kind == GBDT_JOB_NUM) {
        eval_num_trees(m->num_trees, s0_end, f64_ptr, m->use_f32_cmp, um_eff, has_nan, single_class, margins);
    } else if (kind == GBDT_JOB_FB) {
        eval_fallback_trees_8way(m->fallback_trees, s0_end, m->cat_bitsets,
                                 features, m->use_f32_cmp, single_class, margins);
    } else {
        for (uint32_t b = 0u; b < s0_end; b++) {
            eval_qs_block(&m->qs_blocks[b], features, m->use_f32_cmp, single_class, margins);
        }
    }

    if (kind != GBDT_JOB_QS) {
        for (uint32_t b = 0u; b < m->num_qs_blocks; b++) {
            eval_qs_block(&m->qs_blocks[b], features, m->use_f32_cmp, single_class, margins);
        }
    }
    if (kind != GBDT_JOB_XGB && m->num_xgb_trees > 0u) {
        if (m->num_features <= 4096u) {
            float xgb_f32[4096];
            uint32_t nan_seen = 0u;
            for (uint32_t f = 0u; f < m->num_features; f++) {
                float v = (float)features[f];
                nan_seen |= (uint32_t)(v != v);
                xgb_f32[f] = v;
            }
            eval_xgb_trees_8b(m->xgb_trees, m->num_xgb_trees, xgb_f32, nan_seen != 0u, single_class, margins);
        }
    }
    if (kind != GBDT_JOB_NUM && m->num_num_trees > 0u) {
        eval_num_trees(m->num_trees, m->num_num_trees, features, m->use_f32_cmp, 3u, true, single_class, margins);
    }
    if (kind != GBDT_JOB_FB && m->num_fallback_trees > 0u) {
        eval_fallback_trees_8way(m->fallback_trees, m->num_fallback_trees,
                                 m->cat_bitsets, features, m->use_f32_cmp, single_class, margins);
    }

    gbdt_shard_collect_and_release(pool, target_gen, k, margins);
    gbdt_apply_objective(m, margins, k, out_preds);
}
