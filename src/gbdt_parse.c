#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gbdt.h"
#include "alloc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ========================================================================= */
/* Part 1: BlockWise QuickScorer Compiler                                    */
/* ========================================================================= */

typedef struct qs_raw_entry {
    uint32_t feature_idx;
    uint32_t mask;
    double threshold;
    uint8_t local_tree;
    uint8_t pad[7];
} qs_raw_entry_t;

typedef struct qs_raw_miss {
    uint32_t feature_idx;
    uint32_t mask;
    uint8_t local_tree;
    uint8_t pad[7];
} qs_raw_miss_t;

static inline uint64_t parse_fnv1a(const char *data, size_t len)
{
    return gbdt_hash_str(data, len);
}

static uint32_t next_pow2_u32(uint32_t v)
{
    uint32_t p = 8u;
    while (p < v && p < (1u << 28u)) {
        p <<= 1u;
    }
    return p;
}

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

static uint32_t qs_range_clear_mask(uint32_t lo, uint32_t count)
{
    if (count == 0u) {
        return UINT32_MAX;
    }
    if (count >= 32u) {
        return 0u;
    }
    uint32_t bits = ((UINT32_C(1) << count) - UINT32_C(1)) << lo;
    return ~bits;
}

static int emit_qs_tree(const gbdt_tree_t *tree,
                        uint8_t local_tree,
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
    uint32_t sp = 1u;
    uint32_t next_leaf = 0u;

    stk_node[0] = 0u;
    stk_state[0] = 0u;
    stk_left_lo[0] = 0u;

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
            uint32_t mask = qs_range_clear_mask(left_lo, left_cnt);

            if (*entry_pos >= entry_cap) {
                return -1;
            }
            entries_out[*entry_pos].feature_idx = nd->feature_idx;
            entries_out[*entry_pos].mask = mask;
            entries_out[*entry_pos].threshold = use_f32_cmp ? (double)(float)nd->threshold : nd->threshold;
            entries_out[*entry_pos].local_tree = local_tree;
            (void)memset(entries_out[*entry_pos].pad, 0, sizeof(entries_out[*entry_pos].pad));
            (*entry_pos)++;

            bool miss_goes_right = false;
            if (use_f32_cmp || nd->missing_type == (uint8_t)GBDT_MISS_NAN) {
                miss_goes_right = ((nd->flags & GBDT_NODE_DEFAULT_LEFT) == 0u);
            } else if (nd->missing_type == (uint8_t)GBDT_MISS_NONE) {
                miss_goes_right = (0.0 > nd->threshold);
            }

            if (miss_goes_right) {
                if (*miss_pos >= miss_cap) {
                    return -1;
                }
                miss_out[*miss_pos].feature_idx = nd->feature_idx;
                miss_out[*miss_pos].mask = mask;
                miss_out[*miss_pos].local_tree = local_tree;
                (void)memset(miss_out[*miss_pos].pad, 0, sizeof(miss_out[*miss_pos].pad));
                (*miss_pos)++;
            }

            stk_node[top] = nd->right_child;
            stk_state[top] = 0u;
            stk_left_lo[top] = 0u;
        }
    }

    return 0;
}

static bool tree_is_xgb_8b_eligible(const gbdt_tree_t *tree, uint32_t num_features)
{
    if (tree == NULL || tree->nodes == NULL || tree->num_nodes == 0u ||
        tree->num_nodes > 65535u || num_features > 16383u) {
        return false;
    }
    for (uint32_t i = 0u; i < tree->num_nodes; i++) {
        const gbdt_node_t *nd = &tree->nodes[i];
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            if ((double)(float)nd->threshold != nd->threshold) {
                return false;
            }
        } else {
            if ((nd->flags & GBDT_NODE_CAT) != 0u || nd->feature_idx > 16383u) {
                return false;
            }
            if (nd->left_child == 0u || nd->left_child >= tree->num_nodes ||
                nd->right_child == 0u || nd->right_child >= tree->num_nodes) {
                return false;
            }
        }
    }
    return true;
}

static int compile_bfs_xgb_tree(const gbdt_tree_t *src, gbdt_xgb_tree_t *dst)
{
    uint32_t n = src->num_nodes;
    gbdt_xgb_node_t *out = (gbdt_xgb_node_t *)alloc_aligned((size_t)n * sizeof(gbdt_xgb_node_t), 64u);
    uint32_t *bfs_q = (uint32_t *)alloc_aligned((size_t)n * sizeof(uint32_t), 64u);
    uint8_t *depths = (uint8_t *)alloc_aligned((size_t)n, 64u);
    uint16_t *old_to_new = (uint16_t *)alloc_aligned((size_t)n * sizeof(uint16_t), 64u);
    if (out == NULL || bfs_q == NULL || depths == NULL || old_to_new == NULL) {
        return -1;
    }
    for (uint32_t i = 0u; i < n; i++) {
        old_to_new[i] = 0u;
    }

    uint32_t qh = 0u;
    uint32_t qt = 0u;
    bfs_q[qt] = 0u;
    depths[qt] = 0u;
    old_to_new[0] = 0u;
    qt++;
    uint8_t max_d = 0u;

    while (qh < qt) {
        uint32_t u = bfs_q[qh];
        uint8_t d = depths[qh];
        qh++;
        if (d > max_d) {
            max_d = d;
        }
        const gbdt_node_t *nd = &src->nodes[u];
        if ((nd->flags & GBDT_NODE_LEAF) == 0u) {
            if (qt + 2u > n) {
                return -1;
            }
            uint8_t nd_d = (d < 255u) ? (uint8_t)(d + 1u) : 255u;
            old_to_new[nd->left_child] = (uint16_t)qt;
            bfs_q[qt] = nd->left_child;
            depths[qt] = nd_d;
            qt++;
            old_to_new[nd->right_child] = (uint16_t)qt;
            bfs_q[qt] = nd->right_child;
            depths[qt] = nd_d;
            qt++;
        }
    }

    for (uint32_t new_i = 0u; new_i < qt; new_i++) {
        const gbdt_node_t *nd = &src->nodes[bfs_q[new_i]];
        out[new_i].threshold = (float)nd->threshold;
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            /* Self-looping branchless leaf: left_child = self, is_internal = 0. */
            out[new_i].left_child = (uint16_t)new_i;
            out[new_i].feat_flags = 0u;
        } else {
            out[new_i].left_child = old_to_new[nd->left_child];
            uint16_t ff = (uint16_t)(nd->feature_idx & 0x3FFFu) | (uint16_t)0x8000u;
            if ((nd->flags & GBDT_NODE_DEFAULT_LEFT) != 0u) {
                ff |= (uint16_t)0x4000u;
            }
            out[new_i].feat_flags = ff;
        }
    }

    dst->nodes = out;
    dst->num_nodes = qt;
    dst->class_idx = src->class_idx;
    dst->max_depth = max_d;
    dst->pad[0] = 0u;
    dst->pad[1] = 0u;
    dst->pad[2] = 0u;
    return 0;
}

static int cmp_xgb_tree_depth(const void *a, const void *b)
{
    const gbdt_xgb_tree_t *ta = (const gbdt_xgb_tree_t *)a;
    const gbdt_xgb_tree_t *tb = (const gbdt_xgb_tree_t *)b;
    if (ta->max_depth < tb->max_depth) { return -1; }
    if (ta->max_depth > tb->max_depth) { return 1; }
    return 0;
}

static int cmp_num_tree_depth(const void *a, const void *b)
{
    const gbdt_num_tree_t *ta = (const gbdt_num_tree_t *)a;
    const gbdt_num_tree_t *tb = (const gbdt_num_tree_t *)b;
    if (ta->max_depth < tb->max_depth) { return -1; }
    if (ta->max_depth > tb->max_depth) { return 1; }
    return 0;
}

static int cmp_fb_tree_depth(const void *a, const void *b)
{
    const gbdt_tree_t *ta = (const gbdt_tree_t *)a;
    const gbdt_tree_t *tb = (const gbdt_tree_t *)b;
    if (ta->max_depth < tb->max_depth) { return -1; }
    if (ta->max_depth > tb->max_depth) { return 1; }
    return 0;
}

static int compile_bfs_fallback_tree(const gbdt_tree_t *src, gbdt_tree_t *dst)
{
    uint32_t n = src->num_nodes;
    if (n == 0u || src->nodes == NULL) {
        *dst = *src;
        dst->max_depth = 0u;
        return 0;
    }
    gbdt_node_t *out = (gbdt_node_t *)alloc_aligned((size_t)n * sizeof(gbdt_node_t), 64u);
    uint32_t *bfs_q = (uint32_t *)alloc_aligned((size_t)n * sizeof(uint32_t), 64u);
    uint8_t *depths = (uint8_t *)alloc_aligned((size_t)n, 64u);
    uint32_t *old_to_new = (uint32_t *)alloc_aligned((size_t)n * sizeof(uint32_t), 64u);
    if (out == NULL || bfs_q == NULL || depths == NULL || old_to_new == NULL) {
        return -1;
    }
    (void)memset(old_to_new, 0, (size_t)n * sizeof(uint32_t));

    uint32_t qh = 0u;
    uint32_t qt = 0u;
    bfs_q[qt] = 0u;
    depths[qt] = 0u;
    old_to_new[0] = 0u;
    qt++;
    uint8_t max_d = 0u;

    while (qh < qt) {
        uint32_t u = bfs_q[qh];
        uint8_t d = depths[qh];
        qh++;
        if (d > max_d) {
            max_d = d;
        }
        const gbdt_node_t *nd = &src->nodes[u];
        if ((nd->flags & GBDT_NODE_LEAF) == 0u) {
            if (qt + 2u > n || nd->left_child >= n || nd->right_child >= n) {
                /* Fallback to original layout if non-tree DAG/weird indices. */
                *dst = *src;
                dst->max_depth = 255u;
                return 0;
            }
            uint8_t nd_d = (d < 255u) ? (uint8_t)(d + 1u) : 255u;
            old_to_new[nd->left_child] = qt;
            bfs_q[qt] = nd->left_child;
            depths[qt] = nd_d;
            qt++;
            old_to_new[nd->right_child] = qt;
            bfs_q[qt] = nd->right_child;
            depths[qt] = nd_d;
            qt++;
        }
    }

    for (uint32_t new_i = 0u; new_i < qt; new_i++) {
        out[new_i] = src->nodes[bfs_q[new_i]];
        if ((out[new_i].flags & GBDT_NODE_LEAF) != 0u) {
            out[new_i].left_child = new_i;
            out[new_i].right_child = new_i;
        } else {
            out[new_i].left_child = old_to_new[out[new_i].left_child];
            out[new_i].right_child = old_to_new[out[new_i].right_child];
        }
    }

    dst->nodes = out;
    dst->num_nodes = qt;
    dst->class_idx = src->class_idx;
    dst->max_depth = max_d;
    dst->pad[0] = 0u;
    dst->pad[1] = 0u;
    dst->pad[2] = 0u;
    return 0;
}

