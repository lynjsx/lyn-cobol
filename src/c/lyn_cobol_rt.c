#define _POSIX_C_SOURCE 200809L
#include "lyn_cobol_rt.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"
#include "lyn_markup.h"

#include <ctype.h>
#include <libcob.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* =========================================================================
 * Thread-Local Active COBOL Execution Context
 * ========================================================================= */

static _Thread_local LynCobolExecCtx *tls_cob_ctx = NULL;

void lyn_cobrt_enter(LynCobolExecCtx *ctx) { tls_cob_ctx = ctx; }
void lyn_cobrt_leave(LynCobolExecCtx *prev) { tls_cob_ctx = prev; }
LynCobolExecCtx *lyn_cobrt_current(void) { return tls_cob_ctx; }

void lyn_mangle_program_id(const char *prog_id, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; prog_id && prog_id[i] && o + 2 < cap; i++) {
        if (prog_id[i] == '-') { out[o++] = '_'; out[o++] = '_'; }
        else out[o++] = prog_id[i];
    }
    out[o] = '\0';
}

static _Thread_local LynAtEnd *tls_at_end = NULL;
static _Thread_local char tls_what[PATH_MAX + 1100];
static _Thread_local int tls_running; /* programs of the app, one inside the other */

void lyn_cobrt_at_end(LynAtEnd *mine) { mine->outer = tls_at_end; tls_at_end = mine; tls_what[0] = '\0'; }
void lyn_cobrt_went_well(LynAtEnd *mine) { tls_at_end = mine->outer; }

/* The file and the line of the statement that runs now. libcob knows only those of what the compiler wrote for cobc (gen,
 * gen_line); the app's own stand in the compiler's map. False: libcob doesn't know the statement. */
static bool statement(const char **file, int64_t *line, const char **gen, unsigned *gen_line) {
    const cob_global *g = cob_get_global_ptr();
    const cob_module *m = g ? g->cob_current_module : NULL;
    *gen = m && m->module_stmt && m->module_sources ? m->module_sources[COB_GET_FILE_NUM(m->module_stmt)] : NULL;
    if (!*gen) return false;
    *gen_line = COB_GET_LINE_NUM(m->module_stmt);
    const LynVal *at = tls_cob_ctx && tls_cob_ctx->rc ? lyn_app_source_line(tls_cob_ctx->rc->app, *gen, *gen_line) : NULL;
    *file = at ? lyn_obj_get_str(at, "file", "") : *gen;
    *line = at ? lyn_obj_get_int(at, "line", 1) : (int64_t)*gen_line;
    return true;
}

const char *lyn_cobrt_place(void) {
    static _Thread_local char at[PATH_MAX + 32];
    const char *file, *gen;
    int64_t line;
    unsigned gen_line;
    at[0] = '\0';
    if (tls_running && statement(&file, &line, &gen, &gen_line)) snprintf(at, sizeof(at), "%s:%lld: ", file, (long long)line);
    return at;
}

/* What went wrong, with its place in front, for the terminal and for whoever waits (LynAtEnd) */
static bool told(const char *why) {
    const char *file, *gen;
    int64_t line;
    unsigned gen_line;
    if (!statement(&file, &line, &gen, &gen_line)) { snprintf(tls_what, sizeof(tls_what), "%s", why); return false; }
    char its_own[PATH_MAX + 32]; /* 3.2 has put its file and line in front already */
    size_t n = (size_t)snprintf(its_own, sizeof(its_own), "%s:%u: ", gen, gen_line);
    if (strncmp(why, its_own, n) == 0) why += n;
    snprintf(tls_what, sizeof(tls_what), "%s:%lld: %s", file, (long long)line, why);
    snprintf(its_own, sizeof(its_own), "%s:%lld: ", file, (long long)line);
    lyn_log(tls_cob_ctx && tls_cob_ctx->rc && tls_cob_ctx->rc->app ? &tls_cob_ctx->rc->app->env : NULL, its_own, "%s", why);
    return true;
}

/* libcob calls this before it says itself what is wrong; 0: it needn't any more */
static int on_error(char *why) { return told(why) ? 0 : 1; }

/* ... and this before it ends the process */
static int on_end(void) {
    if (tls_at_end && !tls_what[0]) told("STOP RUN ends the whole process");
    for (LynAtEnd *e; (e = tls_at_end) != NULL;) { tls_at_end = e->outer; e->fn(e->ctx, tls_what); }
    return 0;
}

static void listen_to_libcob(cob_global *g) {
    static int (*const error)(char *) = on_error;
    static int (*const end)(void) = on_end;
    const unsigned char install = 0;
    g->cob_call_params = 2;
    cob_sys_error_proc(&install, &error); /* (libcob forgets it after an error) */
    cob_sys_exit_proc(&install, &end);
}

int lyn_cobrt_invoke(void *fn_ptr) {
    if (!fn_ptr) return -1;
    typedef int (*CobEntry)(void);
    CobEntry fn = (CobEntry)fn_ptr;
    lyn_cobol_lock();
    cob_global *g = cob_get_global_ptr();
    int prev = g ? g->cob_call_params : 0;
    if (g) { listen_to_libcob(g); g->cob_call_params = 0; }
    tls_running++;
    int rc = fn();
    tls_running--;
    if (g) g->cob_call_params = prev;
    lyn_cobol_unlock();
    return rc;
}

/* =========================================================================
 * COBOL Fixed-Width String & DISPLAY Numeric Helpers
 * ========================================================================= */

/* Without the bytes at the end that are only the beginning of a character: MOVE cut it off */
static int32_t whole_chars(const char *buf, int32_t len) {
    int32_t at = len, back = 0;
    while (at > 0 && back < 3 && ((unsigned char)buf[at - 1] & 0xC0) == 0x80) { at--; back++; }
    if (at == 0) return len;
    unsigned char lead = (unsigned char)buf[at - 1];
    int32_t need = lead >= 0xF0 && lead < 0xF8 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    return lead < 0xF8 && need > back + 1 ? at - 1 : len;
}

/* The text of a field: without the spaces that fill it up */
static char *cob_str_dup(const char *buf, int32_t len) {
    if (!buf || len <= 0) return lyn_strdup("");
    int32_t end = whole_chars(buf, len);
    while (end > 0 && (buf[end - 1] == ' ' || buf[end - 1] == '\0')) end--;
    return lyn_strndup(buf, (size_t)end);
}

/* A whole number for a BINARY-LONG; 0 for one that doesn't fit in it, which would otherwise be another row's id */
static int32_t cob_int(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX ? (int32_t)v : 0; }

