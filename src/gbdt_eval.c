#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gbdt.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint64_t gbdt_fnv1a(const char *data, size_t len)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)(unsigned char)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

uint32_t gbdt_lookup_feature(const gbdt_model_t *m, const char *name, size_t len)
{
    if (m == NULL || m->feat_ht == NULL || name == NULL) {
        return UINT32_MAX;
    }
    uint64_t h = gbdt_fnv1a(name, len);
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
                          double *margins)
{
    uint64_t bv[GBDT_QS_BLOCK_TREES];
    uint32_t ntrees = blk->num_trees;
    for (uint32_t t = 0u; t < ntrees; t++) {
        bv[t] = UINT64_MAX;
    }

    const gbdt_qs_feat_slice_t *slices = blk->feat_slices;
    const gbdt_qs_entry_t *entries = blk->entries;
    const gbdt_qs_miss_entry_t *miss_entries = blk->miss_entries;
    uint32_t nslices = blk->num_feat_slices;

    if (use_f32_cmp) {
        /* XGBoost: left iff (float)x < (float)thr; right iff (float)x >= (float)thr. */
        for (uint32_t s = 0u; s < nslices; s++) {
            double raw = features[slices[s].feature_idx];
            if (__builtin_expect(isnan(raw), 0)) {
                uint32_t ms = slices[s].miss_start;
                uint32_t me = ms + slices[s].miss_count;
                for (uint32_t i = ms; i < me; i++) {
                    bv[miss_entries[i].local_tree] &= miss_entries[i].mask;
                }
            } else {
                float xf = (float)raw;
                uint32_t es = slices[s].entry_start;
                uint32_t ee = es + slices[s].entry_count;
                for (uint32_t i = es; i < ee; i++) {
                    if (xf < (float)entries[i].threshold) {
                        break;
                    }
                    bv[entries[i].local_tree] &= entries[i].mask;
                }
            }
        }
    } else {
        /* LightGBM: left iff x <= thr; right iff x > thr (exact float64). */
        for (uint32_t s = 0u; s < nslices; s++) {
            double raw = features[slices[s].feature_idx];
            if (__builtin_expect(isnan(raw), 0)) {
                uint32_t ms = slices[s].miss_start;
                uint32_t me = ms + slices[s].miss_count;
                for (uint32_t i = ms; i < me; i++) {
                    bv[miss_entries[i].local_tree] &= miss_entries[i].mask;
                }
            } else {
                uint32_t es = slices[s].entry_start;
                uint32_t ee = es + slices[s].entry_count;
                for (uint32_t i = es; i < ee; i++) {
                    if (raw <= entries[i].threshold) {
                        break;
                    }
                    bv[entries[i].local_tree] &= entries[i].mask;
                }
            }
        }
    }

    const double *leaves = blk->leaf_values;
    const uint32_t *classes = blk->tree_classes;
    for (uint32_t t = 0u; t < ntrees; t++) {
        unsigned int leaf_idx = (unsigned int)__builtin_ctzll((unsigned long long)bv[t]);
        margins[classes[t]] += leaves[((size_t)t * (size_t)GBDT_QS_MAX_LEAVES) + (size_t)leaf_idx];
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

static double eval_fallback_tree(const gbdt_tree_t *tree,
                                 const uint32_t *cat_bitsets,
                                 const double *features,
                                 bool use_f32_cmp)
{
    const gbdt_node_t *nodes = tree->nodes;
    uint32_t idx = 0u;

    for (;;) {
        const gbdt_node_t *nd = &nodes[idx];
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            return nd->threshold;
        }

        double val = features[nd->feature_idx];
        bool go_left;

        if ((nd->flags & GBDT_NODE_CAT) != 0u) {
            if (isnan(val) || val < 0.0) {
                go_left = ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u);
            } else {
                int32_t code = (int32_t)val;
                bool matched = cat_bitset_test(cat_bitsets, nd->cat_offset, nd->cat_words, code);
                if ((nd->flags & GBDT_NODE_CAT_MATCH_RIGHT) != 0u) {
                    go_left = !matched;
                } else {
                    go_left = matched;
                }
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

        idx = go_left ? nd->left_child : nd->right_child;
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

static void eval_num_trees(const gbdt_num_tree_t *trees,
                           uint32_t count,
                           const double *features,
                           bool use_f32_cmp,
                           double *margins)
{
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
            while ((n0[i0].left_child | n1[i1].left_child |
                    n2[i2].left_child | n3[i3].left_child |
                    n4[i4].left_child | n5[i5].left_child |
                    n6[i6].left_child | n7[i7].left_child) != 0u) {
                if (n0[i0].left_child != 0u) { i0 = step_num_node_xgb(&n0[i0], features); }
                if (n1[i1].left_child != 0u) { i1 = step_num_node_xgb(&n1[i1], features); }
                if (n2[i2].left_child != 0u) { i2 = step_num_node_xgb(&n2[i2], features); }
                if (n3[i3].left_child != 0u) { i3 = step_num_node_xgb(&n3[i3], features); }
                if (n4[i4].left_child != 0u) { i4 = step_num_node_xgb(&n4[i4], features); }
                if (n5[i5].left_child != 0u) { i5 = step_num_node_xgb(&n5[i5], features); }
                if (n6[i6].left_child != 0u) { i6 = step_num_node_xgb(&n6[i6], features); }
                if (n7[i7].left_child != 0u) { i7 = step_num_node_xgb(&n7[i7], features); }
            }
            margins[trees[t + 0u].class_idx] += n0[i0].threshold;
            margins[trees[t + 1u].class_idx] += n1[i1].threshold;
            margins[trees[t + 2u].class_idx] += n2[i2].threshold;
            margins[trees[t + 3u].class_idx] += n3[i3].threshold;
            margins[trees[t + 4u].class_idx] += n4[i4].threshold;
            margins[trees[t + 5u].class_idx] += n5[i5].threshold;
            margins[trees[t + 6u].class_idx] += n6[i6].threshold;
            margins[trees[t + 7u].class_idx] += n7[i7].threshold;
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while (n0[i0].left_child != 0u) {
                i0 = step_num_node_xgb(&n0[i0], features);
            }
            margins[trees[t].class_idx] += n0[i0].threshold;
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
            while ((n0[i0].left_child | n1[i1].left_child |
                    n2[i2].left_child | n3[i3].left_child |
                    n4[i4].left_child | n5[i5].left_child |
                    n6[i6].left_child | n7[i7].left_child) != 0u) {
                if (n0[i0].left_child != 0u) { i0 = step_num_node_lgb(&n0[i0], features); }
                if (n1[i1].left_child != 0u) { i1 = step_num_node_lgb(&n1[i1], features); }
                if (n2[i2].left_child != 0u) { i2 = step_num_node_lgb(&n2[i2], features); }
                if (n3[i3].left_child != 0u) { i3 = step_num_node_lgb(&n3[i3], features); }
                if (n4[i4].left_child != 0u) { i4 = step_num_node_lgb(&n4[i4], features); }
                if (n5[i5].left_child != 0u) { i5 = step_num_node_lgb(&n5[i5], features); }
                if (n6[i6].left_child != 0u) { i6 = step_num_node_lgb(&n6[i6], features); }
                if (n7[i7].left_child != 0u) { i7 = step_num_node_lgb(&n7[i7], features); }
            }
            margins[trees[t + 0u].class_idx] += n0[i0].threshold;
            margins[trees[t + 1u].class_idx] += n1[i1].threshold;
            margins[trees[t + 2u].class_idx] += n2[i2].threshold;
            margins[trees[t + 3u].class_idx] += n3[i3].threshold;
            margins[trees[t + 4u].class_idx] += n4[i4].threshold;
            margins[trees[t + 5u].class_idx] += n5[i5].threshold;
            margins[trees[t + 6u].class_idx] += n6[i6].threshold;
            margins[trees[t + 7u].class_idx] += n7[i7].threshold;
        }
        for (; t < count; t++) {
            const gbdt_num_node_t *n0 = trees[t].nodes;
            uint16_t i0 = 0u;
            while (n0[i0].left_child != 0u) {
                i0 = step_num_node_lgb(&n0[i0], features);
            }
            margins[trees[t].class_idx] += n0[i0].threshold;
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

    for (uint32_t b = 0u; b < m->num_qs_blocks; b++) {
        eval_qs_block(&m->qs_blocks[b], features, m->use_f32_cmp, margins);
    }

    if (m->num_num_trees > 0u) {
        eval_num_trees(m->num_trees, m->num_num_trees, features, m->use_f32_cmp, margins);
    }

    for (uint32_t t = 0u; t < m->num_fallback_trees; t++) {
        const gbdt_tree_t *tree = &m->fallback_trees[t];
        margins[tree->class_idx] += eval_fallback_tree(tree, m->cat_bitsets,
                                                       features, m->use_f32_cmp);
    }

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
