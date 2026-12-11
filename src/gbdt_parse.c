#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gbdt.h"
#include "alloc.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct qs_raw_entry {
    uint32_t feature_idx;
    uint16_t local_tree;
    uint16_t pad0;
    double threshold;
    uint64_t mask;
} qs_raw_entry_t;

typedef struct qs_raw_miss {
    uint32_t feature_idx;
    uint16_t local_tree;
    uint16_t pad0;
    uint64_t mask;
} qs_raw_miss_t;

static int cmp_qs_raw_entry(const void *a, const void *b)
{
    const qs_raw_entry_t *ea = (const qs_raw_entry_t *)a;
    const qs_raw_entry_t *eb = (const qs_raw_entry_t *)b;
    if (ea->feature_idx < eb->feature_idx) {
        return -1;
    }
    if (ea->feature_idx > eb->feature_idx) {
        return 1;
    }
    if (ea->threshold < eb->threshold) {
        return -1;
    }
    if (ea->threshold > eb->threshold) {
        return 1;
    }
    if (ea->local_tree < eb->local_tree) {
        return -1;
    }
    if (ea->local_tree > eb->local_tree) {
        return 1;
    }
    return 0;
}

static int cmp_qs_raw_miss(const void *a, const void *b)
{
    const qs_raw_miss_t *ma = (const qs_raw_miss_t *)a;
    const qs_raw_miss_t *mb = (const qs_raw_miss_t *)b;
    if (ma->feature_idx < mb->feature_idx) {
        return -1;
    }
    if (ma->feature_idx > mb->feature_idx) {
        return 1;
    }
    if (ma->local_tree < mb->local_tree) {
        return -1;
    }
    if (ma->local_tree > mb->local_tree) {
        return 1;
    }
    return 0;
}

static bool tree_is_qs_eligible(const gbdt_tree_t *tree, bool use_f32_cmp, uint32_t *out_leaves)
{
    if (tree == NULL || tree->nodes == NULL || tree->num_nodes == 0u) {
        return false;
    }
    uint32_t leaves = 0u;
    for (uint32_t i = 0u; i < tree->num_nodes; i++) {
        const gbdt_node_t *nd = &tree->nodes[i];
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            leaves++;
        } else {
            if ((nd->flags & GBDT_NODE_CAT) != 0u) {
                return false;
            }
            if (!use_f32_cmp && nd->missing_type == (uint8_t)GBDT_MISS_ZERO) {
                return false;
            }
            if (nd->left_child >= tree->num_nodes || nd->right_child >= tree->num_nodes) {
                return false;
            }
        }
    }
    if (leaves == 0u || leaves > GBDT_QS_MAX_LEAVES) {
        return false;
    }
    *out_leaves = leaves;
    return true;
}

static uint64_t qs_range_clear_mask(uint32_t lo, uint32_t count)
{
    if (count == 0u) {
        return UINT64_MAX;
    }
    if (count >= 64u) {
        return 0u;
    }
    uint64_t bits = ((UINT64_C(1) << count) - UINT64_C(1)) << lo;
    return ~bits;
}

/*
 * Iterative in-order DFS for a <=64-leaf tree:
 * Assigns leaf IDs 0..L-1 left-to-right into `leaf_dst[0..L-1]`,
 * and emits one qs_raw_entry_t per internal node (plus qs_raw_miss_t if missing goes right).
 */
