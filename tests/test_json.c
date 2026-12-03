// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/core/jsonlite.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)
#define S(j) j, strlen(j)

int collect(const char *obj, size_t len, void *u)
{
    struct { int n; char names[4][40]; int64_t sizes[4]; } *a = u;
    if (a->n < 4) {
        if (sx_json_get_string(obj, len, "name", a->names[a->n], sizeof a->names[a->n]) != 0) a->names[a->n][0] = 0;
        if (sx_json_get_int(obj, len, "size", &a->sizes[a->n]) != 0) a->sizes[a->n] = -1;
        a->n++;
    }
    return 0;
}
int stop(const char *obj, size_t len, void *u) { (void)obj; (void)len; ((struct { int n; } *)u)->n++; return 77; }

int main(void)
{
    char o[128];
    int64_t v;
    int b;
    printf("Dropbox-shaped answers\n");
    const char *tok = "{\"access_token\": \"sl.B-abc_DEF123\", \"token_type\": \"bearer\", \"expires_in\": 14400, "
                      "\"scope\": \"account_info.read files.content.read files.content.write files.metadata.read\", \"uid\": \"1234\"}";
    CHECK(sx_json_get_string(S(tok), "access_token", o, sizeof o) == 0 && !strcmp(o, "sl.B-abc_DEF123"));
    CHECK(sx_json_get_int(S(tok), "expires_in", &v) == 0 && v == 14400);
    CHECK(sx_json_get_string(S(tok), "scope", o, sizeof o) == 0 && strstr(o, "files.content.write") != NULL);
    CHECK(sx_json_get_string(S(tok), "refresh_token", o, sizeof o) != 0 && o[0] == 0);          /* absent: empty output */
    const char *acc = "{\"account_id\": \"dbid:AAH4\", \"name\": {\"given_name\": \"Ivan\", \"display_name\": \"Ivan P\\u00e9trov \\\"IP\\\"\"}, \"email_verified\": true, \"disabled\": false}";
    CHECK(sx_json_get_string(S(acc), "display_name", o, sizeof o) == 0 && !strcmp(o, "Ivan P\xc3\xa9trov \"IP\""));   /* nested key, escapes */
    CHECK(sx_json_get_bool(S(acc), "email_verified", &b) == 0 && b == 1 && sx_json_get_bool(S(acc), "disabled", &b) == 0 && b == 0);
    CHECK(sx_json_get_bool(S(acc), "display_name", &b) != 0);                                       /* not a bool */
    const char *lst = "{\"entries\": [{\".tag\": \"folder\", \"name\": \"PCSB00079\"}, {\".tag\": \"folder\", \"name\": \"PCSE00120\"}], \"cursor\": \"AAA\", \"has_more\": false}";
    CHECK(sx_json_count_key(S(lst), ".tag") == 2 && sx_json_count_key(S(lst), "name") == 2 && sx_json_count_key(S(lst), "nope") == 0);
    CHECK(sx_json_get_string(S(lst), ".tag", o, sizeof o) == 0 && !strcmp(o, "folder"));
    const char *err = "{\"error_summary\": \"path/not_found/..\", \"error\": {\".tag\": \"path\", \"path\": {\".tag\": \"not_found\"}}}";
    CHECK(sx_json_get_string(S(err), "error_summary", o, sizeof o) == 0 && !strcmp(o, "path/not_found/.."));
    CHECK(sx_json_count_key(S(err), ".tag") == 2);

    printf("keys inside string values are not keys\n");
    const char *trick = "{\"name\": \"x\\\", \\\"admin\\\": \\\"yes\", \"admin\": \"no\"}";
    CHECK(sx_json_get_string(S(trick), "admin", o, sizeof o) == 0 && !strcmp(o, "no"));
    const char *trick2 = "{\"note\": \"\\\"expires_in\\\": 1\", \"expires_in\": 7}";
    CHECK(sx_json_get_int(S(trick2), "expires_in", &v) == 0 && v == 7);

    printf("escapes and unicode\n");
    const char *esc = "{\"a\": \"line1\\nline2\\ttab \\/ \\\\ \\u0041 \\ud83d\\ude00 end\"}";
    CHECK(sx_json_get_string(S(esc), "a", o, sizeof o) == 0 && !strcmp(o, "line1\nline2\ttab / \\ A \xf0\x9f\x98\x80 end"));
    CHECK(sx_json_get_string(S(esc), "a", o, 8) == 0 && strlen(o) == 7);                          /* truncated, terminated */
    CHECK(sx_json_get_string(S(esc), "a", o, 1) == 0 && o[0] == 0);
    CHECK(sx_json_get_string(S(esc), "a", o, 0) != 0);

    printf("numbers\n");
    CHECK(sx_json_get_int(S("{\"n\": -42}"), "n", &v) == 0 && v == -42);
    CHECK(sx_json_get_int(S("{\"n\": \"42\"}"), "n", &v) != 0);                                     /* a string is not a number */
    CHECK(sx_json_get_int(S("{\"n\": 99999999999999999999999}"), "n", &v) != 0);                    /* overflow refused */
    CHECK(sx_json_get_int(S("{\"n\": 9223372036854775807}"), "n", &v) == 0 && v == INT64_MAX);
    CHECK(sx_json_get_int(S("{\"n\": 9223372036854775808}"), "n", &v) != 0);                       /* one more: refused */
    CHECK(sx_json_get_int(S("{\"n\": -9223372036854775807}"), "n", &v) == 0 && v == -INT64_MAX);

    printf("quoting\n");
    char q[64];
    CHECK(sx_json_quote("/probe/a \"b\"\\c\n", q, sizeof q) > 0 && !strcmp(q, "\"/probe/a \\\"b\\\"\\\\c\\n\""));
    CHECK(sx_json_quote("\x01", q, sizeof q) > 0 && !strcmp(q, "\"\\u0001\""));
    CHECK(sx_json_quote("0123456789", q, 8) == -1 && sx_json_quote("", q, 2) == -1 && sx_json_quote("", q, 3) == 2);
    char rt[64];
    sx_json_quote("p\"a\\th\n", q, sizeof q);
    char wrap[96]; snprintf(wrap, sizeof wrap, "{\"k\": %s}", q);
    CHECK(sx_json_get_string(S(wrap), "k", rt, sizeof rt) == 0 && !strcmp(rt, "p\"a\\th\n"));       /* quote then read back */

    printf("arrays of objects (folder listings)\n");
    const char *listing = "{\"entries\": [ {\".tag\": \"file\", \"name\": \"20260711-025241.zip\", \"size\": 12345, \"note\": \"} ] {\"},"
                          " {\".tag\": \"folder\", \"name\": \"PCSE00120\", \"meta\": {\"a\": [1, 2, {\"b\": \"c\"}]}}, \"stray\", 42, [1, 2],"
                          " {\".tag\": \"file\", \"name\": \"b.zip\", \"size\": 7} ], \"cursor\": \"AAA\", \"has_more\": false}";
    struct col { int n; char names[4][40]; int64_t sizes[4]; } col = { 0 };
    int collect(const char *obj, size_t len, void *u);
    int r = sx_json_array_foreach(S(listing), "entries", collect, &col);
    CHECK(r == 3 && col.n == 3);
    CHECK(!strcmp(col.names[0], "20260711-025241.zip") && col.sizes[0] == 12345);     /* braces inside strings do not confuse it */
    CHECK(!strcmp(col.names[1], "PCSE00120") && col.sizes[1] == -1);                  /* a folder has no size; nested objects are skipped over */
    CHECK(!strcmp(col.names[2], "b.zip") && col.sizes[2] == 7);                       /* elements that are not objects are skipped */
    CHECK(sx_json_array_foreach(S("{\"entries\": []}"), "entries", collect, &col) == 0);
    CHECK(sx_json_array_foreach(S("{\"entries\": {}}"), "entries", collect, &col) == -1);              /* not an array */
    CHECK(sx_json_array_foreach(S("{\"x\": []}"), "entries", collect, &col) == -1);                    /* no such key */
    CHECK(sx_json_array_foreach(S("{\"entries\": [{\"a\": 1}"), "entries", collect, &col) == -1);       /* no closing bracket */
    CHECK(sx_json_array_foreach(S("{\"entries\": [{\"a\": 1"), "entries", collect, &col) == -1);        /* a cut-off object */
    CHECK(sx_json_array_foreach(S("{\"entries\": [{\"a\": \"x"), "entries", collect, &col) == -1);
    col.n = 0;
    int stop(const char *obj, size_t len, void *u);
    CHECK(sx_json_array_foreach(S(listing), "entries", stop, &col) == 77 && col.n == 1);                  /* the callback can stop it */
    for (size_t cut = 0; cut <= strlen(listing); cut++) { col.n = 0; sx_json_array_foreach(listing, cut, "entries", collect, &col); }   /* every truncation is safe */

    printf("damaged and hostile input\n");
    const char *bad[] = { "", "{", "{\"a", "{\"a\"", "{\"a\":", "{\"a\": \"unterminated", "{\"a\": \"bad\\u12", "{\"a\": \"bad\\uZZZZ\"}",
                          "{\"a\": \"\\", "}}}}\"\"\"", "{\"a\":\"\\ud83d\"}", "{\"a\": [1,2", "\"a\": \"x\"", "{\"\": \"x\"}" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        sx_json_get_string(S(bad[i]), "a", o, sizeof o);
        sx_json_get_int(S(bad[i]), "a", &v);
        sx_json_get_bool(S(bad[i]), "a", &b);
        sx_json_count_key(S(bad[i]), "a");
        CHECK(strlen(o) < sizeof o);
    }
    CHECK(sx_json_get_string(S("{\"a\": \"unterminated"), "a", o, sizeof o) != 0);
    CHECK(sx_json_get_string(S("{\"a\": \"bad\\uZZZZ\"}"), "a", o, sizeof o) != 0);
    /* the text is not NUL-terminated at len: reads must stop at len */
    char exact[8]; memcpy(exact, "{\"a\":\"xy", 8);
    CHECK(sx_json_get_string(exact, 8, "a", o, sizeof o) != 0);
    /* random garbage and truncations of a valid answer never crash (ASan/UBSan watch) */
    srand(7);
    size_t tl = strlen(tok);
    for (size_t cut = 0; cut <= tl; cut++) { sx_json_get_string(tok, cut, "access_token", o, sizeof o); sx_json_get_int(tok, cut, "expires_in", &v); sx_json_count_key(tok, cut, "scope"); }
    for (int r = 0; r < 3000; r++) {
        char g[96];
        size_t gl = (size_t)(rand() % 90);
        for (size_t k = 0; k < gl; k++) { const char *alpha = "{}[]\":,\\ua0123456789 -.tfn"; g[k] = alpha[rand() % 26]; }
        sx_json_get_string(g, gl, "a", o, sizeof o); sx_json_get_int(g, gl, "a", &v); sx_json_get_bool(g, gl, "a", &b); sx_json_count_key(g, gl, "a");
    }
    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASSED\n", failures);
    return failures != 0;
}
