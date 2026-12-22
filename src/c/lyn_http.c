#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"

#include "lyn_crypto.h"
#include "lyn_runtime_files.h"

#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LYN_MULTIPART_MAX_BYTES (50 * 1024 * 1024)
#define LYN_MULTIPART_MAX_PARTS 1000
#define LYN_MULTIPART_MAX_HEAD  (16 * 1024) /* the headers of one part */
#define LYN_MULTIPART_MAX_BOUNDARY 200
#define LYN_RPC_MAX_BATCH       100

/* =========================================================================
 * Response Helpers
 * ========================================================================= */

void lyn_http_resp_init(LynHttpResponse *r) {
    memset(r, 0, sizeof(*r));
    r->status = 200;
    r->ctype = lyn_strdup("text/html; charset=utf-8");
    r->headers = lyn_obj();
    r->set_cookies = lyn_arr();
}

void lyn_http_resp_free(LynHttpResponse *r) {
    if (!r) return;
    free(r->ctype);
    lyn_free(r->headers);
    lyn_free(r->set_cookies);
    free(r->body);
    free(r->stream_channels);
    memset(r, 0, sizeof(*r));
}

void lyn_http_resp_set_body(LynHttpResponse *r, int status, const char *ctype, const void *body, size_t len) {
    r->status = status;
    free(r->ctype);
    r->ctype = lyn_strdup(ctype ? ctype : "text/plain; charset=utf-8");
    free(r->body);
    r->body = (char *)malloc(len + 1);
    if (body && len) memcpy(r->body, body, len);
    r->body[len] = '\0';
    r->body_len = len;
}

void lyn_http_resp_set_json(LynHttpResponse *r, int status, const LynVal *val) {
    char *js = lyn_json_stringify(val);
    lyn_http_resp_set_body(r, status, "application/json; charset=utf-8", js, strlen(js));
    free(js);
}

/* H-01 Default Security Headers */
static void apply_security_headers(LynApp *app, LynHttpResponse *r) {
    if (!lyn_obj_has(r->headers, "X-Content-Type-Options"))
        lyn_obj_set_str(r->headers, "X-Content-Type-Options", "nosniff");
    if (!lyn_obj_has(r->headers, "X-Frame-Options"))
        lyn_obj_set_str(r->headers, "X-Frame-Options", "DENY");
    if (!lyn_obj_has(r->headers, "Referrer-Policy"))
        lyn_obj_set_str(r->headers, "Referrer-Policy", "strict-origin-when-cross-origin");
    if (!lyn_obj_has(r->headers, "Cross-Origin-Opener-Policy"))
        lyn_obj_set_str(r->headers, "Cross-Origin-Opener-Policy", "same-origin");
    if (!lyn_obj_has(r->headers, "Permissions-Policy"))
        lyn_obj_set_str(r->headers, "Permissions-Policy", "camera=(), microphone=(), geolocation=()");
    if (app && lyn_env_is_prod(&app->env) && !lyn_obj_has(r->headers, "Strict-Transport-Security")) {
        lyn_obj_set_str(r->headers, "Strict-Transport-Security", "max-age=31536000; includeSubDomains");
    }
}

const char *lyn_http_header(const LynVal *headers, const char *name) {
    if (!headers || headers->type != LYN_OBJ || !name) return NULL;
    for (size_t i = 0; i < headers->u.o.len; i++) {
        if (lyn_strcasecmp(headers->u.o.entries[i].key, name) == 0) {
            return lyn_as_str(headers->u.o.entries[i].val, "");
        }
    }
    return NULL;
}

static bool is_loopback_ip(const char *ip) {
    if (!ip) return false;
    return strncmp(ip, "127.", 4) == 0 || strcmp(ip, "::1") == 0 || strcmp(ip, "::ffff:127.0.0.1") == 0;
}

/* "localhost:8080", "127.0.0.1", "[::1]:8080" */
static bool host_is_local(const char *host) {
    char h[64];
    size_t n = 0;
    if (!host) return false;
    if (host[0] == '[') return strncmp(host, "[::1]", 5) == 0 && (host[5] == '\0' || host[5] == ':');
    for (; host[n] && host[n] != ':'; n++) {
        if (n + 1 >= sizeof(h)) return false;
        h[n] = (char)tolower((unsigned char)host[n]);
    }
    h[n] = '\0';
    return strcmp(h, "localhost") == 0 || strcmp(h, "127.0.0.1") == 0;
}

/* True when the browser says the request comes from another site, or the Origin is not the host that
 * was asked. A request with neither header is no browser's: cross-site forgery needs a browser. */
bool lyn_http_is_cross_site(const LynVal *req) {
    LynVal *hdrs = lyn_obj_get(req, "headers");
    const char *sfs = lyn_http_header(hdrs, "Sec-Fetch-Site");
    if (sfs && lyn_strcasecmp(sfs, "same-origin") != 0 && lyn_strcasecmp(sfs, "none") != 0) return true;
    const char *origin = lyn_http_header(hdrs, "Origin");
    if (!origin) return false;
    const char *host = lyn_http_header(hdrs, "Host");
    const char *oh = strstr(origin, "://");
    if (!oh || !host || !*host) return true; /* "null" too */
    return lyn_strcasecmp(oh + 3, host) != 0;
}

/* Development tools (Studio, reload, the open console): never in production, only for a browser on
 * this computer that asked for this computer by name, and not on another site's behalf. */