static int emit_qs_tree(const gbdt_tree_t *tree,
                        uint16_t local_tree,
                        bool use_f32_cmp,
                        double *leaf_dst,
                        qs_raw_entry_t *entries_out,
                        uint32_t *entry_pos,
                        uint32_t entry_cap,
                        qs_raw_miss_t *miss_out,
                        uint32_t *miss_pos,
                        uint32_t miss_cap)
{
    uint32_t stk_node[128];
    uint8_t stk_state[128];
    uint32_t stk_left_lo[128];
    uint32_t sp = 0u;
    uint32_t next_leaf = 0u;

    stk_node[0] = 0u;
    stk_state[0] = 0u;
    stk_left_lo[0] = 0u;
    sp = 1u;

    while (sp > 0u) {
        uint32_t top = sp - 1u;
        uint32_t nid = stk_node[top];
        const gbdt_node_t *nd = &tree->nodes[nid];

        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            if (next_leaf >= GBDT_QS_MAX_LEAVES) {
                return -1;
            }
            leaf_dst[next_leaf] = nd->threshold;
            next_leaf++;
            sp--;
            continue;
        }

        if (stk_state[top] == 0u) {
            stk_left_lo[top] = next_leaf;
            stk_state[top] = 1u;
            if (sp >= 128u) {
                return -1;
            }
            stk_node[sp] = nd->left_child;
            stk_state[sp] = 0u;
            stk_left_lo[sp] = 0u;
            sp++;
        } else {
            uint32_t left_lo = stk_left_lo[top];
            uint32_t left_cnt = next_leaf - left_lo;
            uint64_t mask = qs_range_clear_mask(left_lo, left_cnt);

            if (*entry_pos >= entry_cap) {
                return -1;
            }
            entries_out[*entry_pos].feature_idx = nd->feature_idx;
            entries_out[*entry_pos].local_tree = local_tree;
            entries_out[*entry_pos].pad0 = 0u;
            entries_out[*entry_pos].threshold = use_f32_cmp ? (double)(float)nd->threshold : nd->threshold;
            entries_out[*entry_pos].mask = mask;
            (*entry_pos)++;

            bool miss_goes_right = false;
            if (use_f32_cmp || nd->missing_type == (uint8_t)GBDT_MISS_NAN) {
                miss_goes_right = ((nd->flags & GBDT_NODE_DEFAULT_LEFT) == 0u);
            } else if (nd->missing_type == (uint8_t)GBDT_MISS_NONE) {
                /* LightGBM missing_type=None treats missing as 0.0 -> goes right iff 0.0 > threshold. */
                miss_goes_right = (0.0 > nd->threshold);
            }

            if (miss_goes_right) {
                if (*miss_pos >= miss_cap) {
                    return -1;
                }
                miss_out[*miss_pos].feature_idx = nd->feature_idx;
                miss_out[*miss_pos].local_tree = local_tree;
                miss_out[*miss_pos].pad0 = 0u;
                miss_out[*miss_pos].mask = mask;
                (*miss_pos)++;
            }

            /* Replace current frame with right child (tail recursion). */
            stk_node[top] = nd->right_child;
            stk_state[top] = 0u;
            stk_left_lo[top] = 0u;
        }
    }

    return 0;
}