static bool tree_is_num_eligible(const gbdt_tree_t *tree, uint32_t num_features)
{
    if (tree == NULL || tree->nodes == NULL || tree->num_nodes == 0u ||
        tree->num_nodes > 65535u || num_features > 65535u) {
        return false;
    }
    for (uint32_t i = 0u; i < tree->num_nodes; i++) {
        const gbdt_node_t *nd = &tree->nodes[i];
        if ((nd->flags & GBDT_NODE_LEAF) == 0u) {
            if ((nd->flags & GBDT_NODE_CAT) != 0u) {
                return false;
            }
            if (nd->left_child == 0u || nd->left_child >= tree->num_nodes ||
                nd->right_child == 0u || nd->right_child >= tree->num_nodes) {
                return false;
            }
        }
    }
    return true;
}

static int compile_bfs_num_tree(const gbdt_tree_t *src, gbdt_num_tree_t *dst, uint8_t *miss_mask_out)
{
    uint32_t n = src->num_nodes;
    gbdt_num_node_t *out = (gbdt_num_node_t *)alloc_aligned((size_t)n * sizeof(gbdt_num_node_t), 64u);
    uint32_t *bfs_q = (uint32_t *)alloc_aligned((size_t)n * sizeof(uint32_t), 64u);
    uint8_t *depths = (uint8_t *)alloc_aligned((size_t)n, 64u);
    uint16_t *old_to_new = (uint16_t *)alloc_aligned((size_t)n * sizeof(uint16_t), 64u);
    if (out == NULL || bfs_q == NULL || depths == NULL || old_to_new == NULL) {
        return -1;
    }
    for (uint32_t i = 0u; i < n; i++) {
        old_to_new[i] = 0u;
    }

    uint32_t qh = 0u;
    uint32_t qt = 0u;
    bfs_q[qt] = 0u;
    depths[qt] = 0u;
    old_to_new[0] = 0u;
    qt++;
    uint8_t max_d = 0u;

    while (qh < qt) {
        uint32_t u = bfs_q[qh];
        uint8_t d = depths[qh];
        qh++;
        if (d > max_d) {
            max_d = d;
        }
        const gbdt_node_t *nd = &src->nodes[u];
        if ((nd->flags & GBDT_NODE_LEAF) == 0u) {
            if (qt + 2u > n) {
                return -1;
            }
            uint8_t nd_d = (d < 255u) ? (uint8_t)(d + 1u) : 255u;
            old_to_new[nd->left_child] = (uint16_t)qt;
            bfs_q[qt] = nd->left_child;
            depths[qt] = nd_d;
            qt++;
            old_to_new[nd->right_child] = (uint16_t)qt;
            bfs_q[qt] = nd->right_child;
            depths[qt] = nd_d;
            qt++;
        }
    }

    for (uint32_t new_i = 0u; new_i < qt; new_i++) {
        const gbdt_node_t *nd = &src->nodes[bfs_q[new_i]];
        out[new_i].threshold = nd->threshold;
        if ((nd->flags & GBDT_NODE_LEAF) != 0u) {
            /* Self-looping branchless leaf: left_child = right_child = self. */
            out[new_i].left_child = (uint16_t)new_i;
            out[new_i].right_child = (uint16_t)new_i;
            out[new_i].feature_idx = 0u;
            out[new_i].flags = 0u;
            out[new_i].missing_type = 0u;
        } else {
            out[new_i].left_child = old_to_new[nd->left_child];
            out[new_i].right_child = old_to_new[nd->right_child];
            out[new_i].feature_idx = (uint16_t)nd->feature_idx;
            out[new_i].flags = nd->flags | GBDT_NUM_INTERNAL;
            out[new_i].missing_type = nd->missing_type;
            if (nd->missing_type <= 2u) {
                *miss_mask_out |= (uint8_t)(1u << nd->missing_type);
            }
        }
    }

    dst->nodes = out;
    dst->num_nodes = qt;
    dst->class_idx = src->class_idx;
    dst->max_depth = max_d;
    dst->pad[0] = 0u;
    dst->pad[1] = 0u;
    dst->pad[2] = 0u;
    return 0;
}