bool lyn_http_dev_allowed(const LynApp *app, const LynVal *req, const char **why) {
    const char *dummy;
    if (!why) why = &dummy;
    LynVal *hdrs = lyn_obj_get(req, "headers");
    if (!app || lyn_env_is_prod(&app->env)) { *why = "off in production"; return false; }
    if (!is_loopback_ip(lyn_obj_get_str(req, "peer", lyn_obj_get_str(req, "ip", ""))) ||
        !is_loopback_ip(lyn_obj_get_str(req, "ip", ""))) { *why = "only for this computer"; return false; }
    if (lyn_http_header(hdrs, "X-Forwarded-For") || lyn_http_header(hdrs, "X_Forwarded_For") ||
        lyn_http_header(hdrs, "Forwarded") || lyn_http_header(hdrs, "X-Real-IP") ||
        lyn_http_header(hdrs, "X-Forwarded-Host") || lyn_http_header(hdrs, "Via")) { *why = "not through a proxy"; return false; }
    if (!host_is_local(lyn_http_header(hdrs, "Host"))) { *why = "only as localhost"; return false; }
    if (lyn_http_is_cross_site(req)) { *why = "not from another site"; return false; }
    return true;
}

/* =========================================================================
 * Route Matcher (:param and [param])
 * ========================================================================= */

bool lyn_route_match(const char *pattern, const char *path, LynVal *params_out) {
    if (!pattern || !path) return false;
    /* Normalize trailing slashes except root "/" */
    size_t plen = strlen(pattern), ulen = strlen(path);
    while (plen > 1 && pattern[plen - 1] == '/') plen--;
    while (ulen > 1 && path[ulen - 1] == '/') ulen--;

    const char *p = pattern, *pe = pattern + plen;
    const char *u = path,    *ue = path + ulen;
    if (p < pe && *p == '/') p++;
    if (u < ue && *u == '/') u++;

    while (p < pe && u < ue) {
        const char *ps = (const char *)memchr(p, '/', (size_t)(pe - p));
        const char *us = (const char *)memchr(u, '/', (size_t)(ue - u));
        size_t pseg = ps ? (size_t)(ps - p) : (size_t)(pe - p);
        size_t useg = us ? (size_t)(us - u) : (size_t)(ue - u);

        if (pseg > 1 && p[0] == ':') {
            if (params_out) {
                char *k = lyn_strndup(p + 1, pseg - 1);
                char *v = lyn_path_decode(u, useg);
                lyn_obj_set_str(params_out, k, v);
                free(k); free(v);
            }
        } else if (pseg > 2 && ((p[0] == '[' && p[pseg - 1] == ']') || (p[0] == '{' && p[pseg - 1] == '}'))) {
            if (params_out) {
                char *k = lyn_strndup(p + 1, pseg - 2);
                char *v = lyn_path_decode(u, useg);
                lyn_obj_set_str(params_out, k, v);
                free(k); free(v);
            }
        } else {
            if (pseg != useg || memcmp(p, u, pseg) != 0) return false;
        }
        p = ps ? ps + 1 : pe;
        u = us ? us + 1 : ue;
    }
    return (p == pe && u == ue);
}

/* =========================================================================
 * Multipart Parser (H-06: max 50 MB / 1000 parts + H-11 MIME sniffing)
 * ========================================================================= */

/* name="..." of a part; only as a word of its own, so not inside filename="..." */
static bool part_value(const char *hdrs, const char *key, char *out, size_t cap) {
    size_t kl = strlen(key);
    for (const char *p = hdrs; (p = strstr(p, key)) != NULL; p += kl) {
        if (p == hdrs || (p[-1] != ' ' && p[-1] != ';' && p[-1] != '\t') || p[kl] != '=' || p[kl + 1] != '"') continue;
        size_t n = 0;
        for (const char *q = p + kl + 2; *q && *q != '"' && n + 1 < cap; q++) out[n++] = *q;
        out[n] = '\0';
        return true;
    }
    return false;
}

/* The last part of the path, without control characters and without dots in front; "file" when nothing is left */
static void clean_file_name(char *name) {
    if (!*name) return;
    char *from = name, *to = name;
    for (char *p = name; *p; p++) if (*p == '/' || *p == '\\') from = p + 1;
    while (*from == '.' || *from == ' ') from++;
    for (; *from; from++) if ((unsigned char)*from >= 0x20 && *from != 0x7f && !strchr("\"<>|:*?", *from)) *to++ = *from;
    *to = '\0';
    if (!*name) memcpy(name, "file", 5);
}

