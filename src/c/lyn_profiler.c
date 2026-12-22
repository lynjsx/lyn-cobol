/* Studio's profiler: what it keeps of a request, without the secrets in it, the same as lyn-php's Profiler.
 *
 * - Values under a sensitive name (password, token, api_key, ssn ...) wherever they are: query, route, body, context.
 * - A server function's arguments by its parameter names: the browser sends them by position, so their keys say nothing.
 *   A function that isn't loaded can't be matched by name: then every text argument is hidden.
 * - Those values again wherever they come back: the path, the URL, SQL and its bindings, an error, the response.
 * - In text that isn't parsed (a cut or broken JSON body, a form, a URL, a page, a header): the values of sensitive
 *   names, everything after "args": [ or "token": {, tokens (eyJ...) and password hashes.
 * - SQL bindings that go to a sensitive column (password = ?, an INSERT's column list) or look like a password hash. */
#include "lyn_devtools.h"
#include "lyn_html.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MASK "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2" /* •••••••• */
#define MAX_BODY 4096
#define MAX_PREVIEW 512
#define MAX_STRING 1024
#define MAX_ITEMS 100
#define MAX_DEPTH 6

/* ---------------- names ---------------- */

/* word inside key on its own: "ssn", "user_ssn", "ssnNumber", "userPin"; not "className", "shipping", "pins" */
static bool has_word(const char *key, const char *word) {
    size_t n = strlen(word);
    for (const char *p = key; *p; p++) {
        if (lyn_strncasecmp(p, word, n) != 0) continue;
        bool start = p == key || !isalpha((unsigned char)p[-1]) || (isupper((unsigned char)p[0]) && islower((unsigned char)p[-1]));
        if (start && !islower((unsigned char)p[n])) return true;
    }
    return false;
}

bool lyn_sensitive_key(const char *key) {
    static const char *const W[] = {"password", "passwd", "pwd", "passphrase", "secret", "token", "apikey", "privatekey",
                                    "credential", "authorization", "creditcard", "cardnumber", "cvv", "cookie", "session",
                                    "csrf", NULL};
    if (!key) return false;
    size_t len = strlen(key), n = 0;
    char *low = malloc(len + 1);
    for (size_t i = 0; i < len; i++) /* apiKey, api_key, api-key, API.KEY */
        if (isalnum((unsigned char)key[i])) low[n++] = (char)tolower((unsigned char)key[i]);
    low[n] = '\0';
    bool hit = false;
    for (int i = 0; W[i] && !hit; i++) hit = strstr(low, W[i]) != NULL;
    free(low);
    return hit || has_word(key, "ssn") || has_word(key, "pin");
}

/* ---------------- the values to hide again ---------------- */

static char *scalar_text(const LynVal *v) {
    if (!v) return NULL;
    if (v->type == LYN_STR) return v->u.s.len ? lyn_strndup(v->u.s.ptr, v->u.s.len) : NULL;
    if (v->type != LYN_INT && v->type != LYN_DOUBLE) return NULL;
    char *s = lyn_to_cstr_alloc(v);
    if (strlen(s) < 4) { free(s); return NULL; } /* 1, 42: in every text */
    return s;
}

void lyn_secrets_remember(LynVal *secrets, const LynVal *v) {
    char *s = scalar_text(v);
    if (!s) return;
    for (size_t i = 0; i < lyn_arr_len(secrets); i++)
        if (strcmp(lyn_as_str(lyn_arr_get(secrets, i), ""), s) == 0) { free(s); return; }
    lyn_arr_push(secrets, lyn_str(s));
    free(s);
}

void lyn_secrets_collect(LynVal *secrets, const LynVal *v, const char *key, int depth) {
    if (!v || depth > MAX_DEPTH) return;
    if (v->type == LYN_OBJ) {
        for (size_t i = 0; i < v->u.o.len; i++) lyn_secrets_collect(secrets, v->u.o.entries[i].val, v->u.o.entries[i].key, depth + 1);
    } else if (v->type == LYN_ARR) {
        for (size_t i = 0; i < v->u.a.len; i++) lyn_secrets_collect(secrets, v->u.a.items[i], key, depth + 1);
    } else if (key && lyn_sensitive_key(key)) {
        lyn_secrets_remember(secrets, v);
    }
}