static void cob_str_write(char *dst, int32_t cap, const char *src) {
    if (!dst || cap <= 0) return;
    memset(dst, ' ', (size_t)cap);
    if (!src) return;
    size_t n = strlen(src);
    if (n > (size_t)cap) { /* not in the middle of a character */
        n = (size_t)cap;
        while (n && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
}

/* Half a JSON document is no JSON document, and the page would quietly show nothing. So a value that
 * doesn't fit in the field leaves it empty, and the log says which call needs a longer field. */
static void cob_out(char *dst, int32_t cap, const char *src, const char *who) {
    size_t n = src ? strlen(src) : 0;
    if (cap > 0 && n > (size_t)cap) {
        fprintf(stderr, "[lyn] %s%s: the answer is %zu characters and the field has room for %d; it is left empty. "
                        "Make the field longer or select less.\n", lyn_cobrt_place(), who, n, (int)cap);
        src = src[0] == '[' ? "[]" : "";
    }
    cob_str_write(dst, cap, src);
}

/* =========================================================================
 * Exported Host Runtime Functions (BY VALUE int32_t lengths for exact ARM64 ABI)
 * ========================================================================= */

/* Inside a component: what its tag gave it (for a page: the parts of the address and the query). What the
 * tag didn't give stays as it was; it isn't looked for in the address, where a visitor could fill it in. */
int LYN__PROP__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    const LynVal *v = NULL;
    if (ctx && ctx->props) v = lyn_obj_get(ctx->props, key);
    else if (ctx && ctx->rc) {
        v = lyn_obj_get(lyn_obj_get(ctx->rc->req, "params"), key);
        if (!v) v = lyn_obj_get(lyn_obj_get(ctx->rc->req, "query"), key);
    }
    if (v) {
        char *s = lyn_to_cstr_alloc(v);
        cob_str_write(out, olen, s);
        free(s);
    }
    free(key);
    return 0;
}

int LYN__PROP__INT(const char *k, int32_t klen, int32_t *out) {
    char tmp[64];
    memset(tmp, ' ', sizeof(tmp));
    LYN__PROP__GET(k, klen, tmp, 64);
    char *s = cob_str_dup(tmp, 64);
    if (s[0]) *out = cob_int(strtoll(s, NULL, 10));
    free(s);
    return 0;
}

int LYN__QUERY__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc && ctx->rc->req) {
        LynVal *q = lyn_obj_get(ctx->rc->req, "query");
        if (q && lyn_obj_has(q, key)) {
            const char *v = lyn_obj_get_str(q, key, "");
            if (v[0]) cob_str_write(out, olen, v);
        }
    }
    free(key);
    return 0;
}

int LYN__QUERY__INT(const char *k, int32_t klen, int32_t *out) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc && ctx->rc->req) {
        LynVal *q = lyn_obj_get(ctx->rc->req, "query");
        if (q && lyn_obj_has(q, key)) {
            const char *v = lyn_obj_get_str(q, key, "");
            if (v[0]) *out = cob_int(strtoll(v, NULL, 10));
        }
    }
    free(key);
    return 0;
}

int LYN__QUERY__DEC(const char *k, int32_t klen, int64_t *out_cents) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc && ctx->rc->req) {
        LynVal *q = lyn_obj_get(ctx->rc->req, "query");
        if (q && lyn_obj_has(q, key)) {
            const char *v = lyn_obj_get_str(q, key, "");
            if (v[0]) *out_cents = (int64_t)llround(strtod(v, NULL) * 100.0);
        }
    }
    free(key);
    return 0;
}

int LYN__PARAM__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc && ctx->rc->req) {
        LynVal *p = lyn_obj_get(ctx->rc->req, "params");
        if (p && lyn_obj_has(p, key)) cob_str_write(out, olen, lyn_obj_get_str(p, key, ""));
    }
    free(key);
    return 0;
}

int LYN__PARAM__INT(const char *k, int32_t klen, int32_t *out) {
    char tmp[64]; memset(tmp, ' ', sizeof(tmp));
    LYN__PARAM__GET(k, klen, tmp, 64);
    char *s = cob_str_dup(tmp, 64);
    if (s[0]) *out = cob_int(strtoll(s, NULL, 10));
    free(s);
    return 0;
}

int LYN__BODY__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc && ctx->rc->req) {
        LynVal *b = lyn_obj_get(ctx->rc->req, "body");
        if (b && lyn_obj_has(b, key)) {
            char *s = lyn_to_cstr_alloc(lyn_obj_get(b, key));
            cob_str_write(out, olen, s);
            free(s); free(key); return 0;
        }
    }
    cob_str_write(out, olen, "");
    free(key);
    return 0;
}

/* ---- RPC Args & Return ---- */

int LYN__RPC__ARG__STR(int32_t idx, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    int i = idx - 1;
    if (ctx && ctx->rpc_args && i >= 0 && (size_t)i < lyn_arr_len(ctx->rpc_args)) {
        char *s = lyn_to_cstr_alloc(lyn_arr_get(ctx->rpc_args, (size_t)i));
        cob_str_write(out, olen, s);
        free(s);
        return 0;
    }
    cob_str_write(out, olen, "");
    return 0;
}

static void fails(LynCobolExecCtx *ctx, int status, const char *why) {
    ctx->has_error = true;
    ctx->error_status = status;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "%s", why);
    if (ctx->rc) snprintf(ctx->rc->threw_at, sizeof(ctx->rc->threw_at), "%s", lyn_cobrt_place());
}

int LYN__RPC__ARG__INT(int32_t idx, int32_t *out) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    int i = idx - 1;
    if (ctx && ctx->rpc_args && i >= 0 && (size_t)i < lyn_arr_len(ctx->rpc_args)) {
        int64_t v = lyn_to_int(lyn_arr_get(ctx->rpc_args, (size_t)i));
        *out = cob_int(v);
        if (v != *out && !ctx->has_error) { /* the call fails: 0 isn't what it was called with */
            char why[64];
            snprintf(why, sizeof(why), "The number %lld is too large", (long long)v);
            fails(ctx, 422, why);
        }
    }
    return 0;
}

int LYN__RPC__ARG__DEC(int32_t idx, int64_t *out_cents) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    int i = idx - 1;
    if (ctx && ctx->rpc_args && i >= 0 && (size_t)i < lyn_arr_len(ctx->rpc_args)) {
        *out_cents = (int64_t)llround(lyn_to_double(lyn_arr_get(ctx->rpc_args, (size_t)i)) * 100.0);
    }
    return 0;
}

