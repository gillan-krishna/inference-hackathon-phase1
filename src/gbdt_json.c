#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "gbdt.h"
#include "protocol.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif

static const double k_pow10_exact[23] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
    1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
    1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

static inline void skip_ws(const char **pp, const char *end)
{
    const char *p = *pp;
    if (__builtin_expect(p < end && (unsigned char)*p <= 0x20u, 0)) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
            p++;
        }
        *pp = p;
    }
}

static inline bool scan_str_fast(const char **pp,
                                 const char *end,
                                 const char **out_start,
                                 size_t *out_len,
                                 bool *out_has_esc)
{
    const char *p = *pp;
    if (__builtin_expect(p >= end || *p != '"', 0)) {
        return false;
    }
    p++;
    const char *start = p;
    bool has_esc = false;

#if defined(__AVX2__)
    const __m256i v_ctrl = _mm256_set1_epi8(0x20);
    const __m256i v_quote = _mm256_set1_epi8('"');
    const __m256i v_bs = _mm256_set1_epi8('\\');
    while ((size_t)(end - p) >= 32u) {
        __m256i chunk = _mm256_loadu_si256((const __m256i *)(const void *)p);
        __m256i bad = _mm256_or_si256(
            _mm256_cmpgt_epi8(v_ctrl, chunk),
            _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v_quote),
                            _mm256_cmpeq_epi8(chunk, v_bs)));
        unsigned int mask = (unsigned int)_mm256_movemask_epi8(bad);
        if (mask != 0u) {
            p += (size_t)(unsigned int)__builtin_ctz(mask);
            if (__builtin_expect(*p == '"', 1)) {
                *out_start = start;
                *out_len = (size_t)(p - start);
                *out_has_esc = false;
                *pp = p + 1;
                return true;
            }
            break;
        }
        p += 32;
    }
#elif defined(__SSE2__)
    const __m128i v_ctrl = _mm_set1_epi8(0x20);
    const __m128i v_quote = _mm_set1_epi8('"');
    const __m128i v_bs = _mm_set1_epi8('\\');
    while ((size_t)(end - p) >= 16u) {
        __m128i chunk;
        (void)memcpy(&chunk, p, 16u);
        __m128i bad = _mm_or_si128(
            _mm_cmplt_epi8(chunk, v_ctrl),
            _mm_or_si128(_mm_cmpeq_epi8(chunk, v_quote),
                         _mm_cmpeq_epi8(chunk, v_bs)));
        unsigned int mask = (unsigned int)_mm_movemask_epi8(bad);
        if (mask != 0u) {
            p += (size_t)(unsigned int)__builtin_ctz(mask);
            if (__builtin_expect(*p == '"', 1)) {
                *out_start = start;
                *out_len = (size_t)(p - start);
                *out_has_esc = false;
                *pp = p + 1;
                return true;
            }
            break;
        }
        p += 16;
    }
#endif

    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == (unsigned char)'"') {
            *out_start = start;
            *out_len = (size_t)(p - start);
            *out_has_esc = has_esc;
            *pp = p + 1;
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == (unsigned char)'\\') {
            has_esc = true;
            p++;
            if (p >= end) {
                return false;
            }
            unsigned char esc = (unsigned char)*p++;
            if (esc == 'u') {
                if ((size_t)(end - p) < 4u) {
                    return false;
                }
                for (size_t h = 0u; h < 4u; h++) {
                    unsigned char hc = (unsigned char)p[h];
                    bool ok = ((hc >= '0' && hc <= '9') ||
                               (hc >= 'a' && hc <= 'f') ||
                               (hc >= 'A' && hc <= 'F'));
                    if (!ok) {
                        return false;
                    }
                }
                p += 4;
            } else if (esc != '"' && esc != '\\' && esc != '/' && esc != 'b' &&
                       esc != 'f' && esc != 'n' && esc != 'r' && esc != 't') {
                return false;
            }
            continue;
        }
        p++;
    }
    return false;
}

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
static inline bool is_4_ascii_digits(uint32_t v)
{
    return (((v + 0x46464646u) | (v - 0x30303030u)) & 0x80808080u) == 0u;
}