int gbdt_compile_trees(gbdt_model_t *m, const gbdt_tree_t *trees, uint32_t num_trees)
{
    if (m == NULL || (num_trees > 0u && trees == NULL)) {
        return -1;
    }

    m->qs_blocks = NULL;
    m->num_qs_blocks = 0u;
    m->xgb_trees = NULL;
    m->num_xgb_trees = 0u;
    m->num_trees = NULL;
    m->num_num_trees = 0u;
    m->fallback_trees = NULL;
    m->num_fallback_trees = 0u;
    m->uniform_missing_type = 3u;
    m->total_trees = num_trees;

    if (num_trees == 0u) {
        return 0;
    }

    uint32_t *qs_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    uint32_t *xgb_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    uint32_t *num_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    uint32_t *fb_indices = (uint32_t *)alloc_aligned((size_t)num_trees * sizeof(uint32_t), 64u);
    if (qs_indices == NULL || xgb_indices == NULL || num_indices == NULL || fb_indices == NULL) {
        return -1;
    }

    uint32_t qs_cnt = 0u;
    uint32_t xgb_cnt = 0u;
    uint32_t num_cnt = 0u;
    uint32_t fb_cnt = 0u;
    /* QuickScorer excels when the entire ensemble fits in L1/L2 (<=256 trees).
     * Larger ensembles (e.g. 3000-tree LightGBM num_leaves=31) are 2-15x faster
     * in the 8B/16B BFS 8-way interleaved + sharded backends. */
    bool allow_qs = (num_trees <= 256u);
    for (uint32_t i = 0u; i < num_trees; i++) {
        uint32_t leaves = 0u;
        if (allow_qs && tree_is_qs_eligible(&trees[i], m->use_f32_cmp, &leaves)) {
            qs_indices[qs_cnt++] = i;
        } else if (m->use_f32_cmp && tree_is_xgb_8b_eligible(&trees[i], m->num_features)) {
            xgb_indices[xgb_cnt++] = i;
        } else if (tree_is_num_eligible(&trees[i], m->num_features)) {
            num_indices[num_cnt++] = i;
        } else {
            fb_indices[fb_cnt++] = i;
        }
    }

    if (xgb_cnt > 0u) {
        gbdt_xgb_tree_t *xt = (gbdt_xgb_tree_t *)alloc_aligned((size_t)xgb_cnt * sizeof(gbdt_xgb_tree_t), 64u);
        if (xt == NULL) {
            return -1;
        }
        for (uint32_t i = 0u; i < xgb_cnt; i++) {
            if (compile_bfs_xgb_tree(&trees[xgb_indices[i]], &xt[i]) != 0) {
                return -1;
            }
        }
        if (xgb_cnt > 1u) {
            qsort(xt, (size_t)xgb_cnt, sizeof(gbdt_xgb_tree_t), cmp_xgb_tree_depth);
        }
        m->xgb_trees = xt;
        m->num_xgb_trees = xgb_cnt;
    }

    if (num_cnt > 0u) {
        gbdt_num_tree_t *nt = (gbdt_num_tree_t *)alloc_aligned((size_t)num_cnt * sizeof(gbdt_num_tree_t), 64u);
        if (nt == NULL) {
            return -1;
        }
        uint8_t miss_mask = 0u;
        for (uint32_t i = 0u; i < num_cnt; i++) {
            if (compile_bfs_num_tree(&trees[num_indices[i]], &nt[i], &miss_mask) != 0) {
                return -1;
            }
        }
        if (num_cnt > 1u) {
            qsort(nt, (size_t)num_cnt, sizeof(gbdt_num_tree_t), cmp_num_tree_depth);
        }
        if (miss_mask == 1u) {
            m->uniform_missing_type = (uint8_t)GBDT_MISS_NONE;
        } else if (miss_mask == 2u) {
            m->uniform_missing_type = (uint8_t)GBDT_MISS_ZERO;
        } else if (miss_mask == 4u) {
            m->uniform_missing_type = (uint8_t)GBDT_MISS_NAN;
        } else {
            m->uniform_missing_type = 3u;
        }
        m->num_trees = nt;
        m->num_num_trees = num_cnt;
    }

    if (fb_cnt > 0u) {
        gbdt_tree_t *fb = (gbdt_tree_t *)alloc_aligned((size_t)fb_cnt * sizeof(gbdt_tree_t), 64u);
        if (fb == NULL) {
            return -1;
        }
        for (uint32_t i = 0u; i < fb_cnt; i++) {
            if (compile_bfs_fallback_tree(&trees[fb_indices[i]], &fb[i]) != 0) {
                return -1;
            }
        }
        if (fb_cnt > 1u) {
            qsort(fb, (size_t)fb_cnt, sizeof(gbdt_tree_t), cmp_fb_tree_depth);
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
            if (emit_qs_tree(tr, (uint8_t)lt, m->use_f32_cmp,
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

        uint32_t unique_feats = 0u;
        for (uint32_t i = 0u; i < e_cnt; i++) {
            if (i == 0u || raw_entries[i].feature_idx != raw_entries[i - 1u].feature_idx) {
                unique_feats++;
            }
        }

        float *out_thr32 = NULL;
        double *out_thr64 = NULL;
        uint32_t *out_masks = NULL;
        uint8_t *out_ltrees = NULL;
        if (e_cnt > 0u) {
            if (m->use_f32_cmp) {
                out_thr32 = (float *)alloc_aligned(((size_t)e_cnt + 8u) * sizeof(float), 64u);
                if (out_thr32 == NULL) {
                    return -1;
                }
            } else {
                out_thr64 = (double *)alloc_aligned(((size_t)e_cnt + 4u) * sizeof(double), 64u);
                if (out_thr64 == NULL) {
                    return -1;
                }
            }
            out_masks = (uint32_t *)alloc_aligned((size_t)e_cnt * sizeof(uint32_t), 64u);
            out_ltrees = (uint8_t *)alloc_aligned((size_t)e_cnt * sizeof(uint8_t), 64u);
            if (out_masks == NULL || out_ltrees == NULL) {
                return -1;
            }
        }
        uint32_t *out_miss_masks = (m_cnt > 0u)
            ? (uint32_t *)alloc_aligned((size_t)m_cnt * sizeof(uint32_t), 64u)
            : NULL;
        uint8_t *out_miss_trees = (m_cnt > 0u)
            ? (uint8_t *)alloc_aligned((size_t)m_cnt * sizeof(uint8_t), 64u)
            : NULL;
        gbdt_qs_feat_slice_t *out_slices = (unique_feats > 0u)
            ? (gbdt_qs_feat_slice_t *)alloc_aligned((size_t)unique_feats * sizeof(gbdt_qs_feat_slice_t), 64u)
            : NULL;
        if ((m_cnt > 0u && (out_miss_masks == NULL || out_miss_trees == NULL)) ||
            (unique_feats > 0u && out_slices == NULL)) {
            return -1;
        }

        if (e_cnt > 0u) {
            if (m->use_f32_cmp) {
                for (uint32_t i = 0u; i < e_cnt; i++) {
                    out_thr32[i] = (float)raw_entries[i].threshold;
                    out_masks[i] = raw_entries[i].mask;
                    out_ltrees[i] = raw_entries[i].local_tree;
                }
                for (uint32_t p = 0u; p < 8u; p++) {
                    out_thr32[e_cnt + p] = INFINITY;
                }
            } else {
                for (uint32_t i = 0u; i < e_cnt; i++) {
                    out_thr64[i] = raw_entries[i].threshold;
                    out_masks[i] = raw_entries[i].mask;
                    out_ltrees[i] = raw_entries[i].local_tree;
                }
                for (uint32_t p = 0u; p < 4u; p++) {
                    out_thr64[e_cnt + p] = (double)INFINITY;
                }
            }
        }
        for (uint32_t i = 0u; i < m_cnt; i++) {
            out_miss_masks[i] = raw_miss[i].mask;
            out_miss_trees[i] = raw_miss[i].local_tree;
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
        blocks[b].thresholds_f32 = out_thr32;
        blocks[b].thresholds_f64 = out_thr64;
        blocks[b].masks = out_masks;
        blocks[b].local_trees = out_ltrees;
        blocks[b].miss_masks = out_miss_masks;
        blocks[b].miss_trees = out_miss_trees;
        blocks[b].leaf_values = leaf_vals;
        blocks[b].tree_classes = tree_cls;
    }

    m->qs_blocks = blocks;
    m->num_qs_blocks = nblocks;
    return 0;
}

/* ========================================================================= */
/* Part 2: Shared File I/O & Open-Addressed String Table Builder             */
/* ========================================================================= */

static char *read_entire_file_arena(const char *path, size_t *out_len)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        (void)close(fd);
        return NULL;
    }
    size_t fsize = (size_t)st.st_size;
    char *buf = (char *)alloc_aligned(fsize + 1u, 64u);
    if (buf == NULL) {
        (void)close(fd);
        return NULL;
    }
    size_t done = 0u;
    while (done < fsize) {
        ssize_t n = read(fd, buf + done, fsize - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        done += (size_t)n;
    }
    (void)close(fd);
    buf[done] = '\0';
    *out_len = done;
    return buf;
}

static void populate_feat_bloom(gbdt_model_t *m,
                                const char *const *keys,
                                const uint32_t *lens,
                                uint32_t count)
{
    (void)memset(m->feat_bloom, 0, sizeof(m->feat_bloom));
    m->feat_has_empty = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        if (lens[i] == 0u) {
            m->feat_has_empty = 1u;
        } else {
            uint32_t h = gbdt_feature_fp(keys[i], (size_t)lens[i]);
            uint32_t w = (h >> 26u) & 63u;
            uint64_t bmask = (UINT64_C(1) << ((h >> 20u) & 63u)) |
                             (UINT64_C(1) << ((h >> 14u) & 63u)) |
                             (UINT64_C(1) << ((h >> 8u) & 63u));
            m->feat_bloom[w] |= bmask;
        }
    }
}

static int build_str_ht(const char *const *keys,
                        const uint32_t *lens,
                        uint32_t count,
                        const gbdt_str_slot_t **out_slots,
                        uint32_t *out_mask)
{
    uint32_t cap = next_pow2_u32(count * 2u + 4u);
    gbdt_str_slot_t *slots = (gbdt_str_slot_t *)alloc_aligned(
        (size_t)cap * sizeof(gbdt_str_slot_t), 64u);
    if (slots == NULL) {
        return -1;
    }
    (void)memset(slots, 0, (size_t)cap * sizeof(gbdt_str_slot_t));
    uint32_t mask = cap - 1u;

    for (uint32_t i = 0u; i < count; i++) {
        uint64_t h = parse_fnv1a(keys[i], (size_t)lens[i]);
        uint32_t idx = (uint32_t)h & mask;
        while (slots[idx].used != 0u) {
            idx = (idx + 1u) & mask;
        }
        slots[idx].key = keys[i];
        slots[idx].hash = h;
        slots[idx].key_len = lens[i];
        slots[idx].value = i;
        slots[idx].used = 1u;
    }

    *out_slots = slots;
    *out_mask = mask;
    return 0;
}

/* ========================================================================= */
/* Part 3: LightGBM Native Text Parser (model.txt)                           */
/* ========================================================================= */

static uint32_t parse_i32_list(const char *s, int32_t *dst, uint32_t cap)
{
    uint32_t n = 0u;
    const char *p = s;
    while (*p != '\0' && n < cap) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '\r' || *p == '\n') {
            break;
        }
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p) {
            break;
        }
        dst[n++] = (int32_t)v;
        p = end;
    }
    return n;
}

static uint32_t parse_u32_list(const char *s, uint32_t *dst, uint32_t cap)
{
    uint32_t n = 0u;
    const char *p = s;
    while (*p != '\0' && n < cap) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '\r' || *p == '\n') {
            break;
        }
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p) {
            break;
        }
        dst[n++] = (uint32_t)v;
        p = end;
    }
    return n;
}

static uint32_t parse_f64_list(const char *s, double *dst, uint32_t cap)
{
    uint32_t n = 0u;
    const char *p = s;
    while (*p != '\0' && n < cap) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '\r' || *p == '\n') {
            break;
        }
        char *end = NULL;
        double v = strtod(p, &end);
        if (end == p) {
            break;
        }
        dst[n++] = v;
        p = end;
    }
    return n;
}