int gbdt_compile_trees(gbdt_model_t *m, const gbdt_tree_t *trees, uint32_t num_trees)
{
    if (m == NULL || (num_trees > 0u && trees == NULL)) {
        return -1;
    }

    m->qs_blocks = NULL;
    m->num_qs_blocks = 0u;
    m->fallback_trees = NULL;
    m->num_fallback_trees = 0u;
    m->total_trees = num_trees;

    if (num_trees == 0u) {
        return 0;
    }

    uint32_t *qs_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    uint32_t *fb_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    if (qs_indices == NULL || fb_indices == NULL) {
        return -1;
    }

    uint32_t qs_cnt = 0u;
    uint32_t fb_cnt = 0u;
    for (uint32_t i = 0u; i < num_trees; i++) {
        uint32_t leaves = 0u;
        if (tree_is_qs_eligible(&trees[i], m->use_f32_cmp, &leaves)) {
            qs_indices[qs_cnt++] = i;
        } else {
            fb_indices[fb_cnt++] = i;
        }
    }

    if (fb_cnt > 0u) {
        gbdt_tree_t *fb = (gbdt_tree_t *)alloc_aligned((size_t)fb_cnt * sizeof(gbdt_tree_t), 64u);
        if (fb == NULL) {
            return -1;
        }
        for (uint32_t i = 0u; i < fb_cnt; i++) {
            fb[i] = trees[fb_indices[i]];
        }
        m->fallback_trees = fb;
        m->num_fallback_trees = fb_cnt;
    }

    if (qs_cnt == 0u) {
        return 0;
    }

    uint32_t nblocks = (qs_cnt + GBDT_QS_BLOCK_TREES - 1u) / GBDT_QS_BLOCK_TREES;
    gbdt_qs_block_t *blocks = (gbdt_qs_block_t *)alloc_aligned(
        (size_t)nblocks * sizeof(gbdt_qs_block_t), 64u);
    if (blocks == NULL) {
        return -1;
    }

    /* Scratch buffers for compiling one 64-tree block (max 64 * 63 = 4032 internal nodes). */
    const uint32_t max_blk_entries = GBDT_QS_BLOCK_TREES * GBDT_QS_MAX_LEAVES;
    qs_raw_entry_t *raw_entries = (qs_raw_entry_t *)alloc_aligned(
        (size_t)max_blk_entries * sizeof(qs_raw_entry_t), 64u);
    qs_raw_miss_t *raw_miss = (qs_raw_miss_t *)alloc_aligned(
        (size_t)max_blk_entries * sizeof(qs_raw_miss_t), 64u);
    if (raw_entries == NULL || raw_miss == NULL) {
        return -1;
    }

    for (uint32_t b = 0u; b < nblocks; b++) {
        uint32_t t_start = b * GBDT_QS_BLOCK_TREES;
        uint32_t t_cnt = qs_cnt - t_start;
        if (t_cnt > GBDT_QS_BLOCK_TREES) {
            t_cnt = GBDT_QS_BLOCK_TREES;
        }

        double *leaf_vals = (double *)alloc_aligned(
            (size_t)t_cnt * (size_t)GBDT_QS_MAX_LEAVES * sizeof(double), 64u);
        uint32_t *tree_cls = (uint32_t *)alloc_aligned(
            (size_t)t_cnt * sizeof(uint32_t), 64u);
        if (leaf_vals == NULL || tree_cls == NULL) {
            return -1;
        }
        (void)memset(leaf_vals, 0, (size_t)t_cnt * (size_t)GBDT_QS_MAX_LEAVES * sizeof(double));

        uint32_t e_cnt = 0u;
        uint32_t m_cnt = 0u;
        for (uint32_t lt = 0u; lt < t_cnt; lt++) {
            const gbdt_tree_t *tr = &trees[qs_indices[t_start + lt]];
            tree_cls[lt] = tr->class_idx;
            if (emit_qs_tree(tr, (uint16_t)lt, m->use_f32_cmp,
                             leaf_vals + ((size_t)lt * (size_t)GBDT_QS_MAX_LEAVES),
                             raw_entries, &e_cnt, max_blk_entries,
                             raw_miss, &m_cnt, max_blk_entries) != 0) {
                return -1;
            }
        }

        if (e_cnt > 1u) {
            qsort(raw_entries, (size_t)e_cnt, sizeof(qs_raw_entry_t), cmp_qs_raw_entry);
        }
        if (m_cnt > 1u) {
            qsort(raw_miss, (size_t)m_cnt, sizeof(qs_raw_miss_t), cmp_qs_raw_miss);
        }

        /* Count unique features present in raw_entries (every miss feature is also in raw_entries). */
        uint32_t unique_feats = 0u;
        for (uint32_t i = 0u; i < e_cnt; i++) {
            if (i == 0u || raw_entries[i].feature_idx != raw_entries[i - 1u].feature_idx) {
                unique_feats++;
            }
        }

        gbdt_qs_entry_t *out_entries = (e_cnt > 0u)
            ? (gbdt_qs_entry_t *)alloc_aligned((size_t)e_cnt * sizeof(gbdt_qs_entry_t), 64u)
            : NULL;
        gbdt_qs_miss_entry_t *out_miss = (m_cnt > 0u)
            ? (gbdt_qs_miss_entry_t *)alloc_aligned((size_t)m_cnt * sizeof(gbdt_qs_miss_entry_t), 64u)
            : NULL;
        gbdt_qs_feat_slice_t *out_slices = (unique_feats > 0u)
            ? (gbdt_qs_feat_slice_t *)alloc_aligned((size_t)unique_feats * sizeof(gbdt_qs_feat_slice_t), 64u)
            : NULL;
        if ((e_cnt > 0u && out_entries == NULL) ||
            (m_cnt > 0u && out_miss == NULL) ||
            (unique_feats > 0u && out_slices == NULL)) {
            return -1;
        }

        for (uint32_t i = 0u; i < e_cnt; i++) {
            out_entries[i].threshold = raw_entries[i].threshold;
            out_entries[i].mask = raw_entries[i].mask;
            out_entries[i].local_tree = raw_entries[i].local_tree;
            out_entries[i].pad0 = 0u;
            out_entries[i].pad1 = 0u;
        }
        for (uint32_t i = 0u; i < m_cnt; i++) {
            out_miss[i].mask = raw_miss[i].mask;
            out_miss[i].local_tree = raw_miss[i].local_tree;
            out_miss[i].pad0 = 0u;
            out_miss[i].pad1 = 0u;
        }

        uint32_t si = 0u;
        uint32_t mi = 0u;
        uint32_t ei = 0u;
        while (ei < e_cnt) {
            uint32_t fidx = raw_entries[ei].feature_idx;
            uint32_t e_start = ei;
            while (ei < e_cnt && raw_entries[ei].feature_idx == fidx) {
                ei++;
            }
            while (mi < m_cnt && raw_miss[mi].feature_idx < fidx) {
                mi++;
            }
            uint32_t m_start = mi;
            while (mi < m_cnt && raw_miss[mi].feature_idx == fidx) {
                mi++;
            }
            out_slices[si].feature_idx = fidx;
            out_slices[si].entry_start = e_start;
            out_slices[si].entry_count = ei - e_start;
            out_slices[si].miss_start = m_start;
            out_slices[si].miss_count = mi - m_start;
            si++;
        }

        blocks[b].num_trees = t_cnt;
        blocks[b].num_feat_slices = si;
        blocks[b].feat_slices = out_slices;
        blocks[b].entries = out_entries;
        blocks[b].miss_entries = out_miss;
        blocks[b].leaf_values = leaf_vals;
        blocks[b].tree_classes = tree_cls;
    }

    m->qs_blocks = blocks;
    m->num_qs_blocks = nblocks;
    return 0;
}

int gbdt_model_load(gbdt_model_t *out, const char *model_path, gbdt_library_t library)
{
    if (out == NULL || model_path == NULL) {
        return -1;
    }
    (void)memset(out, 0, sizeof(*out));
    out->library = library;
    out->use_f32_cmp = (library == GBDT_LIB_XGBOOST);
    /* Full XGBoost JSON & LightGBM text file parsers wire into gbdt_compile_trees() on P2-0. */
    return -1;
}
