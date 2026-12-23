#define _POSIX_C_SOURCE 200809L
#include "lyn_eval.h"
#include "lyn_cobol_rt.h"
#include "lyn_crypto.h"
#include "lyn_cobol_abi.h"
#include "lyn_http.h"
#include "lyn_markup.h"
#include "lyn_runtime_files.h"
#include "lyn_visitor.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Request Lifecycle
 * ========================================================================= */

static void refresh_user(LynReqCtx *rc);
static bool session_counts(LynReqCtx *rc, const LynVal *user);

void lyn_req_init(LynReqCtx *rc, LynApp *app, LynVal *req_obj) {
    memset(rc, 0, sizeof(*rc));
    rc->app = app;
    rc->req = req_obj ? req_obj : lyn_obj();
    lyn_page_init(&rc->page);
    lyn_ctx_init(&rc->ctx);
    rc->used_comps = lyn_obj();
    rc->live_from = app ? lyn_live_last(&app->live) : 0;

    const char *cname = app && app->config ? lyn_obj_get_str(app->config, "sessionCookie", "lyn_session") : "lyn_session";
    if (!lyn_cookie_name_ok(cname)) cname = "lyn_session";
    const char *secret = app ? lyn_env_app_key(&app->env) : ""; /* no app: no session is accepted */
    bool secure = app ? lyn_env_is_prod(&app->env) : false;
    lyn_session_init(&rc->session, cname, secret, secure);
    lyn_app_database(app);
    if (app && app->db) lyn_session_use_store(&rc->session, app->db);

    LynVal *cookies = lyn_obj_get(rc->req, "cookies");
    if (cookies) {
        const char *cval = lyn_obj_get_str(cookies, cname, "");
        if (cval && *cval) lyn_session_load(&rc->session, cval);
        rc->unknown = rc->session.unread;
    }
    LynVal *su = lyn_session_get(&rc->session, "_user");
    if (su && su->type == LYN_OBJ && session_counts(rc, su)) {
        rc->user = lyn_clone(su);
        refresh_user(rc);
    }
}

/* ---------------- Signing in, and who is still who ----------------
 * lyn.json may name the table the accounts are in:
 *   "auth": { "table": "members", "id": "id" }
 * Then every request looks the signed-in account up again: a deleted account is signed out at once, a
 * changed role counts at once, and a changed password ends the sessions made with the old one. */

/* "id" is what the configured key column has, also in a table with a column "id" that is something else */
static void key_as_id(LynVal *row, const char *col) {
    if (row && strcmp(col, "id") != 0 && lyn_obj_has(row, col)) lyn_obj_set(row, "id", lyn_clone(lyn_obj_get(row, col)));
}

static LynVal *user_row(LynReqCtx *rc, const LynVal *id) {
    LynVal *cfg = rc->app && rc->app->config ? lyn_obj_get(rc->app->config, "auth") : NULL;
    const char *table = lyn_obj_get_str(cfg, "table", "");
    const char *col = lyn_obj_get_str(cfg, "id", "id");
    if (!*table || !rc->app->db || !id) return NULL;
    char sql[256];
    snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" WHERE \"%s\" = ?", table, col);
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_clone(id));
    LynVal *row = lyn_db_query_one(rc->app->db, sql, p);
    lyn_free(p);
    key_as_id(row, col);
    return row;
}

static bool has_user_table(const LynReqCtx *rc) {
    LynVal *cfg = rc->app && rc->app->config ? lyn_obj_get(rc->app->config, "auth") : NULL;
    return *lyn_obj_get_str(cfg, "table", "") != '\0';
}

static void password_mark(const LynVal *row, char out[17]) {
    out[0] = '\0';
    for (size_t i = 0; row && i < row->u.o.len; i++) {
        if (lyn_strncasecmp(row->u.o.entries[i].key, "password", 8) != 0) continue;
        const char *h = lyn_as_str(row->u.o.entries[i].val, "");
        char hex[65];
        lyn_sha256_hex((const uint8_t *)h, strlen(h), hex);
        memcpy(out, hex, 16); out[16] = '\0';
        return;
    }
}