LynVal *lyn_parse_multipart(const char *content_type, const char *body, size_t body_len,
                            char *err_buf, size_t err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    if (body_len > LYN_MULTIPART_MAX_BYTES) {
        if (err_buf) snprintf(err_buf, err_cap, "Multipart body exceeds 50 MB limit (H-06)");
        return NULL;
    }
    const char *b = content_type ? strstr(content_type, "boundary=") : NULL;
    if (!b) return lyn_obj();
    b += 9;
    char boundary[256] = "--";
    size_t bl = 2;
    if (*b == '"') b++;
    while (*b && *b != ';' && *b != '"' && !isspace((unsigned char)*b) && bl < sizeof(boundary) - 1) {
        boundary[bl++] = *b++;
    }
    boundary[bl] = '\0';
    if (bl == 2 || bl > 2 + LYN_MULTIPART_MAX_BOUNDARY) {
        if (err_buf) snprintf(err_buf, err_cap, "Invalid multipart boundary");
        return NULL;
    }

    LynVal *res = lyn_obj();
    LynVal *fields = lyn_obj();
    LynVal *files = lyn_arr();
    const char *cur = body;
    const char *end = body + body_len;
    int parts = 0;

    while (cur < end) {
        const char *pos = NULL;
        for (const char *s = cur; s + bl <= end; s++) {
            if (memcmp(s, boundary, bl) == 0) { pos = s; break; }
        }
        if (!pos) break;
        pos += bl;
        if (pos + 2 <= end && pos[0] == '-' && pos[1] == '-') break;
        if (pos + 2 <= end && pos[0] == '\r' && pos[1] == '\n') pos += 2;

        if (++parts > LYN_MULTIPART_MAX_PARTS) {
            lyn_free(fields); lyn_free(files); lyn_free(res);
            if (err_buf) snprintf(err_buf, err_cap, "Multipart exceeds 1000 parts limit (H-06)");
            return NULL;
        }
        const char *next = NULL;
        for (const char *s = pos; s + bl <= end; s++) {
            if (memcmp(s, boundary, bl) == 0) { next = s; break; }
        }
        if (!next) break;
        const char *part_end = next;
        if (part_end >= pos + 2 && part_end[-2] == '\r' && part_end[-1] == '\n') part_end -= 2;

        const char *hdr_end = NULL;
        for (const char *s = pos; s + 4 <= part_end && s - pos <= LYN_MULTIPART_MAX_HEAD; s++) {
            if (memcmp(s, "\r\n\r\n", 4) == 0) { hdr_end = s; break; }
        }
        if (!hdr_end) {
            lyn_free(fields); lyn_free(files); lyn_free(res);
            if (err_buf) snprintf(err_buf, err_cap, "A part of the form has no end of its headers within 16 KB");
            return NULL;
        }
        if (hdr_end) {
            char *hdrs = lyn_strndup(pos, (size_t)(hdr_end - pos));
            const char *pdata = hdr_end + 4;
            size_t plen = (size_t)(part_end - pdata);
            char name[128] = "", fname[256] = "";
            part_value(hdrs, "name", name, sizeof(name));
            bool is_file = part_value(hdrs, "filename", fname, sizeof(fname));
            clean_file_name(fname);
            if (is_file && !fname[0] && plen == 0) {
                /* a file field in which nothing was chosen */
            } else if (is_file) {
                const char *mime = lyn_sniff_mime((const uint8_t *)pdata, plen, fname);
                LynVal *fo = lyn_obj();
                lyn_obj_set_str(fo, "field", name);
                lyn_obj_set_str(fo, "filename", fname);
                lyn_obj_set_str(fo, "mime", mime);
                lyn_obj_set_bool(fo, "safe", lyn_mime_is_safe_upload(mime));
                lyn_obj_set_int(fo, "size", (int64_t)plen);
                lyn_obj_set(fo, "data", lyn_strn(pdata, plen));
                lyn_arr_push(files, fo);
            } else if (name[0]) {
                lyn_obj_set(fields, name, lyn_strn(pdata, plen));
            }
            free(hdrs);
        }
        cur = next;
    }
    lyn_obj_set(res, "fields", fields);
    lyn_obj_set(res, "files", files);
    return res;
}

/* =========================================================================
 * Browser runtime (built into the binary) and static files (H-10)
 * ========================================================================= */

const LynRuntimeFile *lyn_runtime_file(const char *name) {
    for (const LynRuntimeFile *f = lyn_runtime_files; name && f->name; f++)
        if (strcmp(f->name, name) == 0) return f;
    return NULL;
}

static char g_runtime_version[17];

static void runtime_version_init(void) {
    LynBuf all; lynbuf_init(&all);
    char hex[65];
    for (const LynRuntimeFile *f = lyn_runtime_files; f->name; f++) if (!strchr(f->name, '/')) lynbuf_append(&all, (const char *)f->data, f->len);
    lyn_sha256_hex((const uint8_t *)all.data, all.len, hex);
    memcpy(g_runtime_version, hex, 12);
    lynbuf_free(&all);
}

const char *lyn_runtime_version(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, runtime_version_init);
    return g_runtime_version;
}

static const char *static_mime(const char *name) {
    static const char *const T[][2] = {
        {".html","text/html; charset=utf-8"},{".htm","text/html; charset=utf-8"},{".css","text/css; charset=utf-8"},
        {".js","text/javascript; charset=utf-8"},{".mjs","text/javascript; charset=utf-8"},{".json","application/json; charset=utf-8"},
        {".map","application/json; charset=utf-8"},{".svg","image/svg+xml"},{".png","image/png"},{".jpg","image/jpeg"},
        {".jpeg","image/jpeg"},{".gif","image/gif"},{".webp","image/webp"},{".avif","image/avif"},{".ico","image/x-icon"},
        {".txt","text/plain; charset=utf-8"},{".csv","text/csv; charset=utf-8"},{".xml","application/xml; charset=utf-8"},
        {".pdf","application/pdf"},{".woff2","font/woff2"},{".woff","font/woff"},{".ttf","font/ttf"},{".wasm","application/wasm"},
        {".webmanifest","application/manifest+json"},{".mp4","video/mp4"},{".webm","video/webm"},{".mp3","audio/mpeg"},{NULL,NULL}};
    const char *dot = strrchr(name, '.');
    for (int i = 0; dot && T[i][0]; i++) if (lyn_strcasecmp(dot, T[i][0]) == 0) return T[i][1];
    return "application/octet-stream";
}