int LYN__RPC__RETURN__JSON(const char *j, int32_t jlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx) return 0;
    char *s = cob_str_dup(j, jlen);
    lyn_free(ctx->rpc_result);
    ctx->rpc_result = lyn_json_parse(s, NULL, 0);
    if (!ctx->rpc_result) ctx->rpc_result = lyn_str(s);
    ctx->has_rpc_result = true;
    free(s);
    return 0;
}

/* The text as it is, also when it looks like JSON or a number */
int LYN__RPC__RETURN__TEXT(const char *t, int32_t tlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx) return 0;
    char *s = cob_str_dup(t, tlen);
    lyn_free(ctx->rpc_result);
    ctx->rpc_result = lyn_str(s);
    ctx->has_rpc_result = true;
    free(s);
    return 0;
}

int LYN__RPC__THROW(const char *msg, int32_t mlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx) return 0;
    char *s = cob_str_dup(msg, mlen);
    fails(ctx, 400, s);
    free(s);
    return 0;
}

/* ---- Page & HTTP Response ---- */

int LYN__PAGE__TITLE(const char *t, int32_t tlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(t, tlen);
    lyn_page_set_title(&ctx->rc->page, s);
    free(s);
    return 0;
}

int LYN__PAGE__STYLESHEET(const char *h, int32_t hlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(h, hlen);
    lyn_page_add_stylesheet(&ctx->rc->page, s);
    free(s);
    return 0;
}

int LYN__PAGE__HEAD(const char *h, int32_t hlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(h, hlen);
    lyn_page_add_head(&ctx->rc->page, s);
    free(s);
    return 0;
}

int LYN__PAGE__PATH(char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    const char *p = (ctx && ctx->rc && ctx->rc->req) ? lyn_obj_get_str(ctx->rc->req, "path", "/") : "/";
    cob_str_write(out, olen, p);
    return 0;
}

int LYN__PAGE__REDIRECT(const char *u, int32_t ulen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(u, ulen);
    lyn_page_redirect(&ctx->rc->page, s, 302, false);
    free(s);
    return 0;
}

int LYN__PAGE__NOT__FOUND(void) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (ctx && ctx->rc) lyn_page_not_found(&ctx->rc->page);
    return 0;
}

int LYN__RES__JSON(const char *j, int32_t jlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(j, jlen);
    lyn_page_set_raw(&ctx->rc->page, 200, "application/json; charset=utf-8", s, strlen(s));
    free(s);
    return 0;
}

int LYN__RES__JSON__STATUS(int32_t status, const char *j, int32_t jlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(j, jlen);
    lyn_page_set_raw(&ctx->rc->page, status, "application/json; charset=utf-8", s, strlen(s));
    free(s);
    return 0;
}

int LYN__RES__CSV(const char *fname, int32_t flen, const char *csv, int32_t clen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *fn = cob_str_dup(fname, flen);
    char *bd = cob_str_dup(csv, clen);
    char disp[256];
    for (char *p = fn; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("._- ", *p)) *p = '_';
    snprintf(disp, sizeof(disp), "attachment; filename=\"%.200s\"", *fn ? fn : "export.csv");
    lyn_page_set_header(&ctx->rc->page, "Content-Disposition", disp);
    lyn_page_set_raw(&ctx->rc->page, 200, "text/csv; charset=utf-8", bd, strlen(bd));
    free(fn); free(bd);
    return 0;
}

int LYN__RES__TEXT(int32_t status, const char *txt, int32_t tlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(txt, tlen);
    lyn_page_set_raw(&ctx->rc->page, status, "text/plain; charset=utf-8", s, strlen(s));
    free(s);
    return 0;
}

/* ---- SQLite3 Database ---- */

/* After a statement: when the file can't be read or written, no answer of the program is one, whether it looks at its
 * RETURN-CODE or not. (A mistake in a statement is the program's own business.) */
static void needs_the_file(LynCobolExecCtx *ctx) {
    const LynDb *db = ctx->rc->app->db;
    if (!db->bad_file || !db->last_err[0]) return;
    ctx->rc->no_db = true;
    if (!ctx->has_error) fails(ctx, 500, LYN_NO_DATABASE);
}

int LYN__DB__EXEC__SCRIPT(const char *sql, int32_t slen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) return -1;
    char *s = cob_str_dup(sql, slen);
    bool ok = lyn_db_exec_script(ctx->rc->app->db, s);
    needs_the_file(ctx);
    free(s);
    return ok ? 0 : -1;
}

/* The values of a statement. A list that its field cut isn't JSON any more: the statement doesn't run then, it would
 * write NULL for each value */
static LynVal *sql_values(const char *json, const char *sql, bool *whole) {
    LynVal *v = *json == '[' || *json == '{' ? lyn_json_parse(json, NULL, 0) : NULL;
    *whole = v || (*json != '[' && *json != '{');
    if (!*whole) lyn_log(NULL, lyn_cobrt_place(), "The values of \"%.80s\" aren't whole JSON, so it didn't run. Is their field too short?", lyn_db_names_a_secret(sql) ? "a statement about a secret" : sql);
    return v;
}

int LYN__DB__EXEC(const char *sql, int32_t slen, const char *pjson, int32_t plen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) return -1;
    char *s = cob_str_dup(sql, slen);
    char *pj = cob_str_dup(pjson, plen);
    bool whole;
    LynVal *params = sql_values(pj, s, &whole);
    int64_t ch = whole ? lyn_db_exec(ctx->rc->app->db, s, params) : -1;
    needs_the_file(ctx);
    lyn_free(params); free(s); free(pj);
    return (int)ch;
}

int LYN__DB__QUERY(const char *sql, int32_t slen, const char *pjson, int32_t plen,
                   char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) { cob_str_write(out, olen, "[]"); return 0; }
    char *s = cob_str_dup(sql, slen);
    char *pj = cob_str_dup(pjson, plen);
    bool whole;
    LynVal *params = sql_values(pj, s, &whole);
    LynVal *rows = whole ? lyn_db_query(ctx->rc->app->db, s, params) : lyn_arr();
    needs_the_file(ctx);
    char *js = lyn_json_stringify(rows);
    cob_out(out, olen, js, "LYN-DB-QUERY");
    free(js); lyn_free(rows); lyn_free(params); free(s); free(pj);
    return 0;
}

