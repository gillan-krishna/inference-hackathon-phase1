#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#endif

#define JSTACK_CAP_REQUEST 32776u
#define JSTACK_CAP_MANIFEST 4096u
#define NUMBUF_CAP 2048u
#define DECODE_STACK_CAP 4096u

typedef enum jstack_state {
    JSTATE_OBJ_FIRST = 0,
    JSTATE_OBJ_KEY = 1,
    JSTATE_OBJ_AFTER_VAL = 2,
    JSTATE_ARR_FIRST = 3,
    JSTATE_ARR_VAL = 4,
    JSTATE_ARR_AFTER_VAL = 5
} jstack_state_t;

typedef enum top_key_kind {
    TOP_KEY_OTHER = 0,
    TOP_KEY_REQUEST_ID,
    TOP_KEY_MODEL_FAMILY,
    TOP_KEY_MODEL_VERSION,
    TOP_KEY_ENTITY_ID,
    TOP_KEY_FEATURES
} top_key_kind_t;

static inline bool is_json_ws(unsigned char c)
{
    return c == (unsigned char)' ' || c == (unsigned char)'\t' ||
           c == (unsigned char)'\n' || c == (unsigned char)'\r';
}

static inline bool is_ascii_space(unsigned char c)
{
    return c == (unsigned char)' ' || (c >= (unsigned char)'\t' && c <= (unsigned char)'\r');
}

static inline unsigned char ascii_lower(unsigned char c)
{
    if (c >= (unsigned char)'A' && c <= (unsigned char)'Z') {
        return (unsigned char)(c + 32u);
    }
    return c;
}

static inline void skip_json_ws(const char *buf, size_t len, size_t *pos)
{
    size_t i = *pos;
    if (__builtin_expect(i < len && (unsigned char)buf[i] <= (unsigned char)' ', 0)) {
        while (i < len && is_json_ws((unsigned char)buf[i])) {
            i++;
        }
        *pos = i;
    }
}

static inline void skip_json_ws_ptr(const char **pp, const char *end)
{
    const char *p = *pp;
    if (__builtin_expect(p < end && (unsigned char)*p <= (unsigned char)' ', 0)) {
        while (p < end && is_json_ws((unsigned char)*p)) {
            p++;
        }
        *pp = p;
    }
}

static inline uint32_t sink_feature_fp(const char *data, size_t len)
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
    uint32_t h = tail4 ^
                 ((uint32_t)(unsigned char)data[0] * 2654435761u) ^
                 ((uint32_t)len * 2246822519u);
    h ^= h >> 16u;
    h *= 2246822519u;
    h ^= h >> 13u;
    return h;
}

static inline bool sink_bloom_test_fp(const manifest_t *m,
                                      const char *data,
                                      size_t len,
                                      uint32_t *fp_out)
{
    if (len == 0u) {
        *fp_out = 2246822519u;
        return m->sink_has_empty != 0u;
    }
    uint32_t h = sink_feature_fp(data, len);
    *fp_out = h;
    uint32_t w = (h >> 26u) & 63u;
    uint64_t bmask = (UINT64_C(1) << ((h >> 20u) & 63u)) |
                     (UINT64_C(1) << ((h >> 14u) & 63u));
    return (m->sink_bloom[w] & bmask) == bmask;
}

static inline int hex_digit_val(unsigned char c)
{
    if (c >= (unsigned char)'0' && c <= (unsigned char)'9') {
        return (int)(c - (unsigned char)'0');
    }
    if (c >= (unsigned char)'a' && c <= (unsigned char)'f') {
        return 10 + (int)(c - (unsigned char)'a');
    }
    if (c >= (unsigned char)'A' && c <= (unsigned char)'F') {
        return 10 + (int)(c - (unsigned char)'A');
    }
    return -1;
}

static bool parse_hex4(const char *p, uint32_t *out)
{
    uint32_t v = 0u;
    for (size_t k = 0u; k < 4u; k++) {
        int d = hex_digit_val((unsigned char)p[k]);
        if (d < 0) {
            return false;
        }
        v = (v << 4u) | (uint32_t)d;
    }
    *out = v;
    return true;
}

static inline uint64_t fnv1a_init(void)
{
    return UINT64_C(14695981039346656037);
}

static inline uint64_t fnv1a_update(uint64_t h, const char *data, size_t len)
{
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)(unsigned char)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static inline uint64_t fnv1a_byte(uint64_t h, unsigned char b)
{
    h ^= (uint64_t)b;
    h *= UINT64_C(1099511628211);
    return h;
}

static uint64_t hash_route(bytes_view_t fam, bytes_view_t ver)
{
    uint64_t h = fnv1a_init();
    h = fnv1a_update(h, fam.data, fam.len);
    h = fnv1a_byte(h, (unsigned char)0xFFu);
    h = fnv1a_update(h, ver.data, ver.len);
    return h;
}

static __attribute__((noinline)) bool scan_json_string_slow(const char *buf,
                                                            size_t len,
                                                            size_t *pos,
                                                            size_t start,
                                                            size_t i,
                                                            size_t dec_len,
                                                            bytes_view_t *raw_out,
                                                            size_t *decoded_len_out,
                                                            bool *has_escapes_out)
{
    bool has_esc = false;

    while (i < len) {
        unsigned char c = (unsigned char)buf[i];
        if (c >= 0x20u && c < 0x80u && c != (unsigned char)'"' && c != (unsigned char)'\\') {
            size_t run_start = i;
            i++;
            while (i < len) {
                unsigned char nc = (unsigned char)buf[i];
                if (nc < 0x20u || nc >= 0x80u || nc == (unsigned char)'"' || nc == (unsigned char)'\\') {
                    break;
                }
                i++;
            }
            dec_len += (i - run_start);
            continue;
        }
        if (c == (unsigned char)'"') {
            raw_out->data = buf + start;
            raw_out->len = i - start;
            *decoded_len_out = dec_len;
            *has_escapes_out = has_esc;
            *pos = i + 1u;
            return true;
        }
        if (c < 0x20u) {
            return false;
        }
        if (c == (unsigned char)'\\') {
            has_esc = true;
            i++;
            if (i >= len) {
                return false;
            }
            unsigned char esc = (unsigned char)buf[i++];
            switch (esc) {
                case '"':
                case '\\':
                case '/':
                case 'b':
                case 'f':
                case 'n':
                case 'r':
                case 't':
                    dec_len += 1u;
                    break;
                case 'u': {
                    if (i + 4u > len) {
                        return false;
                    }
                    uint32_t u1 = 0u;
                    if (!parse_hex4(buf + i, &u1)) {
                        return false;
                    }
                    i += 4u;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (i + 6u > len || buf[i] != '\\' || buf[i + 1u] != 'u') {
                            return false;
                        }
                        uint32_t u2 = 0u;
                        if (!parse_hex4(buf + i + 2u, &u2)) {
                            return false;
                        }
                        if (u2 < 0xDC00u || u2 > 0xDFFFu) {
                            return false;
                        }
                        i += 6u;
                        dec_len += 4u;
                    } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                        return false;
                    } else if (u1 <= 0x007Fu) {
                        dec_len += 1u;
                    } else if (u1 <= 0x07FFu) {
                        dec_len += 2u;
                    } else {
                        dec_len += 3u;
                    }
                    break;
                }
                default:
                    return false;
            }
            continue;
        }
        /* Multi-byte UTF-8 sequence */
        if ((c & 0xE0u) == 0xC0u) {
            if (c < 0xC2u || i + 2u > len) {
                return false;
            }
            unsigned char c1 = (unsigned char)buf[i + 1u];
            if ((c1 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2u;
            dec_len += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 3u > len) {
                return false;
            }
            unsigned char c1 = (unsigned char)buf[i + 1u];
            unsigned char c2 = (unsigned char)buf[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
                return false;
            }
            if (c == 0xE0u && c1 < 0xA0u) {
                return false;
            }
            if (c == 0xEDu && c1 >= 0xA0u) {
                return false;
            }
            i += 3u;
            dec_len += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (c > 0xF4u || i + 4u > len) {
                return false;
            }
            unsigned char c1 = (unsigned char)buf[i + 1u];
            unsigned char c2 = (unsigned char)buf[i + 2u];
            unsigned char c3 = (unsigned char)buf[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
                return false;
            }
            if (c == 0xF0u && c1 < 0x90u) {
                return false;
            }
            if (c == 0xF4u && c1 > 0x8Fu) {
                return false;
            }
            i += 4u;
            dec_len += 4u;
        } else {
            return false;
        }
    }

    return false;
}

static inline bool scan_json_string_ptr(const char *buf,
                                        const char *end,
                                        const char **pp,
                                        bytes_view_t *raw_out,
                                        size_t *dec_len_out,
                                        bool *has_esc_out)
{
    const char *p = *pp;
    if (__builtin_expect(p >= end || *p != '"', 0)) {
        return false;
    }
    p++;
    const char *start = p;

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
            if (__builtin_expect(*p == '"', 1)) {
                size_t slen = (size_t)(p - start);
                raw_out->data = start;
                raw_out->len = slen;
                *dec_len_out = slen;
                *has_esc_out = false;
                *pp = p + 1;
                return true;
            }
            goto slow;
        }
        p += 16;
    }
#endif

    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == (unsigned char)'"') {
            size_t slen = (size_t)(p - start);
            raw_out->data = start;
            raw_out->len = slen;
            *dec_len_out = slen;
            *has_esc_out = false;
            *pp = p + 1;
            return true;
        }
        if (__builtin_expect(c < 0x20u || c >= 0x80u || c == (unsigned char)'\\', 0)) {
            goto slow;
        }
        p++;
    }
    return false;

slow:
    {
        size_t pos_tmp = (size_t)(p - buf);
        bool ok = scan_json_string_slow(buf, (size_t)(end - buf), &pos_tmp,
                                        (size_t)(start - buf), (size_t)(p - buf),
                                        (size_t)(p - start),
                                        raw_out, dec_len_out, has_esc_out);
        if (ok) {
            *pp = buf + pos_tmp;
        }
        return ok;
    }
}

static inline bool scan_json_string(const char *buf,
                                    size_t len,
                                    size_t *pos,
                                    bytes_view_t *raw_out,
                                    size_t *decoded_len_out,
                                    bool *has_escapes_out)
{
    const char *p = buf + *pos;
    if (!scan_json_string_ptr(buf, buf + len, &p, raw_out, decoded_len_out, has_escapes_out)) {
        return false;
    }
    *pos = (size_t)(p - buf);
    return true;
}

static bool decode_json_string(const char *raw,
                               size_t raw_len,
                               char *dst,
                               size_t dst_cap,
                               size_t *out_len)
{
    size_t i = 0u;
    size_t out = 0u;

    while (i < raw_len) {
        unsigned char c = (unsigned char)raw[i];
        if (c != (unsigned char)'\\') {
            if (out >= dst_cap) {
                return false;
            }
            dst[out++] = raw[i++];
            continue;
        }
        i++;
        if (i >= raw_len) {
            return false;
        }
        unsigned char esc = (unsigned char)raw[i++];
        unsigned char ch = 0u;
        switch (esc) {
            case '"':
                ch = (unsigned char)'"';
                break;
            case '\\':
                ch = (unsigned char)'\\';
                break;
            case '/':
                ch = (unsigned char)'/';
                break;
            case 'b':
                ch = (unsigned char)'\b';
                break;
            case 'f':
                ch = (unsigned char)'\f';
                break;
            case 'n':
                ch = (unsigned char)'\n';
                break;
            case 'r':
                ch = (unsigned char)'\r';
                break;
            case 't':
                ch = (unsigned char)'\t';
                break;
            case 'u': {
                if (i + 4u > raw_len) {
                    return false;
                }
                uint32_t u1 = 0u;
                if (!parse_hex4(raw + i, &u1)) {
                    return false;
                }
                i += 4u;
                uint32_t cp = u1;
                if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                    if (i + 6u > raw_len || raw[i] != '\\' || raw[i + 1u] != 'u') {
                        return false;
                    }
                    uint32_t u2 = 0u;
                    if (!parse_hex4(raw + i + 2u, &u2) || u2 < 0xDC00u || u2 > 0xDFFFu) {
                        return false;
                    }
                    i += 6u;
                    cp = 0x10000u + (((u1 - 0xD800u) << 10u) | (u2 - 0xDC00u));
                } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                    return false;
                }
                if (cp <= 0x7Fu) {
                    if (out + 1u > dst_cap) {
                        return false;
                    }
                    dst[out++] = (char)(unsigned char)cp;
                } else if (cp <= 0x7FFu) {
                    if (out + 2u > dst_cap) {
                        return false;
                    }
                    dst[out++] = (char)(unsigned char)(0xC0u | (cp >> 6u));
                    dst[out++] = (char)(unsigned char)(0x80u | (cp & 0x3Fu));
                } else if (cp <= 0xFFFFu) {
                    if (out + 3u > dst_cap) {
                        return false;
                    }
                    dst[out++] = (char)(unsigned char)(0xE0u | (cp >> 12u));
                    dst[out++] = (char)(unsigned char)(0x80u | ((cp >> 6u) & 0x3Fu));
                    dst[out++] = (char)(unsigned char)(0x80u | (cp & 0x3Fu));
                } else {
                    if (out + 4u > dst_cap) {
                        return false;
                    }
                    dst[out++] = (char)(unsigned char)(0xF0u | (cp >> 18u));
                    dst[out++] = (char)(unsigned char)(0x80u | ((cp >> 12u) & 0x3Fu));
                    dst[out++] = (char)(unsigned char)(0x80u | ((cp >> 6u) & 0x3Fu));
                    dst[out++] = (char)(unsigned char)(0x80u | (cp & 0x3Fu));
                }
                continue;
            }
            default:
                return false;
        }
        if (out >= dst_cap) {
            return false;
        }
        dst[out++] = (char)ch;
    }

    *out_len = out;
    return true;
}

static bool scan_json_number(const char *buf, size_t len, size_t *pos, bytes_view_t *raw_out)
{
    size_t start = *pos;
    size_t i = start;

    if (i < len && buf[i] == '-') {
        i++;
    }
    if (i >= len) {
        return false;
    }
    if (buf[i] == '0') {
        i++;
        if (i < len && buf[i] >= '0' && buf[i] <= '9') {
            return false;
        }
    } else if (buf[i] >= '1' && buf[i] <= '9') {
        i++;
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            i++;
        }
    } else {
        return false;
    }

    if (i < len && buf[i] == '.') {
        i++;
        if (i >= len || buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            i++;
        }
    }

    if (i < len && (buf[i] == 'e' || buf[i] == 'E')) {
        i++;
        if (i < len && (buf[i] == '+' || buf[i] == '-')) {
            i++;
        }
        if (i >= len || buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        while (i < len && buf[i] >= '0' && buf[i] <= '9') {
            i++;
        }
    }

    raw_out->data = buf + start;
    raw_out->len = i - start;
    *pos = i;
    return true;
}