/* A file of public/. The path is the raw one of the URL: decoded once here, then checked, so "%2e%2e"
 * and "%2f" are caught and "%252e" is just a strange name. */
static bool serve_public_file(const char *root_dir, const char *url_path, const LynVal *headers, LynHttpResponse *resp) {
    while (*url_path == '/') url_path++;
    if (!*url_path || strstr(url_path, "%00")) return false;
    char *rel = lyn_path_decode(url_path, strlen(url_path));
    bool done = false;
    char base[PATH_MAX], root_rp[PATH_MAX], cand[PATH_MAX], file_rp[PATH_MAX];
    struct stat st;
    if (strchr(rel, '\\') || strstr(rel, "..") || lyn_path_has_dotfile(rel, strlen(rel))) goto out;
    if ((size_t)snprintf(base, sizeof(base), "%s/public", root_dir) >= sizeof(base) || !realpath(base, root_rp)) goto out;
    if ((size_t)snprintf(cand, sizeof(cand), "%s/%s", root_rp, rel) >= sizeof(cand) || !realpath(cand, file_rp)) goto out;
    size_t rlen = strlen(root_rp);
    if (strncmp(file_rp, root_rp, rlen) != 0 || file_rp[rlen] != '/') goto out;
    if (stat(file_rp, &st) != 0 || !S_ISREG(st.st_mode)) goto out;
    char etag[64];
    snprintf(etag, sizeof(etag), "\"%llx-%llx\"", (long long)st.st_mtime, (long long)st.st_size);
    lyn_obj_set_str(resp->headers, "ETag", etag);
    lyn_obj_set_str(resp->headers, "Cache-Control", "public, max-age=300");
    const char *inm = lyn_http_header(headers, "If-None-Match");
    if (inm && strcmp(inm, etag) == 0) {
        lyn_http_resp_set_body(resp, 304, static_mime(rel), "", 0);
        done = true; goto out;
    }
    size_t flen = 0;
    char *data = lyn_read_file_alloc(file_rp, &flen);
    if (!data) goto out;
    lyn_http_resp_set_body(resp, 200, static_mime(rel), data, flen);
    free(data);
    done = true;
out:
    free(rel);
    return done;
}

/* /_lyn/assets/lyn.js, also as /_lyn/lyn.js */
static bool serve_runtime_file(const char *path, const LynVal *query, LynHttpResponse *resp) {
    const char *name = strncmp(path, "/_lyn/assets/", 13) == 0 ? path + 13 : path + 6;
    const LynRuntimeFile *f = lyn_runtime_file(name);
    if (!f) return false;
    /* with the current ?v= the address changes when the content does */
    bool current = strcmp(lyn_obj_get_str(query, "v", ""), lyn_runtime_version()) == 0;
    lyn_obj_set_str(resp->headers, "Cache-Control", current ? "public, max-age=31536000, immutable" : "no-cache");
    lyn_http_resp_set_body(resp, 200, static_mime(name), f->data, f->len);
    return true;
}

static void json_error(LynHttpResponse *resp, int status, const char *msg) {
    LynVal *e = lyn_obj();
    lyn_obj_set_bool(e, "ok", false);
    lyn_obj_set_str(e, "error", msg);
    lyn_http_resp_set_json(resp, status, e);
    lyn_free(e);
}

/* =========================================================================
 * /_lyn/rpc: server functions that browser code calls
 * ========================================================================= */

static LynVal *rpc_one(LynReqCtx *rc, const char *fn, const LynVal *args, int *status, char *err, size_t cap) {
    if (args && args->type != LYN_ARR && args->type != LYN_NULL) {
        *status = 422;
        snprintf(err, cap, "args must be a list");
        return NULL;
    }
    return lyn_eval_function(rc, fn, args && args->type == LYN_ARR ? args : NULL, true, status, err, cap);
}