int LYN__DB__ONE(const char *sql, int32_t slen, const char *pjson, int32_t plen,
                 char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) { cob_str_write(out, olen, ""); return 0; }
    char *s = cob_str_dup(sql, slen);
    char *pj = cob_str_dup(pjson, plen);
    bool whole;
    LynVal *params = sql_values(pj, s, &whole);
    LynVal *row = whole ? lyn_db_query_one(ctx->rc->app->db, s, params) : NULL;
    needs_the_file(ctx);
    if (row) {
        char *js = lyn_json_stringify(row);
        cob_out(out, olen, js, "LYN-DB-ONE");
        free(js); lyn_free(row);
    } else {
        cob_str_write(out, olen, "");
    }
    lyn_free(params); free(s); free(pj);
    return 0;
}

int LYN__DB__SCALAR__INT(const char *sql, int32_t slen, const char *pjson, int32_t plen, int64_t *out) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *out = 0;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) return 0;
    char *s = cob_str_dup(sql, slen);
    char *pj = cob_str_dup(pjson, plen);
    bool whole;
    LynVal *params = sql_values(pj, s, &whole);
    LynVal *row = whole ? lyn_db_query_one(ctx->rc->app->db, s, params) : NULL;
    needs_the_file(ctx);
    if (row && row->type == LYN_OBJ && row->u.o.len > 0) *out = lyn_to_int(row->u.o.entries[0].val);
    lyn_free(row); lyn_free(params); free(s); free(pj);
    return 0;
}

int LYN__DB__LAST__ID(int64_t *out) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *out = (ctx && ctx->rc && ctx->rc->app && ctx->rc->app->db) ? lyn_db_last_insert_id(ctx->rc->app->db) : 0;
    return 0;
}

/* ---- Auth, Session & RBAC ---- */

int LYN__AUTH__USER(char *out, int32_t olen, int32_t *logged_in) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (ctx && ctx->rc && ctx->rc->user) {
        char *js = lyn_json_stringify(ctx->rc->user);
        cob_out(out, olen, js, "LYN-AUTH-USER");
        free(js);
        *logged_in = 1;
    } else {
        cob_str_write(out, olen, "");
        *logged_in = 0;
    }
    return 0;
}

int LYN__AUTH__LOGIN(const char *ujson, int32_t ulen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *s = cob_str_dup(ujson, ulen);
    LynVal *u = lyn_json_parse(s, NULL, 0);
    free(s);
    if (!lyn_req_login(ctx->rc, u)) fprintf(stderr, "[lyn] %sLYN-AUTH-LOGIN: no account with that id, nobody signed in\n", lyn_cobrt_place());
    lyn_free(u);
    return 0;
}

int LYN__AUTH__LOGOUT(void) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    lyn_req_logout(ctx->rc);
    return 0;
}

/* Signs a user out on every device (all sessions, also a copied cookie) */
int LYN__AUTH__END__SESSIONS(const char *uid, int32_t ulen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *u = cob_str_dup(uid, ulen);
    lyn_session_end_all(ctx->rc->app->db, u);
    free(u);
    return 0;
}

/* 1 when the signed-in user has the permission ("a.b" or "a.b|c.d"), else 0 */
int LYN__AUTH__CAN(const char *perm, int32_t plen, int32_t *ok) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *p = cob_str_dup(perm, plen);
    *ok = ctx && ctx->rc && lyn_req_can(ctx->rc, p) ? 1 : 0;
    free(p);
    return 0;
}

/* 1 when a stored hash was made with fewer rounds than today's: hash the password again */
int LYN__AUTH__NEEDS__REHASH(const char *hash, int32_t hlen, int32_t *needs) {
    char *h = cob_str_dup(hash, hlen);
    *needs = lyn_password_needs_rehash(h) ? 1 : 0;
    free(h);
    return 0;
}

int LYN__AUTH__HASH(const char *pw, int32_t plen, char *out, int32_t olen) {
    char *s = cob_str_dup(pw, plen);
    char *h = lyn_password_hash(s);
    cob_str_write(out, olen, h);
    free(h); free(s);
    return 0;
}

int LYN__AUTH__VERIFY(const char *pw, int32_t plen, const char *hash, int32_t hlen, int32_t *ok) {
    char *p = cob_str_dup(pw, plen);
    char *h = cob_str_dup(hash, hlen);
    *ok = lyn_password_verify(p, h) ? 1 : 0;
    free(p); free(h);
    return 0;
}

int LYN__AUTH__DUMMY__VERIFY(const char *pw, int32_t plen) {
    char *p = cob_str_dup(pw, plen);
    lyn_password_dummy_verify(p);
    free(p);
    return 0;
}

int LYN__SESSION__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    if (ctx && ctx->rc) {
        LynVal *v = lyn_session_get(&ctx->rc->session, key);
        if (v) { char *s = lyn_to_cstr_alloc(v); cob_str_write(out, olen, s); free(s); free(key); return 0; }
    }
    cob_str_write(out, olen, "");
    free(key);
    return 0;
}

int LYN__SESSION__SET(const char *k, int32_t klen, const char *v, int32_t vlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *key = cob_str_dup(k, klen), *val = cob_str_dup(v, vlen);
    lyn_session_set(&ctx->rc->session, key, lyn_str(val));
    free(key); free(val);
    return 0;
}

int LYN__SESSION__DEL(const char *k, int32_t klen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc) return 0;
    char *key = cob_str_dup(k, klen);
    lyn_session_del(&ctx->rc->session, key);
    free(key);
    return 0;
}

int LYN__PERM__DEFINE__ROLE(const char *r, int32_t rlen, const char *d, int32_t dlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->perms) return 0;
    char *rn = cob_str_dup(r, rlen), *ds = cob_str_dup(d, dlen);
    lyn_perms_define_role(ctx->rc->app->perms, rn, ds);
    free(rn); free(ds);
    return 0;
}

int LYN__PERM__GRANT__ROLE(const char *r, int32_t rlen, const char *p, int32_t plen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->perms) return 0;
    char *rn = cob_str_dup(r, rlen), *pn = cob_str_dup(p, plen);
    lyn_perms_grant_role(ctx->rc->app->perms, rn, pn);
    free(rn); free(pn);
    return 0;
}

int LYN__PERM__ASSIGN(const char *uid, int32_t ulen, const char *r, int32_t rlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->perms) return 0;
    char *u = cob_str_dup(uid, ulen), *rn = cob_str_dup(r, rlen);
    lyn_perms_assign_user_role(ctx->rc->app->perms, u, rn);
    free(u); free(rn);
    return 0;
}