static int parse_lgb_pandas_categorical(const char *json_arr,
                                        gbdt_cat_map_t *cat_maps,
                                        const uint8_t *feat_is_cat,
                                        uint32_t num_features)
{
    const char *p = json_arr;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '[') {
        return 0;
    }
    p++;

    uint32_t cur_feat = 0u;
    while (*p != '\0' && *p != ']') {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        if (*p != '[') {
            break;
        }
        p++;

        /* Advance to next categorical feature index. */
        while (cur_feat < num_features && feat_is_cat[cur_feat] == 0u) {
            cur_feat++;
        }

        /* First pass: count labels in this sub-array. */
        const char *scan = p;
        uint32_t lcnt = 0u;
        while (*scan != '\0' && *scan != ']') {
            while (*scan == ' ' || *scan == '\t' || *scan == ',') {
                scan++;
            }
            if (*scan == '"') {
                scan++;
                while (*scan != '\0' && *scan != '"') {
                    if (*scan == '\\' && scan[1] != '\0') {
                        scan += 2;
                    } else {
                        scan++;
                    }
                }
                if (*scan == '"') {
                    scan++;
                }
                lcnt++;
            } else if (*scan != ']') {
                while (*scan != '\0' && *scan != ',' && *scan != ']') {
                    scan++;
                }
                lcnt++;
            }
        }

        if (lcnt > 0u && cur_feat < num_features) {
            const char **keys = (const char **)alloc_aligned((size_t)lcnt * sizeof(const char *), 64u);
            uint32_t *lens = (uint32_t *)alloc_aligned((size_t)lcnt * sizeof(uint32_t), 64u);
            if (keys == NULL || lens == NULL) {
                return -1;
            }
            uint32_t idx = 0u;
            while (*p != '\0' && *p != ']' && idx < lcnt) {
                while (*p == ' ' || *p == '\t' || *p == ',') {
                    p++;
                }
                if (*p == '"') {
                    p++;
                    const char *start = p;
                    while (*p != '\0' && *p != '"') {
                        if (*p == '\\' && p[1] != '\0') {
                            p += 2;
                        } else {
                            p++;
                        }
                    }
                    keys[idx] = start;
                    lens[idx] = (uint32_t)(p - start);
                    if (*p == '"') {
                        p++;
                    }
                    idx++;
                } else if (*p != ']') {
                    const char *start = p;
                    while (*p != '\0' && *p != ',' && *p != ']') {
                        p++;
                    }
                    keys[idx] = start;
                    lens[idx] = (uint32_t)(p - start);
                    idx++;
                }
            }
            if (build_str_ht(keys, lens, idx, &cat_maps[cur_feat].slots, &cat_maps[cur_feat].mask) != 0) {
                return -1;
            }
            cat_maps[cur_feat].num_categories = idx;
            cur_feat++;
        } else {
            p = scan;
            if (cur_feat < num_features) {
                cur_feat++;
            }
        }

        if (*p == ']') {
            p++;
        }
    }
    return 0;
}

static int load_lightgbm_txt(gbdt_model_t *m, char *buf, size_t len)
{
    /* Pass 1: count trees and total cat_threshold words, read header fields. */
    uint32_t num_trees = 0u;
    uint32_t num_classes = 1u;
    uint32_t num_features = 0u;
    uint32_t max_leaves_any = 2u;
    uint32_t total_cat_words = 0u;
    gbdt_objective_t obj = GBDT_OBJ_REGRESSION;
    bool avg_out = false;
    const char *feat_names_line = NULL;
    const char *feat_infos_line = NULL;
    const char *pandas_cat_line = NULL;

    char *p = buf;
    char *end = buf + len;
    while (p < end) {
        char *nl = (char *)memchr(p, '\n', (size_t)(end - p));
        size_t llen = (nl != NULL) ? (size_t)(nl - p) : (size_t)(end - p);
        if (llen > 0u && p[llen - 1u] == '\r') {
            p[llen - 1u] = '\0';
        }
        if (nl != NULL) {
            *nl = '\0';
        }

        if (strncmp(p, "Tree=", 5u) == 0) {
            num_trees++;
        } else if (strncmp(p, "num_class=", 10u) == 0) {
            unsigned long v = strtoul(p + 10, NULL, 10);
            if (v >= 1ul && v <= (unsigned long)GBDT_MAX_CLASSES) {
                num_classes = (uint32_t)v;
            }
        } else if (strncmp(p, "max_feature_idx=", 16u) == 0) {
            unsigned long v = strtoul(p + 16, NULL, 10);
            num_features = (uint32_t)(v + 1ul);
        } else if (strncmp(p, "num_leaves=", 11u) == 0) {
            unsigned long v = strtoul(p + 11, NULL, 10);
            if ((uint32_t)v > max_leaves_any) {
                max_leaves_any = (uint32_t)v;
            }
        } else if (strncmp(p, "objective=", 10u) == 0) {
            const char *ov = p + 10;
            if (strncmp(ov, "binary", 6u) == 0) {
                obj = GBDT_OBJ_BINARY;
            } else if (strncmp(ov, "multiclass", 10u) == 0) {
                obj = GBDT_OBJ_MULTICLASS;
            } else if (strncmp(ov, "poisson", 7u) == 0) {
                obj = GBDT_OBJ_POISSON;
            } else {
                obj = GBDT_OBJ_REGRESSION;
            }
        } else if (strcmp(p, "average_output") == 0 || strncmp(p, "average_output=1", 16u) == 0) {
            avg_out = true;
        } else if (strncmp(p, "feature_names=", 14u) == 0) {
            feat_names_line = p + 14;
        } else if (strncmp(p, "feature_infos=", 14u) == 0) {
            feat_infos_line = p + 14;
        } else if (strncmp(p, "pandas_categorical:", 19u) == 0) {
            pandas_cat_line = p + 19;
        } else if (strncmp(p, "cat_threshold=", 14u) == 0) {
            const char *q = p + 14;
            while (*q != '\0') {
                while (*q == ' ' || *q == '\t') {
                    q++;
                }
                if (*q == '\0') {
                    break;
                }
                total_cat_words++;
                while (*q != '\0' && *q != ' ' && *q != '\t') {
                    q++;
                }
            }
        }

        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }

    if (num_trees == 0u || num_features == 0u) {
        return -1;
    }

    m->library = GBDT_LIB_LIGHTGBM;
    m->objective = obj;
    m->num_classes = num_classes;
    m->num_features = num_features;
    m->average_output = avg_out;
    m->use_f32_cmp = false;

    double *base_margins = (double *)alloc_aligned((size_t)num_classes * sizeof(double), 64u);
    uint8_t *feat_is_cat = (uint8_t *)alloc_aligned((size_t)num_features, 64u);
    gbdt_cat_map_t *cat_maps = (gbdt_cat_map_t *)alloc_aligned(
        (size_t)num_features * sizeof(gbdt_cat_map_t), 64u);
    gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)num_trees * sizeof(gbdt_tree_t), 64u);
    uint32_t *cat_bitsets = (total_cat_words > 0u)
        ? (uint32_t *)alloc_aligned((size_t)total_cat_words * sizeof(uint32_t), 64u)
        : NULL;
    if (base_margins == NULL || feat_is_cat == NULL || cat_maps == NULL || trees == NULL ||
        (total_cat_words > 0u && cat_bitsets == NULL)) {
        return -1;
    }
    (void)memset(base_margins, 0, (size_t)num_classes * sizeof(double));
    (void)memset(feat_is_cat, 0, (size_t)num_features);
    (void)memset(cat_maps, 0, (size_t)num_features * sizeof(gbdt_cat_map_t));

    if (feat_names_line != NULL) {
        const char **fkeys = (const char **)alloc_aligned((size_t)num_features * sizeof(const char *), 64u);
        uint32_t *flens = (uint32_t *)alloc_aligned((size_t)num_features * sizeof(uint32_t), 64u);
        if (fkeys == NULL || flens == NULL) {
            return -1;
        }
        const char *q = feat_names_line;
        uint32_t fi = 0u;
        while (*q != '\0' && fi < num_features) {
            while (*q == ' ' || *q == '\t') {
                q++;
            }
            if (*q == '\0') {
                break;
            }
            const char *s = q;
            while (*q != '\0' && *q != ' ' && *q != '\t') {
                q++;
            }
            fkeys[fi] = s;
            flens[fi] = (uint32_t)(q - s);
            fi++;
        }
        if (build_str_ht(fkeys, flens, fi, &m->feat_ht, &m->feat_ht_mask) != 0) {
            return -1;
        }
        populate_feat_bloom(m, fkeys, flens, fi);
    }

    if (feat_infos_line != NULL) {
        const char *q = feat_infos_line;
        uint32_t fi = 0u;
        while (*q != '\0' && fi < num_features) {
            while (*q == ' ' || *q == '\t') {
                q++;
            }
            if (*q == '\0') {
                break;
            }
            const char *s = q;
            while (*q != '\0' && *q != ' ' && *q != '\t') {
                q++;
            }
            size_t tlen = (size_t)(q - s);
            if (tlen > 0u && s[0] != '[' && !(tlen == 4u && memcmp(s, "none", 4u) == 0)) {
                feat_is_cat[fi] = 1u;
            }
            fi++;
        }
    }

    /* Scratch arrays for one tree's lines. */
    uint32_t max_splits = (max_leaves_any > 1u) ? (max_leaves_any - 1u) : 1u;
    int32_t *s_feat = (int32_t *)alloc_aligned((size_t)max_splits * sizeof(int32_t), 64u);
    double *s_thr = (double *)alloc_aligned((size_t)max_splits * sizeof(double), 64u);
    uint32_t *s_dt = (uint32_t *)alloc_aligned((size_t)max_splits * sizeof(uint32_t), 64u);
    int32_t *s_left = (int32_t *)alloc_aligned((size_t)max_splits * sizeof(int32_t), 64u);
    int32_t *s_right = (int32_t *)alloc_aligned((size_t)max_splits * sizeof(int32_t), 64u);
    double *s_leaf = (double *)alloc_aligned((size_t)max_leaves_any * sizeof(double), 64u);
    uint32_t *s_cbound = (uint32_t *)alloc_aligned(((size_t)max_splits + 2u) * sizeof(uint32_t), 64u);
    if (s_feat == NULL || s_thr == NULL || s_dt == NULL || s_left == NULL ||
        s_right == NULL || s_leaf == NULL || s_cbound == NULL) {
        return -1;
    }

    /* Pass 2: parse each Tree=... block. */
    uint32_t cur_tree = UINT32_MAX;
    uint32_t cur_leaves = 0u;
    uint32_t cur_cbound_cnt = 0u;
    uint32_t cur_cat_base = 0u;
    uint32_t cat_cursor = 0u;
    bool in_tree = false;

    p = buf;
    while (p <= end) {
        bool at_end = (p >= end);
        bool is_new_tree = (!at_end && strncmp(p, "Tree=", 5u) == 0);
        bool is_section_end = (at_end || is_new_tree || strncmp(p, "end of trees", 12u) == 0);

        if (in_tree && is_section_end && cur_tree < num_trees) {
            uint32_t nsplits = (cur_leaves > 1u) ? (cur_leaves - 1u) : 0u;
            uint32_t nnodes = nsplits + cur_leaves;
            gbdt_node_t *nodes = (gbdt_node_t *)alloc_aligned(
                (size_t)nnodes * sizeof(gbdt_node_t), 64u);
            if (nodes == NULL) {
                return -1;
            }
            (void)memset(nodes, 0, (size_t)nnodes * sizeof(gbdt_node_t));

            for (uint32_t i = 0u; i < nsplits; i++) {
                uint32_t dt = s_dt[i];
                uint32_t fidx = (s_feat[i] >= 0 && (uint32_t)s_feat[i] < num_features)
                                    ? (uint32_t)s_feat[i]
                                    : 0u;
                nodes[i].feature_idx = fidx;
                nodes[i].left_child = (s_left[i] >= 0)
                                          ? (uint32_t)s_left[i]
                                          : (nsplits + (uint32_t)(~s_left[i]));
                nodes[i].right_child = (s_right[i] >= 0)
                                           ? (uint32_t)s_right[i]
                                           : (nsplits + (uint32_t)(~s_right[i]));
                uint8_t flags = ((dt & 2u) != 0u) ? GBDT_NODE_DEFAULT_LEFT : 0u;
                nodes[i].missing_type = (uint8_t)((dt >> 2u) & 3u);

                if ((dt & 1u) != 0u) {
                    flags |= GBDT_NODE_CAT;
                    feat_is_cat[fidx] = 1u;
                    uint32_t cidx = (uint32_t)s_thr[i];
                    if (cidx + 1u < cur_cbound_cnt) {
                        uint32_t b0 = s_cbound[cidx];
                        uint32_t b1 = s_cbound[cidx + 1u];
                        nodes[i].cat_offset = cur_cat_base + b0;
                        nodes[i].cat_words = (uint16_t)(b1 - b0);
                    }
                } else {
                    nodes[i].threshold = s_thr[i];
                }
                nodes[i].flags = flags;
            }
            for (uint32_t l = 0u; l < cur_leaves; l++) {
                nodes[nsplits + l].flags = GBDT_NODE_LEAF;
                nodes[nsplits + l].threshold = s_leaf[l];
            }
            trees[cur_tree].nodes = nodes;
            trees[cur_tree].num_nodes = nnodes;
            trees[cur_tree].class_idx = cur_tree % num_classes;
            in_tree = false;
        }

        if (at_end) {
            break;
        }

        if (is_new_tree) {
            cur_tree = (uint32_t)strtoul(p + 5, NULL, 10);
            cur_leaves = 0u;
            cur_cbound_cnt = 0u;
            cur_cat_base = cat_cursor;
            in_tree = true;
        } else if (in_tree) {
            if (strncmp(p, "num_leaves=", 11u) == 0) {
                cur_leaves = (uint32_t)strtoul(p + 11, NULL, 10);
            } else if (strncmp(p, "split_feature=", 14u) == 0) {
                (void)parse_i32_list(p + 14, s_feat, max_splits);
            } else if (strncmp(p, "threshold=", 10u) == 0) {
                (void)parse_f64_list(p + 10, s_thr, max_splits);
            } else if (strncmp(p, "decision_type=", 14u) == 0) {
                (void)parse_u32_list(p + 14, s_dt, max_splits);
            } else if (strncmp(p, "left_child=", 11u) == 0) {
                (void)parse_i32_list(p + 11, s_left, max_splits);
            } else if (strncmp(p, "right_child=", 12u) == 0) {
                (void)parse_i32_list(p + 12, s_right, max_splits);
            } else if (strncmp(p, "leaf_value=", 11u) == 0) {
                (void)parse_f64_list(p + 11, s_leaf, max_leaves_any);
            } else if (strncmp(p, "cat_boundaries=", 15u) == 0) {
                cur_cbound_cnt = parse_u32_list(p + 15, s_cbound, max_splits + 2u);
            } else if (strncmp(p, "cat_threshold=", 14u) == 0 && cat_bitsets != NULL) {
                uint32_t rem = (total_cat_words > cat_cursor) ? (total_cat_words - cat_cursor) : 0u;
                cur_cat_base = cat_cursor;
                cat_cursor += parse_u32_list(p + 14, cat_bitsets + cat_cursor, rem);
            }
        }

        p += strlen(p) + 1u;
    }

    if (pandas_cat_line != NULL) {
        if (parse_lgb_pandas_categorical(pandas_cat_line, cat_maps, feat_is_cat, num_features) != 0) {
            return -1;
        }
    }

    m->base_margins = base_margins;
    m->feat_is_cat = feat_is_cat;
    m->feat_cat_maps = cat_maps;
    m->cat_bitsets = cat_bitsets;
    m->cat_bitsets_len = cat_cursor;

    return gbdt_compile_trees(m, trees, num_trees);
}