static void handle_rpc(LynReqCtx *rc, LynHttpResponse *resp) {
    LynVal *headers = lyn_obj_get(rc->req, "headers");
    if (strcmp(lyn_obj_get_str(rc->req, "method", "GET"), "POST") != 0) {
        lyn_obj_set_str(resp->headers, "Allow", "POST");
        json_error(resp, 405, "RPC requires POST");
        return;
    }
    const char *xrpc = lyn_http_header(headers, "X-Lyn-Rpc");
    if (!xrpc || strcmp(xrpc, "1") != 0) { json_error(resp, 403, "Missing X-Lyn-Rpc: 1 header"); return; }
    const char *ct = lyn_http_header(headers, "Content-Type");
    if (!ct || lyn_strncasecmp(ct, "application/json", 16) != 0) { json_error(resp, 415, "RPC requires application/json"); return; }

    LynVal *rawv = lyn_obj_get(rc->req, "raw_body");
    const char *raw = (rawv && rawv->type == LYN_STR) ? rawv->u.s.ptr : "";
    size_t rlen = (rawv && rawv->type == LYN_STR) ? rawv->u.s.len : 0;
    char jerr[160] = "";
    LynVal *payload = lyn_json_parse_ex(raw, rlen, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, jerr, sizeof(jerr));
    if (!payload || payload->type != LYN_OBJ) {
        lyn_free(payload);
        json_error(resp, rlen > LYN_JSON_MAX_SIZE ? 413 : 400, jerr[0] ? jerr : "Invalid JSON RPC body");
        return;
    }

    LynVal *batch = lyn_obj_get(payload, "batch");
    LynVal *out = lyn_obj();
    int status = 200;
    if (batch && batch->type == LYN_ARR) {
        if (lyn_arr_len(batch) > LYN_RPC_MAX_BATCH) {
            json_error(resp, 400, "RPC batch exceeds max 100 calls");
            lyn_free(payload); lyn_free(out);
            return;
        }
        LynVal *results = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(batch); i++) {
            LynVal *item = lyn_arr_get(batch, i);
            int st = 200; char eb[512] = "";
            LynVal *rv = rpc_one(rc, lyn_obj_get_str(item, "fn", ""), lyn_obj_get(item, "args"), &st, eb, sizeof(eb));
            LynVal *ro = lyn_obj();
            lyn_obj_set_bool(ro, "ok", rv != NULL);
            if (rv) lyn_obj_set(ro, "result", rv);
            else { lyn_obj_set_int(ro, "status", st); lyn_obj_set_str(ro, "error", eb[0] ? eb : "RPC failed"); }
            lyn_arr_push(results, ro);
        }
        lyn_obj_set_bool(out, "ok", true);
        lyn_obj_set(out, "results", results);
    } else {
        char eb[512] = "";
        LynVal *rv = rpc_one(rc, lyn_obj_get_str(payload, "fn", ""), lyn_obj_get(payload, "args"), &status, eb, sizeof(eb));
        lyn_obj_set_bool(out, "ok", rv != NULL);
        if (rv) { lyn_obj_set(out, "result", rv); status = 200; }
        else { lyn_obj_set_str(out, "error", eb[0] ? eb : "RPC failed"); if (status < 400) status = 400; }
        if (status == 429 && rc->retry_after > 0) {
            char ra[16]; snprintf(ra, sizeof(ra), "%d", rc->retry_after);
            lyn_obj_set_str(resp->headers, "Retry-After", ra);
        }
    }
    lyn_http_resp_set_json(resp, status, out);
    lyn_free(out);
    lyn_free(payload);
}

/* =========================================================================
 * /_lyn/live (H-19: nothing without a rule) and event streams
 * ========================================================================= */

#define LIVE_MAX_CHANNELS 32

/* 0 = every channel may be read, else the status */
static int live_authorize(LynReqCtx *rc, const char *channels) {
    if (!channels || !*channels) return 400;
    char *uid = rc->user ? lyn_to_cstr_alloc(lyn_obj_get(rc->user, "id")) : lyn_strdup("");
    const char *role = rc->user ? lyn_obj_get_str(rc->user, "role", "") : "";
    char *copy = lyn_strdup(channels);
    int status = 0, n = 0;
    for (char *tok = copy; tok && !status;) {
        char *comma = strchr(tok, ',');
        if (comma) *comma = '\0';
        if (++n > LIVE_MAX_CHANNELS) status = 400;
        else if (!lyn_live_authorize(&rc->app->live, tok, uid, role)) status = 403;
        tok = comma ? comma + 1 : NULL;
    }
    free(copy); free(uid);
    return status;
}

static void handle_live(LynReqCtx *rc, LynHttpResponse *resp) {
    LynVal *q = lyn_obj_get(rc->req, "query");
    LynVal *hdrs = lyn_obj_get(rc->req, "headers");
    const char *channels = lyn_obj_get_str(q, "channels", lyn_obj_get_str(q, "channel", ""));
    int64_t since = strtoll(lyn_obj_get_str(q, "since", "0"), NULL, 10);
    bool stream = strcmp(lyn_obj_get_str(q, "stream", "0"), "1") == 0;

    int st = live_authorize(rc, channels);
    if (st) { json_error(resp, st, st == 400 ? "Name 1 to 32 channels" : "Channel access denied"); return; }
    lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
    if (stream) {
        const char *last = lyn_http_header(hdrs, "Last-Event-ID");
        resp->stream = LYN_STREAM_LIVE;
        resp->stream_channels = lyn_strdup(channels);
        resp->stream_since = last ? strtoll(last, NULL, 10) : since;
        return;
    }
    int64_t latest = 0;
    LynVal *events = lyn_live_since(&rc->app->live, channels, since, &latest);
    char *etag = lyn_live_etag(latest);
    lyn_obj_set_str(resp->headers, "ETag", etag);
    const char *inm = lyn_http_header(hdrs, "If-None-Match");
    if (inm && strcmp(inm, etag) == 0 && lyn_arr_len(events) == 0) {
        lyn_http_resp_set_body(resp, 304, "application/json", "", 0);
        lyn_free(events);
    } else {
        LynVal *out = lyn_obj();
        lyn_obj_set_int(out, "cursor", latest);
        lyn_obj_set(out, "events", events);
        lyn_http_resp_set_json(resp, 200, out);
        lyn_free(out);
    }
    free(etag);
}

bool lyn_http_stream_allowed(LynApp *app, LynVal *req, const char *channels) {
    LynReqCtx rc;
    lyn_cobol_lock();
    lyn_req_init(&rc, app, req);
    bool ok = live_authorize(&rc, channels) == 0;
    lyn_req_free(&rc);
    lyn_cobol_unlock();
    return ok;
}