/* ---- Live / Queue / Storage / Date / JSON / COBOL Finance JSON ---- */

int LYN__LIVE__ALLOW(const char *ch, int32_t clen, const char *pol, int32_t plen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *c = cob_str_dup(ch, clen), *p = cob_str_dup(pol, plen);
    lyn_live_allow_channel(&ctx->rc->app->live, c, p);
    free(c); free(p);
    return 0;
}

int LYN__QUEUE__PUSH(const char *typ, int32_t tlen, const char *pjson, int32_t plen, int64_t *out_id) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *out_id = -1;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *t = cob_str_dup(typ, tlen), *pj = cob_str_dup(pjson, plen);
    LynVal *pl = *pj ? lyn_json_parse(pj, NULL, 0) : NULL;
    if (*pj && !pl) {
        if (*pj == '{' || *pj == '[') { /* most likely cut off: the job would run without what it is about */
            fprintf(stderr, "[lyn] %sLYN-QUEUE-PUSH: the values for %s aren't whole JSON; the job isn't queued. Make the field longer.\n", lyn_cobrt_place(), t);
            free(t); free(pj);
            return 0;
        }
        pl = lyn_str(pj);
    }
    char *uid = ctx->rc->user ? lyn_to_cstr_alloc(lyn_obj_get(ctx->rc->user, "id")) : lyn_strdup("");
    *out_id = lyn_queue_push(&ctx->rc->app->queue, t, pl, 5, 0, "", uid, 3);
    free(uid); lyn_free(pl); free(t); free(pj);
    return 0;
}

int LYN__QUEUE__STATS(char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) { cob_str_write(out, olen, "{}"); return 0; }
    LynVal *st = lyn_queue_stats(&ctx->rc->app->queue);
    char *js = lyn_json_stringify(st);
    cob_out(out, olen, js, "LYN-QUEUE-STATS");
    free(js); lyn_free(st);
    return 0;
}

int LYN__QUEUE__LIST(char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) { cob_str_write(out, olen, "[]"); return 0; }
    LynVal *ls = lyn_queue_list(&ctx->rc->app->queue, 30);
    char *js = lyn_json_stringify(ls);
    cob_out(out, olen, js, "LYN-QUEUE-LIST");
    free(js); lyn_free(ls);
    return 0;
}

int LYN__STORAGE__PUT(const char *path, int32_t plen, const char *data, int32_t dlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return -1;
    char *p = cob_str_dup(path, plen), *d = cob_str_dup(data, dlen);
    bool ok = lyn_disk_put(&ctx->rc->app->disk, p, d, strlen(d));
    free(p); free(d);
    return ok ? 0 : -1;
}

int LYN__STORAGE__GET(const char *path, int32_t plen, char *out, int32_t olen, int32_t *found) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *found = 0;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *p = cob_str_dup(path, plen);
    size_t l = 0; char *d = lyn_disk_get(&ctx->rc->app->disk, p, &l);
    if (d) { cob_str_write(out, olen, d); *found = 1; free(d); }
    else cob_str_write(out, olen, "");
    free(p);
    return 0;
}

int LYN__DATE__TODAY(char *out, int32_t olen) {
    time_t now = time(NULL); struct tm t; localtime_r(&now, &t);
    char buf[16]; strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
    cob_str_write(out, olen, buf);
    return 0;
}

int LYN__DATE__MONDAY(char *out, int32_t olen) {
    time_t now = time(NULL); struct tm t; localtime_r(&now, &t);
    t.tm_mday += (t.tm_wday == 0) ? -6 : (1 - t.tm_wday);
    mktime(&t);
    char buf[16]; strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
    cob_str_write(out, olen, buf);
    return 0;
}

int LYN__DATE__ADD__DAYS(const char *ymd, int32_t ylen, int32_t days, char *out, int32_t olen) {
    char *s = cob_str_dup(ymd, ylen);
    struct tm t = {0}; int y = 2026, m = 1, d = 1;
    sscanf(s, "%d-%d-%d", &y, &m, &d);
    t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d + days; t.tm_hour = 12;
    mktime(&t);
    char buf[16]; strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
    cob_str_write(out, olen, buf);
    free(s);
    return 0;
}

int LYN__DATE__NOW(int64_t *out) {
    *out = (int64_t)time(NULL);
    return 0;
}

int LYN__JSON__FIELD(const char *json, int32_t jlen, const char *key, int32_t klen, char *out, int32_t olen) {
    char *js = cob_str_dup(json, jlen), *ky = cob_str_dup(key, klen);
    LynVal *o = lyn_json_parse(js, NULL, 0);
    if (o && o->type == LYN_OBJ && lyn_obj_has(o, ky)) {
        char *v = lyn_to_cstr_alloc(lyn_obj_get(o, ky));
        cob_str_write(out, olen, v);
        free(v);
    } else cob_str_write(out, olen, "");
    lyn_free(o); free(js); free(ky);
    return 0;
}

int LYN__JSON__INT(const char *json, int32_t jlen, const char *key, int32_t klen, int64_t *out) {
    char *js = cob_str_dup(json, jlen), *ky = cob_str_dup(key, klen);
    *out = 0;
    LynVal *o = lyn_json_parse(js, NULL, 0);
    if (o && o->type == LYN_OBJ && lyn_obj_has(o, ky)) *out = lyn_to_int(lyn_obj_get(o, ky));
    lyn_free(o); free(js); free(ky);
    return 0;
}

int LYN__JSON__ARR1(const char *s1, int32_t l1, char *out, int32_t olen) {
    char *a = cob_str_dup(s1, l1);
    LynVal *arr = lyn_arr(); lyn_arr_push(arr, lyn_str(a));
    char *js = lyn_json_stringify(arr);
    cob_out(out, olen, js, "LYN-JSON-ARR1");
    free(js); lyn_free(arr); free(a);
    return 0;
}

int LYN__JSON__ARR2(const char *s1, int32_t l1, const char *s2, int32_t l2, char *out, int32_t olen) {
    char *a = cob_str_dup(s1, l1), *b = cob_str_dup(s2, l2);
    LynVal *arr = lyn_arr(); lyn_arr_push(arr, lyn_str(a)); lyn_arr_push(arr, lyn_str(b));
    char *js = lyn_json_stringify(arr);
    cob_out(out, olen, js, "LYN-JSON-ARR2");
    free(js); lyn_free(arr); free(a); free(b);
    return 0;
}