static inline uint32_t parse_4_digits_swar(uint32_t val)
{
    val = ((val & 0x0F0F0F0Fu) * 2561u) >> 8u;
    return ((val & 0x00FF00FFu) * 6553601u) >> 16u;
}
#endif

static inline const char *skip_digits_fast(const char *p, const char *end)
{
    while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
        p++;
    }
    return p;
}

static inline bool skip_json_number_only(const char **pp, const char *end)
{
    const char *p = *pp;
    if (__builtin_expect(p >= end, 0)) {
        return false;
    }
    p += (size_t)(*p == '-');
    if (__builtin_expect(p >= end, 0)) {
        return false;
    }
    if (*p == '0') {
        p++;
        if (__builtin_expect(p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u, 0)) {
            return false;
        }
    } else if (__builtin_expect((unsigned int)((unsigned char)*p - (unsigned char)'1') <= 8u, 1)) {
        p = skip_digits_fast(p + 1, end);
    } else {
        return false;
    }
    if (p < end && *p == '.') {
        p++;
        if (__builtin_expect(p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u, 0)) {
            return false;
        }
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        if ((size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                p += 4;
                p = skip_digits_fast(p, end);
                goto check_exp;
            }
        }
#endif
        p = skip_digits_fast(p + 1, end);
    }
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
check_exp:
#endif
    if (__builtin_expect(p < end && (*p == 'e' || *p == 'E'), 0)) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) {
            p++;
        }
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
        p = skip_digits_fast(p + 1, end);
    }
    *pp = p;
    return true;
}

static inline bool parse_json_number(const char **pp, const char *end, double *out_val)
{
    const char *p = *pp;
    const char *start = p;
    if (__builtin_expect(p >= end, 0)) {
        return false;
    }
    bool neg = (*p == '-');
    p += (size_t)neg;
    if (__builtin_expect(p >= end, 0)) {
        return false;
    }

    uint64_t sig = 0u;
    size_t digits = 0u;
    if (*p == '0') {
        p++;
        if (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            return false;
        }
    } else if ((unsigned int)((unsigned char)*p - (unsigned char)'1') <= 8u) {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        if ((size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                sig = (uint64_t)parse_4_digits_swar(w4);
                digits = 4u;
                p += 4;
            }
        }
#endif
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            if (digits < 16u) {
                sig = sig * 10u + (uint64_t)(unsigned char)(*p - '0');
            }
            digits++;
            p++;
        }
    } else {
        return false;
    }

    size_t frac = 0u;
    if (p < end && *p == '.') {
        p++;
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        if (digits <= 11u && (size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                sig = sig * UINT64_C(10000) + (uint64_t)parse_4_digits_swar(w4);
                frac = 4u;
                p += 4;
            }
        }
#endif
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            if (digits + frac < 16u) {
                sig = sig * 10u + (uint64_t)(unsigned char)(*p - '0');
            }
            frac++;
            p++;
        }
    }

    int32_t exp_val = 0;
    bool exp_overflow = false;
    if (__builtin_expect(p < end && (*p == 'e' || *p == 'E'), 0)) {
        p++;
        bool exp_neg = false;
        if (p < end && (*p == '+' || *p == '-')) {
            exp_neg = (*p == '-');
            p++;
        }
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            if (exp_val < 10000) {
                exp_val = exp_val * 10 + (int32_t)(unsigned char)(*p - '0');
            } else {
                exp_overflow = true;
            }
            p++;
        }
        if (exp_neg) {
            exp_val = -exp_val;
        }
    }

    *pp = p;

    /* Clinger exact IEEE-754 fast path: sig <= 2^53 - 1 and |exp10| <= 22. */
    if (!exp_overflow && (digits + frac) <= 15u && sig <= UINT64_C(9007199254740991)) {
        int32_t exp10 = exp_val - (int32_t)frac;
        if (exp10 >= -22 && exp10 <= 22) {
            double v = (double)sig;
            if (exp10 > 0) {
                v *= k_pow10_exact[(size_t)exp10];
            } else if (exp10 < 0) {
                v /= k_pow10_exact[(size_t)(-exp10)];
            }
            *out_val = neg ? -v : v;
            return true;
        }
    }

    size_t n = (size_t)(p - start);
    if (n < 512u) {
        char tmp[512];
        (void)memcpy(tmp, start, n);
        tmp[n] = '\0';
        *out_val = strtod(tmp, NULL);
        return true;
    }
    return false;
}