bool lyn_http_stream_next(LynApp *app, const LynHttpResponse *resp, int64_t *since, LynBuf *out) {
    if (resp->stream == LYN_STREAM_HMR) {
        /* The browser keeps the first message and compares: a new "code" means "fetch the page again".
         * A change of code restarts the worker, so within one stream only "css" changes. */
        char *css = lyn_app_css_version(app);
        LynVal *h = lyn_obj();
        lyn_obj_set_str(h, "code", app->code_version);
        lyn_obj_set_str(h, "css", css);
        char *js = lyn_json_stringify(h);
        uint64_t mix = 0; /* unsigned: it may wrap */
        for (const char *p = js; *p; p++) mix = mix * 31 + (unsigned char)*p;
        int64_t sum = (int64_t)(mix >> 1) + 1;
        if (sum != *since) lynbuf_appendf(out, "%sdata: %s\n\n", *since == 0 ? "retry: 300\n" : "", js);
        *since = sum;
        free(js); free(css); lyn_free(h);
        return true;
    }
    int64_t latest = 0;
    LynVal *events = lyn_live_since(&app->live, resp->stream_channels, *since, &latest);
    for (size_t i = 0; i < lyn_arr_len(events); i++) {
        LynVal *ev = lyn_arr_get(events, i);
        char *js = lyn_json_stringify(ev);
        lynbuf_appendf(out, "id: %lld\ndata: %s\n\n", (long long)lyn_obj_get_int(ev, "cursor", 0), js);
        free(js);
    }
    lyn_free(events);
    if (latest > *since) *since = latest;
    return true;
}

/* =========================================================================
 * One request
 * ========================================================================= */

static bool is_read_method(const char *m) {
    return strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0 || strcmp(m, "OPTIONS") == 0;
}

/* A short page for "you may not" and "not found" when the app has none of its own */
static void plain_page(LynHttpResponse *resp, int status, const char *title) {
    char html[256];
    int n = snprintf(html, sizeof(html), "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\" /><title>%s</title></head>"
                     "<body><h1>%d %s</h1></body></html>\n", title, status, title);
    lyn_http_resp_set_body(resp, status, "text/html; charset=utf-8", html, (size_t)n);
}

static void page_result(LynReqCtx *rc, LynHttpResponse *resp, char *doc) {
    lyn_http_resp_set_body(resp, rc->page.status, "text/html; charset=utf-8", doc, strlen(doc));
    free(doc);
}

/* Puts the layout around the page and the document around both */
static void finish_page(LynReqCtx *rc, LynHttpResponse *resp, char *body, const char *cname, bool no_layout) {
    LynApp *app = rc->app;
    bool whole = lyn_strncasecmp(body, "<!doctype", 9) == 0;
    if (app->layout_comp && !no_layout && !whole && strcmp(cname, app->layout_comp) != 0) {
        LynVal *lp = lyn_obj();
        if (rc->page.title) lyn_obj_set_str(lp, "title", rc->page.title);
        char *wrapped = lyn_render_component(rc, app->layout_comp, lp, body);
        free(body); lyn_free(lp);
        body = wrapped;
        if (rc->page.redirect_url) { free(body); return; }
    }
    char *doc = lyn_render_document(rc, body);
    free(body);
    page_result(rc, resp, doc);
}

static void not_found_page(LynReqCtx *rc, LynHttpResponse *resp) {
    LynApp *app = rc->app;
    rc->page.status = 404;
    if (!app->notfound_comp) { plain_page(resp, 404, "Not Found"); return; }
    LynVal *anns = lyn_obj_get(lyn_obj_get(app->components, app->notfound_comp), "annotations");
    LynVal *none = lyn_obj();
    char *body = lyn_render_page(rc, app->notfound_comp, none, "");
    lyn_free(none);
    rc->page.status = 404;
    finish_page(rc, resp, body, app->notfound_comp, lyn_obj_has(anns, "NoLayout"));
}

static bool has_login_page(const LynApp *app) {
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++)
        if (strcmp(lyn_obj_get_str(lyn_arr_get(app->routes, i), "path", ""), "/login") == 0) return true;
    return false;
}

static void set_retry_after(LynReqCtx *rc, LynHttpResponse *resp) {
    char ra[16];
    snprintf(ra, sizeof(ra), "%d", rc->retry_after > 0 ? rc->retry_after : 1);
    lyn_obj_set_str(resp->headers, "Retry-After", ra);
}

static void handle_endpoint(LynReqCtx *rc, LynHttpResponse *resp, const LynVal *ep) {
    LynVal *ast = lyn_obj_get(ep, "ast");
    char err[256] = "";
    int st = lyn_guard(rc, lyn_obj_get(ast, "annotations"), lyn_obj_get_str(ep, "path", ""), err, sizeof(err));
    if (st) {
        if (st == 429) set_retry_after(rc, resp);
        json_error(resp, st, err);
        return;
    }
    int status = 200;
    LynVal *rv = lyn_eval_endpoint(rc, ast, &status, err, sizeof(err));
    if (!rv) json_error(resp, status >= 400 ? status : 500, err[0] ? err : "The endpoint failed");
    else if (rc->page.redirect_url) lyn_http_resp_set_body(resp, rc->page.status, "text/plain", "", 0);
    else if (rc->page.is_raw) lyn_http_resp_set_body(resp, rc->page.status, rc->page.raw_ctype, rc->page.raw_body, rc->page.raw_body_len);
    else lyn_http_resp_set_json(resp, rc->page.status, rv);
    lyn_free(rv);
}