static void refresh_user(LynReqCtx *rc) {
    if (!has_user_table(rc)) return;
    unsigned failures = lyn_db_read_failures(NULL);
    LynVal *row = user_row(rc, lyn_obj_get(rc->user, "id"));
    char mark[17];
    if (!row && lyn_db_read_failures(NULL) != failures) { /* not gone: nobody knows. The session stays for when the table can be read */
        lyn_free(rc->user);
        rc->user = NULL;
        rc->unknown = true;
        return;
    }
    password_mark(row, mark);
    if (!row || strcmp(mark, lyn_obj_get_str(rc->session.data, "_pwm", "")) != 0) {
        lyn_free(row);
        lyn_req_logout(rc);
        return;
    }
    for (size_t i = 0; i < rc->user->u.o.len; i++) {
        LynKV *kv = &rc->user->u.o.entries[i];
        LynVal *now = lyn_obj_get(row, kv->key);
        if (now) { lyn_free(kv->val); kv->val = lyn_clone(now); }
    }
    lyn_free(row);
}

bool lyn_req_login(LynReqCtx *rc, const LynVal *user) {
    LynVal *id = user && user->type == LYN_OBJ ? lyn_obj_get(user, "id") : NULL;
    if (!id || (id->type != LYN_INT && (id->type != LYN_STR || !id->u.s.len))) return false;
    LynVal *u = lyn_clone(user);
    lyn_db_drop_secrets(u);
    lyn_session_regenerate(&rc->session);
    if (has_user_table(rc)) {
        LynVal *row = user_row(rc, id);
        if (!row) { lyn_free(u); return false; }
        char mark[17];
        password_mark(row, mark);
        lyn_session_set(&rc->session, "_pwm", lyn_str(mark));
        lyn_free(row);
    }
    lyn_session_set(&rc->session, "_quick", lyn_bool(false));
    lyn_session_set(&rc->session, "_user", lyn_clone(u));
    lyn_free(rc->user);
    rc->user = u;
    return true;
}

void lyn_req_logout(LynReqCtx *rc) {
    lyn_session_del(&rc->session, "_user");
    lyn_session_del(&rc->session, "_pwm");
    lyn_session_del(&rc->session, "_quick");
    lyn_session_regenerate(&rc->session);
    lyn_free(rc->user);
    rc->user = NULL;
}

/* ---------------- The quick sign-in of the Admin Console ---------------- */

bool lyn_quick_possible(const LynApp *app) {
    return app && !lyn_env_is_prod(&app->env) && !*lyn_obj_get_str(lyn_obj_get(app->config, "admin"), "ability", "") &&
           !*lyn_env_get(&app->env, "LYN_ADMIN_PASSWORD", "") && !*lyn_env_get(&app->env, "LYN_ADMIN_PASSWORD_HASH", "") &&
           !*lyn_env_get(&app->env, "LYN_ADMIN_TOKEN", "");
}

/* What "_quick" holds: false for a session with a password behind it, this for one of the quick sign-in, true for one that
 * version 0.2.1 made (without an account), and nothing before that */
static const char QUICK_ACCOUNT[] = "account";

bool lyn_req_login_quick(LynReqCtx *rc, const LynVal *account) {
    bool in = lyn_quick_possible(rc->app) && lyn_req_login(rc, account);
    if (in) lyn_session_set(&rc->session, "_quick", lyn_str(QUICK_ACCOUNT));
    return in;
}

/* A session with a password behind it counts everywhere. One of the quick sign-in counts at this computer, and ends
 * when there is no quick sign-in any more. Up to 0.2.1 it made up an account ("admin", "Dev Admin"), and up to 0.2.0
 * a tunnel's visitor could have made one: those sessions end. */
static bool session_counts(LynReqCtx *rc, const LynVal *user) {
    const LynVal *quick = lyn_session_get(&rc->session, "_quick");
    if (quick && strcmp(lyn_as_str(quick, ""), QUICK_ACCOUNT) == 0) {
        if (!lyn_quick_possible(rc->app)) { lyn_req_logout(rc); return false; }
        return lyn_local_visitor(rc->req) && lyn_asks_for_this_computer(rc->req);
    }
    bool made_up = strcmp(lyn_obj_get_str(user, "id", ""), "admin") == 0 && strcmp(lyn_obj_get_str(user, "name", ""), "Dev Admin") == 0;
    if (!lyn_is_truthy(quick) && (quick || !made_up)) return true;
    lyn_req_logout(rc);
    return false;
}