/* ========================================================================= */
/* Part 4: XGBoost JSON Parser (XGBoost >= 2.0 schema)                       */
/* ========================================================================= */

typedef struct jcursor {
    const char *p;
    const char *end;
} jcursor_t;

static void j_ws(jcursor_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static bool j_read_str(jcursor_t *c, const char **out_s, uint32_t *out_len)
{
    j_ws(c);
    if (c->p >= c->end || *c->p != '"') {
        return false;
    }
    c->p++;
    const char *s = c->p;
    while (c->p < c->end && *c->p != '"') {
        if (*c->p == '\\' && c->p + 1 < c->end) {
            c->p += 2;
        } else {
            c->p++;
        }
    }
    if (c->p >= c->end) {
        return false;
    }
    *out_s = s;
    *out_len = (uint32_t)(c->p - s);
    c->p++;
    return true;
}

static bool j_skip_val(jcursor_t *c)
{
    j_ws(c);
    if (c->p >= c->end) {
        return false;
    }
    char ch = *c->p;
    if (ch == '"') {
        const char *s = NULL;
        uint32_t l = 0u;
        return j_read_str(c, &s, &l);
    }
    if (ch == '{' || ch == '[') {
        int depth = 0;
        while (c->p < c->end) {
            char cur = *c->p++;
            if (cur == '"') {
                while (c->p < c->end && *c->p != '"') {
                    if (*c->p == '\\' && c->p + 1 < c->end) {
                        c->p += 2;
                    } else {
                        c->p++;
                    }
                }
                if (c->p < c->end) {
                    c->p++;
                }
            } else if (cur == '{' || cur == '[') {
                depth++;
            } else if (cur == '}' || cur == ']') {
                depth--;
                if (depth == 0) {
                    return true;
                }
            }
        }
        return false;
    }
    while (c->p < c->end && *c->p != ',' && *c->p != '}' && *c->p != ']' &&
           *c->p != ' ' && *c->p != '\t' && *c->p != '\r' && *c->p != '\n') {
        c->p++;
    }
    return true;
}

static uint32_t j_count_array(jcursor_t c)
{
    j_ws(&c);
    if (c.p >= c.end || *c.p != '[') {
        return 0u;
    }
    c.p++;
    j_ws(&c);
    if (c.p < c.end && *c.p == ']') {
        return 0u;
    }
    uint32_t cnt = 0u;
    while (c.p < c.end) {
        if (!j_skip_val(&c)) {
            break;
        }
        cnt++;
        j_ws(&c);
        if (c.p < c.end && *c.p == ',') {
            c.p++;
        } else {
            break;
        }
    }
    return cnt;
}

static bool j_read_i32_array(jcursor_t *c, int32_t **out_arr, uint32_t *out_cnt)
{
    uint32_t n = j_count_array(*c);
    j_ws(c);
    if (c->p >= c->end || *c->p != '[') {
        return false;
    }
    c->p++;
    int32_t *arr = (n > 0u) ? (int32_t *)alloc_aligned((size_t)n * sizeof(int32_t), 64u) : NULL;
    if (n > 0u && arr == NULL) {
        return false;
    }
    uint32_t i = 0u;
    j_ws(c);
    while (c->p < c->end && *c->p != ']' && i < n) {
        j_ws(c);
        char *ep = NULL;
        long v = strtol(c->p, &ep, 10);
        if (ep == c->p) {
            return false;
        }
        arr[i++] = (int32_t)v;
        c->p = ep;
        j_ws(c);
        if (c->p < c->end && *c->p == ',') {
            c->p++;
        }
    }
    j_ws(c);
    if (c->p < c->end && *c->p == ']') {
        c->p++;
    }
    *out_arr = arr;
    *out_cnt = i;
    return true;
}

static bool j_read_f64_array(jcursor_t *c, double **out_arr, uint32_t *out_cnt)
{
    uint32_t n = j_count_array(*c);
    j_ws(c);
    if (c->p >= c->end || *c->p != '[') {
        return false;
    }
    c->p++;
    double *arr = (n > 0u) ? (double *)alloc_aligned((size_t)n * sizeof(double), 64u) : NULL;
    if (n > 0u && arr == NULL) {
        return false;
    }
    uint32_t i = 0u;
    j_ws(c);
    while (c->p < c->end && *c->p != ']' && i < n) {
        j_ws(c);
        char *ep = NULL;
        double v = strtod(c->p, &ep);
        if (ep == c->p) {
            return false;
        }
        arr[i++] = v;
        c->p = ep;
        j_ws(c);
        if (c->p < c->end && *c->p == ',') {
            c->p++;
        }
    }
    j_ws(c);
    if (c->p < c->end && *c->p == ']') {
        c->p++;
    }
    *out_arr = arr;
    *out_cnt = i;
    return true;
}

static bool j_key_eq(const char *k, uint32_t klen, const char *lit)
{
    size_t n = strlen(lit);
    return (size_t)klen == n && memcmp(k, lit, n) == 0;
}

static double xgb_transform_base_score(double raw, gbdt_objective_t obj)
{
    if (obj == GBDT_OBJ_BINARY) {
        if (raw > 0.0 && raw < 1.0) {
            return log(raw / (1.0 - raw));
        }
        return 0.0;
    }
    if (obj == GBDT_OBJ_POISSON) {
        return (raw > 0.0) ? log(raw) : 0.0;
    }
    return raw;
}

static int parse_xgb_tree(jcursor_t *c,
                          gbdt_tree_t *out_tree,
                          uint32_t class_idx,
                          uint32_t num_features,
                          uint32_t *cat_bitsets,
                          uint32_t *cat_cursor,
                          uint32_t cat_cap)
{
    j_ws(c);
    if (c->p >= c->end || *c->p != '{') {
        return -1;
    }
    c->p++;

    int32_t *left_ch = NULL;
    uint32_t left_cnt = 0u;
    int32_t *right_ch = NULL;
    uint32_t right_cnt = 0u;
    int32_t *split_idx = NULL;
    uint32_t split_cnt = 0u;
    double *split_cond = NULL;
    uint32_t cond_cnt = 0u;
    int32_t *def_left = NULL;
    uint32_t def_cnt = 0u;
    int32_t *split_type = NULL;
    uint32_t stype_cnt = 0u;
    int32_t *cat_nodes = NULL;
    uint32_t cnodes_cnt = 0u;
    int32_t *cat_segs = NULL;
    uint32_t csegs_cnt = 0u;
    int32_t *cat_sizes = NULL;
    uint32_t csizes_cnt = 0u;
    int32_t *cats = NULL;
    uint32_t cats_cnt = 0u;

    while (c->p < c->end) {
        j_ws(c);
        if (c->p < c->end && *c->p == '}') {
            c->p++;
            break;
        }
        const char *k = NULL;
        uint32_t klen = 0u;
        if (!j_read_str(c, &k, &klen)) {
            return -1;
        }
        j_ws(c);
        if (c->p >= c->end || *c->p != ':') {
            return -1;
        }
        c->p++;

        bool ok = true;
        if (j_key_eq(k, klen, "left_children")) {
            ok = j_read_i32_array(c, &left_ch, &left_cnt);
        } else if (j_key_eq(k, klen, "right_children")) {
            ok = j_read_i32_array(c, &right_ch, &right_cnt);
        } else if (j_key_eq(k, klen, "split_indices")) {
            ok = j_read_i32_array(c, &split_idx, &split_cnt);
        } else if (j_key_eq(k, klen, "split_conditions")) {
            ok = j_read_f64_array(c, &split_cond, &cond_cnt);
        } else if (j_key_eq(k, klen, "default_left")) {
            ok = j_read_i32_array(c, &def_left, &def_cnt);
        } else if (j_key_eq(k, klen, "split_type")) {
            ok = j_read_i32_array(c, &split_type, &stype_cnt);
        } else if (j_key_eq(k, klen, "categories_nodes")) {
            ok = j_read_i32_array(c, &cat_nodes, &cnodes_cnt);
        } else if (j_key_eq(k, klen, "categories_segments")) {
            ok = j_read_i32_array(c, &cat_segs, &csegs_cnt);
        } else if (j_key_eq(k, klen, "categories_sizes")) {
            ok = j_read_i32_array(c, &cat_sizes, &csizes_cnt);
        } else if (j_key_eq(k, klen, "categories")) {
            ok = j_read_i32_array(c, &cats, &cats_cnt);
        } else {
            ok = j_skip_val(c);
        }
        if (!ok) {
            return -1;
        }
        j_ws(c);
        if (c->p < c->end && *c->p == ',') {
            c->p++;
        }
    }

    if (left_cnt == 0u || right_cnt != left_cnt || split_cnt != left_cnt || cond_cnt != left_cnt) {
        return -1;
    }

    gbdt_node_t *nodes = (gbdt_node_t *)alloc_aligned((size_t)left_cnt * sizeof(gbdt_node_t), 64u);
    if (nodes == NULL) {
        return -1;
    }
    (void)memset(nodes, 0, (size_t)left_cnt * sizeof(gbdt_node_t));

    for (uint32_t i = 0u; i < left_cnt; i++) {
        if (left_ch[i] < 0) {
            nodes[i].flags = GBDT_NODE_LEAF;
            nodes[i].threshold = split_cond[i];
        } else {
            uint32_t fidx = (split_idx[i] >= 0 && (uint32_t)split_idx[i] < num_features)
                                ? (uint32_t)split_idx[i]
                                : 0u;
            nodes[i].feature_idx = fidx;
            nodes[i].left_child = (uint32_t)left_ch[i];
            nodes[i].right_child = (uint32_t)right_ch[i];
            nodes[i].threshold = split_cond[i];
            nodes[i].missing_type = (uint8_t)GBDT_MISS_NAN;
            uint8_t flags = (i < def_cnt && def_left[i] != 0) ? GBDT_NODE_DEFAULT_LEFT : 0u;
            if (i < stype_cnt && split_type[i] == 1) {
                flags |= GBDT_NODE_CAT | GBDT_NODE_CAT_MATCH_RIGHT;
            }
            nodes[i].flags = flags;
        }
    }

    /* Populate categorical bitsets for nodes listed in categories_nodes. */
    for (uint32_t ci = 0u; ci < cnodes_cnt && ci < csegs_cnt && ci < csizes_cnt; ci++) {
        if (cat_nodes[ci] < 0 || (uint32_t)cat_nodes[ci] >= left_cnt) {
            continue;
        }
        uint32_t nid = (uint32_t)cat_nodes[ci];
        uint32_t seg = (cat_segs[ci] >= 0) ? (uint32_t)cat_segs[ci] : 0u;
        uint32_t sz = (cat_sizes[ci] >= 0) ? (uint32_t)cat_sizes[ci] : 0u;
        int32_t max_cat = -1;
        for (uint32_t k = 0u; k < sz && (seg + k) < cats_cnt; k++) {
            if (cats[seg + k] > max_cat) {
                max_cat = cats[seg + k];
            }
        }
        if (max_cat < 0) {
            continue;
        }
        uint32_t words = ((uint32_t)max_cat >> 5u) + 1u;
        if (*cat_cursor + words > cat_cap) {
            return -1;
        }
        uint32_t base = *cat_cursor;
        (void)memset(cat_bitsets + base, 0, (size_t)words * sizeof(uint32_t));
        for (uint32_t k = 0u; k < sz && (seg + k) < cats_cnt; k++) {
            int32_t cv = cats[seg + k];
            if (cv >= 0) {
                uint32_t u = (uint32_t)cv;
                cat_bitsets[base + (u >> 5u)] |= (1u << (u & 31u));
            }
        }
        nodes[nid].flags |= GBDT_NODE_CAT | GBDT_NODE_CAT_MATCH_RIGHT;
        nodes[nid].cat_offset = base;
        nodes[nid].cat_words = (uint16_t)words;
        *cat_cursor += words;
    }

    out_tree->nodes = nodes;
    out_tree->num_nodes = left_cnt;
    out_tree->class_idx = class_idx;
    return 0;
}

static int parse_xgb_attr_categories(const gbdt_model_t *m,
                                     const char *raw_escaped,
                                     uint32_t raw_len,
                                     uint8_t *feat_is_cat,
                                     gbdt_cat_map_t *cat_maps)
{
    if (raw_escaped == NULL || raw_len == 0u) {
        return 0;
    }
    char *unesc = (char *)alloc_aligned((size_t)raw_len + 1u, 64u);
    if (unesc == NULL) {
        return -1;
    }
    size_t ulen = 0u;
    for (uint32_t i = 0u; i < raw_len; i++) {
        if (raw_escaped[i] == '\\' && i + 1u < raw_len) {
            i++;
            char e = raw_escaped[i];
            switch (e) {
                case '"':  unesc[ulen++] = '"'; break;
                case '\\': unesc[ulen++] = '\\'; break;
                case '/':  unesc[ulen++] = '/'; break;
                case 'n':  unesc[ulen++] = '\n'; break;
                case 'r':  unesc[ulen++] = '\r'; break;
                case 't':  unesc[ulen++] = '\t'; break;
                default:   unesc[ulen++] = e; break;
            }
        } else {
            unesc[ulen++] = raw_escaped[i];
        }
    }
    unesc[ulen] = '\0';

    jcursor_t cur = { unesc, unesc + ulen };
    j_ws(&cur);
    if (cur.p >= cur.end || *cur.p != '{') {
        return 0;
    }
    cur.p++;

    while (cur.p < cur.end) {
        j_ws(&cur);
        if (cur.p < cur.end && *cur.p == '}') {
            break;
        }
        const char *fname = NULL;
        uint32_t flen = 0u;
        if (!j_read_str(&cur, &fname, &flen)) {
            return -1;
        }
        j_ws(&cur);
        if (cur.p >= cur.end || *cur.p != ':') {
            return -1;
        }
        cur.p++;

        uint32_t fidx = gbdt_lookup_feature(m, fname, (size_t)flen);
        uint32_t lcnt = j_count_array(cur);
        if (fidx < m->num_features && lcnt > 0u) {
            const char **keys = (const char **)alloc_aligned((size_t)lcnt * sizeof(const char *), 64u);
            uint32_t *lens = (uint32_t *)alloc_aligned((size_t)lcnt * sizeof(uint32_t), 64u);
            if (keys == NULL || lens == NULL) {
                return -1;
            }
            j_ws(&cur);
            if (cur.p < cur.end && *cur.p == '[') {
                cur.p++;
            }
            uint32_t li = 0u;
            while (cur.p < cur.end && *cur.p != ']' && li < lcnt) {
                if (!j_read_str(&cur, &keys[li], &lens[li])) {
                    break;
                }
                li++;
                j_ws(&cur);
                if (cur.p < cur.end && *cur.p == ',') {
                    cur.p++;
                }
            }
            j_ws(&cur);
            if (cur.p < cur.end && *cur.p == ']') {
                cur.p++;
            }
            if (build_str_ht(keys, lens, li, &cat_maps[fidx].slots, &cat_maps[fidx].mask) != 0) {
                return -1;
            }
            cat_maps[fidx].num_categories = li;
            feat_is_cat[fidx] = 1u;
        } else {
            if (!j_skip_val(&cur)) {
                return -1;
            }
        }

        j_ws(&cur);
        if (cur.p < cur.end && *cur.p == ',') {
            cur.p++;
        }
    }
    return 0;
}

static int load_xgboost_json(gbdt_model_t *m, const char *buf, size_t len)
{
    jcursor_t root = { buf, buf + len };
    j_ws(&root);
    if (root.p >= root.end || *root.p != '{') {
        return -1;
    }
    root.p++;

    jcursor_t learner = { NULL, NULL };
    while (root.p < root.end) {
        j_ws(&root);
        if (root.p < root.end && *root.p == '}') {
            break;
        }
        const char *k = NULL;
        uint32_t klen = 0u;
        if (!j_read_str(&root, &k, &klen)) {
            return -1;
        }
        j_ws(&root);
        if (root.p >= root.end || *root.p != ':') {
            return -1;
        }
        root.p++;
        if (j_key_eq(k, klen, "learner")) {
            learner = root;
            break;
        }
        if (!j_skip_val(&root)) {
            return -1;
        }
        j_ws(&root);
        if (root.p < root.end && *root.p == ',') {
            root.p++;
        }
    }
    if (learner.p == NULL) {
        return -1;
    }

    j_ws(&learner);
    if (learner.p >= learner.end || *learner.p != '{') {
        return -1;
    }
    learner.p++;

    uint32_t num_classes = 1u;
    uint32_t num_features = 0u;
    gbdt_objective_t obj = GBDT_OBJ_REGRESSION;
    const char *base_score_str = NULL;
    uint32_t base_score_len = 0u;
    jcursor_t fnames_cur = { NULL, NULL };
    jcursor_t ftypes_cur = { NULL, NULL };
    jcursor_t gbm_cur = { NULL, NULL };
    const char *attr_cats_raw = NULL;
    uint32_t attr_cats_len = 0u;

    while (learner.p < learner.end) {
        j_ws(&learner);
        if (learner.p < learner.end && *learner.p == '}') {
            break;
        }
        const char *k = NULL;
        uint32_t klen = 0u;
        if (!j_read_str(&learner, &k, &klen)) {
            return -1;
        }
        j_ws(&learner);
        if (learner.p >= learner.end || *learner.p != ':') {
            return -1;
        }
        learner.p++;

        if (j_key_eq(k, klen, "feature_names")) {
            fnames_cur = learner;
            if (!j_skip_val(&learner)) {
                return -1;
            }
        } else if (j_key_eq(k, klen, "feature_types")) {
            ftypes_cur = learner;
            if (!j_skip_val(&learner)) {
                return -1;
            }
        } else if (j_key_eq(k, klen, "learner_model_param")) {
            j_ws(&learner);
            if (learner.p >= learner.end || *learner.p != '{') {
                return -1;
            }
            learner.p++;
            while (learner.p < learner.end) {
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == '}') {
                    learner.p++;
                    break;
                }
                const char *pk = NULL;
                uint32_t pklen = 0u;
                if (!j_read_str(&learner, &pk, &pklen)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p >= learner.end || *learner.p != ':') {
                    return -1;
                }
                learner.p++;
                const char *pv = NULL;
                uint32_t pvlen = 0u;
                if (j_read_str(&learner, &pv, &pvlen)) {
                    if (j_key_eq(pk, pklen, "num_class")) {
                        unsigned long v = strtoul(pv, NULL, 10);
                        num_classes = (v > 1ul && v <= (unsigned long)GBDT_MAX_CLASSES) ? (uint32_t)v : 1u;
                    } else if (j_key_eq(pk, pklen, "num_feature")) {
                        num_features = (uint32_t)strtoul(pv, NULL, 10);
                    } else if (j_key_eq(pk, pklen, "base_score")) {
                        base_score_str = pv;
                        base_score_len = pvlen;
                    }
                } else if (!j_skip_val(&learner)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == ',') {
                    learner.p++;
                }
            }
        } else if (j_key_eq(k, klen, "objective")) {
            j_ws(&learner);
            if (learner.p >= learner.end || *learner.p != '{') {
                return -1;
            }
            learner.p++;
            while (learner.p < learner.end) {
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == '}') {
                    learner.p++;
                    break;
                }
                const char *ok = NULL;
                uint32_t oklen = 0u;
                if (!j_read_str(&learner, &ok, &oklen)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p >= learner.end || *learner.p != ':') {
                    return -1;
                }
                learner.p++;
                if (j_key_eq(ok, oklen, "name")) {
                    const char *ov = NULL;
                    uint32_t ovlen = 0u;
                    if (j_read_str(&learner, &ov, &ovlen)) {
                        if (j_key_eq(ov, ovlen, "binary:logistic")) {
                            obj = GBDT_OBJ_BINARY;
                        } else if (j_key_eq(ov, ovlen, "multi:softprob")) {
                            obj = GBDT_OBJ_MULTICLASS;
                        } else if (j_key_eq(ov, ovlen, "count:poisson")) {
                            obj = GBDT_OBJ_POISSON;
                        } else {
                            obj = GBDT_OBJ_REGRESSION;
                        }
                    }
                } else if (!j_skip_val(&learner)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == ',') {
                    learner.p++;
                }
            }
        } else if (j_key_eq(k, klen, "attributes")) {
            j_ws(&learner);
            if (learner.p >= learner.end || *learner.p != '{') {
                return -1;
            }
            learner.p++;
            while (learner.p < learner.end) {
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == '}') {
                    learner.p++;
                    break;
                }
                const char *ak = NULL;
                uint32_t aklen = 0u;
                if (!j_read_str(&learner, &ak, &aklen)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p >= learner.end || *learner.p != ':') {
                    return -1;
                }
                learner.p++;
                if (j_key_eq(ak, aklen, "categories")) {
                    if (!j_read_str(&learner, &attr_cats_raw, &attr_cats_len)) {
                        return -1;
                    }
                } else if (!j_skip_val(&learner)) {
                    return -1;
                }
                j_ws(&learner);
                if (learner.p < learner.end && *learner.p == ',') {
                    learner.p++;
                }
            }
        } else if (j_key_eq(k, klen, "gradient_booster")) {
            gbm_cur = learner;
            if (!j_skip_val(&learner)) {
                return -1;
            }
        } else {
            if (!j_skip_val(&learner)) {
                return -1;
            }
        }

        j_ws(&learner);
        if (learner.p < learner.end && *learner.p == ',') {
            learner.p++;
        }
    }

    if (num_features == 0u || gbm_cur.p == NULL) {
        return -1;
    }

    m->library = GBDT_LIB_XGBOOST;
    m->objective = obj;
    m->num_classes = num_classes;
    m->num_features = num_features;
    m->average_output = false;
    m->use_f32_cmp = true;

    double *base_margins = (double *)alloc_aligned((size_t)num_classes * sizeof(double), 64u);
    uint8_t *feat_is_cat = (uint8_t *)alloc_aligned((size_t)num_features, 64u);
    gbdt_cat_map_t *cat_maps = (gbdt_cat_map_t *)alloc_aligned(
        (size_t)num_features * sizeof(gbdt_cat_map_t), 64u);
    if (base_margins == NULL || feat_is_cat == NULL || cat_maps == NULL) {
        return -1;
    }
    (void)memset(feat_is_cat, 0, (size_t)num_features);
    (void)memset(cat_maps, 0, (size_t)num_features * sizeof(gbdt_cat_map_t));
    for (uint32_t c = 0u; c < num_classes; c++) {
        base_margins[c] = 0.0;
    }

    if (base_score_str != NULL && base_score_len > 0u) {
        const char *bp = base_score_str;
        const char *bend = base_score_str + base_score_len;
        if (*bp == '[') {
            bp++;
        }
        uint32_t ci = 0u;
        while (bp < bend && ci < num_classes) {
            while (bp < bend && (*bp == ' ' || *bp == ',' || *bp == '\t')) {
                bp++;
            }
            if (bp >= bend || *bp == ']') {
                break;
            }
            char *ep = NULL;
            double v = strtod(bp, &ep);
            if (ep == bp) {
                break;
            }
            base_margins[ci++] = xgb_transform_base_score(v, obj);
            bp = ep;
        }
        if (ci == 1u && num_classes > 1u) {
            for (uint32_t c = 1u; c < num_classes; c++) {
                base_margins[c] = base_margins[0];
            }
        }
    }

    if (fnames_cur.p != NULL) {
        uint32_t fn = j_count_array(fnames_cur);
        if (fn > 0u) {
            const char **fkeys = (const char **)alloc_aligned((size_t)fn * sizeof(const char *), 64u);
            uint32_t *flens = (uint32_t *)alloc_aligned((size_t)fn * sizeof(uint32_t), 64u);
            if (fkeys == NULL || flens == NULL) {
                return -1;
            }
            j_ws(&fnames_cur);
            fnames_cur.p++;
            uint32_t fi = 0u;
            while (fnames_cur.p < fnames_cur.end && *fnames_cur.p != ']' && fi < fn) {
                if (!j_read_str(&fnames_cur, &fkeys[fi], &flens[fi])) {
                    break;
                }
                fi++;
                j_ws(&fnames_cur);
                if (fnames_cur.p < fnames_cur.end && *fnames_cur.p == ',') {
                    fnames_cur.p++;
                }
            }
            if (build_str_ht(fkeys, flens, fi, &m->feat_ht, &m->feat_ht_mask) != 0) {
                return -1;
            }
            populate_feat_bloom(m, fkeys, flens, fi);
        }
    }

    if (ftypes_cur.p != NULL) {
        j_ws(&ftypes_cur);
        if (ftypes_cur.p < ftypes_cur.end && *ftypes_cur.p == '[') {
            ftypes_cur.p++;
            uint32_t fi = 0u;
            while (ftypes_cur.p < ftypes_cur.end && *ftypes_cur.p != ']' && fi < num_features) {
                const char *ts = NULL;
                uint32_t tlen = 0u;
                if (!j_read_str(&ftypes_cur, &ts, &tlen)) {
                    break;
                }
                if (tlen == 1u && ts[0] == 'c') {
                    feat_is_cat[fi] = 1u;
                }
                fi++;
                j_ws(&ftypes_cur);
                if (ftypes_cur.p < ftypes_cur.end && *ftypes_cur.p == ',') {
                    ftypes_cur.p++;
                }
            }
        }
    }

    if (attr_cats_raw != NULL && attr_cats_len > 0u) {
        if (parse_xgb_attr_categories(m, attr_cats_raw, attr_cats_len, feat_is_cat, cat_maps) != 0) {
            return -1;
        }
    }

    /* Navigate gradient_booster -> model -> {tree_info, trees}. */
    j_ws(&gbm_cur);
    if (gbm_cur.p >= gbm_cur.end || *gbm_cur.p != '{') {
        return -1;
    }
    gbm_cur.p++;
    jcursor_t model_cur = { NULL, NULL };
    while (gbm_cur.p < gbm_cur.end) {
        j_ws(&gbm_cur);
        if (gbm_cur.p < gbm_cur.end && *gbm_cur.p == '}') {
            break;
        }
        const char *k = NULL;
        uint32_t klen = 0u;
        if (!j_read_str(&gbm_cur, &k, &klen)) {
            return -1;
        }
        j_ws(&gbm_cur);
        if (gbm_cur.p >= gbm_cur.end || *gbm_cur.p != ':') {
            return -1;
        }
        gbm_cur.p++;
        if (j_key_eq(k, klen, "model")) {
            model_cur = gbm_cur;
            break;
        }
        if (!j_skip_val(&gbm_cur)) {
            return -1;
        }
        j_ws(&gbm_cur);
        if (gbm_cur.p < gbm_cur.end && *gbm_cur.p == ',') {
            gbm_cur.p++;
        }
    }
    if (model_cur.p == NULL) {
        return -1;
    }

    j_ws(&model_cur);
    if (model_cur.p >= model_cur.end || *model_cur.p != '{') {
        return -1;
    }
    model_cur.p++;

    int32_t *tree_info = NULL;
    uint32_t tree_info_cnt = 0u;
    jcursor_t trees_cur = { NULL, NULL };

    while (model_cur.p < model_cur.end) {
        j_ws(&model_cur);
        if (model_cur.p < model_cur.end && *model_cur.p == '}') {
            break;
        }
        const char *k = NULL;
        uint32_t klen = 0u;
        if (!j_read_str(&model_cur, &k, &klen)) {
            return -1;
        }
        j_ws(&model_cur);
        if (model_cur.p >= model_cur.end || *model_cur.p != ':') {
            return -1;
        }
        model_cur.p++;
        if (j_key_eq(k, klen, "tree_info")) {
            if (!j_read_i32_array(&model_cur, &tree_info, &tree_info_cnt)) {
                return -1;
            }
        } else if (j_key_eq(k, klen, "trees")) {
            trees_cur = model_cur;
            if (!j_skip_val(&model_cur)) {
                return -1;
            }
        } else {
            if (!j_skip_val(&model_cur)) {
                return -1;
            }
        }
        j_ws(&model_cur);
        if (model_cur.p < model_cur.end && *model_cur.p == ',') {
            model_cur.p++;
        }
    }

    if (trees_cur.p == NULL) {
        return -1;
    }

    uint32_t num_trees = j_count_array(trees_cur);
    if (num_trees == 0u) {
        return -1;
    }

    gbdt_tree_t *trees = (gbdt_tree_t *)alloc_aligned((size_t)num_trees * sizeof(gbdt_tree_t), 64u);
    const uint32_t cat_cap = 262144u;
    uint32_t *cat_bitsets = (uint32_t *)alloc_aligned((size_t)cat_cap * sizeof(uint32_t), 64u);
    if (trees == NULL || cat_bitsets == NULL) {
        return -1;
    }
    uint32_t cat_cursor = 0u;

    j_ws(&trees_cur);
    trees_cur.p++;
    for (uint32_t ti = 0u; ti < num_trees; ti++) {
        uint32_t cidx = (ti < tree_info_cnt && tree_info[ti] >= 0 &&
                         (uint32_t)tree_info[ti] < num_classes)
                            ? (uint32_t)tree_info[ti]
                            : (ti % num_classes);
        if (parse_xgb_tree(&trees_cur, &trees[ti], cidx, num_features,
                           cat_bitsets, &cat_cursor, cat_cap) != 0) {
            return -1;
        }
        j_ws(&trees_cur);
        if (trees_cur.p < trees_cur.end && *trees_cur.p == ',') {
            trees_cur.p++;
        }
    }

    m->base_margins = base_margins;
    m->feat_is_cat = feat_is_cat;
    m->feat_cat_maps = cat_maps;
    m->cat_bitsets = cat_bitsets;
    m->cat_bitsets_len = cat_cursor;

    return gbdt_compile_trees(m, trees, num_trees);
}

