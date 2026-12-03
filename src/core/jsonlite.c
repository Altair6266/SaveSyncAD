// SPDX-License-Identifier: GPL-3.0-or-later
#include "jsonlite.h"
#include <stdio.h>
#include <string.h>

static size_t skip_ws(const char *j, size_t i, size_t n) { while (i < n && (j[i] == ' ' || j[i] == '\t' || j[i] == '\n' || j[i] == '\r')) i++; return i; }

/* i points at the opening quote; returns the index just after the closing quote, or n if unterminated. */
static size_t skip_string(const char *j, size_t i, size_t n)
{
    for (i++; i < n; i++) {
        if (j[i] == '\\') { i++; continue; }
        if (j[i] == '"') return i + 1;
    }
    return n;
}

/* Find the n-th occurrence (0-based) of `key` used as an object key; returns the index of the value, or (size_t)-1. */
static size_t find_value(const char *j, size_t n, const char *key, size_t which)
{
    size_t kl = strlen(key), seen = 0;
    for (size_t i = 0; i < n;) {
        if (j[i] != '"') { i++; continue; }
        size_t end = skip_string(j, i, n);
        if (end > n || end <= i + 1) break;
        size_t content = end - i - 2;
        int is_key = 0;
        if (end <= n && j[end - 1] == '"' && content == kl && memcmp(j + i + 1, key, kl) == 0) {
            size_t k = skip_ws(j, end, n);
            if (k < n && j[k] == ':') {
                k = skip_ws(j, k + 1, n);
                if (k < n) { if (seen == which) return k; seen++; is_key = 1; }
            }
        }
        (void)is_key;
        i = end;
    }
    return (size_t)-1;
}

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static size_t put_utf8(char *out, size_t pos, size_t cap, unsigned cp)
{
    char b[4];
    size_t k;
    if (cp < 0x80) { b[0] = (char)cp; k = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); k = 2; }
    else if (cp < 0x10000) { b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[2] = (char)(0x80 | (cp & 0x3F)); k = 3; }
    else { b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); b[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); b[3] = (char)(0x80 | (cp & 0x3F)); k = 4; }
    if (pos + k >= cap) return pos;                              /* no room: drop the whole character */
    memcpy(out + pos, b, k);
    return pos + k;
}

int sx_json_get_string(const char *json, size_t n, const char *key, char *out, size_t cap)
{
    if (cap == 0) return -1;
    out[0] = 0;
    size_t i = find_value(json, n, key, 0);
    if (i == (size_t)-1 || i >= n || json[i] != '"') return -1;
    size_t pos = 0;
    for (i++; i < n && json[i] != '"'; i++) {
        unsigned char c = (unsigned char)json[i];
        if (c == '\\') {
            if (++i >= n) break;
            switch (json[i]) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                unsigned cp = 0;
                int ok = i + 4 < n;
                for (int k = 1; ok && k <= 4; k++) { int h = hexv(json[i + k]); if (h < 0) ok = 0; else cp = cp * 16 + (unsigned)h; }
                if (!ok) { out[pos] = 0; return -1; }
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < n && json[i + 1] == '\\' && json[i + 2] == 'u') {   /* a surrogate pair */
                    unsigned lo = 0;
                    int ok2 = 1;
                    for (int k = 3; k <= 6; k++) { int h = hexv(json[i + k]); if (h < 0) ok2 = 0; else lo = lo * 16 + (unsigned)h; }
                    if (ok2 && lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); i += 6; }
                }
                pos = put_utf8(out, pos, cap, cp);
                continue;
            }
            default: c = (unsigned char)json[i]; break;          /* \" \\ \/ and anything else: the character itself */
            }
        }
        if (pos + 1 < cap) out[pos++] = (char)c;
    }
    out[pos] = 0;
    return (i < n && json[i] == '"') ? 0 : -1;                    /* an unterminated string is a failure */
}

int sx_json_get_int(const char *json, size_t n, const char *key, int64_t *out)
{
    size_t i = find_value(json, n, key, 0);
    if (i == (size_t)-1) return -1;
    int neg = 0;
    if (i < n && json[i] == '-') { neg = 1; i++; }
    if (i >= n || json[i] < '0' || json[i] > '9') return -1;
    int64_t v = 0;
    for (; i < n && json[i] >= '0' && json[i] <= '9'; i++) {
        int d = json[i] - '0';
        if (v > INT64_MAX / 10 || (v == INT64_MAX / 10 && d > INT64_MAX % 10)) return -1;   /* would overflow */
        v = v * 10 + d;
    }
    *out = neg ? -v : v;
    return 0;
}

int sx_json_get_bool(const char *json, size_t n, const char *key, int *out)
{
    size_t i = find_value(json, n, key, 0);
    if (i == (size_t)-1) return -1;
    if (i + 4 <= n && memcmp(json + i, "true", 4) == 0) { *out = 1; return 0; }
    if (i + 5 <= n && memcmp(json + i, "false", 5) == 0) { *out = 0; return 0; }
    return -1;
}

size_t sx_json_count_key(const char *json, size_t n, const char *key)
{
    size_t c = 0;
    while (find_value(json, n, key, c) != (size_t)-1) c++;
    return c;
}

int sx_json_quote(const char *s, char *out, size_t cap)
{
    size_t pos = 0;
    if (cap < 3) return -1;
    out[pos++] = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char esc[8];
        size_t el;
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; el = 2; }
        else if (c == '\n') { esc[0] = '\\'; esc[1] = 'n'; el = 2; }
        else if (c == '\r') { esc[0] = '\\'; esc[1] = 'r'; el = 2; }
        else if (c == '\t') { esc[0] = '\\'; esc[1] = 't'; el = 2; }
        else if (c < 0x20) { el = (size_t)snprintf(esc, sizeof esc, "\\u%04x", c); }
        else { esc[0] = (char)c; el = 1; }
        if (pos + el + 2 > cap) return -1;
        memcpy(out + pos, esc, el);
        pos += el;
    }
    out[pos++] = '"';
    out[pos] = 0;
    return (int)pos;
}

int sx_json_array_foreach(const char *j, size_t n, const char *key,
                          int (*cb)(const char *obj, size_t obj_len, void *user), void *user)
{
    size_t i = find_value(j, n, key, 0);
    if (i == (size_t)-1 || i >= n || j[i] != '[') return -1;
    int count = 0;
    for (i++; i < n;) {
        char c = j[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',') { i++; continue; }
        if (c == ']') return count;
        if (c == '{') {
            size_t start = i;
            int depth = 0;
            for (; i < n; i++) {
                if (j[i] == '"') { i = skip_string(j, i, n) - 1; if (i >= n) return -1; continue; }
                if (j[i] == '{') depth++;
                else if (j[i] == '}' && --depth == 0) { i++; break; }
            }
            if (depth != 0) return -1;                                   /* the object is cut off */
            int r = cb(j + start, i - start, user);
            count++;
            if (r) return r;
            continue;
        }
        /* some other element (string, number, nested array): skip to the next comma or the closing bracket */
        int depth = 0;
        for (; i < n; i++) {
            if (j[i] == '"') { i = skip_string(j, i, n) - 1; if (i >= n) return -1; continue; }
            if (j[i] == '[' || j[i] == '{') depth++;
            else if ((j[i] == ']' || j[i] == '}') && depth > 0) depth--;
            else if (depth == 0 && (j[i] == ',' || j[i] == ']')) break;
        }
        if (i >= n) return -1;
    }
    return -1;                                                           /* no closing bracket */
}