static __attribute__((noinline)) double eval_long_json_number(const char *s, size_t n)
{
    size_t i = 0u;
    bool neg = false;
    if (i < n && s[i] == '-') {
        neg = true;
        i++;
    }

    char sig[800];
    size_t sig_len = 0u;
    bool seen_nz = false;
    int64_t first_nz_exp = 0;
    int64_t int_after_nz = 0;

    while (i < n && s[i] >= '0' && s[i] <= '9') {
        if (!seen_nz) {
            if (s[i] != '0') {
                seen_nz = true;
                sig[sig_len++] = s[i];
            }
        } else {
            int_after_nz++;
            if (sig_len < sizeof(sig)) {
                sig[sig_len++] = s[i];
            }
        }
        i++;
    }
    if (seen_nz) {
        first_nz_exp = int_after_nz;
    }

    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            if (!seen_nz) {
                first_nz_exp--;
                if (s[i] != '0') {
                    seen_nz = true;
                    sig[sig_len++] = s[i];
                }
            } else if (sig_len < sizeof(sig)) {
                sig[sig_len++] = s[i];
            }
            i++;
        }
    }

    int64_t explicit_exp = 0;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        bool exp_neg = false;
        if (i < n && (s[i] == '+' || s[i] == '-')) {
            exp_neg = (s[i] == '-');
            i++;
        }
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            if (explicit_exp < 1000000) {
                explicit_exp = explicit_exp * 10 + (int64_t)(s[i] - '0');
            }
            i++;
        }
        if (exp_neg) {
            explicit_exp = -explicit_exp;
        }
    }

    if (!seen_nz || sig_len == 0u) {
        return neg ? -0.0 : 0.0;
    }

    int64_t total_exp = first_nz_exp + explicit_exp;
    if (total_exp > 400) {
        return neg ? -HUGE_VAL : HUGE_VAL;
    }
    if (total_exp < -400) {
        return neg ? -0.0 : 0.0;
    }

    char norm[900];
    size_t pos = 0u;
    if (neg) {
        norm[pos++] = '-';
    }
    norm[pos++] = sig[0];
    if (sig_len > 1u) {
        norm[pos++] = '.';
        (void)memcpy(norm + pos, sig + 1u, sig_len - 1u);
        pos += sig_len - 1u;
    }
    int exp_n = snprintf(norm + pos, sizeof(norm) - pos, "e%lld", (long long)total_exp);
    if (exp_n < 0 || (size_t)exp_n >= sizeof(norm) - pos) {
        return neg ? -0.0 : 0.0;
    }
    return strtod(norm, NULL);
}

static double eval_json_number(const char *s, size_t n)
{
    size_t i = 0u;
    bool neg = false;
    if (n > 0u && s[0] == '-') {
        neg = true;
        i = 1u;
    }

    if (n > i && (n - i) <= 15u) {
        bool plain_int = true;
        uint64_t acc = 0u;
        for (size_t k = i; k < n; k++) {
            unsigned char ch = (unsigned char)s[k];
            if (ch < (unsigned char)'0' || ch > (unsigned char)'9') {
                plain_int = false;
                break;
            }
            acc = acc * 10u + (uint64_t)(ch - (unsigned char)'0');
        }
        if (plain_int) {
            double v = (double)acc;
            return neg ? -v : v;
        }
    }

    if (n < NUMBUF_CAP) {
        char numbuf[NUMBUF_CAP];
        (void)memcpy(numbuf, s, n);
        numbuf[n] = '\0';
        return strtod(numbuf, NULL);
    }

    return eval_long_json_number(s, n);
}