static bool is_secret(const LynVal *secrets, const LynVal *v) {
    if (!v || (v->type != LYN_STR && v->type != LYN_INT && v->type != LYN_DOUBLE)) return false;
    char *s = lyn_to_cstr_alloc(v);
    bool hit = false;
    for (size_t i = 0; i < lyn_arr_len(secrets) && !hit; i++) hit = strcmp(lyn_as_str(lyn_arr_get(secrets, i), ""), s) == 0;
    free(s);
    return hit;
}

static char *replace_all(const char *text, const char *needle, const char *with) {
    size_t nl = strlen(needle);
    LynBuf b; lynbuf_init(&b);
    const char *p = text, *q;
    while ((q = strstr(p, needle))) {
        lynbuf_append(&b, p, (size_t)(q - p));
        lynbuf_puts(&b, with);
        p = q + nl;
    }
    lynbuf_puts(&b, p);
    return lynbuf_steal(&b);
}

static int longer_first(const void *a, const void *b) {
    size_t x = strlen(*(char *const *)a), y = strlen(*(char *const *)b);
    return x < y ? 1 : x > y ? -1 : 0;
}

/* The text without the remembered values (of 4 bytes or more), as they are and as a URL, JSON or HTML writes them */
char *lyn_secrets_forget(const LynVal *secrets, const char *text) {
    size_t n = 0, cap = lyn_arr_len(secrets) * 5;
    char **forms = calloc(cap ? cap : 1, sizeof(char *));
    for (size_t i = 0; i < lyn_arr_len(secrets); i++) {
        const LynVal *s = lyn_arr_get(secrets, i);
        if (s->u.s.len < 4) continue;
        forms[n++] = lyn_strndup(s->u.s.ptr, s->u.s.len);
        forms[n] = lyn_url_encode(s->u.s.ptr, s->u.s.len);
        forms[n + 1] = replace_all(forms[n], "%20", "+");
        n += 2;
        LynBuf j; lynbuf_init(&j);
        lyn_json_write(s, &j, false);
        forms[n++] = lyn_strndup(j.data + 1, j.len - 2);
        lynbuf_free(&j);
        forms[n++] = lyn_html_escape(s->u.s.ptr);
    }
    qsort(forms, n, sizeof(char *), longer_first);
    char *out = lyn_strdup(text ? text : "");
    for (size_t i = 0; i < n; i++) {
        if (*forms[i]) { char *next = replace_all(out, forms[i], MASK); free(out); out = next; }
        free(forms[i]);
    }
    free(forms);
    return out;
}

/* ---------------- text ---------------- */

/* The first bytes of a text, without half a character at the end */
static size_t cut_at(const char *s, size_t len, size_t max) {
    size_t n = len < max ? len : max;
    for (size_t back = 1; back <= 3 && back <= n; back++) {
        unsigned char c = (unsigned char)s[n - back];
        if (c < 0x80) break;
        if (c >= 0xC0) { /* a first byte: whole when the bytes it needs are there */
            size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            if (back < need) n -= back;
            break;
        }
    }
    return n;
}

static bool key_hides(const char *key, size_t len) {
    char *raw = lyn_url_decode(key, len);
    bool hit = lyn_sensitive_key(raw);
    free(raw);
    return hit;
}

/* A JSON string from s[i] (a quote) to its closing quote: the index after it, or 0 when it isn't closed */
static size_t string_end(const char *s, size_t n, size_t i) {
    for (size_t k = i + 1; k < n; k++) {
        if (s[k] == '\\') { if (k + 1 >= n) return 0; k++; }
        else if (s[k] == '"') return k + 1;
    }
    return 0;
}

static size_t skip_space(const char *s, size_t n, size_t i) {
    while (i < n && isspace((unsigned char)s[i])) i++;
    return i;
}