/* ---------------- Guards ----------------
 * One place for pages, endpoints and server functions: @RateLimit, @Auth, @Permission. 0 = go on, else the
 * status to answer. What isn't understood refuses; the compiler has already reported it by then. */

static const LynVal *ann_args(const LynVal *anns, const char *name) { return lyn_obj_get(lyn_obj_get(anns, name), "_args"); }

int lyn_guard(LynReqCtx *rc, const LynVal *anns, const char *what, char *err, size_t cap) {
    if (lyn_obj_has(anns, "RateLimit")) {
        const LynVal *a = ann_args(anns, "RateLimit");
        int max = (int)lyn_as_int(lyn_arr_get(a, 0), 0), win = (int)lyn_as_int(lyn_arr_get(a, 1), 60);
        char *key = NULL;
        LynBuf b; lynbuf_init(&b);
        char from[64];
        lyn_address_key(lyn_obj_get_str(rc->req, "ip", "?"), from);
        lynbuf_appendf(&b, "%s|%s", what ? what : "", from);
        key = b.data;
        int retry = 0;
        bool ok = max > 0 && win > 0 && lyn_rl_allow(&rc->app->rl, key, max, win, &retry);
        lynbuf_free(&b);
        if (!ok) {
            rc->retry_after = retry;
            snprintf(err, cap, "Too many requests. Try again in %d seconds.", retry > 0 ? retry : 1);
            return 429;
        }
    }
    if (!rc->user && rc->unknown && (lyn_obj_has(anns, "Auth") || lyn_obj_has(anns, "Permission"))) { snprintf(err, cap, LYN_NO_DATABASE); return 503; }
    if (lyn_obj_has(anns, "Auth")) {
        if (!rc->user) { snprintf(err, cap, "Sign in first"); return 401; }
        const LynVal *roles = ann_args(anns, "Auth");
        const char *role = lyn_obj_get_str(rc->user, "role", "");
        bool ok = lyn_arr_len(roles) == 0;
        for (size_t i = 0; i < lyn_arr_len(roles); i++)
            if (*role && strcmp(lyn_as_str(lyn_arr_get(roles, i), ""), role) == 0) ok = true;
        if (!ok) { snprintf(err, cap, "You may not do this"); return 403; }
    }
    if (lyn_obj_has(anns, "Permission")) {
        if (!rc->user) { snprintf(err, cap, "Sign in first"); return 401; }
        if (!lyn_req_can(rc, lyn_as_str(lyn_arr_get(ann_args(anns, "Permission"), 0), ""))) {
            snprintf(err, cap, "You may not do this");
            return 403;
        }
    }
    return 0;
}

bool lyn_req_can(LynReqCtx *rc, const char *perm) {
    if (!rc->user || !rc->app || !rc->app->perms || !perm || !*perm) return false;
    char *uid = lyn_to_cstr_alloc(lyn_obj_get(rc->user, "id"));
    bool ok = *uid && lyn_perms_can_as(rc->app->perms, uid, lyn_obj_get_str(rc->user, "role", ""), perm);
    free(uid);
    return ok;
}

void lyn_req_free(LynReqCtx *rc) {
    if (!rc) return;
    lyn_page_free(&rc->page);
    lyn_session_free(&rc->session);
    lyn_ctx_free(&rc->ctx);
    lyn_free(rc->user);
    lyn_free(rc->used_comps);
    lyn_free(rc->route_info);
    memset(rc, 0, sizeof(*rc));
}

/* =========================================================================
 * Functions, endpoints, components and the document
 * ========================================================================= */

static bool check_param_type(const char *expected, const LynVal *v) {
    if (!expected || !*expected || !v) return true;
    if (strcmp(expected, "int") == 0)    return v->type == LYN_INT;
    if (strcmp(expected, "float") == 0)  return v->type == LYN_INT || v->type == LYN_DOUBLE;
    if (strcmp(expected, "string") == 0) return v->type == LYN_STR;
    if (strcmp(expected, "bool") == 0)   return v->type == LYN_BOOL;
    if (strcmp(expected, "array") == 0)  return v->type == LYN_ARR;
    if (strcmp(expected, "object") == 0) return v->type == LYN_OBJ;
    return true;
}