int gbdt_model_load(gbdt_model_t *out, const char *model_path, gbdt_library_t library)
{
    if (out == NULL || model_path == NULL) {
        return -1;
    }
    (void)memset(out, 0, sizeof(*out));

    size_t len = 0u;
    char *buf = read_entire_file_arena(model_path, &len);
    if (buf == NULL || len == 0u) {
        return -1;
    }

    if (library == GBDT_LIB_LIGHTGBM) {
        return load_lightgbm_txt(out, buf, len);
    }
    return load_xgboost_json(out, buf, len);
}

typedef struct gbdt_load_pool {
    const gbdt_model_spec_t *specs;
    gbdt_model_t *models;
    uint8_t *loaded;
    uint32_t count;
    uint32_t next_idx;
} gbdt_load_pool_t;

static void *gbdt_load_worker_fn(void *arg)
{
    gbdt_load_pool_t *pool = (gbdt_load_pool_t *)arg;
    for (;;) {
        uint32_t idx = __atomic_fetch_add(&pool->next_idx, 1u, __ATOMIC_RELAXED);
        if (idx >= pool->count) {
            break;
        }
        const gbdt_model_spec_t *sp = &pool->specs[idx];
        if (sp->path != NULL &&
            gbdt_model_load(&pool->models[idx], sp->path, sp->library) == 0) {
            pool->loaded[idx] = 1u;
        } else {
            pool->loaded[idx] = 0u;
        }
    }
    return NULL;
}