/* "password": "abc, its end may be missing */
static char *mask_json_pairs(const char *s, size_t n) {
    LynBuf b; lynbuf_init(&b);
    size_t i = 0;
    while (i < n) {
        size_t ke = s[i] == '"' ? string_end(s, n, i) : 0, j = ke ? skip_space(s, n, ke) : 0;
        if (ke && j < n && s[j] == ':') {
            size_t v = skip_space(s, n, j + 1), e = v;
            if (v < n && s[v] == '"') {
                for (e = v + 1; e < n && s[e] != '"'; e++)
                    if (s[e] == '\\') { if (e + 1 >= n) break; e++; }
                if (e < n && s[e] == '"') e++;
            } else {
                while (e < n && !isspace((unsigned char)s[e]) && !strchr(",}]\"[{", s[e])) e++;
            }
            if (e > v) {
                if (key_hides(s + i + 1, ke - i - 2)) { lynbuf_append(&b, s + i, v - i); lynbuf_puts(&b, MASK); }
                else lynbuf_append(&b, s + i, e - i);
                i = e;
                continue;
            }
        }
        lynbuf_putc(&b, s[i++]);
    }
    return lynbuf_steal(&b);
}

/* "args": [... or "tokens": {...: where it ends isn't known, and arguments go by position. All that follows goes */
static char *cut_after_list(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t ke = s[i] == '"' ? string_end(s, n, i) : 0, j = ke ? skip_space(s, n, ke) : 0;
        if (!ke || j >= n || s[j] != ':') continue;
        j = skip_space(s, n, j + 1);
        if (j >= n || (s[j] != '[' && s[j] != '{')) continue;
        char *key = lyn_strndup(s + i + 1, ke - i - 2);
        bool hides = strcmp(key, "args") == 0 || lyn_sensitive_key(key);
        free(key);
        if (hides) {
            LynBuf b; lynbuf_init(&b);
            lynbuf_append(&b, s, j + 1);
            lynbuf_puts(&b, MASK);
            return lynbuf_steal(&b);
        }
        i = j;
    }
    return lyn_strndup(s, n);
}

static bool kv_key_char(char c) { return c && !isspace((unsigned char)c) && !strchr("=&?;\"<>", c); }
static bool kv_value_char(char c) { return c && !isspace((unsigned char)c) && !strchr("&;\"<>", c); }

/* key=value in a URL, a form, a cookie or a log line: k starts the key; the value's start and end, or false */
static bool kv_at(const char *s, size_t k, size_t *vs, size_t *ve) {
    size_t e = k;
    while (kv_key_char(s[e])) e++;
    if (e == k || e - k > 200 || s[e] != '=') return false;
    size_t v = e + 1, w = v;
    while (kv_value_char(s[w])) w++;
    if (w == v) return false;
    *vs = v; *ve = w;
    return true;
}

static char *mask_key_values(const char *s, size_t n) {
    LynBuf b; lynbuf_init(&b);
    size_t i = 0;
    while (i < n) {
        size_t vs = 0, ve = 0, k = 0;
        bool found = false;
        if (i == 0 && kv_at(s, 0, &vs, &ve)) { found = true; k = 0; }
        else if ((strchr("?&;", s[i]) || isspace((unsigned char)s[i])) && kv_at(s, i + 1, &vs, &ve)) { found = true; k = i + 1; }
        if (found) {
            if (key_hides(s + k, vs - 1 - k)) { lynbuf_append(&b, s + i, vs - i); lynbuf_puts(&b, MASK); }
            else lynbuf_append(&b, s + i, ve - i);
            i = ve;
            continue;
        }
        lynbuf_putc(&b, s[i++]);
    }
    return lynbuf_steal(&b);
}