/* Runs one compiled program with its own execution state. NULL with *status and err when it threw. */
static LynVal *run_with_job(LynReqCtx *rc, const char *prog, const LynVal *args, const LynVal *job, int *status, char *err, size_t cap) {
    void *sym = lyn_app_find_cobol_fn(rc->app, prog);
    if (!sym) {
        *status = 500;
        snprintf(err, cap, "Server error");
        fprintf(stderr, "[lyn] program %s is not in the compiled app\n", prog);
        return NULL;
    }
    LynCobolExecCtx *prev = lyn_cobrt_current();
    LynCobolExecCtx ectx;
    memset(&ectx, 0, sizeof(ectx));
    ectx.rc = rc;
    ectx.rpc_args = (LynVal *)args;
    ectx.bindings = lyn_obj();
    ectx.job_id = lyn_obj_get_int(job, "id", 0);
    ectx.job_lease = lyn_obj_get_str(job, "lease", "");
    lyn_cobrt_enter(&ectx);
    lyn_cobrt_invoke(sym);
    lyn_cobrt_leave(prev);
    lyn_free(ectx.bindings);
    free(ectx.rendered_html);
    if (ectx.has_error) {
        *status = ectx.error_status >= 400 ? ectx.error_status : 400;
        snprintf(err, cap, "%s", ectx.error_msg);
        lyn_free(ectx.rpc_result);
        return NULL;
    }
    return ectx.rpc_result ? ectx.rpc_result : lyn_null();
}

static LynVal *run_program(LynReqCtx *rc, const char *prog, const LynVal *args, int *status, char *err, size_t cap) {
    return run_with_job(rc, prog, args, NULL, status, err, cap);
}

LynVal *lyn_eval_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          bool is_rpc, int *http_status_out, char *err_buf, size_t err_cap) {
    return lyn_call_function(rc, fn_name, args, is_rpc ? LYN_CALL_BROWSER : LYN_CALL_SERVER, http_status_out, err_buf, err_cap);
}

/* A value as a @Params type wants it (form values come as text); *ok false when it can't be */
static LynVal *coerce_arg(const LynVal *v, const char *type, bool *ok) {
    *ok = true;
    if (!v || v->type == LYN_NULL) {
        if (strcmp(type, "int") == 0) return lyn_int(0);
        if (strcmp(type, "float") == 0) return lyn_double(0);
        if (strcmp(type, "bool") == 0) return lyn_bool(false);
        if (strcmp(type, "array") == 0) return lyn_arr();
        if (strcmp(type, "object") == 0) return lyn_obj();
        return lyn_str("");
    }
    if (strcmp(type, "int") == 0) {
        if (v->type == LYN_INT) return lyn_clone(v);
        if (v->type == LYN_DOUBLE && v->u.d >= -9.2e18 && v->u.d <= 9.2e18 && v->u.d == (double)(int64_t)v->u.d) return lyn_int((int64_t)v->u.d);
        if (v->type == LYN_STR) {
            char *t = lyn_trim_alloc(v->u.s.ptr), *end = NULL;
            errno = 0;
            long long n = *t ? strtoll(t, &end, 10) : 0;
            bool good = *t && end && !*end && errno == 0 && strlen(v->u.s.ptr) == v->u.s.len; /* (no NUL inside) */
            bool empty = !*t;
            free(t);
            if (good) return lyn_int(n);
            if (empty) return lyn_int(0);
        }
        *ok = false;
        return NULL;
    }
    if (strcmp(type, "float") == 0) {
        if (v->type == LYN_INT || v->type == LYN_DOUBLE) return lyn_clone(v);
        if (v->type == LYN_STR) {
            char *t = lyn_trim_alloc(v->u.s.ptr), *end = NULL;
            double d = *t ? strtod(t, &end) : 0;
            bool good = *t && end && !*end && d == d && d - d == 0 && strlen(v->u.s.ptr) == v->u.s.len;
            bool empty = !*t;
            free(t);
            if (good) return lyn_double(d);
            if (empty) return lyn_double(0);
        }
        *ok = false;
        return NULL;
    }
    if (strcmp(type, "bool") == 0) {
        if (v->type == LYN_BOOL) return lyn_clone(v);
        if (v->type == LYN_INT) return lyn_bool(v->u.i != 0);
        if (v->type == LYN_STR) return lyn_bool(strcmp(v->u.s.ptr, "true") == 0 || strcmp(v->u.s.ptr, "1") == 0 || strcmp(v->u.s.ptr, "on") == 0);
        *ok = false;
        return NULL;
    }
    if (strcmp(type, "string") == 0) {
        if (v->type == LYN_STR) return lyn_clone(v);
        if (v->type == LYN_INT || v->type == LYN_DOUBLE || v->type == LYN_BOOL) { char *s = lyn_to_cstr_alloc(v); LynVal *r = lyn_str(s); free(s); return r; }
        *ok = false;
        return NULL;
    }
    if (strcmp(type, "array") == 0 && v->type != LYN_ARR) { *ok = false; return NULL; }
    if (strcmp(type, "object") == 0 && v->type != LYN_OBJ) { *ok = false; return NULL; }
    return lyn_clone(v);
}