/* Strict iterative RFC 8259 validator for nested objects/arrays (rejected as feature value). */
static bool skip_nested_json(const char **pp, const char *end)
{
    const char *p = *pp;
    uint8_t stk[128]; /* 0 = array, 1 = object */
    uint32_t sp = 0u;
    bool expect_val = true;

    for (;;) {
        skip_ws(&p, end);
        if (p >= end) {
            return false;
        }
        if (expect_val) {
            char c = *p;
            if (c == '{') {
                if (sp >= 128u) {
                    return false;
                }
                p++;
                skip_ws(&p, end);
                if (p < end && *p == '}') {
                    p++;
                    expect_val = false;
                } else {
                    stk[sp++] = 1u;
                    const char *ks = NULL;
                    size_t kl = 0u;
                    bool ke = false;
                    if (!scan_str_fast(&p, end, &ks, &kl, &ke)) {
                        return false;
                    }
                    skip_ws(&p, end);
                    if (p >= end || *p != ':') {
                        return false;
                    }
                    p++;
                    expect_val = true;
                    continue;
                }
            } else if (c == '[') {
                if (sp >= 128u) {
                    return false;
                }
                p++;
                skip_ws(&p, end);
                if (p < end && *p == ']') {
                    p++;
                    expect_val = false;
                } else {
                    stk[sp++] = 0u;
                    expect_val = true;
                    continue;
                }
            } else if (c == '"') {
                const char *s = NULL;
                size_t sl = 0u;
                bool he = false;
                if (!scan_str_fast(&p, end, &s, &sl, &he)) {
                    return false;
                }
                expect_val = false;
            } else if (c == '-' || (c >= '0' && c <= '9')) {
                if (!skip_json_number_only(&p, end)) {
                    return false;
                }
                expect_val = false;
            } else if (c == 't' && (size_t)(end - p) >= 4u && memcmp(p, "true", 4u) == 0) {
                p += 4;
                expect_val = false;
            } else if (c == 'f' && (size_t)(end - p) >= 5u && memcmp(p, "false", 5u) == 0) {
                p += 5;
                expect_val = false;
            } else if (c == 'n' && (size_t)(end - p) >= 4u && memcmp(p, "null", 4u) == 0) {
                p += 4;
                expect_val = false;
            } else {
                return false;
            }
            if (sp == 0u) {
                *pp = p;
                return true;
            }
        } else {
            uint8_t is_obj = stk[sp - 1u];
            char c = *p;
            if (c == ',') {
                p++;
                if (is_obj != 0u) {
                    skip_ws(&p, end);
                    const char *ks = NULL;
                    size_t kl = 0u;
                    bool ke = false;
                    if (!scan_str_fast(&p, end, &ks, &kl, &ke)) {
                        return false;
                    }
                    skip_ws(&p, end);
                    if (p >= end || *p != ':') {
                        return false;
                    }
                    p++;
                }
                expect_val = true;
            } else if ((is_obj != 0u && c == '}') || (is_obj == 0u && c == ']')) {
                p++;
                sp--;
                if (sp == 0u) {
                    *pp = p;
                    return true;
                }
                expect_val = false;
            } else {
                return false;
            }
        }
    }
}

