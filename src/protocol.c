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
    while (i < len && is_json_ws((unsigned char)buf[i])) {
        i++;
    }
    *pos = i;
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

static bool scan_json_string(const char *buf,
                             size_t len,
                             size_t *pos,
                             bytes_view_t *raw_out,
                             size_t *decoded_len_out,
                             bool *has_escapes_out)
{
    size_t i = *pos;
    if (i >= len || buf[i] != '"') {
        return false;
    }
    i++;
    size_t start = i;
    size_t dec_len = 0u;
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

static double eval_long_json_number(const char *s, size_t n)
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
    for (size_t i = 0u; i < MANIFEST_HASH_BUCKETS; i++) {
        m->sink_buckets[i] = -1;
    }
    for (size_t i = 0u; i < MANIFEST_MAX_SINKS; i++) {
        m->sink_next[i] = -1;
        m->sink_hashes[i] = 0u;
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

        uint64_t h = fnv1a_update(fnv1a_init(), feat_v.data, feat_v.len);
        out->sink_hashes[idx] = h;
        size_t bucket = (size_t)(h & (MANIFEST_HASH_BUCKETS - 1u));
        out->sink_next[idx] = out->sink_buckets[bucket];
        out->sink_buckets[bucket] = (int16_t)idx;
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

    return 0;
}

static bool content_type_is_json(const char *ct, size_t ct_len)
{
    if (ct == NULL) {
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
        unsigned char c = (unsigned char)s[i];
        uint64_t nib = 0u;
        if (c >= (unsigned char)'0' && c <= (unsigned char)'9') {
            nib = (uint64_t)(c - (unsigned char)'0');
        } else if (c >= (unsigned char)'a' && c <= (unsigned char)'f') {
            nib = 10u + (uint64_t)(c - (unsigned char)'a');
        } else {
            return false;
        }
        key = (key << 4u) | nib;
    }
    *key_out = key;
    return true;
}

static void match_sink_rules(const manifest_t *manifest,
                             bytes_view_t fkey_raw,
                             size_t fkey_dec_len,
                             bool fkey_has_esc,
                             double val,
                             bytes_view_t num_raw,
                             parsed_request_t *out,
                             int16_t *rule_slot)
{
    char dec_buf[DECODE_STACK_CAP];
    const char *fname = fkey_raw.data;
    size_t flen = fkey_raw.len;

    if (fkey_has_esc) {
        if (fkey_dec_len > sizeof(dec_buf)) {
            return;
        }
        size_t out_len = 0u;
        if (!decode_json_string(fkey_raw.data, fkey_raw.len, dec_buf, sizeof(dec_buf), &out_len)) {
            return;
        }
        fname = dec_buf;
        flen = out_len;
    }

    uint64_t h = fnv1a_update(fnv1a_init(), fname, flen);
    size_t bucket = (size_t)(h & (MANIFEST_HASH_BUCKETS - 1u));
    int16_t idx = manifest->sink_buckets[bucket];

    while (idx >= 0) {
        const sink_rule_t *rule = &manifest->sinks[idx];
        if (manifest->sink_hashes[idx] == h &&
            rule->feature.len == flen &&
            (flen == 0u || memcmp(rule->feature.data, fname, flen) == 0) &&
            rule->min_val <= val && val < rule->max_val) {
            int16_t existing = rule_slot[idx];
            if (existing >= 0) {
                out->matches[existing].raw_value = num_raw;
            } else if (out->match_count < REQUEST_MAX_SINK_MATCHES) {
                size_t m_idx = out->match_count++;
                out->matches[m_idx].sink_idx = rule->sink_idx;
                out->matches[m_idx].rule_idx = rule->rule_idx;
                out->matches[m_idx].raw_value = num_raw;
                rule_slot[idx] = (int16_t)m_idx;
            }
        }
        idx = manifest->sink_next[idx];
    }
}

static bool parse_infer_features(const char *buf,
                                 size_t len,
                                 size_t *pos,
                                 const manifest_t *manifest,
                                 uint8_t *jstack,
                                 size_t jstack_cap,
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
        return json_skip_value_iter(buf, len, pos, jstack, jstack_cap);
    }

    *features_is_obj = true;
    (*pos)++;
    skip_json_ws(buf, len, pos);
    if (*pos < len && buf[*pos] == '}') {
        (*pos)++;
        return true;
    }

    int16_t rule_slot[MANIFEST_MAX_SINKS];
    bool check_sinks = (manifest != NULL && manifest->has_sinks != 0u);
    if (check_sinks) {
        for (size_t i = 0u; i < MANIFEST_MAX_SINKS; i++) {
            rule_slot[i] = -1;
        }
    }

    for (;;) {
        skip_json_ws(buf, len, pos);
        bytes_view_t fkey_raw;
        size_t fkey_dec_len = 0u;
        bool fkey_has_esc = false;
        if (!scan_json_string(buf, len, pos, &fkey_raw, &fkey_dec_len, &fkey_has_esc)) {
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

        char vc = buf[*pos];
        if (vc == '"') {
            bytes_view_t fval_raw;
            size_t fval_dec_len = 0u;
            bool fval_has_esc = false;
            if (!scan_json_string(buf, len, pos, &fval_raw, &fval_dec_len, &fval_has_esc)) {
                return false;
            }
            out->stub_output += (double)fval_dec_len;
        } else if (vc == '-' || (vc >= '0' && vc <= '9')) {
            bytes_view_t num_raw;
            if (!scan_json_number(buf, len, pos, &num_raw)) {
                return false;
            }
            double val = eval_json_number(num_raw.data, num_raw.len);
            if (!isfinite(val)) {
                *features_val_err = true;
            } else {
                out->stub_output += val;
                if (check_sinks) {
                    match_sink_rules(manifest, fkey_raw, fkey_dec_len, fkey_has_esc,
                                     val, num_raw, out, rule_slot);
                }
            }
        } else if (vc == 'n') {
            if (*pos + 4u > len || memcmp(buf + *pos, "null", 4u) != 0) {
                return false;
            }
            *pos += 4u;
        } else if (vc == 't' || vc == 'f') {
            if (!scan_json_primitive(buf, len, pos)) {
                return false;
            }
            *features_val_err = true;
        } else if (vc == '{' || vc == '[') {
            if (!json_skip_value_iter(buf, len, pos, jstack, jstack_cap)) {
                return false;
            }
            *features_val_err = true;
        } else {
            return false;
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

    return true;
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

    out->request_id_raw.data = NULL;
    out->request_id_raw.len = 0u;
    out->model_family_raw.data = NULL;
    out->model_family_raw.len = 0u;
    out->model_version_raw.data = NULL;
    out->model_version_raw.len = 0u;
    out->entity_key = 0u;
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

    uint8_t jstack[JSTACK_CAP_REQUEST];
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
                        if (!json_skip_value_iter(body, body_len, &pos, jstack, sizeof(jstack))) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        rid_is_str = false;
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
                        if (!json_skip_value_iter(body, body_len, &pos, jstack, sizeof(jstack))) {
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
                        if (!json_skip_value_iter(body, body_len, &pos, jstack, sizeof(jstack))) {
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
                        if (!json_skip_value_iter(body, body_len, &pos, jstack, sizeof(jstack))) {
                            out->has_request_id = false;
                            return INFER_ERR_MALFORMED;
                        }
                        eid_is_str = false;
                        eid_valid_hex = false;
                        eid_key = 0u;
                    }
                    break;

                case TOP_KEY_FEATURES:
                    if (!parse_infer_features(body, body_len, &pos, manifest,
                                              jstack, sizeof(jstack), out,
                                              &features_is_obj, &features_val_err)) {
                        out->has_request_id = false;
                        return INFER_ERR_MALFORMED;
                    }
                    break;

                case TOP_KEY_OTHER:
                default:
                    if (!json_skip_value_iter(body, body_len, &pos, jstack, sizeof(jstack))) {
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

size_t format_infer_ok_json(char *dst, size_t cap, const parsed_request_t *req, double entity_score)
{
    if (dst == NULL || cap == 0u || req == NULL) {
        return 0u;
    }

    double out_val = (req->stub_output == 0.0) ? 0.0 : req->stub_output;
    double ent_val = (entity_score == 0.0) ? 0.0 : entity_score;

    char out_buf[64];
    char ent_buf[64];
    int out_n = snprintf(out_buf, sizeof(out_buf), "%.17g", out_val);
    int ent_n = snprintf(ent_buf, sizeof(ent_buf), "%.17g", ent_val);
    if (out_n <= 0 || (size_t)out_n >= sizeof(out_buf) ||
        ent_n <= 0 || (size_t)ent_n >= sizeof(ent_buf)) {
        return 0u;
    }

    static const char k_p1[] = "{\"request_id\":\"";
    static const char k_p2[] = "\",\"model_family\":\"";
    static const char k_p3[] = "\",\"model_version\":\"";
    static const char k_p4[] = "\",\"output\":";
    static const char k_p5[] = ",\"entity_score\":";
    static const char k_p6[] = "}";

    size_t rid_len = (req->request_id_raw.data != NULL) ? req->request_id_raw.len : 0u;
    size_t fam_len = (req->model_family_raw.data != NULL) ? req->model_family_raw.len : 0u;
    size_t ver_len = (req->model_version_raw.data != NULL) ? req->model_version_raw.len : 0u;
    size_t out_len = (size_t)out_n;
    size_t ent_len = (size_t)ent_n;

    size_t total = (sizeof(k_p1) - 1u) + rid_len +
                   (sizeof(k_p2) - 1u) + fam_len +
                   (sizeof(k_p3) - 1u) + ver_len +
                   (sizeof(k_p4) - 1u) + out_len +
                   (sizeof(k_p5) - 1u) + ent_len +
                   (sizeof(k_p6) - 1u);

    if (total + 1u > cap) {
        return 0u;
    }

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
    (void)memcpy(dst + pos, out_buf, out_len);
    pos += out_len;
    (void)memcpy(dst + pos, k_p5, sizeof(k_p5) - 1u);
    pos += sizeof(k_p5) - 1u;
    (void)memcpy(dst + pos, ent_buf, ent_len);
    pos += ent_len;
    (void)memcpy(dst + pos, k_p6, sizeof(k_p6) - 1u);
    pos += sizeof(k_p6) - 1u;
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