LynVal *lyn_args_from_object(const LynVal *params, const LynVal *args, char *bad, size_t cap) {
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(params); i++) {
        const LynVal *p = lyn_arr_get(params, i);
        const char *name = lyn_obj_get_str(p, "name", "");
        bool ok = true;
        LynVal *v = coerce_arg(args && args->type == LYN_OBJ ? lyn_obj_get(args, name) : NULL, lyn_obj_get_str(p, "type", "string"), &ok);
        if (!ok) { snprintf(bad, cap, "%s", name); lyn_free(out); return NULL; }
        lyn_arr_push(out, v);
    }
    return out;
}

LynVal *lyn_call_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          int from, int *http_status_out, char *err_buf, size_t err_cap) {
    int st_dummy; char eb_dummy[64];
    int *status = http_status_out ? http_status_out : &st_dummy;
    char *err = err_buf && err_cap ? err_buf : eb_dummy;
    size_t cap = err_buf && err_cap ? err_cap : sizeof(eb_dummy);
    *status = 200;
    err[0] = '\0';

    /* From the browser only what browser code calls: the wire names the compiler collected. Everything
     * else, whether it exists or not, gets one and the same answer. */
    const char *name = fn_name ? fn_name : "";
    if (from == LYN_CALL_BROWSER) name = rc && rc->app ? lyn_obj_get_str(rc->app->rpc, name, "") : "";
    LynVal *fn = rc && rc->app ? lyn_obj_get(rc->app->functions, name) : NULL;
    if (fn && from == LYN_CALL_ADMIN && !lyn_obj_has(lyn_obj_get(fn, "annotations"), "Admin")) fn = NULL;
    if (!fn) {
        *status = 404;
        snprintf(err, cap, "Unknown function");
        return NULL;
    }
    if (from != LYN_CALL_SERVER) {
        int st = lyn_guard(rc, lyn_obj_get(fn, "annotations"), name, err, cap);
        if (st) { *status = st; return NULL; }
    }
    /* H-24: exactly the declared parameters, each of the declared type */
    LynVal *params = lyn_obj_get(fn, "params");
    if (from != LYN_CALL_SERVER) {
        if (lyn_arr_len(args) != lyn_arr_len(params)) {
            *status = 422;
            snprintf(err, cap, "Expected %zu arguments, got %zu", lyn_arr_len(params), lyn_arr_len(args));
            return NULL;
        }
        for (size_t i = 0; i < lyn_arr_len(params); i++) {
            LynVal *pm = lyn_arr_get(params, i);
            const char *pt = lyn_obj_get_str(pm, "type", "");
            if (!check_param_type(pt, lyn_arr_get(args, i))) {
                *status = 422;
                snprintf(err, cap, "Type mismatch for parameter '%s' (expected %s)", lyn_obj_get_str(pm, "name", "?"), pt);
                return NULL;
            }
        }
    }
    return run_program(rc, lyn_obj_get_str(fn, "program", name), args, status, err, cap);
}