int LYN__CSV__FROM__QUERY(const char *sql, int32_t slen, const char *pjson, int32_t plen,
                          char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) { cob_str_write(out, olen, ""); return 0; }
    char *s = cob_str_dup(sql, slen), *pj = cob_str_dup(pjson, plen);
    bool whole;
    LynVal *params = sql_values(pj, s, &whole);
    LynVal *rows = whole ? lyn_db_query(ctx->rc->app->db, s, params) : lyn_arr();
    needs_the_file(ctx);
    char *csv = lyn_csv_from_rows(rows);
    cob_out(out, olen, csv, "LYN-CSV-FROM-QUERY");
    free(csv); lyn_free(rows); lyn_free(params); free(s); free(pj);
    return 0;
}

/* Helper called from COBOL to run exact COMP-3 LYN-AMORT-CALC and serialize to JSON */
int LYN__AMORT__JSON(int32_t *cfg_id, int64_t *p_cents, int32_t *rate_bps,
                     int32_t *months, int32_t *fee_bps, int32_t *is_flat,
                     char *out, int32_t olen) {
    LynAmortResult ar;
    lyn_cob_amort_calc((double)(*p_cents) / 100.0, (double)(*rate_bps) / 100.0,
                       *months, (double)(*fee_bps) / 100.0, *is_flat, &ar);
    LynVal *o = lyn_obj();
    lyn_obj_set_int(o, "configId", *cfg_id);
    lyn_obj_set_double(o, "principal", (double)(*p_cents) / 100.0);
    lyn_obj_set_int(o, "termMonths", *months);
    lyn_obj_set_double(o, "annualRatePct", (double)(*rate_bps) / 100.0);
    lyn_obj_set_str(o, "method", *is_flat ? "flat" : "diminishing");
    lyn_obj_set_double(o, "processingFee", ar.processing_fee);
    lyn_obj_set_double(o, "netProceeds", ar.net_proceeds);
    lyn_obj_set_double(o, "monthlyPayment", ar.monthly_payment);
    lyn_obj_set_double(o, "totalInterest", ar.total_interest);
    lyn_obj_set_double(o, "totalPayable", ar.total_payable);
    lyn_obj_set_str(o, "engine", "GnuCOBOL 3.2 COMP-3 (LYN-AMORT-CALC)");
    char *js = lyn_json_stringify(o);
    cob_out(out, olen, js, "LYN-AMORT-JSON");
    free(js); lyn_free(o);
    return 0;
}

/* Helper called from COBOL to compute weekly ShiftGrid payroll via COMP-3 LYN-PAYROLL-CALC */
int LYN__ROSTER__PAYROLL(char *out_json, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app || !ctx->rc->app->db) { cob_str_write(out_json, olen, "{}"); return 0; }
    LynDb *db = ctx->rc->app->db;
    LynVal *emps = lyn_db_query(db, "SELECT e.*, d.name AS dept_name, d.code AS dept_code FROM employees e JOIN departments d ON e.department_id=d.id ORDER BY e.id ASC", NULL);
    LynVal *shifts = lyn_db_query(db, "SELECT * FROM shifts WHERE employee_id IS NOT NULL", NULL);
    LynVal *rows = lyn_arr();
    double grand = 0.0, tot_ot = 0.0;
    for (size_t i = 0; i < lyn_arr_len(emps); i++) {
        LynVal *e = lyn_arr_get(emps, i);
        int64_t eid = lyn_obj_get_int(e, "id", 0);
        double hrs = 0.0; int sc = 0;
        for (size_t j = 0; j < lyn_arr_len(shifts); j++) {
            LynVal *sh = lyn_arr_get(shifts, j);
            if (lyn_obj_get_int(sh, "employee_id", -1) != eid) continue;
            int sh_h=0, sh_m=0, eh_h=0, eh_m=0;
            sscanf(lyn_obj_get_str(sh, "start_time", "00:00"), "%d:%d", &sh_h, &sh_m);
            sscanf(lyn_obj_get_str(sh, "end_time", "00:00"), "%d:%d", &eh_h, &eh_m);
            int smin = sh_h * 60 + sh_m, emin = eh_h * 60 + eh_m;
            if (emin <= smin) emin += 1440;
            int net = emin - smin - (int)lyn_obj_get_int(sh, "break_mins", 30);
            if (net > 0) hrs += net / 60.0;
            sc++;
        }
        double cap = lyn_obj_get_double(e, "max_hours_week", 40.0);
        double rate = lyn_obj_get_double(e, "hourly_rate", 25.0);
        LynPayrollResult pr;
        lyn_cob_payroll_calc(hrs, cap, rate, &pr);
        double ot = hrs > cap ? round((hrs - cap) * 100.0) / 100.0 : 0.0;
        grand += pr.total_pay; tot_ot += ot;
        LynVal *r = lyn_obj();
        lyn_obj_set_int(r, "id", eid);
        lyn_obj_set_str(r, "name", lyn_obj_get_str(e, "name", ""));
        lyn_obj_set_str(r, "dept", lyn_obj_get_str(e, "dept_name", ""));
        lyn_obj_set_str(r, "title", lyn_obj_get_str(e, "title", ""));
        lyn_obj_set_int(r, "shifts", sc);
        lyn_obj_set_double(r, "hours", round(hrs * 100.0) / 100.0);
        lyn_obj_set_double(r, "overtime_hours", ot);
        lyn_obj_set_double(r, "rate", rate);
        lyn_obj_set_double(r, "regular_pay", pr.regular_pay);
        lyn_obj_set_double(r, "overtime_pay", pr.overtime_pay);
        lyn_obj_set_double(r, "total_pay", pr.total_pay);
        lyn_arr_push(rows, r);
    }
    LynVal *res = lyn_obj();
    lyn_obj_set(res, "rows", rows);
    lyn_obj_set_double(res, "totalCost", round(grand * 100.0) / 100.0);
    lyn_obj_set_double(res, "overtimeHours", round(tot_ot * 100.0) / 100.0);
    char *js = lyn_json_stringify(res);
    cob_out(out_json, olen, js, "LYN-ROSTER-PAYROLL");
    free(js); lyn_free(res); lyn_free(emps); lyn_free(shifts);
    return 0;
}

/* ---- JSON, piece by piece: quotes and backslashes in a value stay a part of it ---- */