static void handle_page(LynReqCtx *rc, LynHttpResponse *resp, const LynVal *route, const LynVal *params) {
    LynApp *app = rc->app;
    const char *cname = lyn_obj_get_str(route, "component", "");
    LynVal *anns = lyn_obj_get(lyn_obj_get(app->components, cname), "annotations");
    char err[256] = "";
    int st = lyn_guard(rc, anns, lyn_obj_get_str(route, "path", ""), err, sizeof(err));
    if (st == 401 && has_login_page(app)) {
        lyn_obj_set_str(resp->headers, "Location", "/login");
        lyn_http_resp_set_body(resp, 302, "text/plain", "", 0);
        return;
    }
    if (st) {
        if (st == 429) set_retry_after(rc, resp);
        plain_page(resp, st, st == 401 ? "Sign in first" : st == 429 ? "Too Many Requests" : "Forbidden");
        return;
    }
    /* Route parameters, then query values that don't hide one, are the page's props */
    LynVal *props = lyn_clone(params);
    LynVal *q = lyn_obj_get(rc->req, "query");
    for (size_t i = 0; q && q->type == LYN_OBJ && i < q->u.o.len; i++)
        if (!lyn_obj_has(props, q->u.o.entries[i].key)) lyn_obj_set(props, q->u.o.entries[i].key, lyn_clone(q->u.o.entries[i].val));
    char *body = lyn_render_page(rc, cname, props, "");
    lyn_free(props);
    if (rc->page.redirect_url) {
        lyn_http_resp_set_body(resp, rc->page.status, "text/plain", "", 0);
        free(body);
    } else if (rc->page.is_raw) {
        lyn_http_resp_set_body(resp, rc->page.status, rc->page.raw_ctype, rc->page.raw_body, rc->page.raw_body_len);
        free(body);
    } else if (rc->page.not_found) {
        free(body);
        not_found_page(rc, resp);
    } else {
        finish_page(rc, resp, body, cname, lyn_obj_has(anns, "NoLayout"));
    }
}

static void handle_storage(LynReqCtx *rc, LynHttpResponse *resp) {
    LynVal *q = lyn_obj_get(rc->req, "query");
    const char *sp = lyn_obj_get_str(q, "path", "");
    if (!lyn_disk_verify_signed_url(&rc->app->disk, sp, strtoll(lyn_obj_get_str(q, "exp", "0"), NULL, 10),
                                    lyn_obj_get_str(q, "sig", ""))) {
        lyn_http_resp_set_body(resp, 403, "text/plain; charset=utf-8", "Invalid or expired signed URL", 29);
        return;
    }
    size_t len = 0;
    char *data = lyn_disk_get(&rc->app->disk, sp, &len);
    if (!data) { lyn_http_resp_set_body(resp, 404, "text/plain; charset=utf-8", "Not found", 9); return; }
    const char *mime = lyn_sniff_mime((const uint8_t *)data, len, sp);
    /* What a visitor uploaded never runs as a page of this site */
    lyn_obj_set_str(resp->headers, "Content-Security-Policy", "sandbox; default-src 'none'");
    if (!lyn_mime_is_safe_upload(mime)) {
        mime = "application/octet-stream";
        lyn_obj_set_str(resp->headers, "Content-Disposition", "attachment");
    }
    lyn_obj_set_str(resp->headers, "Cache-Control", "private, no-store");
    lyn_http_resp_set_body(resp, 200, mime, data, len);
    free(data);
}

static void handle_app_request(LynReqCtx *rc, LynHttpResponse *resp) {
    LynApp *app = rc->app;
    const char *method = lyn_obj_get_str(rc->req, "method", "GET");
    const char *path   = lyn_obj_get_str(rc->req, "path", "/");

    if (strcmp(path, "/_lyn/rpc") == 0)     { handle_rpc(rc, resp); return; }
    if (strcmp(path, "/_lyn/live") == 0)    { handle_live(rc, resp); return; }
    if (strcmp(path, "/_lyn/storage") == 0) { handle_storage(rc, resp); return; }
    if (strcmp(path, "/_lyn/admin") == 0 || strncmp(path, "/_lyn/admin/", 12) == 0) { lyn_admin_handle(app, rc, resp); return; }
    if (strcmp(path, "/_lyn/studio") == 0 || strncmp(path, "/_lyn/studio/", 13) == 0) { lyn_studio_handle(app, rc, resp); return; }
    if (strncmp(path, "/_lyn/", 6) == 0)    { plain_page(resp, 404, "Not Found"); return; }

    bool other_method = false;
    for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
        LynVal *ep = lyn_arr_get(app->endpoints, i);
        const char *em = lyn_obj_get_str(ep, "method", "GET");
        LynVal *params = lyn_obj();
        if (lyn_route_match(lyn_obj_get_str(ep, "path", ""), path, params)) {
            bool same = lyn_strcasecmp(em, method) == 0 || strcmp(em, "ANY") == 0 ||
                        (strcmp(method, "HEAD") == 0 && lyn_strcasecmp(em, "GET") == 0);
            if (same) {
                lyn_obj_set(rc->req, "params", params);
                handle_endpoint(rc, resp, ep);
                return;
            }
            other_method = true;
        }
        lyn_free(params);
    }
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        LynVal *rt = lyn_arr_get(app->routes, i);
        LynVal *params = lyn_obj();
        if (lyn_route_match(lyn_obj_get_str(rt, "path", ""), path, params)) {
            if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) { lyn_free(params); other_method = true; continue; }
            lyn_obj_set(rc->req, "params", lyn_clone(params));
            handle_page(rc, resp, rt, params);
            lyn_free(params);
            return;
        }
        lyn_free(params);
    }
    if (other_method) { json_error(resp, 405, "Method not allowed"); return; }
    not_found_page(rc, resp);
}