/* name="..." at s[i], at the start of a word: the key's start and end */
static bool name_attr(const char *s, size_t n, size_t i, size_t *ks, size_t *ke) {
    if (strncmp(s + i, "name=\"", 6) != 0 || (i > 0 && (isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_'))) return false;
    const char *q = memchr(s + i + 6, '"', n - i - 6);
    if (!q) return false;
    *ks = i + 6; *ke = (size_t)(q - s);
    return true;
}

static size_t newline_at(const char *s, size_t n, size_t i) { /* \r?\n at i: its length, else 0 */
    if (i < n && s[i] == '\n') return 1;
    if (i + 1 < n && s[i] == '\r' && s[i + 1] == '\n') return 2;
    return 0;
}

static bool part_ends(const char *s, size_t n, size_t e) { /* \r?\n-- */
    size_t a = newline_at(s, n, e);
    return a && e + a + 1 < n && s[e + a] == '-' && s[e + a + 1] == '-';
}

/* A part of a multipart body: name="password" ..., its headers, an empty line, then the value up to \r\n-- */
static bool multipart_value(const char *s, size_t n, size_t ke, size_t *vs, size_t *ve) {
    size_t p = ke + 1;
    while (p < n && s[p] != '\r' && s[p] != '\n') p++;
    for (;;) {
        size_t a = newline_at(s, n, p);
        if (!a) return false;
        size_t c = newline_at(s, n, p + a);
        if (c) { *vs = p + a + c; break; }
        if (p + a >= n || s[p + a] == '\r') return false; /* "\r" alone isn't a line */
        p += a;
        while (p < n && s[p] != '\r' && s[p] != '\n') p++;
    }
    size_t e = *vs;
    while (e < n && !part_ends(s, n, e)) e++;
    if (e == *vs) return false;
    *ve = e;
    return true;
}

/* <input name="password" value="..."> or <meta name="csrf-token" content="..."> */
static bool attribute_value(const char *s, size_t n, size_t ke, size_t *vs, size_t *ve) {
    for (size_t p = ke + 1; p < n && s[p] != '<' && s[p] != '>'; p++) {
        if (!isspace((unsigned char)s[p])) continue;
        size_t at = strncmp(s + p + 1, "value=\"", 7) == 0 ? p + 8 : strncmp(s + p + 1, "content=\"", 9) == 0 ? p + 10 : 0;
        if (!at) continue;
        size_t e = at;
        while (e < n && s[e] != '"') e++;
        if (e > at) { *vs = at; *ve = e; return true; }
    }
    return false;
}

/* The values of sensitive names: the parts of a multipart body, then the fields of a page */
static char *mask_named(const char *s, size_t n, bool multipart) {
    LynBuf b; lynbuf_init(&b);
    size_t i = 0;
    while (i < n) {
        size_t ks, ke, vs, ve;
        if (name_attr(s, n, i, &ks, &ke) && (multipart ? multipart_value(s, n, ke, &vs, &ve) : attribute_value(s, n, ke, &vs, &ve))) {
            if (key_hides(s + ks, ke - ks)) { lynbuf_append(&b, s + i, vs - i); lynbuf_puts(&b, MASK); }
            else lynbuf_append(&b, s + i, ve - i);
            i = ve;
            continue;
        }
        lynbuf_putc(&b, s[i++]);
    }
    return lynbuf_steal(&b);
}

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }
static bool token_char(char c) { return word_char(c) || c == '-'; }

/* A password hash ($lyn-pbkdf2-sha256$, $2y$, $argon2id$ ...) or a token (eyJ...): its length at s, else 0 */
static size_t hash_or_token(const char *s, size_t at) {
    static const char *const H[] = {"$lyn-pbkdf2-sha256$", "$2a$", "$2b$", "$2x$", "$2y$", "$argon2i$", "$argon2id$", NULL};
    const char *p = s + at;
    for (int i = 0; H[i]; i++) {
        size_t hl = strlen(H[i]), e = hl;
        if (strncmp(p, H[i], hl) != 0) continue;
        while (p[e] && !isspace((unsigned char)p[e]) && !strchr("\"'<>&", p[e])) e++;
        if (e > hl) return e;
    }
    if (strncmp(p, "eyJ", 3) != 0 || (at > 0 && word_char(s[at - 1]))) return 0;
    size_t e = 3;
    for (int part = 0; part < 2; part++) {
        size_t from = e;
        while (token_char(p[e])) e++;
        if (e == from || p[e] != '.') return 0;
        e++;
    }
    while (token_char(p[e])) e++;
    return e;
}

static char *mask_parts(const char *s, size_t n) { return mask_named(s, n, true); }
static char *mask_fields(const char *s, size_t n) { return mask_named(s, n, false); }

static char *mask_hashes(const char *s, size_t n) {
    LynBuf b; lynbuf_init(&b);
    for (size_t i = 0; i < n;) {
        size_t len = hash_or_token(s, i);
        if (len) { lynbuf_puts(&b, MASK); i += len; }
        else lynbuf_putc(&b, s[i++]);
    }
    return lynbuf_steal(&b);
}

char *lyn_redact_text(const LynVal *secrets, const char *text) {
    char *t = lyn_secrets_forget(secrets, text), *next;
    char *(*const passes[])(const char *, size_t) = {mask_json_pairs, cut_after_list, mask_key_values, mask_parts, mask_fields, mask_hashes};
    for (size_t i = 0; i < sizeof(passes) / sizeof(passes[0]); i++) { next = passes[i](t, strlen(t)); free(t); t = next; }
    return t;
}

/* ---------------- values ---------------- */

static LynVal *cut_string(const char *s, size_t len, size_t max, const char *more) {
    if (len <= max) return lyn_strn(s, len);
    size_t n = cut_at(s, len, max);
    LynBuf b; lynbuf_init(&b);
    lynbuf_append(&b, s, n);
    lynbuf_puts(&b, more);
    LynVal *v = lyn_strn(b.data, b.len);
    lynbuf_free(&b);
    return v;
}

LynVal *lyn_sanitize(const LynVal *v, int depth) {
    if (!v) return lyn_null();
    if (depth > MAX_DEPTH) return lyn_str("…");
    char more[48];
    if (v->type == LYN_OBJ) {
        LynVal *o = lyn_obj();
        for (size_t i = 0; i < v->u.o.len; i++) {
            if (i == MAX_ITEMS) { snprintf(more, sizeof(more), "(%zu more)", v->u.o.len - MAX_ITEMS); lyn_obj_set_str(o, "…", more); break; }
            const LynKV *kv = &v->u.o.entries[i];
            lyn_obj_set(o, kv->key, lyn_sensitive_key(kv->key) ? lyn_str(MASK) : lyn_sanitize(kv->val, depth + 1));
        }
        return o;
    }
    if (v->type == LYN_ARR) {
        LynVal *a = lyn_arr();
        for (size_t i = 0; i < v->u.a.len; i++) {
            if (i == MAX_ITEMS) { snprintf(more, sizeof(more), "… (%zu more)", v->u.a.len - MAX_ITEMS); lyn_arr_push(a, lyn_str(more)); break; }
            lyn_arr_push(a, lyn_sanitize(v->u.a.items[i], depth + 1));
        }
        return a;
    }
    if (v->type == LYN_STR) return cut_string(v->u.s.ptr, v->u.s.len, MAX_STRING, "…");
    return lyn_clone(v);
}

/* v with the remembered values taken out of its texts: {"password": "x", "confirm": "x"} hides both */
static void forget_values(const LynVal *secrets, LynVal *v) {
    if (v->type == LYN_OBJ) for (size_t i = 0; i < v->u.o.len; i++) forget_values(secrets, v->u.o.entries[i].val);
    if (v->type == LYN_ARR) for (size_t i = 0; i < v->u.a.len; i++) forget_values(secrets, v->u.a.items[i]);
    if (v->type != LYN_STR) return;
    char *t = lyn_secrets_forget(secrets, v->u.s.ptr);
    free(v->u.s.ptr);
    v->u.s.len = strlen(t);
    v->u.s.ptr = t;
}

/* {"fn": ..., "args": [...]} and each call of a batch: arguments by the function's parameter names */
static void redact_rpc(LynVal *secrets, const LynApp *app, LynVal *clean, const LynVal *raw, int depth) {
    if (!clean || clean->type != LYN_OBJ || depth > 2) return;
    LynVal *batch = lyn_obj_get(clean, "batch");
    if (batch && batch->type == LYN_ARR) {
        const LynVal *rb = lyn_obj_get(raw, "batch");
        for (size_t i = 0; i < lyn_arr_len(batch); i++) redact_rpc(secrets, app, lyn_arr_get(batch, i), lyn_arr_get(rb, i), depth + 1);
        return;
    }
    const LynVal *fn = lyn_obj_get(clean, "fn");
    LynVal *args = lyn_obj_get(clean, "args");
    const LynVal *rargs = lyn_obj_get(raw, "args");
    if (!fn || fn->type != LYN_STR || !args || args->type != LYN_ARR || !rargs || rargs->type != LYN_ARR) return;
    const char *name = app ? lyn_obj_get_str(app->rpc, fn->u.s.ptr, "") : "";
    const LynVal *params = *name ? lyn_obj_get(lyn_obj_get(app->functions, name), "params") : NULL;
    size_t np = lyn_arr_len(params);
    for (size_t i = 0; i < lyn_arr_len(args) && i < lyn_arr_len(rargs); i++) {
        const LynVal *value = lyn_arr_get(rargs, i);
        bool hide;
        if (!*name) hide = value->type == LYN_STR; /* not loaded: no name to go by */
        else hide = np && lyn_sensitive_key(lyn_obj_get_str(lyn_arr_get(params, i < np ? i : np - 1), "name", ""));
        if (!hide) continue;
        lyn_secrets_remember(secrets, value);
        lyn_arr_set(args, i, lyn_str(MASK));
    }
}

LynVal *lyn_profile_body(LynVal *secrets, const LynApp *app, const LynVal *req) {
    const LynVal *rawv = lyn_obj_get(req, "raw_body");
    const char *raw = rawv && rawv->type == LYN_STR ? rawv->u.s.ptr : "";
    size_t len = rawv && rawv->type == LYN_STR ? rawv->u.s.len : 0, at = skip_space(raw, len, 0);
    if (at == len) return lyn_null();
    char ct[128] = "";
    const char *h = lyn_http_header(lyn_obj_get(req, "headers"), "Content-Type");
    for (size_t i = 0; h && h[i] && i + 1 < sizeof(ct); i++) { ct[i] = (char)tolower((unsigned char)h[i]); ct[i + 1] = '\0'; }
    if (strstr(ct, "json") || raw[at] == '{' || raw[at] == '[') {
        LynVal *parsed = lyn_json_parse_ex(raw, len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
        if (parsed && (parsed->type == LYN_OBJ || parsed->type == LYN_ARR)) {
            lyn_secrets_collect(secrets, parsed, NULL, 0);
            LynVal *clean = lyn_sanitize(parsed, 0);
            if (parsed->type == LYN_OBJ && (lyn_obj_has(parsed, "fn") || lyn_obj_has(parsed, "batch"))) redact_rpc(secrets, app, clean, parsed, 0);
            lyn_free(parsed);
            forget_values(secrets, clean);
            return clean;
        }
        lyn_free(parsed);
    }
    if (strstr(ct, "application/x-www-form-urlencoded") || strstr(ct, "multipart/form-data")) {
        const LynVal *fields = lyn_obj_get(req, "body"); /* as the server read them */
        lyn_secrets_collect(secrets, fields, NULL, 0);
        LynVal *clean = lyn_sanitize(fields, 0);
        forget_values(secrets, clean);
        return clean;
    }
    LynVal *cut = cut_string(raw, strlen(raw), MAX_BODY, "… (truncated)");
    char *text = lyn_redact_text(secrets, cut->u.s.ptr);
    lyn_free(cut);
    LynVal *v = lyn_str(text);
    free(text);
    return v;
}

LynVal *lyn_profile_preview(const LynVal *secrets, const char *body, size_t len, const char *ctype) {
    if (!body || !len) return lyn_null();
    size_t at = skip_space(body, len, 0);
    if ((ctype && strstr(ctype, "json")) || (at < len && (body[at] == '{' || body[at] == '['))) {
        LynVal *parsed = lyn_json_parse_ex(body, len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
        if (parsed && (parsed->type == LYN_OBJ || parsed->type == LYN_ARR)) {
            LynVal *clean = lyn_sanitize(parsed, 0);
            lyn_free(parsed);
            forget_values(secrets, clean);
            return clean;
        }
        lyn_free(parsed);
    }
    char *whole = lyn_strndup(body, len);
    char *t = lyn_secrets_forget(secrets, whole); /* before the cut, which could leave half a secret */
    free(whole);
    LynVal *cut = cut_string(t, strlen(t), MAX_PREVIEW, "…");
    free(t);
    char *text = lyn_redact_text(secrets, cut->u.s.ptr);
    lyn_free(cut);
    LynVal *v = lyn_str(text);
    free(text);
    return v;
}

LynVal *lyn_profile_headers(const LynVal *secrets, const LynVal *headers) {
    static const char *const H[] = {"cookie", "set-cookie", "authorization", "x-csrf-token", "x-api-key", "proxy-authorization", NULL};
    LynVal *out = lyn_obj();
    for (size_t i = 0; headers && headers->type == LYN_OBJ && i < headers->u.o.len; i++) {
        const LynKV *kv = &headers->u.o.entries[i];
        bool hide = lyn_sensitive_key(kv->key);
        for (int k = 0; H[k] && !hide; k++) hide = lyn_strcasecmp(kv->key, H[k]) == 0;
        if (hide) { lyn_obj_set_str(out, kv->key, MASK); continue; }
        char *s = lyn_to_cstr_alloc(kv->val), *t = lyn_redact_text(secrets, s); /* Referer and Location are URLs */
        lyn_obj_set_str(out, kv->key, t);
        free(s); free(t);
    }
    return out;
}

/* ---------------- SQL ---------------- */

/* Identifier ending at s[e] (exclusive), as `[A-Za-z_][A-Za-z0-9_]*`: its start, or e when there is none */
static size_t identifier_before(const char *s, size_t from, size_t e) {
    size_t b = e;
    while (b > from && word_char(s[b - 1])) b--;
    while (b < e && isdigit((unsigned char)s[b])) b++;
    return b;
}

static bool ends_with_word(const char *s, size_t e, const char *w) {
    size_t n = strlen(w);
    return e >= n && lyn_strncasecmp(s + e - n, w, n) == 0 && (e == n || !word_char(s[e - n - 1]));
}

/* The column a `?` that ends s[0..e) is compared with: `password = ?`, "token" <> ?, `name LIKE ?`, `id IN (?, ?` */
static char *compared_column(const char *s, size_t e) {
    size_t from = e > 80 ? e - 80 : 0;
    while (e > from && isspace((unsigned char)s[e - 1])) e--;
    if (e > from && s[e - 1] == '=') e -= e - 1 > from && strchr("<>!", s[e - 2]) ? 2 : 1;
    else if (e > from && s[e - 1] == '>') e -= e - 1 > from && s[e - 2] == '<' ? 2 : 1;
    else if (e > from && s[e - 1] == '<') e--;
    else if (ends_with_word(s + from, e - from, "LIKE")) e -= 4;
    else {
        while (e > from && s[e - 1] == ',') { /* IN (?, ?, */
            e--;
            while (e > from && isspace((unsigned char)s[e - 1])) e--;
            if (e == from || s[e - 1] != '?') return NULL;
            e--;
            while (e > from && isspace((unsigned char)s[e - 1])) e--;
        }
        if (e == from || s[e - 1] != '(') return NULL;
        e--;
        while (e > from && isspace((unsigned char)s[e - 1])) e--;
        if (!ends_with_word(s + from, e - from, "IN")) return NULL;
        e -= 2;
    }
    while (e > from && isspace((unsigned char)s[e - 1])) e--;
    if (e > from && strchr("\"`]", s[e - 1])) e--;
    size_t b = identifier_before(s, from, e);
    return b < e ? lyn_strndup(s + b, e - b) : NULL;
}

/* The column each `?` of sql goes to, in order (NULL when unknown): compared with, or inserted into */
static LynVal *placeholder_columns(const char *sql) {
    LynBuf p; lynbuf_init(&p); /* without quoted text, where a ? is no placeholder */
    for (const char *s = sql; *s; s++) {
        if (*s != '\'') { lynbuf_putc(&p, *s); continue; }
        lynbuf_puts(&p, "''");
        for (s++; *s && !(*s == '\'' && s[1] != '\''); s++) if (*s == '\'') s++;
        if (!*s) break;
    }
    const char *plain = p.data ? p.data : "";
    LynVal *inserted = lyn_arr(), *columns = lyn_arr();
    long values_at = -1;
    size_t at = skip_space(plain, strlen(plain), 0);
    if (lyn_strncasecmp(plain + at, "INSERT", 6) == 0 && isspace((unsigned char)plain[at + 6])) {
        at = skip_space(plain, strlen(plain), at + 6);
        if (lyn_strncasecmp(plain + at, "INTO", 4) == 0 && isspace((unsigned char)plain[at + 4])) {
            at = skip_space(plain, strlen(plain), at + 4);
            while (plain[at] && !isspace((unsigned char)plain[at]) && plain[at] != '(') at++;
            at = skip_space(plain, strlen(plain), at);
            const char *close = plain[at] == '(' ? strchr(plain + at, ')') : NULL;
            size_t after = close ? skip_space(plain, strlen(plain), (size_t)(close - plain) + 1) : 0;
            if (close && lyn_strncasecmp(plain + after, "VALUES", 6) == 0) {
                for (const char *c = plain + at + 1; c <= close;) {
                    const char *end = memchr(c, ',', (size_t)(close - c));
                    if (!end) end = close;
                    while (c < end && strchr(" \t\r\n\"`[]", *c)) c++;
                    const char *z = end;
                    while (z > c && strchr(" \t\r\n\"`[]", z[-1])) z--;
                    char *name = lyn_strndup(c, (size_t)(z - c));
                    lyn_arr_push(inserted, lyn_str(name));
                    free(name);
                    c = end + 1;
                }
                values_at = (long)after;
            }
        }
    }
    for (const char *q = strchr(plain, '?'); q; q = strchr(q + 1, '?')) {
        size_t pos = (size_t)(q - plain);
        char *column = NULL;
        bool in_values = values_at >= 0 && (long)pos > values_at;
        if (in_values) { /* not in ON CONFLICT ... or RETURNING */
            for (size_t k = (size_t)values_at; k < pos && in_values; k++)
                if (!word_char(plain[k]) && word_char(plain[k + 1]) && (lyn_strncasecmp(plain + k + 1, "ON", 2) == 0 ||
                    lyn_strncasecmp(plain + k + 1, "RETURNING", 9) == 0)) {
                    size_t w = k + 1;
                    while (word_char(plain[w])) w++;
                    if (w - k - 1 == 9 && lyn_strncasecmp(plain + k + 1, "RETURNING", 9) == 0) in_values = false;
                    else if (w - k - 1 == 2) {
                        size_t x = skip_space(plain, pos, w);
                        if (x > w && (lyn_strncasecmp(plain + x, "CONFLICT", 8) == 0 || lyn_strncasecmp(plain + x, "DUPLICATE", 9) == 0)) in_values = false;
                    }
                }
        }
        if (in_values) { /* VALUES (?, ?), (?, ?): the n-th placeholder of a row goes to the n-th column */
            size_t row = pos, count = 0;
            while (row > 0 && plain[row - 1] != '(') row--;
            for (size_t k = row; k < pos; k++) count += plain[k] == '?';
            column = lyn_strdup(lyn_as_str(lyn_arr_get(inserted, count), ""));
        } else {
            column = compared_column(plain, pos);
        }
        lyn_arr_push(columns, column && *column ? lyn_str(column) : lyn_null());
        free(column);
    }
    lyn_free(inserted);
    lynbuf_free(&p);
    return columns;
}

static bool looks_hashed(const LynVal *v) { /* a password hash or a token */
    return v && v->type == LYN_STR && hash_or_token(v->u.s.ptr, 0) > 0;
}

LynVal *lyn_profile_query(const LynVal *secrets, const LynVal *q) {
    LynVal *o = lyn_obj();
    const char *sql = lyn_obj_get_str(q, "sql", "");
    char *forgotten = lyn_secrets_forget(secrets, sql);
    lyn_obj_set_str(o, "sql", forgotten);
    free(forgotten);
    const LynVal *in = lyn_obj_get(q, "bindings");
    LynVal *columns = placeholder_columns(sql), *bindings = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(in); i++) {
        const LynVal *v = lyn_arr_get(in, i);
        const char *column = lyn_as_str(lyn_arr_get(columns, i), NULL);
        bool hide = (column && lyn_sensitive_key(column)) || is_secret(secrets, v) || looks_hashed(v);
        lyn_arr_push(bindings, hide ? lyn_str(MASK) : lyn_sanitize(v, 1));
    }
    lyn_free(columns);
    lyn_obj_set(o, "bindings", bindings);
    return o;
}