int gbdt_model_set_load(gbdt_model_set_t *out,
                        const gbdt_model_spec_t *specs,
                        uint32_t count,
                        uint32_t num_threads)
{
    if (out == NULL || (count > 0u && specs == NULL)) {
        return -1;
    }
    (void)memset(out, 0, sizeof(*out));
    if (count == 0u) {
        return 0;
    }

    gbdt_model_t *models = (gbdt_model_t *)alloc_aligned((size_t)count * sizeof(gbdt_model_t), 64u);
    uint8_t *loaded = (uint8_t *)alloc_aligned((size_t)count, 64u);
    if (models == NULL || loaded == NULL) {
        return -1;
    }
    (void)memset(models, 0, (size_t)count * sizeof(gbdt_model_t));
    (void)memset(loaded, 0, (size_t)count);

    gbdt_load_pool_t pool;
    pool.specs = specs;
    pool.models = models;
    pool.loaded = loaded;
    pool.count = count;
    pool.next_idx = 0u;

    uint32_t nthreads = (num_threads == 0u) ? 1u : num_threads;
    if (nthreads > count) {
        nthreads = count;
    }
    if (nthreads > 64u) {
        nthreads = 64u;
    }

    if (nthreads == 1u) {
        (void)gbdt_load_worker_fn(&pool);
    } else {
        pthread_t tids[64];
        uint32_t spawned = 0u;
        for (uint32_t i = 0u; i < nthreads; i++) {
            if (pthread_create(&tids[i], NULL, gbdt_load_worker_fn, &pool) != 0) {
                break;
            }
            spawned++;
        }
        if (spawned == 0u) {
            (void)gbdt_load_worker_fn(&pool);
        } else {
            for (uint32_t i = 0u; i < spawned; i++) {
                (void)pthread_join(tids[i], NULL);
            }
        }
    }

    uint32_t ok_cnt = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        if (loaded[i] != 0u) {
            ok_cnt++;
        }
    }

    out->models = models;
    out->loaded = loaded;
    out->count = count;
    out->loaded_count = ok_cnt;
    return 0;
}