static const double k_exact_pow10[23] = {
    1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
    1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
    1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

static const double k_inv_pow10[23] = {
    1.0 / 1e0,  1.0 / 1e1,  1.0 / 1e2,  1.0 / 1e3,  1.0 / 1e4,
    1.0 / 1e5,  1.0 / 1e6,  1.0 / 1e7,  1.0 / 1e8,  1.0 / 1e9,
    1.0 / 1e10, 1.0 / 1e11, 1.0 / 1e12, 1.0 / 1e13, 1.0 / 1e14,
    1.0 / 1e15, 1.0 / 1e16, 1.0 / 1e17, 1.0 / 1e18, 1.0 / 1e19,
    1.0 / 1e20, 1.0 / 1e21, 1.0 / 1e22
};

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
static inline bool is_4_ascii_digits(uint32_t v)
{
    return (((v + 0x46464646u) | (v - 0x30303030u)) & 0x80808080u) == 0u;
}

static inline uint32_t parse_4_ascii_digits(uint32_t v)
{
    v -= 0x30303030u;
    v = ((v & 0x00ff00ffu) * 2560u + (v & 0xff00ff00u)) >> 8u;
    return (v & 0xffffu) * 100u + (v >> 16u);
}
#endif

static inline bool scan_and_eval_json_number_ptr(
    const char **pp,
    const char *end,
    const char **raw_start_out,
    double *val_out,
    bool *nonfinite_out,
    uint64_t *exact_sig_out,
    int *exact_neg_exp_out,
    bool *exact_neg_out)
{
    const char *p = *pp;
    const char *start = p;
    bool neg = false;

    if (p < end && *p == '-') {
        neg = true;
        p++;
    }
    if (__builtin_expect(p >= end, 0)) {
        return false;
    }

    uint64_t sig = 0u;
    size_t int_digits = 0u;
    bool overflow_sig = false;

    if (*p == '0') {
        p++;
        if (__builtin_expect(p < end && (unsigned int)((unsigned char)*p - (unsigned char)'0') <= 9u, 0)) {
            return false;
        }
    } else if (__builtin_expect((unsigned int)((unsigned char)*p - (unsigned char)'1') <= 8u, 1)) {
        const char *int_start = p;
        sig = (uint64_t)(unsigned int)((unsigned char)*p - (unsigned char)'0');
        p++;
        while (p < end) {
            unsigned int d = (unsigned int)((unsigned char)*p - (unsigned char)'0');
            if (d > 9u) {
                break;
            }
            sig = sig * 10u + (uint64_t)d;
            p++;
        }
        int_digits = (size_t)(p - int_start);
        if (__builtin_expect(int_digits > 15u, 0)) {
            overflow_sig = true;
        }
    } else {
        return false;
    }

    size_t frac_digits = 0u;
    if (p < end && *p == '.') {
        p++;
        if (__builtin_expect(p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u, 0)) {
            return false;
        }
        const char *frac_start = p;
        const char *sig_start;
        if (int_digits == 0u) {
            while (p < end && *p == '0') {
                p++;
            }
            sig_start = p;
        } else {
            sig_start = frac_start;
        }
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        if ((size_t)(end - p) >= 4u) {
            uint32_t w4 = 0u;
            (void)memcpy(&w4, p, 4u);
            if (is_4_ascii_digits(w4)) {
                sig = sig * 10000u + (uint64_t)parse_4_ascii_digits(w4);
                p += 4;
            }
        }
#endif
        while (p < end) {
            unsigned int d = (unsigned int)((unsigned char)*p - (unsigned char)'0');
            if (d > 9u) {
                break;
            }
            sig = sig * 10u + (uint64_t)d;
            p++;
        }
        frac_digits = (size_t)(p - frac_start);
        size_t total_sig = int_digits + (size_t)(p - sig_start);
        if (__builtin_expect(total_sig > 15u || frac_digits > 1000000u, 0)) {
            overflow_sig = true;
        }
    }

    int exp10 = 0;
    if (__builtin_expect(p < end && (((unsigned char)*p | 0x20u) == (unsigned char)'e'), 0)) {
        p++;
        bool exp_neg = false;
        if (p < end && (*p == '+' || *p == '-')) {
            exp_neg = (*p == '-');
            p++;
        }
        if (p >= end || (unsigned int)((unsigned char)*p - (unsigned char)'0') > 9u) {
            return false;
        }
        while (p < end) {
            unsigned int d = (unsigned int)((unsigned char)*p - (unsigned char)'0');
            if (d > 9u) {
                break;
            }
            if (exp10 < 1000000) {
                exp10 = exp10 * 10 + (int)d;
            } else {
                overflow_sig = true;
            }
            p++;
        }
        if (exp_neg) {
            exp10 = -exp10;
        }
    }

    *raw_start_out = start;
    *pp = p;

    /* Clinger fast path: VMULSD by k_inv_pow10 (<=0.5 ULP; exact Clinger div on sink Bloom hit). */
    if (__builtin_expect(!overflow_sig, 1)) {
        if (sig == 0u) {
            *val_out = neg ? -0.0 : 0.0;
            *nonfinite_out = false;
            *exact_neg_exp_out = 0;
            return true;
        }
        int e = exp10 - (int)frac_digits;
        if (e < 0 && e >= -22) {
            double v = (double)sig * k_inv_pow10[-e];
            *val_out = neg ? -v : v;
            *nonfinite_out = false;
            *exact_sig_out = sig;
            *exact_neg_exp_out = -e;
            *exact_neg_out = neg;
            return true;
        }
        if (e == 0) {
            double v = (double)sig;
            *val_out = neg ? -v : v;
            *nonfinite_out = false;
            *exact_neg_exp_out = 0;
            return true;
        }
        if (e > 0 && e <= 22) {
            double v = (double)sig * k_exact_pow10[e];
            *val_out = neg ? -v : v;
            *nonfinite_out = false;
            *exact_neg_exp_out = 0;
            return true;
        }
    }

    double fv = eval_json_number(start, (size_t)(p - start));
    *val_out = fv;
    *nonfinite_out = !isfinite(fv);
    *exact_neg_exp_out = 0;
    return true;
}

static bool scan_json_primitive(const char *buf, size_t len, size_t *pos)
{
    size_t i = *pos;
    if (i >= len) {
        return false;
    }
    char c = buf[i];
    if (c == '"') {
        bytes_view_t dummy_raw;
        size_t dummy_dec = 0u;
        bool dummy_esc = false;
        return scan_json_string(buf, len, pos, &dummy_raw, &dummy_dec, &dummy_esc);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        bytes_view_t dummy_raw;
        return scan_json_number(buf, len, pos, &dummy_raw);
    }
    if (c == 't') {
        if (i + 4u <= len && memcmp(buf + i, "true", 4u) == 0) {
            *pos = i + 4u;
            return true;
        }
        return false;
    }
    if (c == 'f') {
        if (i + 5u <= len && memcmp(buf + i, "false", 5u) == 0) {
            *pos = i + 5u;
            return true;
        }
        return false;
    }
    if (c == 'n') {
        if (i + 4u <= len && memcmp(buf + i, "null", 4u) == 0) {
            *pos = i + 4u;
            return true;
        }
        return false;
    }
    return false;
}

static bool json_skip_value_iter(const char *buf,
                                 size_t len,
                                 size_t *pos,
                                 uint8_t *jstack,
                                 size_t jstack_cap)
{
    if (*pos >= len) {
        return false;
    }
    char first = buf[*pos];
    if (first != '{' && first != '[') {
        return scan_json_primitive(buf, len, pos);
    }

    if (jstack_cap == 0u) {
        return false;
    }

    size_t depth = 0u;
    jstack[depth++] = (uint8_t)((first == '{') ? JSTATE_OBJ_FIRST : JSTATE_ARR_FIRST);
    (*pos)++;

    while (depth > 0u) {
        skip_json_ws(buf, len, pos);
        if (*pos >= len) {
            return false;
        }
        uint8_t st = jstack[depth - 1u];
        char cur = buf[*pos];

        if (st == (uint8_t)JSTATE_OBJ_FIRST || st == (uint8_t)JSTATE_OBJ_KEY) {
            if (st == (uint8_t)JSTATE_OBJ_FIRST && cur == '}') {
                (*pos)++;
                depth--;
                continue;
            }
            if (cur != '"') {
                return false;
            }
            bytes_view_t kraw;
            size_t kdec = 0u;
            bool kesc = false;
            if (!scan_json_string(buf, len, pos, &kraw, &kdec, &kesc)) {
                return false;
            }
            skip_json_ws(buf, len, pos);
            if (*pos >= len || buf[*pos] != ':') {
                return false;
            }
            (*pos)++;
            skip_json_ws(buf, len, pos);
            if (*pos >= len) {
                return false;
            }
            jstack[depth - 1u] = (uint8_t)JSTATE_OBJ_AFTER_VAL;
            char valc = buf[*pos];
            if (valc == '{' || valc == '[') {
                if (depth >= jstack_cap) {
                    return false;
                }
                jstack[depth++] = (uint8_t)((valc == '{') ? JSTATE_OBJ_FIRST : JSTATE_ARR_FIRST);
                (*pos)++;
            } else if (!scan_json_primitive(buf, len, pos)) {
                return false;
            }
        } else if (st == (uint8_t)JSTATE_OBJ_AFTER_VAL) {
            if (cur == ',') {
                (*pos)++;
                jstack[depth - 1u] = (uint8_t)JSTATE_OBJ_KEY;
            } else if (cur == '}') {
                (*pos)++;
                depth--;
            } else {
                return false;
            }
        } else if (st == (uint8_t)JSTATE_ARR_FIRST || st == (uint8_t)JSTATE_ARR_VAL) {
            if (st == (uint8_t)JSTATE_ARR_FIRST && cur == ']') {
                (*pos)++;
                depth--;
                continue;
            }
            jstack[depth - 1u] = (uint8_t)JSTATE_ARR_AFTER_VAL;
            if (cur == '{' || cur == '[') {
                if (depth >= jstack_cap) {
                    return false;
                }
                jstack[depth++] = (uint8_t)((cur == '{') ? JSTATE_OBJ_FIRST : JSTATE_ARR_FIRST);
                (*pos)++;
            } else if (!scan_json_primitive(buf, len, pos)) {
                return false;
            }
        } else {
            if (cur == ',') {
                (*pos)++;
                jstack[depth - 1u] = (uint8_t)JSTATE_ARR_VAL;
            } else if (cur == ']') {
                (*pos)++;
                depth--;
            } else {
                return false;
            }
        }
    }

    return true;
}

static bool arena_store_string(bytes_view_t raw,
                               size_t dec_len,
                               bool has_esc,
                               char *arena,
                               size_t arena_cap,
                               size_t *arena_off,
                               bytes_view_t *out)
{
    if (!has_esc) {
        *out = raw;
        return true;
    }
    if (dec_len > arena_cap || *arena_off > arena_cap - dec_len) {
        return false;
    }
    size_t actual = 0u;
    if (!decode_json_string(raw.data, raw.len, arena + *arena_off, arena_cap - *arena_off, &actual)) {
        return false;
    }
    out->data = arena + *arena_off;
    out->len = actual;
    *arena_off += actual;
    return true;
}

static bool manifest_has_route(const manifest_t *m, bytes_view_t fam, bytes_view_t ver, uint64_t h)
{
    size_t bucket = (size_t)(h & (MANIFEST_HASH_BUCKETS - 1u));
    int16_t idx = m->route_buckets[bucket];
    while (idx >= 0) {
        const model_route_t *r = &m->models[idx];
        if (m->route_hashes[idx] == h &&
            r->family.len == fam.len &&
            r->version.len == ver.len &&
            (fam.len == 0u || memcmp(r->family.data, fam.data, fam.len) == 0) &&
            (ver.len == 0u || memcmp(r->version.data, ver.data, ver.len) == 0)) {
            return true;
        }
        idx = m->route_next[idx];
    }
    return false;
}

static void manifest_reset_models(manifest_t *m)
{
    m->model_count = 0u;
    for (size_t i = 0u; i < MANIFEST_HASH_BUCKETS; i++) {
        m->route_buckets[i] = -1;
    }
    for (size_t i = 0u; i < MANIFEST_MAX_MODELS; i++) {
        m->route_next[i] = -1;
        m->route_hashes[i] = 0u;
    }
}

static void manifest_reset_sinks(manifest_t *m)
{
    m->sink_count = 0u;
    m->has_sinks = 0u;
    m->sink_has_empty = 0u;
    (void)memset(m->sink_bloom, 0, sizeof(m->sink_bloom));
    for (size_t i = 0u; i < MANIFEST_HASH_BUCKETS; i++) {
        m->sink_buckets[i] = -1;
    }
    for (size_t i = 0u; i < MANIFEST_MAX_SINKS; i++) {
        m->sink_next[i] = -1;
        m->sink_fps[i] = 0u;
    }
}

static bool parse_manifest_models(const char *buf,
                                  size_t len,
                                  size_t *pos,
                                  manifest_t *out,
                                  char *arena,
                                  size_t arena_cap,
                                  size_t *arena_off,
                                  uint8_t *jstack,
                                  size_t jstack_cap)
{
    if (*pos >= len || buf[*pos] != '[') {
        return false;
    }
    manifest_reset_models(out);
    (*pos)++;
    skip_json_ws(buf, len, pos);
    if (*pos < len && buf[*pos] == ']') {
        (*pos)++;
        return true;
    }

    for (;;) {
        skip_json_ws(buf, len, pos);
        if (*pos >= len || buf[*pos] != '{') {
            return false;
        }
        (*pos)++;
        skip_json_ws(buf, len, pos);

        bool has_fam = false;
        bool has_ver = false;
        bytes_view_t fam_v = {NULL, 0u};
        bytes_view_t ver_v = {NULL, 0u};
        bytes_view_t lib_v = {NULL, 0u};
        bytes_view_t path_v = {NULL, 0u};

        if (*pos < len && buf[*pos] != '}') {
            for (;;) {
                skip_json_ws(buf, len, pos);
                bytes_view_t kraw;
                size_t kdec = 0u;
                bool kesc = false;
                if (!scan_json_string(buf, len, pos, &kraw, &kdec, &kesc)) {
                    return false;
                }
                char key_buf[32];
                bytes_view_t key_v = kraw;
                if (kesc) {
                    if (kdec > sizeof(key_buf)) {
                        key_v.data = NULL;
                        key_v.len = kdec;
                    } else {
                        size_t kl = 0u;
                        if (!decode_json_string(kraw.data, kraw.len, key_buf, sizeof(key_buf), &kl)) {
                            return false;
                        }
                        key_v.data = key_buf;
                        key_v.len = kl;
                    }
                }

                skip_json_ws(buf, len, pos);
                if (*pos >= len || buf[*pos] != ':') {
                    return false;
                }
                (*pos)++;
                skip_json_ws(buf, len, pos);
                if (*pos >= len) {
                    return false;
                }

                if (key_v.data != NULL && key_v.len == 12u &&
                    memcmp(key_v.data, "model_family", 12u) == 0) {
                    bytes_view_t vraw;
                    size_t vdec = 0u;
                    bool vesc = false;
                    if (!scan_json_string(buf, len, pos, &vraw, &vdec, &vesc)) {
                        return false;
                    }
                    if (!arena_store_string(vraw, vdec, vesc, arena, arena_cap, arena_off, &fam_v)) {
                        return false;
                    }
                    has_fam = true;
                } else if (key_v.data != NULL && key_v.len == 13u &&
                           memcmp(key_v.data, "model_version", 13u) == 0) {
                    bytes_view_t vraw;
                    size_t vdec = 0u;
                    bool vesc = false;
                    if (!scan_json_string(buf, len, pos, &vraw, &vdec, &vesc)) {
                        return false;
                    }
                    if (!arena_store_string(vraw, vdec, vesc, arena, arena_cap, arena_off, &ver_v)) {
                        return false;
                    }
                    has_ver = true;
                } else if (key_v.data != NULL && key_v.len == 7u &&
                           memcmp(key_v.data, "library", 7u) == 0) {
                    bytes_view_t vraw;
                    size_t vdec = 0u;
                    bool vesc = false;
                    if (!scan_json_string(buf, len, pos, &vraw, &vdec, &vesc)) {
                        return false;
                    }
                    if (!arena_store_string(vraw, vdec, vesc, arena, arena_cap, arena_off, &lib_v)) {
                        return false;
                    }
                } else if (key_v.data != NULL && key_v.len == 4u &&
                           memcmp(key_v.data, "path", 4u) == 0) {
                    bytes_view_t vraw;
                    size_t vdec = 0u;
                    bool vesc = false;
                    if (!scan_json_string(buf, len, pos, &vraw, &vdec, &vesc)) {
                        return false;
                    }
                    if (!arena_store_string(vraw, vdec, vesc, arena, arena_cap, arena_off, &path_v)) {
                        return false;
                    }
                } else {
                    if (!json_skip_value_iter(buf, len, pos, jstack, jstack_cap)) {
                        return false;
                    }
                }

                skip_json_ws(buf, len, pos);
                if (*pos >= len) {
                    return false;
                }
                if (buf[*pos] == ',') {
                    (*pos)++;
                    continue;
                }
                if (buf[*pos] == '}') {
                    (*pos)++;
                    break;
                }
                return false;
            }
        } else {
            if (*pos >= len) {
                return false;
            }
            (*pos)++;
        }

        if (!has_fam || !has_ver) {
            return false;
        }

        uint64_t h = hash_route(fam_v, ver_v);
        if (!manifest_has_route(out, fam_v, ver_v, h)) {
            if (out->model_count >= MANIFEST_MAX_MODELS) {
                return false;
            }
            size_t idx = out->model_count++;
            out->models[idx].family = fam_v;
            out->models[idx].version = ver_v;
            out->models[idx].library = lib_v;
            out->models[idx].path = path_v;
            out->models[idx].model_index = (uint32_t)idx;
            out->route_hashes[idx] = h;
            size_t bucket = (size_t)(h & (MANIFEST_HASH_BUCKETS - 1u));
            out->route_next[idx] = out->route_buckets[bucket];
            out->route_buckets[bucket] = (int16_t)idx;
        }

        skip_json_ws(buf, len, pos);
        if (*pos >= len) {
            return false;
        }
        if (buf[*pos] == ',') {
            (*pos)++;
            continue;
        }
        if (buf[*pos] == ']') {
            (*pos)++;
            break;
        }
        return false;
    }

    return true;
}

static bool parse_manifest_sinks(const char *buf,
                                 size_t len,
                                 size_t *pos,
                                 manifest_t *out,
                                 char *arena,
                                 size_t arena_cap,
                                 size_t *arena_off,
                                 uint8_t *jstack,
                                 size_t jstack_cap)
{
    if (*pos >= len || buf[*pos] != '[') {
        return false;
    }
    manifest_reset_sinks(out);
    (*pos)++;
    skip_json_ws(buf, len, pos);
    if (*pos < len && buf[*pos] == ']') {
        (*pos)++;
        return true;
    }

    for (;;) {
        skip_json_ws(buf, len, pos);
        if (*pos >= len || buf[*pos] != '{') {
            return false;
        }
        (*pos)++;
        skip_json_ws(buf, len, pos);

        bool has_feat = false;
        bool has_min = false;
        bool has_max = false;
        bool has_sink = false;
        bytes_view_t feat_v = {NULL, 0u};
        double min_v = 0.0;
        double max_v = 0.0;
        uint8_t sink_v = 0u;

        if (*pos < len && buf[*pos] != '}') {
            for (;;) {
                skip_json_ws(buf, len, pos);
                bytes_view_t kraw;
                size_t kdec = 0u;
                bool kesc = false;
                if (!scan_json_string(buf, len, pos, &kraw, &kdec, &kesc)) {
                    return false;
                }
                char key_buf[16];
                bytes_view_t key_v = kraw;
                if (kesc) {
                    if (kdec > sizeof(key_buf)) {
                        key_v.data = NULL;
                        key_v.len = kdec;
                    } else {
                        size_t kl = 0u;
                        if (!decode_json_string(kraw.data, kraw.len, key_buf, sizeof(key_buf), &kl)) {
                            return false;
                        }
                        key_v.data = key_buf;
                        key_v.len = kl;
                    }
                }

                skip_json_ws(buf, len, pos);
                if (*pos >= len || buf[*pos] != ':') {
                    return false;
                }
                (*pos)++;
                skip_json_ws(buf, len, pos);
                if (*pos >= len) {
                    return false;
                }

                if (key_v.data != NULL && key_v.len == 7u &&
                    memcmp(key_v.data, "feature", 7u) == 0) {
                    bytes_view_t vraw;
                    size_t vdec = 0u;
                    bool vesc = false;
                    if (!scan_json_string(buf, len, pos, &vraw, &vdec, &vesc)) {
                        return false;
                    }
                    if (!arena_store_string(vraw, vdec, vesc, arena, arena_cap, arena_off, &feat_v)) {
                        return false;
                    }
                    has_feat = true;
                } else if (key_v.data != NULL && key_v.len == 3u &&
                           memcmp(key_v.data, "min", 3u) == 0) {
                    bytes_view_t nraw;
                    if (!scan_json_number(buf, len, pos, &nraw)) {
                        return false;
                    }
                    min_v = eval_json_number(nraw.data, nraw.len);
                    if (!isfinite(min_v)) {
                        return false;
                    }
                    has_min = true;
                } else if (key_v.data != NULL && key_v.len == 3u &&
                           memcmp(key_v.data, "max", 3u) == 0) {
                    bytes_view_t nraw;
                    if (!scan_json_number(buf, len, pos, &nraw)) {
                        return false;
                    }
                    max_v = eval_json_number(nraw.data, nraw.len);
                    if (!isfinite(max_v)) {
                        return false;
                    }
                    has_max = true;
                } else if (key_v.data != NULL && key_v.len == 4u &&
                           memcmp(key_v.data, "sink", 4u) == 0) {
                    bytes_view_t nraw;
                    if (!scan_json_number(buf, len, pos, &nraw)) {
                        return false;
                    }
                    double sv = eval_json_number(nraw.data, nraw.len);
                    if (!isfinite(sv) || sv < 0.0 || sv >= 4.0) {
                        return false;
                    }
                    int si = (int)sv;
                    if ((double)si != sv) {
                        return false;
                    }
                    sink_v = (uint8_t)si;
                    has_sink = true;
                } else {
                    if (!json_skip_value_iter(buf, len, pos, jstack, jstack_cap)) {
                        return false;
                    }
                }

                skip_json_ws(buf, len, pos);
                if (*pos >= len) {
                    return false;
                }
                if (buf[*pos] == ',') {
                    (*pos)++;
                    continue;
                }
                if (buf[*pos] == '}') {
                    (*pos)++;
                    break;
                }
                return false;
            }
        } else {
            if (*pos >= len) {
                return false;
            }
            (*pos)++;
        }

        if (!has_feat || !has_min || !has_max || !has_sink || !(min_v < max_v)) {
            return false;
        }
        if (out->sink_count >= MANIFEST_MAX_SINKS) {
            return false;
        }

        size_t idx = out->sink_count++;
        out->sinks[idx].feature = feat_v;
        out->sinks[idx].min_val = min_v;
        out->sinks[idx].max_val = max_v;
        out->sinks[idx].sink_idx = sink_v;
        out->sinks[idx].rule_idx = (uint32_t)idx;

        uint32_t fp = sink_feature_fp(feat_v.data, feat_v.len);
        out->sink_fps[idx] = fp;
        size_t bucket = (size_t)(fp & (MANIFEST_HASH_BUCKETS - 1u));
        out->sink_next[idx] = out->sink_buckets[bucket];
        out->sink_buckets[bucket] = (int16_t)idx;
        if (feat_v.len == 0u) {
            out->sink_has_empty = 1u;
        } else {
            uint32_t w = (fp >> 26u) & 63u;
            uint64_t bmask = (UINT64_C(1) << ((fp >> 20u) & 63u)) |
                             (UINT64_C(1) << ((fp >> 14u) & 63u));
            out->sink_bloom[w] |= bmask;
        }
        out->has_sinks = 1u;

        skip_json_ws(buf, len, pos);
        if (*pos >= len) {
            return false;
        }
        if (buf[*pos] == ',') {
            (*pos)++;
            continue;
        }
        if (buf[*pos] == ']') {
            (*pos)++;
            break;
        }
        return false;
    }

    return true;
}

int manifest_load(manifest_t *out, const char *models_dir, void *arena_buf, size_t arena_cap)
{
    if (out == NULL || models_dir == NULL || arena_buf == NULL || arena_cap == 0u) {
        return -1;
    }

    (void)memset(out, 0, sizeof(*out));
    manifest_reset_models(out);
    manifest_reset_sinks(out);

    char path_buf[4096];
    int pn = snprintf(path_buf, sizeof(path_buf), "%s/manifest.json", models_dir);
    if (pn < 0 || (size_t)pn >= sizeof(path_buf)) {
        return -1;
    }

    int fd = open(path_buf, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        if ((uint64_t)st.st_size > (uint64_t)arena_cap) {
            (void)close(fd);
            return -1;
        }
    }

    char *raw_buf = (char *)arena_buf;
    size_t raw_len = 0u;
    for (;;) {
        if (raw_len >= arena_cap) {
            char probe = 0;
            ssize_t pr = read(fd, &probe, 1u);
            if (pr < 0 && errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return -1;
        }
        ssize_t nread = read(fd, raw_buf + raw_len, arena_cap - raw_len);
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            return -1;
        }
        if (nread == 0) {
            break;
        }
        raw_len += (size_t)nread;
    }
    (void)close(fd);

    if (raw_len == 0u) {
        return -1;
    }

    size_t arena_off = raw_len;
    size_t pos = 0u;
    uint8_t jstack[JSTACK_CAP_MANIFEST];

    skip_json_ws(raw_buf, raw_len, &pos);
    if (pos >= raw_len || raw_buf[pos] != '{') {
        return -1;
    }
    pos++;
    skip_json_ws(raw_buf, raw_len, &pos);

    bool seen_models = false;

    if (pos < raw_len && raw_buf[pos] != '}') {
        for (;;) {
            skip_json_ws(raw_buf, raw_len, &pos);
            bytes_view_t kraw;
            size_t kdec = 0u;
            bool kesc = false;
            if (!scan_json_string(raw_buf, raw_len, &pos, &kraw, &kdec, &kesc)) {
                return -1;
            }
            char key_buf[16];
            bytes_view_t key_v = kraw;
            if (kesc) {
                if (kdec > sizeof(key_buf)) {
                    key_v.data = NULL;
                    key_v.len = kdec;
                } else {
                    size_t kl = 0u;
                    if (!decode_json_string(kraw.data, kraw.len, key_buf, sizeof(key_buf), &kl)) {
                        return -1;
                    }
                    key_v.data = key_buf;
                    key_v.len = kl;
                }
            }

            skip_json_ws(raw_buf, raw_len, &pos);
            if (pos >= raw_len || raw_buf[pos] != ':') {
                return -1;
            }
            pos++;
            skip_json_ws(raw_buf, raw_len, &pos);
            if (pos >= raw_len) {
                return -1;
            }

            if (key_v.data != NULL && key_v.len == 6u &&
                memcmp(key_v.data, "models", 6u) == 0) {
                if (!parse_manifest_models(raw_buf, raw_len, &pos, out,
                                           raw_buf, arena_cap, &arena_off,
                                           jstack, sizeof(jstack))) {
                    return -1;
                }
                seen_models = true;
            } else if (key_v.data != NULL && key_v.len == 5u &&
                       memcmp(key_v.data, "sinks", 5u) == 0) {
                if (!parse_manifest_sinks(raw_buf, raw_len, &pos, out,
                                          raw_buf, arena_cap, &arena_off,
                                          jstack, sizeof(jstack))) {
                    return -1;
                }
            } else {
                if (!json_skip_value_iter(raw_buf, raw_len, &pos, jstack, sizeof(jstack))) {
                    return -1;
                }
            }

            skip_json_ws(raw_buf, raw_len, &pos);
            if (pos >= raw_len) {
                return -1;
            }
            if (raw_buf[pos] == ',') {
                pos++;
                continue;
            }
            if (raw_buf[pos] == '}') {
                pos++;
                break;
            }
            return -1;
        }
    } else {
        if (pos >= raw_len) {
            return -1;
        }
        pos++;
    }

    skip_json_ws(raw_buf, raw_len, &pos);
    if (pos != raw_len || !seen_models) {
        return -1;
    }

#if defined(__x86_64__) && defined(__GNUC__)
    __builtin_cpu_init();
    out->use_avx2 = (__builtin_cpu_supports("avx2") != 0) ? 1u : 0u;
#else
    out->use_avx2 = 0u;
#endif

    return 0;
}

static bool content_type_is_json(const char *ct, size_t ct_len)
{
    if (ct == NULL) {
        return true;
    }
    if (ct_len == 16u && memcmp(ct, "application/json", 16u) == 0) {
        return true;
    }

    size_t end = 0u;
    while (end < ct_len && ct[end] != ';') {
        end++;
    }
    size_t start = 0u;
    while (start < end && is_ascii_space((unsigned char)ct[start])) {
        start++;
    }
    while (end > start && is_ascii_space((unsigned char)ct[end - 1u])) {
        end--;
    }

    static const char k_app_json[] = "application/json";
    const size_t target_len = sizeof(k_app_json) - 1u;
    if ((end - start) != target_len) {
        return false;
    }
    for (size_t i = 0u; i < target_len; i++) {
        if (ascii_lower((unsigned char)ct[start + i]) != (unsigned char)k_app_json[i]) {
            return false;
        }
    }
    return true;
}

static top_key_kind_t classify_top_key(bytes_view_t raw, size_t dec_len, bool has_esc)
{
    if (dec_len < 8u || dec_len > 13u) {
        return TOP_KEY_OTHER;
    }

    char dec_buf[16];
    const char *k = raw.data;
    if (has_esc) {
        size_t out_len = 0u;
        if (!decode_json_string(raw.data, raw.len, dec_buf, sizeof(dec_buf), &out_len)) {
            return TOP_KEY_OTHER;
        }
        if (out_len != dec_len) {
            return TOP_KEY_OTHER;
        }
        k = dec_buf;
    }

    switch (dec_len) {
        case 8u:
            if (memcmp(k, "features", 8u) == 0) {
                return TOP_KEY_FEATURES;
            }
            break;
        case 9u:
            if (memcmp(k, "entity_id", 9u) == 0) {
                return TOP_KEY_ENTITY_ID;
            }
            break;
        case 10u:
            if (memcmp(k, "request_id", 10u) == 0) {
                return TOP_KEY_REQUEST_ID;
            }
            break;
        case 12u:
            if (memcmp(k, "model_family", 12u) == 0) {
                return TOP_KEY_MODEL_FAMILY;
            }
            break;
        case 13u:
            if (memcmp(k, "model_version", 13u) == 0) {
                return TOP_KEY_MODEL_VERSION;
            }
            break;
        default:
            break;
    }
    return TOP_KEY_OTHER;
}

static bool parse_entity_hex(bytes_view_t raw, size_t dec_len, bool has_esc, uint64_t *key_out)
{
    static const int8_t k_hex_lo[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
         0, 1, 2, 3, 4, 5, 6, 7, 8, 9,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,10,11,12,13,14,15,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    if (dec_len != 16u) {
        return false;
    }

    char dec_buf[16];
    const char *s = raw.data;
    if (has_esc) {
        size_t out_len = 0u;
        if (!decode_json_string(raw.data, raw.len, dec_buf, sizeof(dec_buf), &out_len) ||
            out_len != 16u) {
            return false;
        }
        s = dec_buf;
    }

    uint64_t key = 0u;
    for (size_t i = 0u; i < 16u; i++) {
        int8_t nib = k_hex_lo[(unsigned char)s[i]];
        if (nib < 0) {
            return false;
        }
        key = (key << 4u) | (uint64_t)(unsigned char)nib;
    }
    *key_out = key;
    return true;
}

static void match_sink_rules_unescaped(const manifest_t *manifest,
                                       const char *fname,
                                       size_t flen,
                                       uint32_t fp,
                                       double val,
                                       bytes_view_t num_raw,
                                       parsed_request_t *out,
                                       int16_t *rule_slot,
                                       uint64_t matched_mask[2])
{
    size_t bucket = (size_t)(fp & (MANIFEST_HASH_BUCKETS - 1u));
    int16_t idx = manifest->sink_buckets[bucket];

    while (idx >= 0) {
        const sink_rule_t *rule = &manifest->sinks[idx];
        if (manifest->sink_fps[idx] == fp &&
            rule->feature.len == flen &&
            (flen == 0u || memcmp(rule->feature.data, fname, flen) == 0) &&
            rule->min_val <= val && val < rule->max_val) {
            unsigned int uidx = (unsigned int)idx;
            uint64_t bit = UINT64_C(1) << (uidx & 63u);
            size_t word = (size_t)(uidx >> 6u);
            uint32_t voff = (uint32_t)(num_raw.data - out->body_base);
            uint16_t vlen = (uint16_t)num_raw.len;
            if ((matched_mask[word] & bit) != 0u) {
                int16_t existing = rule_slot[idx];
                out->matches[existing].val_off = voff;
                out->matches[existing].val_len = vlen;
            } else if (out->match_count < REQUEST_MAX_SINK_MATCHES) {
                size_t m_idx = out->match_count++;
                out->matches[m_idx].val_off = voff;
                out->matches[m_idx].val_len = vlen;
                out->matches[m_idx].sink_idx = rule->sink_idx;
                out->matches[m_idx].rule_idx = (uint8_t)rule->rule_idx;
                rule_slot[idx] = (int16_t)m_idx;
                matched_mask[word] |= bit;
            }
        }
        idx = manifest->sink_next[idx];
    }
}

static __attribute__((noinline)) void match_sink_rules_escaped(const manifest_t *manifest,
                                                             bytes_view_t fkey_raw,
                                                             size_t fkey_dec_len,
                                                             double val,
                                                             bytes_view_t num_raw,
                                                             parsed_request_t *out,
                                                             int16_t *rule_slot,
                                                             uint64_t matched_mask[2])
{
    char dec_buf[DECODE_STACK_CAP];
    if (fkey_dec_len > sizeof(dec_buf)) {
        return;
    }
    size_t out_len = 0u;
    if (!decode_json_string(fkey_raw.data, fkey_raw.len, dec_buf, sizeof(dec_buf), &out_len)) {
        return;
    }
    uint32_t fp = 0u;
    if (!sink_bloom_test_fp(manifest, dec_buf, out_len, &fp)) {
        return;
    }
    match_sink_rules_unescaped(manifest, dec_buf, out_len, fp, val, num_raw, out, rule_slot, matched_mask);
}

static __attribute__((noinline)) bool json_skip_nested_request(const char *buf,
                                                               size_t len,
                                                               size_t *pos)
{
    uint8_t jstack[JSTACK_CAP_REQUEST];
    return json_skip_value_iter(buf, len, pos, jstack, sizeof(jstack));
}

static inline bool json_skip_value_request(const char *buf, size_t len, size_t *pos)
{
    if (*pos >= len) {
        return false;
    }
    char c = buf[*pos];
    if (c != '{' && c != '[') {
        return scan_json_primitive(buf, len, pos);
    }
    return json_skip_nested_request(buf, len, pos);
}

#if defined(__x86_64__) && defined(__GNUC__)
static inline __attribute__((always_inline, target("avx2"))) bool scan_json_string_avx2_ptr(
    const char *buf,
    const char *end,
    const char **pp,
    __m256i v_ctrl,
    __m256i v_quote,
    __m256i v_bs,
    bytes_view_t *raw_out,
    size_t *dec_len_out,
    bool *has_esc_out)
{
    const char *p = *pp;
    if (__builtin_expect(p >= end || *p != '"', 0)) {
        return false;
    }
    p++;
    const char *start = p;

    while ((size_t)(end - p) >= 32u) {
        __m256i chunk;
        (void)memcpy(&chunk, p, 32u);
        __m256i bad = _mm256_or_si256(
            _mm256_cmpgt_epi8(v_ctrl, chunk),
            _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v_quote),
                            _mm256_cmpeq_epi8(chunk, v_bs)));
        unsigned int mask = (unsigned int)_mm256_movemask_epi8(bad);
        if (mask != 0u) {
            p += (size_t)(unsigned int)__builtin_ctz(mask);
            if (__builtin_expect(*p == '"', 1)) {
                size_t slen = (size_t)(p - start);
                raw_out->data = start;
                raw_out->len = slen;
                *dec_len_out = slen;
                *has_esc_out = false;
                *pp = p + 1;
                return true;
            }
            goto slow;
        }
        p += 32;
    }

    if ((size_t)(end - p) >= 16u) {
        __m128i v_ctrl128 = _mm256_castsi256_si128(v_ctrl);
        __m128i v_quote128 = _mm256_castsi256_si128(v_quote);
        __m128i v_bs128 = _mm256_castsi256_si128(v_bs);
        __m128i chunk;
        (void)memcpy(&chunk, p, 16u);
        __m128i bad = _mm_or_si128(
            _mm_cmplt_epi8(chunk, v_ctrl128),
            _mm_or_si128(_mm_cmpeq_epi8(chunk, v_quote128),
                         _mm_cmpeq_epi8(chunk, v_bs128)));
        unsigned int mask = (unsigned int)_mm_movemask_epi8(bad);
        if (mask != 0u) {
            p += (size_t)(unsigned int)__builtin_ctz(mask);
            if (__builtin_expect(*p == '"', 1)) {
                size_t slen = (size_t)(p - start);
                raw_out->data = start;
                raw_out->len = slen;
                *dec_len_out = slen;
                *has_esc_out = false;
                *pp = p + 1;
                return true;
            }
            goto slow;
        }
        p += 16;
    }

    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == (unsigned char)'"') {
            size_t slen = (size_t)(p - start);
            raw_out->data = start;
            raw_out->len = slen;
            *dec_len_out = slen;
            *has_esc_out = false;
            *pp = p + 1;
            return true;
        }
        if (__builtin_expect(c < 0x20u || c >= 0x80u || c == (unsigned char)'\\', 0)) {
            goto slow;
        }
        p++;
    }
    return false;