static size_t decode_simple_escapes(const char *src, size_t len, char *dst, size_t cap)
{
    size_t o = 0u;
    for (size_t i = 0u; i < len && o < cap; i++) {
        if (src[i] == '\\' && i + 1u < len) {
            i++;
            switch (src[i]) {
                case '"':  dst[o++] = '"'; break;
                case '\\': dst[o++] = '\\'; break;
                case '/':  dst[o++] = '/'; break;
                case 'b':  dst[o++] = '\b'; break;
                case 'f':  dst[o++] = '\f'; break;
                case 'n':  dst[o++] = '\n'; break;
                case 'r':  dst[o++] = '\r'; break;
                case 't':  dst[o++] = '\t'; break;
                default:   dst[o++] = src[i]; break;
            }
        } else {
            dst[o++] = src[i];
        }
    }
    return o;
}

static inline uint32_t gbdt_lookup_feature_inline(const gbdt_model_t *m,
                                                  const char *name,
                                                  size_t len)
{
    if (__builtin_expect(m->feat_ht == NULL, 0)) {
        return UINT32_MAX;
    }
    uint64_t h = gbdt_hash_str(name, len);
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

static __attribute__((always_inline)) inline gbdt_json_rc_t gbdt_extract_json_features_impl(const gbdt_model_t *m,
                                                             const char *features_obj,
                                                             size_t features_len,
                                                             double *out_f64,
                                                             float *out_f32,
                                                             bool store_f32,
                                                             uint32_t out_cap)
{
    if (m == NULL || features_obj == NULL || out_cap < m->num_features ||
        (store_f32 ? (out_f32 == NULL) : (out_f64 == NULL))) {
        return GBDT_JSON_ERR_MALFORMED;
    }

    if (store_f32) {
        for (uint32_t i = 0u; i < m->num_features; i++) {
            out_f32[i] = (float)NAN;
        }
    } else {
        for (uint32_t i = 0u; i < m->num_features; i++) {
            out_f64[i] = (double)NAN;
        }
    }

    const char *p = features_obj;
    const char *end = features_obj + features_len;
    skip_ws(&p, end);
    if (p >= end || *p != '{') {
        return GBDT_JSON_ERR_MALFORMED;
    }
    p++;
    skip_ws(&p, end);
    if (p < end && *p == '}') {
        p++;
        skip_ws(&p, end);
        return (p == end) ? GBDT_JSON_OK : GBDT_JSON_ERR_MALFORMED;
    }

    bool saw_type_err = false;
    char dec_buf[512];

#if defined(__AVX2__)
    const __m256i v_ctrl = _mm256_set1_epi8(0x20);
    const __m256i v_quote = _mm256_set1_epi8('"');
    const __m256i v_bs = _mm256_set1_epi8('\\');
    const __m256i v_comma = _mm256_set1_epi8(',');
    const __m256i v_dig_off = _mm256_set1_epi8(80);
    const __m256i v_dig_lim = _mm256_set1_epi8(-118);
#endif

    for (;;) {
#if defined(__AVX2__)
        /*
         * 64-byte AVX2 structural-bitmask window for compact flat JSON objects:
         * computes quote/comma/digit masks + single vptest bad-char check once
         * per 64 B, then pops pairs with blsr/tzcnt and validates unused numbers
         * in branchless 64-bit bitmask ops.
         */
        while (__builtin_expect((size_t)(end - p) >= 64u && *p == '"', 1)) {
            __m256i c0 = _mm256_loadu_si256((const __m256i *)(const void *)p);
            __m256i c1 = _mm256_loadu_si256((const __m256i *)(const void *)(p + 32));

            __m256i bad0 = _mm256_or_si256(_mm256_subs_epu8(v_ctrl, c0),
                                           _mm256_cmpeq_epi8(c0, v_bs));
            __m256i bad1 = _mm256_or_si256(_mm256_subs_epu8(v_ctrl, c1),
                                           _mm256_cmpeq_epi8(c1, v_bs));
            if (__builtin_expect(_mm256_testz_si256(_mm256_or_si256(bad0, bad1),
                                                    _mm256_or_si256(bad0, bad1)) == 0, 0)) {
                break;
            }

            uint64_t m_quote = (uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(c0, v_quote)) |
                               ((uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(c1, v_quote)) << 32u);
            uint64_t m_comma = (uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(c0, v_comma)) |
                               ((uint64_t)(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(c1, v_comma)) << 32u);
            uint64_t m_digit = (uint64_t)(uint32_t)_mm256_movemask_epi8(
                                   _mm256_cmpgt_epi8(v_dig_lim, _mm256_add_epi8(c0, v_dig_off))) |
                               ((uint64_t)(uint32_t)_mm256_movemask_epi8(
                                   _mm256_cmpgt_epi8(v_dig_lim, _mm256_add_epi8(c1, v_dig_off))) << 32u);

            uint32_t off = 0u;
            bool need_fallback = false;
            /* Bit 0 of m_quote is guaranteed set because *p == '"'. */
            for (;;) {
                m_quote &= m_quote - 1u; /* clear opening quote at off */
                if (__builtin_expect(m_quote == 0u, 0)) {
                    break;
                }
                uint32_t k1 = (uint32_t)__builtin_ctzll(m_quote);
                if (__builtin_expect(k1 + 3u >= 64u || m_comma == 0u, 0)) {
                    break;
                }
                uint32_t cm = (uint32_t)__builtin_ctzll(m_comma);
                uint32_t voff = k1 + 2u;
                if (__builtin_expect(p[k1 + 1u] != ':' || cm < voff, 0)) {
                    need_fallback = true;
                    break;
                }

                const char *ks = p + off + 1u;
                size_t kl = (size_t)(k1 - (off + 1u));
                if (__builtin_expect(!gbdt_feat_bloom_may_contain(m, ks, kl), 1)) {
                    uint32_t vs = voff + (uint32_t)(p[voff] == '-');
                    if (__builtin_expect(vs >= cm, 0)) {
                        need_fallback = true;
                        break;
                    }
                    uint64_t val_mask = (UINT64_C(1) << cm) - (UINT64_C(1) << vs);
                    uint64_t non_dig = val_mask & ~m_digit;
                    bool num_ok = false;
                    if (non_dig == 0u) {
                        num_ok = ((cm - vs) == 1u) || (p[vs] != '0');
                    } else if (__builtin_expect((non_dig & (non_dig - 1u)) == 0u, 1)) {
                        uint32_t dp = (uint32_t)__builtin_ctzll(non_dig);
                        num_ok = (p[dp] == '.') && (dp > vs) && (dp < cm - 1u) &&
                                 (p[vs] != '0' || dp == vs + 1u);
                    }
                    if (__builtin_expect(!num_ok, 0)) {
                        need_fallback = true;
                        break;
                    }
                } else {
                    uint32_t fidx = gbdt_lookup_feature_inline(m, ks, kl);
                    if (fidx < m->num_features) {
                        if (__builtin_expect((m->feat_is_cat != NULL) && (m->feat_is_cat[fidx] != 0u), 0)) {
                            need_fallback = true;
                            break;
                        }
                        const char *vp = p + voff;
                        double val = 0.0;
                        if (__builtin_expect(!parse_json_number(&vp, p + cm, &val) || vp != p + cm, 0)) {
                            need_fallback = true;
                            break;
                        }
                        if (__builtin_expect(!isfinite(val), 0)) {
                            saw_type_err = true;
                        } else if (store_f32) {
                            out_f32[fidx] = (float)val;
                        } else {
                            out_f64[fidx] = val;
                        }
                    } else {
                        /* Bloom false positive: validate unused number cleanly. */
                        const char *vp = p + voff;
                        if (__builtin_expect(!skip_json_number_only(&vp, p + cm) || vp != p + cm, 0)) {
                            need_fallback = true;
                            break;
                        }
                    }
                }

                m_quote &= m_quote - 1u; /* clear closing quote at k1 */
                m_comma &= m_comma - 1u; /* clear comma at cm */
                off = cm + 1u;
                if (off > 58u || m_quote == 0u || (uint32_t)__builtin_ctzll(m_quote) != off) {
                    break;
                }
            }
            p += off;
            if (off == 0u || need_fallback) {
                break;
            }
        }
#endif
        skip_ws(&p, end);
        const char *kstart = NULL;
        size_t klen = 0u;
        bool k_esc = false;
        if (!scan_str_fast(&p, end, &kstart, &klen, &k_esc)) {
            return GBDT_JSON_ERR_MALFORMED;
        }

        skip_ws(&p, end);
        if (p >= end || *p != ':') {
            return GBDT_JSON_ERR_MALFORMED;
        }
        p++;
        skip_ws(&p, end);
        if (p >= end) {
            return GBDT_JSON_ERR_MALFORMED;
        }

        const char *klook = kstart;
        size_t klook_len = klen;
        if (__builtin_expect(k_esc, 0)) {
            klook_len = decode_simple_escapes(kstart, klen, dec_buf, sizeof(dec_buf));
            klook = dec_buf;
        }
        char vc = *p;
        if (__builtin_expect(!gbdt_feat_bloom_may_contain(m, klook, klook_len), 1)) {
            /* Fast path for unused features (e.g. 90% of 2,000-feature payloads). */
            if (__builtin_expect(vc == '-' || (unsigned int)((unsigned char)vc - (unsigned char)'0') <= 9u, 1)) {
                if (!skip_json_number_only(&p, end)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                if (__builtin_expect(p < end && *p == ',', 1)) {
                    p++;
                    continue;
                }
            } else if (vc == '"') {
                const char *vstart = NULL;
                size_t vlen = 0u;
                bool v_esc = false;
                if (!scan_str_fast(&p, end, &vstart, &vlen, &v_esc)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                if (__builtin_expect(p < end && *p == ',', 1)) {
                    p++;
                    continue;
                }
            } else if (vc == 'n') {
                if ((size_t)(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                p += 4;
            } else if (vc == 't') {
                if ((size_t)(end - p) < 4u || memcmp(p, "true", 4u) != 0) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                p += 4;
                saw_type_err = true;
            } else if (vc == 'f') {
                if ((size_t)(end - p) < 5u || memcmp(p, "false", 5u) != 0) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                p += 5;
                saw_type_err = true;
            } else if (vc == '{' || vc == '[') {
                const char *np = p;
                if (!skip_nested_json(&np, end)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                p = np;
                saw_type_err = true;
            } else {
                return GBDT_JSON_ERR_MALFORMED;
            }
            goto after_value;
        }

        uint32_t fidx = gbdt_lookup_feature_inline(m, klook, klook_len);
        bool used = (fidx < m->num_features);
        bool is_cat = used && (m->feat_is_cat != NULL) && (m->feat_is_cat[fidx] != 0u);

        if (__builtin_expect(vc == '-' || (unsigned int)((unsigned char)vc - (unsigned char)'0') <= 9u, 1)) {
            if (!used) {
                if (!skip_json_number_only(&p, end)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
            } else if (is_cat) {
                if (!skip_json_number_only(&p, end)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                saw_type_err = true;
            } else {
                double val = 0.0;
                if (!parse_json_number(&p, end, &val)) {
                    return GBDT_JSON_ERR_MALFORMED;
                }
                if (!isfinite(val)) {
                    saw_type_err = true;
                } else if (store_f32) {
                    out_f32[fidx] = (float)val;
                } else {
                    out_f64[fidx] = val;
                }
            }
        } else if (vc == '"') {
            const char *vstart = NULL;
            size_t vlen = 0u;
            bool v_esc = false;
            if (!scan_str_fast(&p, end, &vstart, &vlen, &v_esc)) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            if (used) {
                if (!is_cat) {
                    saw_type_err = true;
                } else {
                    const char *vlook = vstart;
                    size_t vlook_len = vlen;
                    if (__builtin_expect(v_esc, 0)) {
                        vlook_len = decode_simple_escapes(vstart, vlen, dec_buf, sizeof(dec_buf));
                        vlook = dec_buf;
                    }
                    int32_t code = gbdt_lookup_category(m, fidx, vlook, vlook_len);
                    if (store_f32) {
                        out_f32[fidx] = (code >= 0) ? (float)code : (float)NAN;
                    } else {
                        out_f64[fidx] = (code >= 0) ? (double)code : (double)NAN;
                    }
                }
            }
        } else if (vc == 'n') {
            if ((size_t)(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            p += 4;
            if (used) {
                if (store_f32) {
                    out_f32[fidx] = (float)NAN;
                } else {
                    out_f64[fidx] = (double)NAN;
                }
            }
        } else if (vc == 't') {
            if ((size_t)(end - p) < 4u || memcmp(p, "true", 4u) != 0) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            p += 4;
            saw_type_err = true;
        } else if (vc == 'f') {
            if ((size_t)(end - p) < 5u || memcmp(p, "false", 5u) != 0) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            p += 5;
            saw_type_err = true;
        } else if (vc == '{' || vc == '[') {
            const char *np = p;
            if (!skip_nested_json(&np, end)) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            p = np;
            saw_type_err = true;
        } else {
            return GBDT_JSON_ERR_MALFORMED;
        }

after_value:
        skip_ws(&p, end);
        if (p >= end) {
            return GBDT_JSON_ERR_MALFORMED;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            p++;
            break;
        }
        return GBDT_JSON_ERR_MALFORMED;
    }

    skip_ws(&p, end);
    if (p != end) {
        return GBDT_JSON_ERR_MALFORMED;
    }
    return saw_type_err ? GBDT_JSON_ERR_FEATURE_VALUE : GBDT_JSON_OK;
}

gbdt_json_rc_t gbdt_extract_json_features(const gbdt_model_t *m,
                                          const char *features_obj,
                                          size_t features_len,
                                          double *out_features,
                                          uint32_t out_cap)
{
    return gbdt_extract_json_features_impl(m, features_obj, features_len,
                                           out_features, NULL, false, out_cap);
}

gbdt_json_rc_t gbdt_extract_json_features_f32(const gbdt_model_t *m,
                                              const char *features_obj,
                                              size_t features_len,
                                              float *out_features,
                                              uint32_t out_cap)
{
    return gbdt_extract_json_features_impl(m, features_obj, features_len,
                                           NULL, out_features, true, out_cap);
}

static bool append_bytes(char *dst, size_t cap, size_t *pos, const char *src, size_t len)
{
    if (*pos + len > cap) {
        return false;
    }
    if (len > 0u) {
        (void)memcpy(dst + *pos, src, len);
        *pos += len;
    }
    return true;
}

static inline size_t gbdt_append_output_tail(char *dst,
                                             size_t cap,
                                             size_t pos,
                                             const gbdt_model_t *m,
                                             const double *preds)
{
    if (m->objective == GBDT_OBJ_MULTICLASS && m->num_classes > 1u) {
        size_t need_fast = 4u + (size_t)m->num_classes * 33u;
        if (__builtin_expect(cap >= pos + need_fast, 1)) {
            dst[pos++] = '[';
            for (uint32_t c = 0u; c < m->num_classes; c++) {
                if (c > 0u) {
                    dst[pos++] = ',';
                }
                size_t dn = format_double_fast(dst + pos, cap - pos, preds[c]);
                if (__builtin_expect(dn == 0u, 0)) {
                    return 0u;
                }
                pos += dn;
            }
            dst[pos++] = ']';
            dst[pos++] = '}';
            dst[pos] = '\0';
            return pos;
        }
        if (!append_bytes(dst, cap, &pos, "[", 1u)) {
            return 0u;
        }
        for (uint32_t c = 0u; c < m->num_classes; c++) {
            if (c > 0u && !append_bytes(dst, cap, &pos, ",", 1u)) {
                return 0u;
            }
            size_t dn = format_double_fast(dst + pos, cap - pos, preds[c]);
            if (dn == 0u || pos + dn >= cap) {
                return 0u;
            }
            pos += dn;
        }
        if (!append_bytes(dst, cap, &pos, "]}", 2u)) {
            return 0u;
        }
    } else {
        if (__builtin_expect(cap >= pos + 36u, 1)) {
            size_t dn = format_double_fast(dst + pos, cap - pos, preds[0]);
            if (__builtin_expect(dn == 0u, 0)) {
                return 0u;
            }
            pos += dn;
            dst[pos++] = '}';
            dst[pos] = '\0';
            return pos;
        }
        size_t dn = format_double_fast(dst + pos, cap - pos, preds[0]);
        if (dn == 0u || pos + dn >= cap) {
            return 0u;
        }
        pos += dn;
        if (!append_bytes(dst, cap, &pos, "}", 1u)) {
            return 0u;
        }
    }

    if (pos < cap) {
        dst[pos] = '\0';
    }
    return pos;
}

size_t gbdt_format_response_json_prefix(char *dst,
                                        size_t cap,
                                        const char *ok_prefix,
                                        size_t ok_prefix_len,
                                        const gbdt_model_t *m,
                                        const double *preds)
{
    if (dst == NULL || ok_prefix == NULL || ok_prefix_len == 0u || m == NULL || preds == NULL) {
        return 0u;
    }
    if (__builtin_expect(ok_prefix_len + 12u >= cap, 0)) {
        return 0u;
    }
    (void)memcpy(dst, ok_prefix, ok_prefix_len);
    (void)memcpy(dst + ok_prefix_len, ",\"output\":", 10u);
    return gbdt_append_output_tail(dst, cap, ok_prefix_len + 10u, m, preds);
}

size_t gbdt_format_response_json(char *dst,
                                 size_t cap,
                                 const char *req_id,
                                 size_t req_id_len,
                                 const char *family,
                                 size_t family_len,
                                 const char *version,
                                 size_t version_len,
                                 const gbdt_model_t *m,
                                 const double *preds)
{
    if (dst == NULL || m == NULL || preds == NULL) {
        return 0u;
    }
    size_t pos = 0u;
    if (__builtin_expect(cap >= 64u + req_id_len + family_len + version_len, 1)) {
        (void)memcpy(dst, "{\"request_id\":\"", 15u);
        pos = 15u;
        if (req_id_len > 0u) {
            (void)memcpy(dst + pos, req_id, req_id_len);
            pos += req_id_len;
        }
        (void)memcpy(dst + pos, "\",\"model_family\":\"", 18u);
        pos += 18u;
        if (family_len > 0u) {
            (void)memcpy(dst + pos, family, family_len);
            pos += family_len;
        }
        (void)memcpy(dst + pos, "\",\"model_version\":\"", 19u);
        pos += 19u;
        if (version_len > 0u) {
            (void)memcpy(dst + pos, version, version_len);
            pos += version_len;
        }
        (void)memcpy(dst + pos, "\",\"output\":", 11u);
        pos += 11u;
    } else if (!append_bytes(dst, cap, &pos, "{\"request_id\":\"", 15u) ||
               !append_bytes(dst, cap, &pos, req_id, req_id_len) ||
               !append_bytes(dst, cap, &pos, "\",\"model_family\":\"", 18u) ||
               !append_bytes(dst, cap, &pos, family, family_len) ||
               !append_bytes(dst, cap, &pos, "\",\"model_version\":\"", 19u) ||
               !append_bytes(dst, cap, &pos, version, version_len) ||
               !append_bytes(dst, cap, &pos, "\",\"output\":", 11u)) {
        return 0u;
    }

    return gbdt_append_output_tail(dst, cap, pos, m, preds);
}