static void record_request(LynApp *app, const char *method, const char *path, int status, double ms) {
    if (!app || !app->profiler_reqs || lyn_env_is_prod(&app->env) || strncmp(path, "/_lyn/studio", 12) == 0) return;
    pthread_mutex_lock(&app->mu);
    if (lyn_arr_len(app->profiler_reqs) >= 100) {
        lyn_free(app->profiler_reqs);
        app->profiler_reqs = lyn_arr();
    }
    LynVal *pr = lyn_obj();
    lyn_obj_set_str(pr, "method", method);
    lyn_obj_set_str(pr, "path", path);
    lyn_obj_set_int(pr, "status", status);
    lyn_obj_set_double(pr, "ms", ms);
    lyn_arr_push(app->profiler_reqs, pr);
    pthread_mutex_unlock(&app->mu);
}

void lyn_project_id(const char *dir, char out[17]) {
    char hash[65];
    lyn_sha256_hex((const uint8_t *)dir, strlen(dir), hash);
    memcpy(out, hash, 16);
    out[16] = '\0';
}

void lyn_http_handle(LynApp *app, LynVal *req, LynHttpResponse *resp) {
    lyn_http_resp_init(resp);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const char *method = lyn_obj_get_str(req, "method", "GET");
    const char *path   = lyn_obj_get_str(req, "path", "/");
    LynVal *headers    = lyn_obj_get(req, "headers");
    bool reads = is_read_method(method);

    /* What needs neither the app nor its lock */
    if (strcmp(path, "/_lyn/health") == 0) {
        LynVal *o = lyn_obj(); lyn_obj_set_bool(o, "ok", true);
        lyn_http_resp_set_json(resp, 200, o); lyn_free(o);
        lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
        goto done;
    }
    if (strcmp(path, "/_lyn/hmr") == 0) {
        const char *why = "";
        if (!lyn_http_dev_allowed(app, req, &why)) { json_error(resp, 403, why); goto done; }
        char id[17];
        lyn_project_id(app->root_dir, id);
        lyn_obj_set_str(resp->headers, "X-Lyn-Project", id); /* for serve --reuse */
        lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
        resp->stream = LYN_STREAM_HMR;
        goto done;
    }
    if (strncmp(path, "/_lyn/", 6) == 0 && serve_runtime_file(path, lyn_obj_get(req, "query"), resp)) goto done;
    if (strncmp(path, "/_lyn/assets/", 13) == 0) {
        lyn_http_resp_set_body(resp, 404, "text/plain; charset=utf-8", "Asset not found", 15);
        goto done;
    }
    /* Forged by another site: refused before any session is read or code runs (H-07) */
    if (!reads && lyn_http_is_cross_site(req)) {
        json_error(resp, 403, "Cross-site request refused");
        goto done;
    }
    if (app->error_page) {
        lyn_http_resp_set_body(resp, 500, "text/html; charset=utf-8", app->error_page, strlen(app->error_page));
        goto done;
    }
    if (reads && strncmp(path, "/_lyn/", 6) != 0 && strcmp(path, "/") != 0 &&
        serve_public_file(app->root_dir, path, headers, resp)) goto done;

    /* The app itself: one request at a time */
    lyn_cobol_lock();
    {
        LynReqCtx rc;
        lyn_req_init(&rc, app, req);
        rc.dev = reads && lyn_http_dev_allowed(app, req, NULL);
        handle_app_request(&rc, resp);
        if (app->db && lyn_db_end_request(app->db))
            fprintf(stderr, "[lyn] %s %s left a transaction open: rolled back\n", method, path);
        if (rc.page.redirect_url) {
            lyn_http_resp_set_body(resp, rc.page.status, "text/plain; charset=utf-8", "", 0);
            lyn_obj_set_str(resp->headers, "Location", rc.page.redirect_url);
        }
        for (size_t i = 0; i < rc.page.headers->u.o.len; i++)
            lyn_obj_set(resp->headers, rc.page.headers->u.o.entries[i].key, lyn_clone(rc.page.headers->u.o.entries[i].val));
        for (size_t i = 0; i < lyn_arr_len(rc.page.set_cookies); i++)
            lyn_arr_push(resp->set_cookies, lyn_clone(lyn_arr_get(rc.page.set_cookies, i)));
        if (rc.session.dirty) {
            char *ck = lyn_session_cookie_header(&rc.session);
            lyn_arr_push(resp->set_cookies, lyn_str(ck));
            free(ck);
        }
        /* Pages differ per visitor: no shared cache may keep one */
        if (!lyn_obj_has(resp->headers, "Cache-Control")) lyn_obj_set_str(resp->headers, "Cache-Control", "private, no-cache");
        lyn_req_free(&rc);
    }
    lyn_cobol_unlock();

done:
    apply_security_headers(app, resp);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    record_request(app, method, path, resp->status, (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
}