/* A worker runs the program with @Job for this type. NULL with err when it threw or there is none */
LynVal *lyn_run_job(LynReqCtx *rc, const LynVal *job, int *status, char *err, size_t cap) {
    const char *type = lyn_obj_get_str(job, "type", "");
    const LynVal *fn = lyn_obj_get(rc->app->functions, lyn_obj_get_str(rc->app->jobs, type, ""));
    if (!fn) { *status = 500; snprintf(err, cap, "No program has *> @Job(\"%s\")", type); return NULL; }
    /* a list gives the program its items, anything else is its one argument */
    const char *payload = lyn_obj_get_str(job, "payload", "");
    LynVal *args = lyn_json_parse(payload, NULL, 0);
    if (!args && *payload) { *status = 500; snprintf(err, cap, "The values of this job aren't JSON, so its program didn't run"); return NULL; }
    if (!args || args->type != LYN_ARR) {
        LynVal *one = lyn_arr();
        lyn_arr_push(one, args ? args : lyn_obj());
        args = one;
    }
    LynVal *r = run_with_job(rc, lyn_obj_get_str(fn, "program", ""), args, job, status, err, cap);
    lyn_free(args);
    return r;
}

LynVal *lyn_eval_endpoint(LynReqCtx *rc, const LynVal *ep_ast, int *status, char *err, size_t cap) {
    return run_program(rc, lyn_obj_get_str(ep_ast, "program", ""), NULL, status, err, cap);
}

/* Draws one component: its own COBOL program runs and comes to one of its RETURNs. Guards above a component
 * that is used as a tag count as they do above a page: who may not see it gets nothing in its place. */
#define MAX_DEPTH 60

static char *render(LynReqCtx *rc, const char *name, const LynVal *props, const char *children, bool guarded) {
    LynVal *comp = rc && rc->app && name ? lyn_obj_get(rc->app->components, name) : NULL;
    if (!comp) return lyn_strdup("");
    char err[256];
    if (!guarded && lyn_guard(rc, lyn_obj_get(comp, "annotations"), name, err, sizeof(err))) return lyn_strdup("");
    if (rc->depth >= MAX_DEPTH) {
        if (!rc->too_deep) fprintf(stderr, "[lyn] <%s> is %d components deep: does it contain itself?\n", name, MAX_DEPTH);
        rc->too_deep = true;
        return lyn_strdup("");
    }
    void *sym = lyn_app_find_cobol_fn(rc->app, lyn_obj_get_str(comp, "program", ""));
    if (!sym) { fprintf(stderr, "[lyn] component %s is not in the compiled app\n", name); return lyn_strdup(""); }
    LynVal *none = props ? NULL : lyn_obj();
    LynCobolExecCtx *prev = lyn_cobrt_current(), in;
    memset(&in, 0, sizeof(in));
    in.rc = rc;
    in.comp = comp;
    in.children = children ? children : "";
    in.props = props ? props : none;
    in.bindings = lyn_obj();
    in.branches = lyn_obj();
    rc->depth++;
    lyn_cobrt_enter(&in);
    lyn_cobrt_invoke(sym);
    lyn_cobrt_leave(prev);
    rc->depth--;
    if (in.has_error) { rc->threw = true; lyn_log(&rc->app->env, rc->threw_at, "%s: %s", name, in.error_msg); }
    char *html = in.rendered_html ? in.rendered_html : lyn_strdup("");
    lyn_free(in.bindings);
    lyn_free(in.branches);
    lyn_free(in.rpc_result);
    lyn_free(none);
    return html;
}

char *lyn_render_component(LynReqCtx *rc, const char *name, const LynVal *props, const char *children) { return render(rc, name, props, children, false); }
char *lyn_render_page(LynReqCtx *rc, const char *name, const LynVal *props, const char *children) { return render(rc, name, props, children, true); }

static void script_tag(const LynReqCtx *rc, LynBuf *b, const char *file) {
    const LynRuntimeFile *f = rc->inline_js ? lyn_runtime_file(file) : NULL;
    if (f) {
        lynbuf_puts(b, "\n<script data-lyn-runtime>\n");
        const char *p = (const char *)f->data, *end = p + f->len, *hit;
        while (p < end && (hit = strstr(p, "</script"))) { lynbuf_append(b, p, (size_t)(hit - p)); lynbuf_puts(b, "<\\/script"); p = hit + 8; }
        if (p < end) lynbuf_append(b, p, (size_t)(end - p));
        lynbuf_puts(b, "\n</script>");
        return;
    }
    lynbuf_appendf(b, "\n<script src=\"/_lyn/assets/%s?v=%s\" data-lyn-runtime></script>", file, lyn_runtime_version());
}

