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

#if defined(__SSE2__)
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
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    *pp = p;
}

static bool scan_str_fast(const char **pp,
                          const char *end,
                          const char **out_start,
                          size_t *out_len,
                          bool *out_has_esc)
{
    const char *p = *pp;
    if (p >= end || *p != '"') {
        return false;
    }
    p++;
    const char *start = p;
    bool has_esc = false;

#if defined(__SSE2__)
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
            if (*p == '"') {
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
static inline bool is_8_ascii_digits(uint64_t v)
{
    return (((v + UINT64_C(0x4646464646464646)) |
             (v - UINT64_C(0x3030303030303030))) &
            UINT64_C(0x8080808080808080)) == 0u;
}

static inline bool is_4_ascii_digits(uint32_t v)
{
    return (((v + 0x46464646u) | (v - 0x30303030u)) & 0x80808080u) == 0u;
}
#endif

static bool skip_json_number_only(const char **pp, const char *end)
{
    const char *p = *pp;
    if (p < end && *p == '-') {
        p++;
    }
    if (p >= end) {
        return false;
    }
    if (*p == '0') {
        p++;
        if (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            return false;
        }
    } else if ((unsigned int)((unsigned char)*p - (unsigned char)'1') <= 8u) {
        p++;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        while ((size_t)(end - p) >= 8u) {
            uint64_t w8 = 0u;
            (void)memcpy(&w8, p, 8u);
            if (!is_8_ascii_digits(w8)) {
                break;
            }
            p += 8;
        }
        if ((size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                p += 4;
            }
        }
#endif
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            p++;
        }
    } else {
        return false;
    }
    if (p < end && *p == '.') {
        p++;
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        while ((size_t)(end - p) >= 8u) {
            uint64_t w8 = 0u;
            (void)memcpy(&w8, p, 8u);
            if (!is_8_ascii_digits(w8)) {
                break;
            }
            p += 8;
        }
        if ((size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                p += 4;
            }
        }
#endif
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            p++;
        }
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) {
            p++;
        }
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
        while (p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u) {
            p++;
        }
    }
    *pp = p;
    return true;
}

static bool parse_json_number(const char **pp, const char *end, double *out_val)
{
    const char *p = *pp;
    const char *start = p;
    bool neg = false;
    if (p < end && *p == '-') {
        neg = true;
        p++;
    }
    if (p >= end) {
        return false;
    }

    uint64_t sig = 0u;
    size_t digits = 0u;
    if (*p == '0') {
        p++;
        if (p < end && *p >= '0' && *p <= '9') {
            return false;
        }
    } else if (*p >= '1' && *p <= '9') {
        while (p < end && *p >= '0' && *p <= '9') {
            if (digits < 16u) {
                sig = sig * 10u + (uint64_t)(*p - '0');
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
        if (p >= end || *p < '0' || *p > '9') {
            return false;
        }
        while (p < end && *p >= '0' && *p <= '9') {
            if (digits + frac < 16u) {
                sig = sig * 10u + (uint64_t)(*p - '0');
            }
            frac++;
            p++;
        }
    }

    bool has_exp = false;
    if (p < end && (*p == 'e' || *p == 'E')) {
        has_exp = true;
        p++;
        if (p < end && (*p == '+' || *p == '-')) {
            p++;
        }
        if (p >= end || *p < '0' || *p > '9') {
            return false;
        }
        while (p < end && *p >= '0' && *p <= '9') {
            p++;
        }
    }

    *pp = p;

    if (!has_exp && (digits + frac) <= 15u && frac <= 22u) {
        double v = (double)sig;
        if (frac > 0u) {
            v /= k_pow10_exact[frac];
        }
        *out_val = neg ? -v : v;
        return true;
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

static bool skip_nested_json(const char **pp, const char *end)
{
    const char *p = *pp;
    int depth = 0;
    while (p < end) {
        char c = *p++;
        if (c == '"') {
            p--;
            const char *s = NULL;
            size_t sl = 0u;
            bool he = false;
            if (!scan_str_fast(&p, end, &s, &sl, &he)) {
                return false;
            }
        } else if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            if (depth == 0) {
                *pp = p;
                return true;
            }
        }
    }
    return false;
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

gbdt_json_rc_t gbdt_extract_json_features(const gbdt_model_t *m,
                                          const char *features_obj,
                                          size_t features_len,
                                          double *out_features,
                                          uint32_t out_cap)
{
    if (m == NULL || features_obj == NULL || out_features == NULL || out_cap < m->num_features) {
        return GBDT_JSON_ERR_MALFORMED;
    }

    for (uint32_t i = 0u; i < m->num_features; i++) {
        out_features[i] = (double)NAN;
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

    for (;;) {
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
        uint32_t fidx = gbdt_feat_bloom_may_contain(m, klook, klook_len)
                            ? gbdt_lookup_feature(m, klook, klook_len)
                            : UINT32_MAX;
        bool used = (fidx < m->num_features);
        bool is_cat = used && (m->feat_is_cat != NULL) && (m->feat_is_cat[fidx] != 0u);

        char vc = *p;
        if (vc == '"') {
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
                    out_features[fidx] = (code >= 0) ? (double)code : (double)NAN;
                }
            }
        } else if (vc == '-' || (vc >= '0' && vc <= '9')) {
            if (!used) {
                /* Unused feature: skip numeric token without strtod / float math. */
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
                } else {
                    out_features[fidx] = val;
                }
            }
        } else if (vc == 'n') {
            if ((size_t)(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            p += 4;
            if (used) {
                out_features[fidx] = (double)NAN;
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
            if (!skip_nested_json(&p, end)) {
                return GBDT_JSON_ERR_MALFORMED;
            }
            saw_type_err = true;
        } else {
            return GBDT_JSON_ERR_MALFORMED;
        }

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
    if (!append_bytes(dst, cap, &pos, "{\"request_id\":\"", 15u) ||
        !append_bytes(dst, cap, &pos, req_id, req_id_len) ||
        !append_bytes(dst, cap, &pos, "\",\"model_family\":\"", 18u) ||
        !append_bytes(dst, cap, &pos, family, family_len) ||
        !append_bytes(dst, cap, &pos, "\",\"model_version\":\"", 19u) ||
        !append_bytes(dst, cap, &pos, version, version_len) ||
        !append_bytes(dst, cap, &pos, "\",\"output\":", 11u)) {
        return 0u;
    }

    if (m->objective == GBDT_OBJ_MULTICLASS && m->num_classes > 1u) {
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