slow:
    {
        size_t pos_tmp = (size_t)(p - buf);
        bool ok = scan_json_string_slow(buf, (size_t)(end - buf), &pos_tmp,
                                        (size_t)(start - buf), (size_t)(p - buf),
                                        (size_t)(p - start),
                                        raw_out, dec_len_out, has_esc_out);
        if (ok) {
            *pp = buf + pos_tmp;
        }
        return ok;
    }
}

static __attribute__((target("avx2"), noinline)) bool parse_infer_features_avx2(
    const char *buf,
    size_t len,
    size_t *pos,
    const manifest_t *manifest,
    parsed_request_t *out,
    bool *features_val_err)
{
    const char *p = buf + *pos + 1u;
    const char *end = buf + len;
    skip_json_ws_ptr(&p, end);
    if (p < end && *p == '}') {
        *pos = (size_t)(p - buf) + 1u;
        return true;
    }

    const __m256i v_ctrl = _mm256_set1_epi8(0x20);
    const __m256i v_quote = _mm256_set1_epi8('"');
    const __m256i v_bs = _mm256_set1_epi8('\\');

    int16_t rule_slot[MANIFEST_MAX_SINKS];
    uint64_t matched_mask[2] = {0u, 0u};
    bool check_sinks = (manifest != NULL && manifest->has_sinks != 0u);
    double stub_sum = 0.0;

    for (;;) {
        if (__builtin_expect(p >= end || *p != '"', 0)) {
            skip_json_ws_ptr(&p, end);
        }
        bytes_view_t fkey_raw;
        size_t fkey_dec_len = 0u;
        bool fkey_has_esc = false;

        if (__builtin_expect((size_t)(end - p) >= 33u && *p == '"', 1)) {
            const char *kstart = p + 1;
            __m256i chunk;
            (void)memcpy(&chunk, kstart, 32u);
            __m256i bad = _mm256_or_si256(
                _mm256_cmpgt_epi8(v_ctrl, chunk),
                _mm256_or_si256(_mm256_cmpeq_epi8(chunk, v_quote),
                                _mm256_cmpeq_epi8(chunk, v_bs)));
            unsigned int bad_mask = (unsigned int)_mm256_movemask_epi8(bad);
            if (__builtin_expect(bad_mask != 0u, 1)) {
                unsigned int k0 = (unsigned int)__builtin_ctz(bad_mask);
                if (__builtin_expect(kstart[k0] == '"', 1)) {
                    fkey_raw.data = kstart;
                    fkey_raw.len = (size_t)k0;
                    fkey_dec_len = (size_t)k0;
                    fkey_has_esc = false;
                    p = kstart + (size_t)k0 + 1u;

                    if (k0 <= 28u && kstart[k0 + 1u] == ':') {
                        char vc0 = kstart[k0 + 2u];
                        if (vc0 == '"') {
                            unsigned int rem_mask = bad_mask >> (k0 + 3u);
                            if (rem_mask != 0u) {
                                unsigned int vlen = (unsigned int)__builtin_ctz(rem_mask);
                                if (__builtin_expect(kstart[k0 + 3u + vlen] == '"', 1)) {
                                    stub_sum += (double)vlen;
                                    p = kstart + (size_t)k0 + 3u + (size_t)vlen + 1u;
                                    goto after_val;
                                }
                            }
                        } else if (__builtin_expect(vc0 == '-' ||
                                                    (unsigned int)((unsigned char)vc0 - (unsigned char)'0') <= 9u, 1)) {
                            p = kstart + (size_t)k0 + 2u;
                            goto parse_num_avx2;
                        }
                    }
                    goto after_key;
                }
            }
        }

        if (!scan_json_string_avx2_ptr(buf, end, &p, v_ctrl, v_quote, v_bs,
                                       &fkey_raw, &fkey_dec_len, &fkey_has_esc)) {
            return false;
        }

    after_key:
        if (__builtin_expect(p < end && *p == ':', 1)) {
            p++;
        } else {
            skip_json_ws_ptr(&p, end);
            if (p >= end || *p != ':') {
                return false;
            }
            p++;
        }
        if (__builtin_expect(p < end && (unsigned char)*p <= (unsigned char)' ', 0)) {
            skip_json_ws_ptr(&p, end);
        }
        if (__builtin_expect(p >= end, 0)) {
            return false;
        }

        {
        char vc = *p;
        if (__builtin_expect(vc == '-' || (unsigned int)((unsigned char)vc - (unsigned char)'0') <= 9u, 1)) {
        parse_num_avx2:;
            const char *num_start = NULL;
            double val = 0.0;
            bool nonfinite = false;
            uint64_t exact_sig = 0u;
            int exact_neg_exp = 0;
            bool exact_neg = false;
            if (!scan_and_eval_json_number_ptr(&p, end, &num_start, &val, &nonfinite,
                                               &exact_sig, &exact_neg_exp, &exact_neg)) {
                return false;
            }
            if (__builtin_expect(nonfinite, 0)) {
                *features_val_err = true;
            } else {
                stub_sum += val;
                if (check_sinks) {
                    if (__builtin_expect(fkey_has_esc, 0)) {
                        bytes_view_t num_raw = {num_start, (size_t)(p - num_start)};
                        double sval = val;
                        if (exact_neg_exp > 0) {
                            double ev = (double)exact_sig / k_exact_pow10[exact_neg_exp];
                            sval = exact_neg ? -ev : ev;
                        }
                        match_sink_rules_escaped(manifest, fkey_raw, fkey_dec_len,
                                                 sval, num_raw, out, rule_slot, matched_mask);
                    } else {
                        uint32_t fp = 0u;
                        if (__builtin_expect(sink_bloom_test_fp(manifest, fkey_raw.data, fkey_raw.len, &fp), 0)) {
                            bytes_view_t num_raw = {num_start, (size_t)(p - num_start)};
                            double sval = val;
                            if (exact_neg_exp > 0) {
                                double ev = (double)exact_sig / k_exact_pow10[exact_neg_exp];
                                sval = exact_neg ? -ev : ev;
                            }
                            match_sink_rules_unescaped(manifest, fkey_raw.data, fkey_raw.len, fp,
                                                       sval, num_raw, out, rule_slot, matched_mask);
                        }
                    }
                }
            }
        } else if (vc == '"') {
            bytes_view_t dummy_raw;
            size_t vdec_len = 0u;
            bool dummy_esc = false;
            if (!scan_json_string_avx2_ptr(buf, end, &p, v_ctrl, v_quote, v_bs,
                                           &dummy_raw, &vdec_len, &dummy_esc)) {
                return false;
            }
            stub_sum += (double)vdec_len;
        } else if (vc == 'n') {
            if ((size_t)(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                return false;
            }
            p += 4;
        } else if (vc == 't' || vc == 'f') {
            size_t pos_tmp = (size_t)(p - buf);
            if (!scan_json_primitive(buf, len, &pos_tmp)) {
                return false;
            }
            p = buf + pos_tmp;
            *features_val_err = true;
        } else if (vc == '{' || vc == '[') {
            size_t pos_tmp = (size_t)(p - buf);
            if (!json_skip_nested_request(buf, len, &pos_tmp)) {
                return false;
            }
            p = buf + pos_tmp;
            *features_val_err = true;
        } else {
            return false;
        }
        }

    after_val:
        if (__builtin_expect(p < end && *p == ',', 1)) {
            p++;
            continue;
        }
        if (__builtin_expect(p < end && *p == '}', 1)) {
            p++;
            break;
        }
        skip_json_ws_ptr(&p, end);
        if (p >= end) {
            return false;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            p++;
            break;
        }
        return false;
    }

    *pos = (size_t)(p - buf);
    out->stub_output = stub_sum;
    return true;
}
#endif

static __attribute__((noinline)) bool parse_infer_features_sse2(
    const char *buf,
    size_t len,
    size_t *pos,
    const manifest_t *manifest,
    parsed_request_t *out,
    bool *features_val_err)
{
    const char *p = buf + *pos + 1u;
    const char *end = buf + len;
    skip_json_ws_ptr(&p, end);
    if (p < end && *p == '}') {
        *pos = (size_t)(p - buf) + 1u;
        return true;
    }

    int16_t rule_slot[MANIFEST_MAX_SINKS];
    uint64_t matched_mask[2] = {0u, 0u};
    bool check_sinks = (manifest != NULL && manifest->has_sinks != 0u);
    double stub_sum = 0.0;

    for (;;) {
        if (__builtin_expect(p >= end || *p != '"', 0)) {
            skip_json_ws_ptr(&p, end);
        }
        bytes_view_t fkey_raw;
        size_t fkey_dec_len = 0u;
        bool fkey_has_esc = false;
        if (!scan_json_string_ptr(buf, end, &p, &fkey_raw, &fkey_dec_len, &fkey_has_esc)) {
            return false;
        }

        if (__builtin_expect(p < end && *p == ':', 1)) {
            p++;
        } else {
            skip_json_ws_ptr(&p, end);
            if (p >= end || *p != ':') {
                return false;
            }
            p++;
        }
        if (__builtin_expect(p < end && (unsigned char)*p <= (unsigned char)' ', 0)) {
            skip_json_ws_ptr(&p, end);
        }
        if (__builtin_expect(p >= end, 0)) {
            return false;
        }

        char vc = *p;
        if (vc == '"') {
            bytes_view_t dummy_raw;
            size_t vdec_len = 0u;
            bool dummy_esc = false;
            if (!scan_json_string_ptr(buf, end, &p, &dummy_raw, &vdec_len, &dummy_esc)) {
                return false;
            }
            stub_sum += (double)vdec_len;
        } else if (vc == '-' || (vc >= '0' && vc <= '9')) {
            const char *num_start = NULL;
            double val = 0.0;
            bool nonfinite = false;
            uint64_t exact_sig = 0u;
            int exact_neg_exp = 0;
            bool exact_neg = false;
            if (!scan_and_eval_json_number_ptr(&p, end, &num_start, &val, &nonfinite,
                                               &exact_sig, &exact_neg_exp, &exact_neg)) {
                return false;
            }
            if (__builtin_expect(nonfinite, 0)) {
                *features_val_err = true;
            } else {
                stub_sum += val;
                if (check_sinks) {
                    if (__builtin_expect(fkey_has_esc, 0)) {
                        bytes_view_t num_raw = {num_start, (size_t)(p - num_start)};
                        double sval = val;
                        if (exact_neg_exp > 0) {
                            double ev = (double)exact_sig / k_exact_pow10[exact_neg_exp];
                            sval = exact_neg ? -ev : ev;
                        }
                        match_sink_rules_escaped(manifest, fkey_raw, fkey_dec_len,
                                                 sval, num_raw, out, rule_slot, matched_mask);
                    } else {
                        uint32_t fp = 0u;
                        if (__builtin_expect(sink_bloom_test_fp(manifest, fkey_raw.data, fkey_raw.len, &fp), 0)) {
                            bytes_view_t num_raw = {num_start, (size_t)(p - num_start)};
                            double sval = val;
                            if (exact_neg_exp > 0) {
                                double ev = (double)exact_sig / k_exact_pow10[exact_neg_exp];
                                sval = exact_neg ? -ev : ev;
                            }
                            match_sink_rules_unescaped(manifest, fkey_raw.data, fkey_raw.len, fp,
                                                       sval, num_raw, out, rule_slot, matched_mask);
                        }
                    }
                }
            }
        } else if (vc == 'n') {
            if ((size_t)(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                return false;
            }
            p += 4;
        } else if (vc == 't' || vc == 'f') {
            size_t pos_tmp = (size_t)(p - buf);
            if (!scan_json_primitive(buf, len, &pos_tmp)) {
                return false;
            }
            p = buf + pos_tmp;
            *features_val_err = true;
        } else if (vc == '{' || vc == '[') {
            size_t pos_tmp = (size_t)(p - buf);
            if (!json_skip_nested_request(buf, len, &pos_tmp)) {
                return false;
            }
            p = buf + pos_tmp;
            *features_val_err = true;
        } else {
            return false;
        }

        if (__builtin_expect(p < end && *p == ',', 1)) {
            p++;
            continue;
        }
        if (__builtin_expect(p < end && *p == '}', 1)) {
            p++;
            break;
        }
        skip_json_ws_ptr(&p, end);
        if (p >= end) {
            return false;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == '}') {
            p++;
            break;
        }
        return false;
    }

    *pos = (size_t)(p - buf);
    out->stub_output = stub_sum;
    return true;
}

static bool parse_infer_features(const char *buf,
                                 size_t len,
                                 size_t *pos,
                                 const manifest_t *manifest,
                                 parsed_request_t *out,
                                 bool *features_is_obj,
                                 bool *features_val_err)
{
    out->stub_output = 0.0;
    out->match_count = 0u;
    *features_val_err = false;

    if (*pos >= len) {
        return false;
    }
    if (buf[*pos] != '{') {
        *features_is_obj = false;
        return json_skip_value_request(buf, len, pos);
    }

    *features_is_obj = true;
#if defined(__x86_64__) && defined(__GNUC__)
    if (manifest != NULL && manifest->use_avx2 != 0u) {
        return parse_infer_features_avx2(buf, len, pos, manifest, out, features_val_err);
    }
#endif
    return parse_infer_features_sse2(buf, len, pos, manifest, out, features_val_err);
}

static __attribute__((noinline)) bool lookup_manifest_route_escaped(const manifest_t *manifest,
                                                                    bytes_view_t fam_raw,
                                                                    bool fam_has_esc,
                                                                    bytes_view_t ver_raw,
                                                                    bool ver_has_esc)
{
    char fam_dec[DECODE_STACK_CAP];
    char ver_dec[DECODE_STACK_CAP];
    bytes_view_t fam = fam_raw;
    bytes_view_t ver = ver_raw;

    if (fam_has_esc) {
        size_t fl = 0u;
        if (!decode_json_string(fam_raw.data, fam_raw.len, fam_dec, sizeof(fam_dec), &fl)) {
            return false;
        }
        fam.data = fam_dec;
        fam.len = fl;
    }
    if (ver_has_esc) {
        size_t vl = 0u;
        if (!decode_json_string(ver_raw.data, ver_raw.len, ver_dec, sizeof(ver_dec), &vl)) {
            return false;
        }
        ver.data = ver_dec;
        ver.len = vl;
    }

    uint64_t h = hash_route(fam, ver);
    return manifest_has_route(manifest, fam, ver, h);
}

static bool lookup_manifest_route(const manifest_t *manifest,
                                  bytes_view_t fam_raw,
                                  bool fam_has_esc,
                                  bytes_view_t ver_raw,
                                  bool ver_has_esc)
{
    if (manifest == NULL) {
        return false;
    }
    if (__builtin_expect(fam_has_esc || ver_has_esc, 0)) {
        return lookup_manifest_route_escaped(manifest, fam_raw, fam_has_esc, ver_raw, ver_has_esc);
    }
    uint64_t h = hash_route(fam_raw, ver_raw);
    return manifest_has_route(manifest, fam_raw, ver_raw, h);
}

static inline void sort_sink_matches(parsed_request_t *out)
{
    if (out->match_count > 1u) {
        for (size_t i = 1u; i < out->match_count; i++) {
            sink_match_t key_m = out->matches[i];
            size_t j = i;
            while (j > 0u && out->matches[j - 1u].rule_idx > key_m.rule_idx) {
                out->matches[j] = out->matches[j - 1u];
                j--;
            }
            out->matches[j] = key_m;
        }
    }
}

infer_err_t parse_infer_request(const char *body,
                                size_t body_len,
                                const char *content_type,
                                size_t content_type_len,
                                const manifest_t *manifest,
                                parsed_request_t *out)
{
    if (out == NULL) {
        return INFER_ERR_MALFORMED;
    }

    out->body_base = body;
    out->request_id_raw.data = NULL;
    out->request_id_raw.len = 0u;
    out->model_family_raw.data = NULL;
    out->model_family_raw.len = 0u;
    out->model_version_raw.data = NULL;
    out->model_version_raw.len = 0u;
    out->entity_key = 0u;
    out->ok_prefix_len = 0u;
    out->has_request_id = false;
    out->stub_output = 0.0;
    out->match_count = 0u;

    if (body_len > INFER_BODY_MAX_BYTES) {
        return INFER_ERR_TOO_LARGE;
    }
    if (!content_type_is_json(content_type, content_type_len)) {
        return INFER_ERR_CONTENT_TYPE;
    }
    if (body == NULL || body_len == 0u) {
        return INFER_ERR_MALFORMED;
    }

    /* Spec §4.2 compact key-order fast path (falls back on any deviation). */
    const char *end = body + body_len;
    if (__builtin_expect(body_len >= 80u && memcmp(body, "{\"request_id\":\"", 15u) == 0, 1)) {
        const char *p = body + 14;
        bytes_view_t rid_raw = {NULL, 0u};
        size_t rid_dec = 0u;
        bool rid_esc = false;
        bytes_view_t fam_raw = {NULL, 0u};
        size_t fam_dec = 0u;
        bool fam_esc = false;
        bytes_view_t ver_raw = {NULL, 0u};
        size_t ver_dec = 0u;
        bool ver_esc = false;
        uint64_t eid_key = 0u;

        if (scan_json_string_ptr(body, end, &p, &rid_raw, &rid_dec, &rid_esc) &&
            (size_t)(end - p) >= 17u && memcmp(p, ",\"model_family\":\"", 17u) == 0) {
            p += 16;
            if (scan_json_string_ptr(body, end, &p, &fam_raw, &fam_dec, &fam_esc) &&
                (size_t)(end - p) >= 18u && memcmp(p, ",\"model_version\":\"", 18u) == 0) {
                p += 17;
                if (scan_json_string_ptr(body, end, &p, &ver_raw, &ver_dec, &ver_esc) &&
                    (size_t)(end - p) >= 31u && memcmp(p, ",\"entity_id\":\"", 14u) == 0) {
                    const char *ver_end = p;
                    p += 14;
                    bytes_view_t eid_v = {p, 16u};
                    if (p[16] == '"' && parse_entity_hex(eid_v, 16u, false, &eid_key)) {
                        p += 17;
                        if ((size_t)(end - p) >= 13u && memcmp(p, ",\"features\":{", 13u) == 0) {
                            p += 12;
                            size_t fpos = (size_t)(p - body);
                            bool features_is_obj = false;
                            bool features_val_err = false;
                            if (!parse_infer_features(body, body_len, &fpos, manifest, out,
                                                      &features_is_obj, &features_val_err)) {
                                out->has_request_id = false;
                                return INFER_ERR_MALFORMED;
                            }
                            if (fpos + 1u == body_len && body[fpos] == '}') {
                                out->has_request_id = true;
                                out->request_id_raw = rid_raw;
                                out->model_family_raw = fam_raw;
                                out->model_version_raw = ver_raw;
                                out->entity_key = eid_key;
                                size_t pref = (size_t)(ver_end - body);
                                out->ok_prefix_len = (pref <= (size_t)UINT16_MAX) ? (uint16_t)pref : 0u;
                                if (features_val_err) {
                                    return INFER_ERR_FEATURE_VALUE;
                                }
                                if (!lookup_manifest_route(manifest, fam_raw, fam_esc,
                                                           ver_raw, ver_esc)) {
                                    return INFER_ERR_MODEL;
                                }
                                sort_sink_matches(out);
                                return INFER_OK;
                            }
                            out->stub_output = 0.0;
                            out->match_count = 0u;
                        }
                    }
                }
            }
        }
    }

    size_t pos = 0u;
    skip_json_ws(body, body_len, &pos);
    if (pos >= body_len || body[pos] != '{') {
        return INFER_ERR_MALFORMED;
    }
    pos++;
    skip_json_ws(body, body_len, &pos);

    bool rid_is_str = false;
    bool fam_is_str = false;
    bool fam_has_esc = false;
    bytes_view_t fam_raw = {NULL, 0u};
    bool ver_is_str = false;
    bool ver_has_esc = false;
    bytes_view_t ver_raw = {NULL, 0u};
    bool eid_is_str = false;
    bool eid_valid_hex = false;
    uint64_t eid_key = 0u;
    bool features_is_obj = false;
    bool features_val_err = false;

    if (pos < body_len && body[pos] != '}') {
        for (;;) {
            skip_json_ws(body, body_len, &pos);
            bytes_view_t kraw;
            size_t kdec = 0u;
            bool kesc = false;
            if (!scan_json_string(body, body_len, &pos, &kraw, &kdec, &kesc)) {
                out->has_request_id = false;
                return INFER_ERR_MALFORMED;
            }

            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len || body[pos] != ':') {
                out->has_request_id = false;
                return INFER_ERR_MALFORMED;
            }
            pos++;
            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len) {
                out->has_request_id = false;
                return INFER_ERR_MALFORMED;
            }

            top_key_kind_t kind = classify_top_key(kraw, kdec, kesc);
            switch (kind) {
                case TOP_KEY_REQUEST_ID:
                    if (body[pos] == '"') {
                        bytes_view_t vraw;
                        size_t vdec = 0u;
                        bool vesc = false;
                        if (!scan_json_string(body, body_len, &pos, &vraw, &vdec, &vesc)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        rid_is_str = true;
                        out->request_id_raw = vraw;
                    } else {
                        if (!json_skip_value_request(body, body_len, &pos)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        rid_is_str = false;
                        out->body_base = body;
    out->request_id_raw.data = NULL;
                        out->request_id_raw.len = 0u;
                    }
                    break;

                case TOP_KEY_MODEL_FAMILY:
                    if (body[pos] == '"') {
                        bytes_view_t vraw;
                        size_t vdec = 0u;
                        bool vesc = false;
                        if (!scan_json_string(body, body_len, &pos, &vraw, &vdec, &vesc)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        fam_is_str = true;
                        fam_has_esc = vesc;
                        fam_raw = vraw;
                    } else {
                        if (!json_skip_value_request(body, body_len, &pos)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        fam_is_str = false;
                        fam_has_esc = false;
                        fam_raw.data = NULL;
                        fam_raw.len = 0u;
                    }
                    break;

                case TOP_KEY_MODEL_VERSION:
                    if (body[pos] == '"') {
                        bytes_view_t vraw;
                        size_t vdec = 0u;
                        bool vesc = false;
                        if (!scan_json_string(body, body_len, &pos, &vraw, &vdec, &vesc)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        ver_is_str = true;
                        ver_has_esc = vesc;
                        ver_raw = vraw;
                    } else {
                        if (!json_skip_value_request(body, body_len, &pos)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        ver_is_str = false;
                        ver_has_esc = false;
                        ver_raw.data = NULL;
                        ver_raw.len = 0u;
                    }
                    break;

                case TOP_KEY_ENTITY_ID:
                    if (body[pos] == '"') {
                        bytes_view_t vraw;
                        size_t vdec = 0u;
                        bool vesc = false;
                        if (!scan_json_string(body, body_len, &pos, &vraw, &vdec, &vesc)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        eid_is_str = true;
                        eid_valid_hex = parse_entity_hex(vraw, vdec, vesc, &eid_key);
                    } else {
                        if (!json_skip_value_request(body, body_len, &pos)) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        eid_is_str = false;
                        eid_valid_hex = false;
                        eid_key = 0u;
                    }
                    break;

                case TOP_KEY_FEATURES:
                    if (!parse_infer_features(body, body_len, &pos, manifest, out,
                                              &features_is_obj, &features_val_err)) {
                        out->has_request_id = false;
                        return INFER_ERR_MALFORMED;
                    }
                    break;

                case TOP_KEY_OTHER:
                default:
                    if (!json_skip_value_request(body, body_len, &pos)) {
                        out->has_request_id = false;
                        return INFER_ERR_MALFORMED;
                    }
                    break;
            }

            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len) {
                out->has_request_id = false;
                return INFER_ERR_MALFORMED;
            }
            if (body[pos] == ',') {
                pos++;
                continue;
            }
            if (body[pos] == '}') {
                pos++;
                break;
            }
            out->has_request_id = false;
            return INFER_ERR_MALFORMED;
        }
    } else {
        if (pos >= body_len) {
            out->has_request_id = false;
            return INFER_ERR_MALFORMED;
        }
        pos++;
    }

    skip_json_ws(body, body_len, &pos);
    if (pos != body_len) {
        out->has_request_id = false;
        return INFER_ERR_MALFORMED;
    }

    out->has_request_id = rid_is_str;
    out->model_family_raw = fam_raw;
    out->model_version_raw = ver_raw;
    out->entity_key = eid_key;

    if (!rid_is_str || !fam_is_str || !ver_is_str || !eid_is_str || !eid_valid_hex) {
        return INFER_ERR_ROUTING;
    }
    if (!features_is_obj) {
        return INFER_ERR_FEATURES;
    }
    if (features_val_err) {
        return INFER_ERR_FEATURE_VALUE;
    }
    if (!lookup_manifest_route(manifest, fam_raw, fam_has_esc, ver_raw, ver_has_esc)) {
        return INFER_ERR_MODEL;
    }

    sort_sink_matches(out);

    return INFER_OK;
}

const char *infer_err_message(infer_err_t err)
{
    switch (err) {
        case INFER_OK:
            return "";
        case INFER_ERR_TOO_LARGE:
            return "payload too large";
        case INFER_ERR_CONTENT_TYPE:
            return "unsupported content type";
        case INFER_ERR_MALFORMED:
            return "malformed JSON body";
        case INFER_ERR_ROUTING:
            return "invalid routing fields";
        case INFER_ERR_FEATURES:
            return "features must be an object";
        case INFER_ERR_FEATURE_VALUE:
            return "invalid feature value";
        case INFER_ERR_MODEL:
            return "model not found";
        case INFER_ERR_ENTITY:
            return "entity not found";
        case INFER_ERR_NOT_FOUND:
            return "not found";
        default:
            return "malformed JSON body";
    }
}

uint16_t infer_err_status(infer_err_t err)
{
    switch (err) {
        case INFER_OK:
            return 200u;
        case INFER_ERR_TOO_LARGE:
            return 413u;
        case INFER_ERR_CONTENT_TYPE:
        case INFER_ERR_MALFORMED:
        case INFER_ERR_ROUTING:
        case INFER_ERR_FEATURES:
        case INFER_ERR_FEATURE_VALUE:
            return 400u;
        case INFER_ERR_MODEL:
        case INFER_ERR_ENTITY:
        case INFER_ERR_NOT_FOUND:
            return 404u;
        default:
            return 400u;
    }
}

/* ------------------------------------------------------------------------- */
/* Fast IEEE-754 Exact Round-Trip Double Formatter (Grisu2 + snprintf fallb) */
/* ------------------------------------------------------------------------- */

typedef struct grisu_fp {
    uint64_t f;
    int e;
} grisu_fp_t;

static inline grisu_fp_t grisu_fp_sub(grisu_fp_t a, grisu_fp_t b)
{
    grisu_fp_t r;
    r.f = a.f - b.f;
    r.e = a.e;
    return r;
}

static inline grisu_fp_t grisu_fp_mul(grisu_fp_t a, grisu_fp_t b)
{
    uint64_t x0 = a.f & UINT64_C(0xffffffff);
    uint64_t x1 = a.f >> 32u;
    uint64_t y0 = b.f & UINT64_C(0xffffffff);
    uint64_t y1 = b.f >> 32u;
    uint64_t p00 = x0 * y0;
    uint64_t p01 = x0 * y1;
    uint64_t p10 = x1 * y0;
    uint64_t p11 = x1 * y1;
    uint64_t mid = (p00 >> 32u) + (p01 & UINT64_C(0xffffffff)) + (p10 & UINT64_C(0xffffffff));
    grisu_fp_t r;
    r.f = p11 + (p01 >> 32u) + (p10 >> 32u) + (mid >> 32u) + ((mid >> 31u) & 1u);
    r.e = a.e + b.e + 64;
    return r;
}

static void grisu_cached_pow(int e, grisu_fp_t *out_pow, int *out_k)
{
    static const uint64_t k_f[87] = {
        UINT64_C(0xfa8fd5a0081c0288), UINT64_C(0xbaaee17fa23ebf76), UINT64_C(0x8b16fb203055ac76),
        UINT64_C(0xcf42894a5dce35ea), UINT64_C(0x9a6bb0aa55653b2d), UINT64_C(0xe61acf033d1a45df),
        UINT64_C(0xab70fe17c79ac6ca), UINT64_C(0xff77b1fcbebcdc4f), UINT64_C(0xbe5691ef416bd60c),
        UINT64_C(0x8dd01fad907ffc3c), UINT64_C(0xd3515c2831559a83), UINT64_C(0x9d71ac8fada6c9b5),
        UINT64_C(0xea9c227723ee8bcb), UINT64_C(0xaecc49914078536d), UINT64_C(0x823c12795db6ce57),
        UINT64_C(0xc21094364dfb5637), UINT64_C(0x9096ea6f3848984f), UINT64_C(0xd77485cb25823ac7),
        UINT64_C(0xa086cfcd97bf97f4), UINT64_C(0xef340a98172aace5), UINT64_C(0xb23867fb2a35b28e),
        UINT64_C(0x84c8d4dfd2c63f3b), UINT64_C(0xc5dd44271ad3cdba), UINT64_C(0x936b9fcebb25c996),
        UINT64_C(0xdbac6c247d62a584), UINT64_C(0xa3ab66580d5fdaf6), UINT64_C(0xf3e2f893dec3f126),
        UINT64_C(0xb5b5ada8aaff80b8), UINT64_C(0x87625f056c7c4a8b), UINT64_C(0xc9bcff6034c13053),
        UINT64_C(0x964e858c91ba2655), UINT64_C(0xdff9772470297ebd), UINT64_C(0xa6dfbd9fb8e5b88f),
        UINT64_C(0xf8a95fcf88747d94), UINT64_C(0xb94470938fa89bcf), UINT64_C(0x8a08f0f8bf0f156b),
        UINT64_C(0xcdb02555653131b6), UINT64_C(0x993fe2c6d07b7fac), UINT64_C(0xe45c10c42a2b3b06),
        UINT64_C(0xaa242499697392d3), UINT64_C(0xfd87b5f28300ca0e), UINT64_C(0xbce5086492111aeb),
        UINT64_C(0x8cbccc096f5088cc), UINT64_C(0xd1b71758e219652c), UINT64_C(0x9c40000000000000),
        UINT64_C(0xe8d4a51000000000), UINT64_C(0xad78ebc5ac620000), UINT64_C(0x813f3978f8940984),
        UINT64_C(0xc097ce7bc90715b3), UINT64_C(0x8f7e32ce7bea5c70), UINT64_C(0xd5d238a4abe98068),
        UINT64_C(0x9f4f2726179a2245), UINT64_C(0xed63a231d4c4fb27), UINT64_C(0xb0de65388cc8ada8),
        UINT64_C(0x83c7088e1aab65db), UINT64_C(0xc45d1df942711d9a), UINT64_C(0x924d692ca61be758),
        UINT64_C(0xda01ee641a708dea), UINT64_C(0xa26da3999aef774a), UINT64_C(0xf209787bb47d6b85),
        UINT64_C(0xb454e4a179dd1877), UINT64_C(0x865b86925b9bc5c2), UINT64_C(0xc83553c5c8965d3d),
        UINT64_C(0x952ab45cfa97a0b3), UINT64_C(0xde469fbd99a05fe3), UINT64_C(0xa59bc234db398c25),
        UINT64_C(0xf6c69a72a3989f5c), UINT64_C(0xb7dcbf5354e9bece), UINT64_C(0x88fcf317f22241e2),
        UINT64_C(0xcc20ce9bd35c78a5), UINT64_C(0x98165af37b2153df), UINT64_C(0xe2a0b5dc971f303a),
        UINT64_C(0xa8d9d1535ce3b396), UINT64_C(0xfb9b7cd9a4a7443c), UINT64_C(0xbb764c4ca7a44410),
        UINT64_C(0x8bab8eefb6409c1a), UINT64_C(0xd01fef10a657842c), UINT64_C(0x9b10a4e5e9913129),
        UINT64_C(0xe7109bfba19c0c9d), UINT64_C(0xac2820d9623bf429), UINT64_C(0x80444b5e7aa7cf85),
        UINT64_C(0xbf21e44003acdd2d), UINT64_C(0x8e679c2f5e44ff8f), UINT64_C(0xd433179d9c8cb841),
        UINT64_C(0x9e19db92b4e31ba9), UINT64_C(0xeb96bf6ebadf77d9), UINT64_C(0xaf87023b9bf0ee6b)
    };
    static const int16_t k_e[87] = {
        -1220, -1193, -1166, -1140, -1113, -1087, -1060, -1034, -1007,  -980,
         -954,  -927,  -901,  -874,  -847,  -821,  -794,  -768,  -741,  -715,
         -688,  -661,  -635,  -608,  -582,  -555,  -529,  -502,  -475,  -449,
         -422,  -396,  -369,  -343,  -316,  -289,  -263,  -236,  -210,  -183,
         -157,  -130,  -103,   -77,   -50,   -24,     3,    30,    56,    83,
          109,   136,   162,   189,   216,   242,   269,   295,   322,   348,
          375,   402,   428,   455,   481,   508,   534,   561,   588,   614,
          641,   667,   694,   720,   747,   774,   800,   827,   853,   880,
          907,   933,   960,   986,  1013,  1039,  1066
    };
    /* index = ceil(((-61 - e) * log10(2) + 347) / 8), log10(2) ~ 78913 / 262144 */
    int scaled = (-61 - e) * 78913;
    int dk = ((scaled >= 0) ? ((scaled + 262143) / 262144) : (scaled / 262144)) + 347;
    int idx = (dk + 7) / 8;
    if (idx < 0) {
        idx = 0;
    } else if (idx > 86) {
        idx = 86;
    }
    while (idx < 86 && (e + (int)k_e[idx] + 64) < -60) {
        idx++;
    }
    while (idx > 0 && (e + (int)k_e[idx] + 64) > -32) {
        idx--;
    }
    *out_k = -(idx * 8 - 348);
    out_pow->f = k_f[idx];
    out_pow->e = (int)k_e[idx];
}

static bool grisu2_round(char *buf, int len, uint64_t delta, uint64_t rest,
                         uint64_t ten_kappa, uint64_t wp_w)
{
    while (rest < wp_w && delta - rest >= ten_kappa &&
           (rest + ten_kappa < wp_w || wp_w - rest > rest + ten_kappa - wp_w)) {
        buf[len - 1]--;
        rest += ten_kappa;
    }
    /* Succeed only when strictly outside the rounding ambiguity window. */
    if (rest < wp_w && delta - rest >= ten_kappa &&
        (rest + ten_kappa < wp_w || wp_w - rest >= rest + ten_kappa - wp_w)) {
        return false;
    }
    return (rest >= 2u && (delta - rest) >= 2u);
}

static bool grisu2_digit_gen(grisu_fp_t W, grisu_fp_t Mp, uint64_t delta,
                             char *buf, int *out_len, int *out_K)
{
    static const uint32_t k_p10_32[10] = {
        1u, 10u, 100u, 1000u, 10000u, 100000u, 1000000u, 10000000u, 100000000u, 1000000000u
    };
    grisu_fp_t one;
    unsigned int neg_e = (unsigned int)(-Mp.e);
    one.f = UINT64_C(1) << neg_e;
    one.e = Mp.e;
    grisu_fp_t wp_w = grisu_fp_sub(Mp, W);
    uint32_t p1 = (uint32_t)(Mp.f >> neg_e);
    uint64_t p2 = Mp.f & (one.f - 1u);
    int len = 0;

    int kappa;
    if (p1 < 100000u) {
        if (p1 < 100u) {
            kappa = (p1 < 10u) ? 1 : 2;
        } else if (p1 < 10000u) {
            kappa = (p1 < 1000u) ? 3 : 4;
        } else {
            kappa = 5;
        }
    } else if (p1 < 100000000u) {
        if (p1 < 10000000u) {
            kappa = (p1 < 1000000u) ? 6 : 7;
        } else {
            kappa = 8;
        }
    } else {
        kappa = (p1 < 1000000000u) ? 9 : 10;
    }

    while (kappa > 0) {
        uint32_t div = k_p10_32[kappa - 1];
        uint32_t d = 0u;
        switch (kappa) {
            case 10: d = p1 / 1000000000u; p1 %= 1000000000u; break;
            case 9:  d = p1 / 100000000u;  p1 %= 100000000u;  break;
            case 8:  d = p1 / 10000000u;   p1 %= 10000000u;   break;
            case 7:  d = p1 / 1000000u;    p1 %= 1000000u;    break;
            case 6:  d = p1 / 100000u;     p1 %= 100000u;     break;
            case 5:  d = p1 / 10000u;      p1 %= 10000u;      break;
            case 4:  d = p1 / 1000u;       p1 %= 1000u;       break;
            case 3:  d = p1 / 100u;        p1 %= 100u;        break;
            case 2:  d = p1 / 10u;         p1 %= 10u;         break;
            case 1:  d = p1;               p1 = 0u;           break;
            default: d = 0u; break;
        }
        if (d != 0u || len != 0) {
            buf[len++] = (char)('0' + (int)d);
        }
        kappa--;
        uint64_t tmp = ((uint64_t)p1 << neg_e) + p2;
        if (tmp <= delta) {
            *out_K += kappa;
            *out_len = len;
            return grisu2_round(buf, len, delta, tmp,
                                (uint64_t)div << neg_e, wp_w.f);
        }
    }

    for (;;) {
        p2 *= 10u;
        delta *= 10u;
        wp_w.f *= 10u;
        uint32_t d = (uint32_t)(p2 >> neg_e);
        if (d != 0u || len != 0) {
            buf[len++] = (char)('0' + (int)d);
        }
        p2 &= one.f - 1u;
        kappa--;
        if (p2 < delta) {
            *out_K += kappa;
            *out_len = len;
            return grisu2_round(buf, len, delta, p2, one.f, wp_w.f);
        }
    }
}

static size_t format_u64_fast(char *dst, uint64_t v)
{
    char tmp[24];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    for (size_t i = 0u; i < n; i++) {
        dst[i] = tmp[n - 1u - i];
    }
    return n;
}

size_t format_double_fast(char *dst, size_t cap, double val)
{
    if (cap == 0u) {
        return 0u;
    }
    if (!isfinite(val)) {
        val = 0.0;
    }
    if (__builtin_expect(cap < 32u, 0)) {
        char tmp[32];
        size_t tn = format_double_fast(tmp, sizeof(tmp), val);
        if (tn >= cap) {
            return 0u;
        }
        (void)memcpy(dst, tmp, tn);
        dst[tn] = '\0';
        return tn;
    }
    if (val == 0.0) {
        dst[0] = '0';
        return 1u;
    }

    uint64_t bits = 0u;
    (void)memcpy(&bits, &val, sizeof(bits));
    bool neg = (bits >> 63u) != 0u;
    uint64_t abs_bits = bits & UINT64_C(0x7fffffffffffffff);
    uint32_t raw_exp = (uint32_t)(abs_bits >> 52u);
    uint64_t raw_sig = abs_bits & UINT64_C(0x000fffffffffffff);

    /* Fast path for exact integers in [-9e15, +9e15]. */
    double abs_v = neg ? -val : val;
    if (abs_v < 9007199254740992.0) {
        uint64_t iv = (uint64_t)abs_v;
        if ((double)iv == abs_v) {
            size_t p = 0u;
            if (neg) {
                dst[p++] = '-';
            }
            p += format_u64_fast(dst + p, iv);
            return p;
        }
    }

    /* Grisu2 exact shortest round-trip for normal finite doubles. */
    if (raw_exp != 0u && raw_exp != 0x7ffu) {
        grisu_fp_t w;
        w.f = raw_sig | UINT64_C(0x0010000000000000);
        w.e = (int)raw_exp - 1075;

        grisu_fp_t mp;
        mp.f = (w.f << 1u) + 1u;
        mp.e = w.e - 1;
        unsigned int norm_shift = (unsigned int)__builtin_clzll(mp.f);
        mp.f <<= norm_shift;
        mp.e -= (int)norm_shift;

        grisu_fp_t mm;
        if (raw_sig == 0u && raw_exp > 1u) {
            mm.f = (w.f << 2u) - 1u;
            mm.e = w.e - 2;
        } else {
            mm.f = (w.f << 1u) - 1u;
            mm.e = w.e - 1;
        }
        mm.f <<= (unsigned int)(mm.e - mp.e);
        mm.e = mp.e;

        grisu_fp_t wn;
        wn.f = w.f << (unsigned int)(w.e - mp.e);
        wn.e = mp.e;
        grisu_fp_t c_mk;
        int K = 0;
        grisu_cached_pow(mp.e, &c_mk, &K);

        grisu_fp_t W = grisu_fp_mul(wn, c_mk);
        grisu_fp_t Mp = grisu_fp_mul(mp, c_mk);
        grisu_fp_t Mm = grisu_fp_mul(mm, c_mk);
        Mp.f -= 1u;
        Mm.f += 1u;

        char digits[32];
        int dlen = 0;
        if (Mp.e >= -60 && Mp.e <= -32 && Mp.f > Mm.f &&
            grisu2_digit_gen(W, Mp, Mp.f - Mm.f, digits, &dlen, &K) &&
            dlen > 0 && dlen <= 20) {
            int kk = dlen + K; /* decimal point position relative to digits[0] */
            size_t p = 0u;
            if (neg) {
                dst[p++] = '-';
            }
            if (dlen <= kk && kk <= 16) {
                (void)memcpy(dst + p, digits, (size_t)dlen);
                p += (size_t)dlen;
                for (int z = dlen; z < kk; z++) {
                    dst[p++] = '0';
                }
                return p;
            }
            if (kk > 0 && kk < dlen) {
                (void)memcpy(dst + p, digits, (size_t)kk);
                p += (size_t)kk;
                dst[p++] = '.';
                (void)memcpy(dst + p, digits + kk, (size_t)(dlen - kk));
                p += (size_t)(dlen - kk);
                return p;
            }
            if (kk > -4 && kk <= 0) {
                dst[p++] = '0';
                dst[p++] = '.';
                for (int z = 0; z < -kk; z++) {
                    dst[p++] = '0';
                }
                (void)memcpy(dst + p, digits, (size_t)dlen);
                p += (size_t)dlen;
                return p;
            }
            /* Scientific notation: d[0](.d[1..])e[+-]exp */
            dst[p++] = digits[0];
            if (dlen > 1) {
                dst[p++] = '.';
                (void)memcpy(dst + p, digits + 1, (size_t)(dlen - 1));
                p += (size_t)(dlen - 1);
            }
            dst[p++] = 'e';
            int exp_val = kk - 1;
            if (exp_val < 0) {
                dst[p++] = '-';
                exp_val = -exp_val;
            } else {
                dst[p++] = '+';
            }
            p += format_u64_fast(dst + p, (uint64_t)(unsigned int)exp_val);
            return p;
        }
    }

    int n = snprintf(dst, cap, "%.17g", val);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0u;
}

static inline size_t copy_ok_prefix(char *dst, const parsed_request_t *req)
{
    if (__builtin_expect(req->ok_prefix_len > 0u && req->body_base != NULL, 1)) {
        static const char k_out[] = ",\"output\":";
        size_t plen = (size_t)req->ok_prefix_len;
        (void)memcpy(dst, req->body_base, plen);
        (void)memcpy(dst + plen, k_out, sizeof(k_out) - 1u);
        return plen + (sizeof(k_out) - 1u);
    }

    static const char k_p1[] = "{\"request_id\":\"";
    static const char k_p2[] = "\",\"model_family\":\"";
    static const char k_p3[] = "\",\"model_version\":\"";
    static const char k_p4[] = "\",\"output\":";

    size_t rid_len = (req->request_id_raw.data != NULL) ? req->request_id_raw.len : 0u;
    size_t fam_len = (req->model_family_raw.data != NULL) ? req->model_family_raw.len : 0u;
    size_t ver_len = (req->model_version_raw.data != NULL) ? req->model_version_raw.len : 0u;

    size_t pos = 0u;
    (void)memcpy(dst + pos, k_p1, sizeof(k_p1) - 1u);
    pos += sizeof(k_p1) - 1u;
    if (rid_len > 0u) {
        (void)memcpy(dst + pos, req->request_id_raw.data, rid_len);
        pos += rid_len;
    }
    (void)memcpy(dst + pos, k_p2, sizeof(k_p2) - 1u);
    pos += sizeof(k_p2) - 1u;
    if (fam_len > 0u) {
        (void)memcpy(dst + pos, req->model_family_raw.data, fam_len);
        pos += fam_len;
    }
    (void)memcpy(dst + pos, k_p3, sizeof(k_p3) - 1u);
    pos += sizeof(k_p3) - 1u;
    if (ver_len > 0u) {
        (void)memcpy(dst + pos, req->model_version_raw.data, ver_len);
        pos += ver_len;
    }
    (void)memcpy(dst + pos, k_p4, sizeof(k_p4) - 1u);
    pos += sizeof(k_p4) - 1u;
    return pos;
}

size_t format_infer_ok_json(char *dst, size_t cap, const parsed_request_t *req, double entity_score)
{
    if (dst == NULL || cap == 0u || req == NULL) {
        return 0u;
    }

    double out_val = (req->stub_output == 0.0) ? 0.0 : req->stub_output;
    double ent_val = (entity_score == 0.0) ? 0.0 : entity_score;

    static const char k_p5[] = ",\"entity_score\":";
    size_t rid_len = (req->request_id_raw.data != NULL) ? req->request_id_raw.len : 0u;
    size_t fam_len = (req->model_family_raw.data != NULL) ? req->model_family_raw.len : 0u;
    size_t ver_len = (req->model_version_raw.data != NULL) ? req->model_version_raw.len : 0u;
    size_t fixed = 67u; /* len(prefix) + len(",\"entity_score\":") + len("}") */

    if (__builtin_expect(cap >= fixed + rid_len + fam_len + ver_len + 128u, 1)) {
        size_t pos = copy_ok_prefix(dst, req);
        size_t out_len = format_double_fast(dst + pos, cap - pos, out_val);
        if (out_len == 0u) {
            return 0u;
        }
        pos += out_len;
        (void)memcpy(dst + pos, k_p5, sizeof(k_p5) - 1u);
        pos += sizeof(k_p5) - 1u;
        size_t ent_len = format_double_fast(dst + pos, cap - pos, ent_val);
        if (ent_len == 0u) {
            return 0u;
        }
        pos += ent_len;
        dst[pos++] = '}';
        dst[pos] = '\0';
        return pos;
    }

    char out_buf[64];
    char ent_buf[64];
    size_t out_len = format_double_fast(out_buf, sizeof(out_buf), out_val);
    size_t ent_len = format_double_fast(ent_buf, sizeof(ent_buf), ent_val);
    if (out_len == 0u || ent_len == 0u) {
        return 0u;
    }

    size_t total = fixed + rid_len + fam_len + ver_len + out_len + ent_len;
    if (total + 1u > cap) {
        return 0u;
    }

    size_t pos = copy_ok_prefix(dst, req);
    (void)memcpy(dst + pos, out_buf, out_len);
    pos += out_len;
    (void)memcpy(dst + pos, k_p5, sizeof(k_p5) - 1u);
    pos += sizeof(k_p5) - 1u;
    (void)memcpy(dst + pos, ent_buf, ent_len);
    pos += ent_len;
    dst[pos++] = '}';
    dst[pos] = '\0';
    return pos;
}

size_t format_infer_err_json(char *dst,
                             size_t cap,
                             bool has_request_id,
                             bytes_view_t request_id_raw,
                             infer_err_t err)
{
    if (dst == NULL || cap == 0u) {
        return 0u;
    }

    const char *msg = infer_err_message(err);
    size_t msg_len = strlen(msg);

    if (has_request_id) {
        static const char k_p1[] = "{\"request_id\":\"";
        static const char k_p2[] = "\",\"error\":\"";
        static const char k_p3[] = "\"}";

        size_t rid_len = (request_id_raw.data != NULL) ? request_id_raw.len : 0u;
        size_t total = (sizeof(k_p1) - 1u) + rid_len +
                       (sizeof(k_p2) - 1u) + msg_len +
                       (sizeof(k_p3) - 1u);
        if (total + 1u > cap) {
            return 0u;
        }

        size_t pos = 0u;
        (void)memcpy(dst + pos, k_p1, sizeof(k_p1) - 1u);
        pos += sizeof(k_p1) - 1u;
        if (rid_len > 0u) {
            (void)memcpy(dst + pos, request_id_raw.data, rid_len);
            pos += rid_len;
        }
        (void)memcpy(dst + pos, k_p2, sizeof(k_p2) - 1u);
        pos += sizeof(k_p2) - 1u;
        (void)memcpy(dst + pos, msg, msg_len);
        pos += msg_len;
        (void)memcpy(dst + pos, k_p3, sizeof(k_p3) - 1u);
        pos += sizeof(k_p3) - 1u;
        dst[pos] = '\0';
        return pos;
    }

    static const char k_null_p1[] = "{\"request_id\":null,\"error\":\"";
    static const char k_null_p2[] = "\"}";
    size_t total = (sizeof(k_null_p1) - 1u) + msg_len + (sizeof(k_null_p2) - 1u);
    if (total + 1u > cap) {
        return 0u;
    }

    size_t pos = 0u;
    (void)memcpy(dst + pos, k_null_p1, sizeof(k_null_p1) - 1u);
    pos += sizeof(k_null_p1) - 1u;
    (void)memcpy(dst + pos, msg, msg_len);
    pos += msg_len;
    (void)memcpy(dst + pos, k_null_p2, sizeof(k_null_p2) - 1u);
    pos += sizeof(k_null_p2) - 1u;
    dst[pos] = '\0';
    return pos;
}

static uint32_t manifest_find_route_index(const manifest_t *m,
                                          bytes_view_t fam_raw,
                                          bool fam_esc,
                                          bytes_view_t ver_raw,
                                          bool ver_esc)
{
    if (m == NULL) {
        return UINT32_MAX;
    }
    char fam_dec[DECODE_STACK_CAP];
    char ver_dec[DECODE_STACK_CAP];
    bytes_view_t fam = fam_raw;
    bytes_view_t ver = ver_raw;

    if (__builtin_expect(fam_esc, 0)) {
        size_t fl = 0u;
        if (!decode_json_string(fam_raw.data, fam_raw.len, fam_dec, sizeof(fam_dec), &fl)) {
            return UINT32_MAX;
        }
        fam.data = fam_dec;
        fam.len = fl;
    }
    if (__builtin_expect(ver_esc, 0)) {
        size_t vl = 0u;
        if (!decode_json_string(ver_raw.data, ver_raw.len, ver_dec, sizeof(ver_dec), &vl)) {
            return UINT32_MAX;
        }
        ver.data = ver_dec;
        ver.len = vl;
    }

    uint64_t h = hash_route(fam, ver);
    size_t bucket = (size_t)(h & (MANIFEST_HASH_BUCKETS - 1u));
    int16_t idx = m->route_buckets[bucket];
    while (idx >= 0) {
        if (m->route_hashes[idx] == h &&
            m->models[idx].family.len == fam.len &&
            m->models[idx].version.len == ver.len &&
            (fam.len == 0u || memcmp(m->models[idx].family.data, fam.data, fam.len) == 0) &&
            (ver.len == 0u || memcmp(m->models[idx].version.data, ver.data, ver.len) == 0)) {
            return m->models[idx].model_index;
        }
        idx = m->route_next[idx];
    }
    return UINT32_MAX;
}

infer_err_t parse_infer_request_phase2(const char *body,
                                       size_t body_len,
                                       const char *content_type,
                                       size_t content_type_len,
                                       const manifest_t *manifest,
                                       parsed_phase2_request_t *out)
{
    if (out == NULL) {
        return INFER_ERR_MALFORMED;
    }
    (void)memset(out, 0, sizeof(*out));
    out->model_index = UINT32_MAX;

    if (body_len > INFER_BODY_MAX_BYTES) {
        return INFER_ERR_TOO_LARGE;
    }
    if (!content_type_is_json(content_type, content_type_len)) {
        return INFER_ERR_CONTENT_TYPE;
    }
    if (body == NULL || body_len == 0u) {
        return INFER_ERR_MALFORMED;
    }

    const char *end = body + body_len;

    const char *trim_end = end;
    while (trim_end > body && (trim_end[-1] == ' ' || trim_end[-1] == '\n' ||
                               trim_end[-1] == '\r' || trim_end[-1] == '\t')) {
        trim_end--;
    }
    size_t trim_len = (size_t)(trim_end - body);

    /* Compact Phase 2 §6.1 fast path:
     * {"request_id":"...","model_family":"...","model_version":"...","features":{...}} */
    if (__builtin_expect(trim_len >= 64u && memcmp(body, "{\"request_id\":\"", 15u) == 0, 1)) {
        const char *p = body + 14;
        bytes_view_t rid_raw = {NULL, 0u};
        size_t rid_dec = 0u;
        bool rid_esc = false;
        bytes_view_t fam_raw = {NULL, 0u};
        size_t fam_dec = 0u;
        bool fam_esc = false;
        bytes_view_t ver_raw = {NULL, 0u};
        size_t ver_dec = 0u;
        bool ver_esc = false;

        if (scan_json_string_ptr(body, trim_end, &p, &rid_raw, &rid_dec, &rid_esc) &&
            (size_t)(trim_end - p) >= 17u && memcmp(p, ",\"model_family\":\"", 17u) == 0) {
            p += 16;
            if (scan_json_string_ptr(body, trim_end, &p, &fam_raw, &fam_dec, &fam_esc) &&
                (size_t)(trim_end - p) >= 18u && memcmp(p, ",\"model_version\":\"", 18u) == 0) {
                p += 17;
                if (scan_json_string_ptr(body, trim_end, &p, &ver_raw, &ver_dec, &ver_esc) &&
                    (size_t)(trim_end - p) >= 13u && memcmp(p, ",\"features\":{", 13u) == 0 &&
                    trim_end[-1] == '}' && trim_end[-2] == '}') {
                    const char *ver_end = p;
                    const char *feat_start = p + 12;
                    size_t feat_len = (size_t)((trim_end - 1) - feat_start);
                    uint32_t midx = manifest_find_route_index(manifest, fam_raw, fam_esc, ver_raw, ver_esc);
                    if (midx != UINT32_MAX) {
                        size_t pref = (size_t)(ver_end - body);
                        out->body_base = body;
                        out->ok_prefix_len = (pref <= (size_t)UINT16_MAX) ? (uint16_t)pref : 0u;
                        out->request_id_raw = rid_raw;
                        out->has_request_id = true;
                        out->model_family_raw = fam_raw;
                        out->model_version_raw = ver_raw;
                        out->features_obj_raw.data = feat_start;
                        out->features_obj_raw.len = feat_len;
                        out->model_index = midx;
                        out->fast_path = true;
                        return INFER_OK;
                    }
                    /* Unknown model on fast path: fall through to general parser for §6.3 validation. */
                }
            }
        }
    }

    return parse_infer_request_phase2_general(body, body_len, content_type, content_type_len, manifest, out);
}

infer_err_t parse_infer_request_phase2_general(const char *body,
                                               size_t body_len,
                                               const char *content_type,
                                               size_t content_type_len,
                                               const manifest_t *manifest,
                                               parsed_phase2_request_t *out)
{
    if (out == NULL) {
        return INFER_ERR_MALFORMED;
    }
    (void)memset(out, 0, sizeof(*out));
    out->model_index = UINT32_MAX;

    if (body_len > INFER_BODY_MAX_BYTES) {
        return INFER_ERR_TOO_LARGE;
    }
    if (!content_type_is_json(content_type, content_type_len)) {
        return INFER_ERR_CONTENT_TYPE;
    }
    if (body == NULL || body_len == 0u) {
        return INFER_ERR_MALFORMED;
    }

    /* General fallback for arbitrary key order / whitespace / extra keys / validation errors. */
    size_t pos = 0u;
    skip_json_ws(body, body_len, &pos);
    if (pos >= body_len || body[pos] != '{') {
        return INFER_ERR_MALFORMED;
    }
    pos++;
    skip_json_ws(body, body_len, &pos);

    bool seen_rid = false;
    bool seen_fam = false;
    bool seen_ver = false;
    bool seen_feat = false;
    bool routing_bad = false;
    bool feat_is_obj = false;
    bool fam_esc = false;
    bool ver_esc = false;

    if (pos < body_len && body[pos] != '}') {
        for (;;) {
            skip_json_ws(body, body_len, &pos);
            bytes_view_t kraw = {NULL, 0u};
            size_t kdec = 0u;
            bool kesc = false;
            if (!scan_json_string(body, body_len, &pos, &kraw, &kdec, &kesc)) {
                return INFER_ERR_MALFORMED;
            }
            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len || body[pos] != ':') {
                return INFER_ERR_MALFORMED;
            }
            pos++;
            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len) {
                return INFER_ERR_MALFORMED;
            }

            top_key_kind_t kind = classify_top_key(kraw, kdec, kesc);
            if (kind == TOP_KEY_REQUEST_ID) {
                if (body[pos] == '"') {
                    bytes_view_t vr;
                    size_t vd = 0u;
                    bool ve = false;
                    if (!scan_json_string(body, body_len, &pos, &vr, &vd, &ve)) {
                        return INFER_ERR_MALFORMED;
                    }
                    out->request_id_raw = vr;
                    out->has_request_id = true;
                    seen_rid = true;
                } else {
                    if (!json_skip_value_request(body, body_len, &pos)) {
                        return INFER_ERR_MALFORMED;
                    }
                    routing_bad = true;
                }
            } else if (kind == TOP_KEY_MODEL_FAMILY) {
                if (body[pos] == '"') {
                    bytes_view_t vr;
                    size_t vd = 0u;
                    if (!scan_json_string(body, body_len, &pos, &vr, &vd, &fam_esc)) {
                        return INFER_ERR_MALFORMED;
                    }
                    out->model_family_raw = vr;
                    seen_fam = true;
                } else {
                    if (!json_skip_value_request(body, body_len, &pos)) {
                        return INFER_ERR_MALFORMED;
                    }
                    routing_bad = true;
                }
            } else if (kind == TOP_KEY_MODEL_VERSION) {
                if (body[pos] == '"') {
                    bytes_view_t vr;
                    size_t vd = 0u;
                    if (!scan_json_string(body, body_len, &pos, &vr, &vd, &ver_esc)) {
                        return INFER_ERR_MALFORMED;
                    }
                    out->model_version_raw = vr;
                    seen_ver = true;
                } else {
                    if (!json_skip_value_request(body, body_len, &pos)) {
                        return INFER_ERR_MALFORMED;
                    }
                    routing_bad = true;
                }
            } else if (kind == TOP_KEY_FEATURES) {
                size_t fstart = pos;
                bool is_obj = (body[pos] == '{');
                if (!json_skip_value_request(body, body_len, &pos)) {
                    return INFER_ERR_MALFORMED;
                }
                seen_feat = true;
                feat_is_obj = is_obj;
                if (is_obj) {
                    out->features_obj_raw.data = body + fstart;
                    out->features_obj_raw.len = pos - fstart;
                }
            } else {
                if (!json_skip_value_request(body, body_len, &pos)) {
                    return INFER_ERR_MALFORMED;
                }
            }

            skip_json_ws(body, body_len, &pos);
            if (pos >= body_len) {
                return INFER_ERR_MALFORMED;
            }
            if (body[pos] == ',') {
                pos++;
                continue;
            }
            if (body[pos] == '}') {
                pos++;
                break;
            }
            return INFER_ERR_MALFORMED;
        }
    } else if (pos < body_len) {
        pos++;
    } else {
        return INFER_ERR_MALFORMED;
    }

    skip_json_ws(body, body_len, &pos);
    if (pos != body_len) {
        return INFER_ERR_MALFORMED;
    }
    if (routing_bad || !seen_rid || !seen_fam || !seen_ver) {
        return INFER_ERR_ROUTING;
    }
    if (!seen_feat || !feat_is_obj) {
        return INFER_ERR_FEATURES;
    }
    uint32_t midx = manifest_find_route_index(manifest, out->model_family_raw, fam_esc,
                                              out->model_version_raw, ver_esc);
    if (midx == UINT32_MAX) {
        return INFER_ERR_MODEL;
    }
    out->model_index = midx;
    return INFER_OK;
}