/* A page without interactive parts gets no JavaScript; others get the files they use. In development a page that is changed
 * is swapped in where it is open, which loads no files, and it may need any of them then: so all of them are there. */
void lyn_render_scripts(const LynReqCtx *rc, LynBuf *b) {
    const struct { const char *file; bool used; } ALL[] = {{"lyn.js", rc->needs_lyn}, {"blocks.js", rc->needs_blocks}, {"context.js", rc->needs_context}, {"server.js", rc->needs_server},
                                                           {"live.js", rc->needs_live}, {"nav.js", false}, {"hmr.js", false}, {"cobol.js", rc->needs_lyn}};
    for (size_t i = 0; i < sizeof(ALL) / sizeof(*ALL); i++) if (ALL[i].used || rc->dev) script_tag(rc, b, ALL[i].file);
}

char *lyn_render_document(LynReqCtx *rc, const char *body_html) {
    const char *body = body_html ? body_html : "";
    if (lyn_strncasecmp(body, "<!doctype", 9) == 0 || lyn_strncasecmp(body, "<html", 5) == 0) return lyn_strdup(body);
    LynBuf b; lynbuf_init(&b);
    const char *title = (rc->page.title && rc->page.title[0]) ? rc->page.title
                      : (rc->app && rc->app->config ? lyn_obj_get_str(rc->app->config, "name", "Lyn COBOL App") : "Lyn COBOL App");
    const char *lang = rc->app && rc->app->config ? lyn_obj_get_str(rc->app->config, "lang", "en") : "en";
    lynbuf_puts(&b, "<!DOCTYPE html>\n<html lang=\"");
    lyn_html_escape_into(lang, strlen(lang), &b);
    lynbuf_puts(&b, "\">\n<head>\n<meta charset=\"utf-8\" />\n"
                    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\" />\n<title>");
    lyn_html_escape_into(title, strlen(title), &b);
    lynbuf_puts(&b, "</title>\n");
    if (rc->dev) lynbuf_puts(&b, "<meta name=\"lyn-hmr\" content=\"/_lyn/hmr\" />\n");
    for (size_t i = 0; i < lyn_arr_len(rc->page.stylesheets); i++) {
        char *safe = lyn_safe_attr_url("href", lyn_as_str(lyn_arr_get(rc->page.stylesheets, i), ""));
        lynbuf_puts(&b, "<link rel=\"stylesheet\" href=\"");
        lyn_html_escape_into(safe, strlen(safe), &b);
        lynbuf_puts(&b, "\" />\n");
        free(safe);
    }
    for (size_t i = 0; i < lyn_arr_len(rc->page.head_tags); i++) {
        lynbuf_puts(&b, lyn_as_str(lyn_arr_get(rc->page.head_tags, i), ""));
        lynbuf_putc(&b, '\n');
    }
    lynbuf_puts(&b, "</head>\n<body>\n");
    lynbuf_puts(&b, body);

    lyn_render_scripts(rc, &b);
    if (rc->needs_lyn) {
        lynbuf_puts(&b, "\n<script data-lyn-components>\n");
        for (size_t i = 0; i < rc->used_comps->u.o.len; i++) lynbuf_puts(&b, lyn_as_str(rc->used_comps->u.o.entries[i].val, ""));
        lynbuf_puts(&b, "</script>");
    }
    for (size_t i = 0; i < lyn_arr_len(rc->page.scripts); i++) {
        char *safe = lyn_safe_attr_url("href", lyn_as_str(lyn_arr_get(rc->page.scripts, i), ""));
        lynbuf_puts(&b, "\n<script src=\"");
        lyn_html_escape_into(safe, strlen(safe), &b);
        lynbuf_puts(&b, "\"></script>");
        free(safe);
    }
    lynbuf_puts(&b, "\n</body>\n</html>\n");
    return lynbuf_steal(&b);
}