static int json_put(char *doc, int32_t dlen, const char *key, LynVal *val, const char *who) {
    char *d = cob_str_dup(doc, dlen);
    LynVal *o = *d ? lyn_json_parse(d, NULL, 0) : key ? lyn_obj() : lyn_arr();
    free(d);
    if (!o || o->type != (key ? LYN_OBJ : LYN_ARR)) {
        fprintf(stderr, "[lyn] %s%s: the field doesn't hold %s; it is left as it was. MOVE SPACES to it first.\n", lyn_cobrt_place(), who, key ? "an object {...}" : "a list [...]");
        lyn_free(o);
        lyn_free(val);
        return 1;
    }
    if (key) lyn_obj_set(o, key, val); else lyn_arr_push(o, val);
    char *js = lyn_json_stringify(o);
    size_t n = strlen(js);
    bool fits = n <= (size_t)dlen;
    if (fits) cob_str_write(doc, dlen, js);
    else {
        /* Not an empty document: what is added next would stand in it alone, and an INSERT would put each value into the wrong
         * column. No JSON at all: the next pieces leave it, and a statement or a job doesn't go out with it */
        fprintf(stderr, "[lyn] %s%s: with this value the document is %zu characters and the field has room for %d: it isn't whole any more, "
                        "and nothing takes it. Make the field longer.\n", lyn_cobrt_place(), who, n, (int)dlen);
        cob_str_write(doc, dlen, key ? "{" : "[");
    }
    free(js);
    lyn_free(o);
    return fits ? 0 : 1;
}

/* A value that is itself JSON with { or [ goes in as that: a list in a list, an object in an object */
static LynVal *json_value(const char *v, int32_t vlen) {
    char *s = cob_str_dup(v, vlen);
    LynVal *p = NULL;
    if ((*s == '{' && s[strlen(s) - 1] == '}') || (*s == '[' && s[strlen(s) - 1] == ']')) p = lyn_json_parse(s, NULL, 0);
    if (!p) p = lyn_str(s);
    free(s);
    return p;
}

int LYN__JSON__ADD(char *doc, int32_t dlen, const char *v, int32_t vlen) {
    char *s = cob_str_dup(v, vlen);
    LynVal *o = lyn_str(s); /* values for SQL: always text */
    free(s);
    return json_put(doc, dlen, NULL, o, "LYN-JSON-ADD");
}
int LYN__JSON__ADD__JSON(char *doc, int32_t dlen, const char *v, int32_t vlen) {
    return json_put(doc, dlen, NULL, json_value(v, vlen), "LYN-JSON-ADD-JSON");
}
int LYN__JSON__ADD__INT(char *doc, int32_t dlen, int64_t *v) { return json_put(doc, dlen, NULL, lyn_int(*v), "LYN-JSON-ADD-INT"); }
int LYN__JSON__SET(char *doc, int32_t dlen, const char *k, int32_t klen, const char *v, int32_t vlen) {
    char *key = cob_str_dup(k, klen);
    int r = json_put(doc, dlen, key, lyn_str(""), "LYN-JSON-SET");
    if (!r) r = json_put(doc, dlen, key, json_value(v, vlen), "LYN-JSON-SET");
    free(key);
    return r;
}
int LYN__JSON__SET__TEXT(char *doc, int32_t dlen, const char *k, int32_t klen, const char *v, int32_t vlen) {
    char *key = cob_str_dup(k, klen), *s = cob_str_dup(v, vlen);
    int r = json_put(doc, dlen, key, lyn_str(s), "LYN-JSON-SET-TEXT");
    free(key);
    free(s);
    return r;
}
int LYN__JSON__SET__INT(char *doc, int32_t dlen, const char *k, int32_t klen, int64_t *v) {
    char *key = cob_str_dup(k, klen);
    int r = json_put(doc, dlen, key, lyn_int(*v), "LYN-JSON-SET-INT");
    free(key);
    return r;
}

/* ---- Live, jobs, mail, cache, signed addresses, validation ---- */

int LYN__LIVE__EMIT(const char *ch, int32_t clen, const char *pj, int32_t plen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *c = cob_str_dup(ch, clen);
    LynVal *p = json_value(pj, plen);
    const char *text = p->type == LYN_STR ? p->u.s.ptr : "";
    if (*text == '{' || *text == '[') fprintf(stderr, "[lyn] %sLYN-LIVE-EMIT: what goes to %s isn't whole JSON; it is sent as text. Make the field longer.\n", lyn_cobrt_place(), c);
    lyn_live_emit(&ctx->rc->app->live, c, p);
    lyn_free(p);
    free(c);
    return 0;
}

int LYN__JOB__PROGRESS(int32_t pct, const char *msg, int32_t mlen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->job_id || !ctx->rc || !ctx->rc->app) return 1;
    char *m = cob_str_dup(msg, mlen);
    bool ok = lyn_queue_progress(&ctx->rc->app->queue, ctx->job_id, ctx->job_lease, pct, m);
    free(m);
    return ok ? 0 : 1;
}

/* The number of the job that a program with @Job runs for; 0 elsewhere */
int LYN__JOB__ID(int64_t *out) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *out = ctx ? ctx->job_id : 0;
    return 0;
}

int LYN__STORAGE__URL(const char *path, int32_t plen, int32_t seconds, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *p = cob_str_dup(path, plen), *u = lyn_disk_signed_url(&ctx->rc->app->disk, p, seconds);
    cob_out(out, olen, u ? u : "", "LYN-STORAGE-URL");
    free(u);
    free(p);
    return 0;
}

int LYN__MAIL__SEND(const char *to, int32_t tlen, const char *subj, int32_t slen, const char *body, int32_t blen, int32_t *ok) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    *ok = 0;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *t = cob_str_dup(to, tlen), *s = cob_str_dup(subj, slen), *b = cob_str_dup(body, blen);
    const char *from = lyn_env_get(&ctx->rc->app->env, "MAIL_FROM", "noreply@localhost");
    *ok = lyn_mailer_send(&ctx->rc->app->mailer, from, t, s, b, false) ? 1 : 0;
    free(t); free(s); free(b);
    return 0;
}

int LYN__CACHE__GET(const char *k, int32_t klen, char *out, int32_t olen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *key = cob_str_dup(k, klen);
    LynVal *v = ctx && ctx->rc && ctx->rc->app ? lyn_cache_get(&ctx->rc->app->cache, key) : NULL;
    char *s = lyn_to_cstr_alloc(v);
    cob_out(out, olen, s, "LYN-CACHE-GET");
    free(s); free(key);
    lyn_free(v);
    return 0;
}

int LYN__CACHE__SET(const char *k, int32_t klen, const char *v, int32_t vlen, int32_t seconds) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->rc->app) return 0;
    char *key = cob_str_dup(k, klen), *s = cob_str_dup(v, vlen);
    LynVal *val = lyn_str(s);
    lyn_cache_set(&ctx->rc->app->cache, key, val, seconds);
    lyn_free(val);
    free(key); free(s);
    return 0;
}

/* LYN-VALIDATE USING values rules errors: errors is empty when everything is right */
int LYN__VALIDATE(const char *data, int32_t dlen, const char *rules, int32_t rlen, char *out, int32_t olen) {
    char *d = cob_str_dup(data, dlen), *r = cob_str_dup(rules, rlen);
    LynVal *dv = lyn_json_parse(d, NULL, 0), *rv = lyn_json_parse(r, NULL, 0);
    LynVal *res = dv && rv ? lyn_validate(dv, rv) : NULL;
    if (!res) { fprintf(stderr, "[lyn] %sLYN-VALIDATE: the values and the rules must be JSON objects\n", lyn_cobrt_place()); cob_str_write(out, olen, "{\"_\":\"not checked\"}"); }
    else if (lyn_obj_get_bool(res, "valid", false)) cob_str_write(out, olen, "");
    else {
        char *js = lyn_json_stringify(lyn_obj_get(res, "errors"));
        cob_str_write(out, olen, strlen(js) > (size_t)olen ? "{\"_\":\"not valid\"}" : js);
        free(js);
    }
    lyn_free(res); lyn_free(dv); lyn_free(rv);
    free(d); free(r);
    return 0;
}

/* ---- What the compiler writes around RETURN ( ... ) ---- */

#define NUM_WIDTH 29 /* PIC S9(19)V9(9) SIGN LEADING SEPARATE: sign, 19 digits, 9 decimals */

static LynVal *num_read(const char *f) {
    bool whole = true;
    for (int i = 20; i < NUM_WIDTH; i++) whole = whole && f[i] == '0';
    char t[40];
    if (whole) {
        memcpy(t, f + 1, 19);
        t[19] = '\0';
        uint64_t v = strtoull(t, NULL, 10);
        return *f == '-' ? lyn_int(-(int64_t)(v & INT64_MAX)) : lyn_int((int64_t)(v & INT64_MAX));
    }
    snprintf(t, sizeof(t), "%c%.19s.%.9s", *f == '-' ? '-' : ' ', f + 1, f + 20);
    return lyn_double(strtod(t, NULL));
}

static void num_write(const LynVal *v, char *f) {
    double d = lyn_number_of(v);
    memset(f, '0', NUM_WIDTH);
    char t[64];
    if (v && v->type == LYN_INT) snprintf(t, sizeof(t), "%019llu%09d", (unsigned long long)(v->u.i < 0 ? 0 - (uint64_t)v->u.i : (uint64_t)v->u.i), 0);
    else if (fabs(d) >= 1e19) snprintf(t, sizeof(t), "%028d", 0);
    else {
        char e[64];
        snprintf(e, sizeof(e), "%.9f", lyn_precise(fabs(d), 15));
        char *dot = strchr(e, '.');
        snprintf(t, sizeof(t), "%*s%.*s%s", (int)(19 - (dot - e)), "", (int)(dot - e), e, dot + 1);
        for (char *p = t; *p == ' '; p++) *p = '0';
    }
    memcpy(f + 1, t, NUM_WIDTH - 1);
    *f = d < 0 ? '-' : '+';
}

/* "@NAME" is the value that the browser starts from: the first one of a run counts */
static void bind(const char *name, int32_t nlen, LynVal *v) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *k = cob_str_dup(name, nlen);
    if (ctx && ctx->bindings && !(*k == '@' && lyn_obj_has(ctx->bindings, k))) lyn_obj_set(ctx->bindings, k, v);
    else lyn_free(v);
    free(k);
}

int LYN__BIND__STR(const char *name, int32_t nlen, const char *val, int32_t vlen, int32_t is_json) {
    char *v = cob_str_dup(val, vlen);
    LynVal *p = is_json ? *v ? lyn_json_parse(v, NULL, 0) : lyn_null() : NULL;
    bind(name, nlen, p ? p : lyn_str(v));
    free(v);
    return 0;
}

int LYN__BIND__DEC(const char *name, int32_t nlen, const char *num) { bind(name, nlen, num_read(num)); return 0; }

int LYN__BRANCH(int32_t k, int32_t i) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char n[24];
    snprintf(n, sizeof(n), "k%d", (int)k);
    if (ctx && ctx->branches) lyn_obj_set_int(ctx->branches, n, i);
    return 0;
}

static const LynVal *shared(const char *key, int32_t klen) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    char *k = cob_str_dup(key, klen);
    const LynVal *v = ctx && ctx->rc ? lyn_ctx_get(&ctx->rc->ctx, k) : NULL;
    free(k);
    return v;
}

int LYN__CTX__STR(const char *key, int32_t klen, char *f, int32_t flen) {
    const LynVal *v = shared(key, klen);
    if (!v) return 0;
    char *s = lyn_text_of(v);
    cob_out(f, flen, s, "IS CONTEXT");
    free(s);
    return 0;
}

int LYN__CTX__NUM(const char *key, int32_t klen, char *num) {
    const LynVal *v = shared(key, klen);
    if (v) num_write(v, num);
    return 0;
}

static const LynVal *fn_arg(int32_t i) { return tls_cob_ctx && i > 0 ? lyn_arr_get(tls_cob_ctx->fn_args, (size_t)i - 1) : NULL; }
int LYN__ARG__STR(int32_t i, char *f, int32_t flen) { char *s = lyn_text_of(fn_arg(i)); cob_str_write(f, flen, s); free(s); return 0; }
int LYN__ARG__NUM(int32_t i, char *num) { num_write(fn_arg(i), num); return 0; }

static void fn_return(LynVal *v) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx) { lyn_free(v); return; }
    lyn_free(ctx->fn_result);
    ctx->fn_result = v;
}
int LYN__RET__STR(const char *f, int32_t flen) { char *s = cob_str_dup(f, flen); fn_return(lyn_str(s)); free(s); return 0; }
int LYN__RET__NUM(const char *num, int32_t dec) { (void)dec; fn_return(num_read(num)); return 0; }

int LYN__RENDER__VIEW(int32_t view) {
    LynCobolExecCtx *ctx = tls_cob_ctx;
    if (!ctx || !ctx->rc || !ctx->comp || ctx->rendered_html) return 0;
    ctx->rendered_html = lyn_render_view(ctx->rc, ctx->comp, ctx->bindings, ctx->branches, ctx->children, view);
    return 0;
}
