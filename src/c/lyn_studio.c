/* Lyn Studio (/_lyn/studio, development only): the page every Lyn port serves (runtime/ui/studio.html, the same file
 * as lyn-php's) and its API, as lyn-php's docs/studio-api.md says. What differs in this port (names, texts and code
 * samples in COBOL) comes from lyn_devtools.c; the UI & Generator tab is in lyn_studio_ui.c. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"
#include "lyn_compiler.h"
#include "lyn_devtools.h"
#include "lyn_project.h"
#include "lyn_runtime_files.h"
#include "lyn_worker.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* =========================================================================
 * Answers
 * ========================================================================= */

static void no_store(LynHttpResponse *resp) {
    lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
    lyn_obj_set_str(resp->headers, "X-Content-Type-Options", "nosniff");
    lyn_obj_set_str(resp->headers, "X-Frame-Options", "DENY");
    lyn_obj_set_str(resp->headers, "Referrer-Policy", "no-referrer");
}

/* Answers v (and frees it) */
static void reply(LynHttpResponse *resp, int status, LynVal *v) {
    lyn_http_resp_set_json(resp, status, v);
    lyn_free(v);
}

static void fail(LynHttpResponse *resp, int status, const char *msg) {
    LynVal *e = lyn_obj();
    lyn_obj_set_str(e, "error", msg);
    reply(resp, status, e);
}

static LynVal *ok_obj(void) {
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    return o;
}

/* The JSON body of a request, or an empty object (borrowed; never NULL) */
static const LynVal *body_of(LynReqCtx *rc) {
    static LynVal *empty = NULL;
    if (!empty) empty = lyn_obj();
    const LynVal *b = lyn_obj_get(rc->req, "body");
    return b && b->type == LYN_OBJ ? b : empty;
}

/* A field that turns something on: true (also 1 and "1"); false, 0, "0", "" and null are off. Anything else ("yes", 2,
 * [1]) is refused before the action runs (mutation()), so it never turns writing on by its type */
static int flag_value(const LynVal *v) {
    if (!v || v->type == LYN_NULL) return 0;
    if (v->type == LYN_BOOL) return v->u.b;
    if (v->type == LYN_INT && (v->u.i == 0 || v->u.i == 1)) return (int)v->u.i;
    if (v->type == LYN_STR && (strcmp(v->u.s.ptr, "1") == 0 || strcmp(v->u.s.ptr, "0") == 0 || !v->u.s.len)) return v->u.s.len && v->u.s.ptr[0] == '1';
    return -1;
}
static bool truthy(const LynVal *v) { return flag_value(v) == 1; }

static int64_t int_of(const LynVal *v, int64_t fallback) {
    if (!v) return fallback;
    if (v->type == LYN_INT) return v->u.i;
    if (v->type == LYN_DOUBLE) return (int64_t)v->u.d;
    if (v->type == LYN_STR && v->u.s.len) {
        char *end = NULL;
        long long n = strtoll(v->u.s.ptr, &end, 10);
        return end && *end == '\0' ? (int64_t)n : fallback;
    }
    return fallback;
}

static double ms_since(const struct timespec *t0) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0->tv_sec) * 1000.0 + (t1.tv_nsec - t0->tv_nsec) / 1e6;
    return (double)(int64_t)(ms * 100 + 0.5) / 100;
}

/* =========================================================================
 * Guards (docs/studio-api.md: host, cross-site, who; then per action)
 * ========================================================================= */

/* NULL when the request may reach Studio, else why not (and the status); msg holds a longer reason */
static const char *refused(LynApp *app, LynReqCtx *rc, int *status, char *msg, size_t cap) {
    const LynVal *hdrs = lyn_obj_get(rc->req, "headers");
    *status = 403;
    /* Off in production: as if there were no Studio */
    if (!app || lyn_env_is_prod(&app->env)) { *status = 404; return "Not Found"; }
    /* DNS rebinding: only names that can't be pointed at this computer by another site's DNS */
    const char *host = lyn_http_header(hdrs, "Host");
    if (host && *host) {
        char name[256];
        lyn_host_name(host, name, sizeof(name));
        if (!lyn_host_is_local_name(name) && !lyn_host_in_env_list(app, "LYN_STUDIO_HOSTS", name))
            return "Lyn Studio doesn't answer to this host name: only to localhost, *.localhost, IP addresses and the names "
                   "you allow, so that a page on another site can't reach it through DNS rebinding. To open Studio at this "
                   "name, add LYN_STUDIO_HOSTS=<name> to .env";
    }
    /* Stricter than a browser's cross-site: same-site (another port on this computer) and Origin: null too */
    if (lyn_http_is_cross_site(rc->req)) return "Lyn dev tools do not answer requests from other sites. Open the URL directly.";
    /* Who: the developer, at this computer: not another computer, and nobody through a proxy or tunnel here */
    if (!lyn_local_visitor(rc->req)) {
        char why[400];
        lyn_local_reason(rc->req, why, sizeof(why));
        snprintf(msg, cap, "Lyn Studio is restricted to localhost%s", why);
        return msg;
    }
    return NULL;
}

/* A call made by Studio's own page: X-Lyn-Studio: 1, which another site can't add without a preflight Studio never
 * answers, and nothing says it came from elsewhere */
static bool studio_call(LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *hdrs = lyn_obj_get(rc->req, "headers");
    const char *x = lyn_http_header(hdrs, "X-Lyn-Studio");
    if (!x || strcmp(x, "1") != 0) { fail(resp, 403, "Missing X-Lyn-Studio header"); return false; }
    if (lyn_http_is_cross_site(rc->req)) { fail(resp, 403, "Cross-site requests to Lyn Studio are not allowed"); return false; }
    return true;
}

static bool mutation(LynReqCtx *rc, LynHttpResponse *resp) {
    if (strcmp(lyn_obj_get_str(rc->req, "method", "GET"), "POST") != 0) {
        lyn_obj_set_str(resp->headers, "Allow", "POST");
        fail(resp, 405, "Method Not Allowed");
        return false;
    }
    if (!studio_call(rc, resp)) return false;
    /* The body: a JSON object, or nothing. Broken JSON, a list or a text is a mistake, not {} */
    const LynVal *rawv = lyn_obj_get(rc->req, "raw_body");
    const char *raw = rawv && rawv->type == LYN_STR ? rawv->u.s.ptr : "";
    size_t len = rawv && rawv->type == LYN_STR ? rawv->u.s.len : 0, at = 0;
    while (at < len && isspace((unsigned char)raw[at])) at++;
    if (at < len) {
        LynVal *body = lyn_json_parse_ex(raw, len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
        if (!body || body->type != LYN_OBJ) { lyn_free(body); fail(resp, 400, "Send a JSON object"); return false; }
        lyn_obj_set(rc->req, "body", body); /* also without Content-Type: application/json */
    }
    static const char *const FLAGS[] = {"allowWrite", "all", "force", "virtual", "auth", NULL};
    for (int i = 0; FLAGS[i]; i++) {
        if (flag_value(lyn_obj_get(body_of(rc), FLAGS[i])) >= 0) continue;
        char msg[80];
        snprintf(msg, sizeof(msg), "\"%s\" must be true or false", FLAGS[i]);
        fail(resp, 422, msg);
        return false;
    }
    return true;
}

/* A page Studio shows in its own frame, which can't carry a header: the browser must say it is same-origin */
static bool frame(LynReqCtx *rc, LynHttpResponse *resp) {
    const char *site = lyn_http_header(lyn_obj_get(rc->req, "headers"), "Sec-Fetch-Site");
    if (!site || lyn_strcasecmp(site, "same-origin") != 0) {
        const char *msg = "Lyn Studio only shows this page inside Studio itself (it needs a browser that sends Sec-Fetch-Site: same-origin).";
        lyn_http_resp_set_body(resp, 403, "text/plain; charset=utf-8", msg, strlen(msg));
        return false;
    }
    if (lyn_origin_mismatch(rc->req)) { fail(resp, 403, "Cross-origin requests to Lyn Studio are not allowed"); return false; }
    return true;
}

/* =========================================================================
 * Overview
 * ========================================================================= */

static bool env_key_is_secret(const char *k) {
    char low[128];
    size_t i = 0;
    for (; k[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)k[i]);
    low[i] = '\0';
    return strstr(low, "secret") || strstr(low, "pass") || strstr(low, "token") || strstr(low, "key") ||
           strstr(low, "private") || strstr(low, "credential") || strstr(low, "auth") || strstr(low, "dsn");
}

/* The middle of a secret hidden, by character: shorter than 8 hidden whole, 8-15 keeps 2 at each end, else 4 */
static char *mask_middle(const char *v) {
    size_t n = 0, len = strlen(v);
    for (size_t i = 0; i < len; i++) if (((unsigned char)v[i] & 0xC0) != 0x80) n++;
    if (n < 8) return lyn_strdup("••••••••");
    size_t keep = n >= 16 ? 4 : 2, head, tail = len, seen = 0;
    for (head = 0; head < len; head++) if (((unsigned char)v[head] & 0xC0) != 0x80 && seen++ == keep) break;
    for (seen = 0; tail > 0 && seen < keep;) { tail--; if (((unsigned char)v[tail] & 0xC0) != 0x80) seen++; }
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%.*s••••••••%s", (int)head, v, v + tail);
    return lynbuf_steal(&b);
}

/* .env's variables: [{key, value, masked}]; a secret's full value only comes from env/reveal */
static LynVal *partly_masked_env(const LynEnv *env) {
    LynVal *out = lyn_arr();
    if (!env || !env->vars || env->vars->type != LYN_OBJ) return out;
    for (size_t i = 0; i < env->vars->u.o.len; i++) {
        const char *k = env->vars->u.o.entries[i].key, *v = lyn_as_str(env->vars->u.o.entries[i].val, "");
        bool secret = *v && env_key_is_secret(k);
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "key", k);
        if (secret) { char *m = mask_middle(v); lyn_obj_set_str(o, "value", m); free(m); }
        else lyn_obj_set_str(o, "value", v);
        lyn_obj_set_bool(o, "masked", secret);
        lyn_arr_push(out, o);
    }
    return out;
}

static size_t server_function_count(const LynApp *app) {
    size_t n = 0;
    for (size_t i = 0; app->functions && i < app->functions->u.o.len; i++)
        if (strcmp(lyn_obj_get_str(app->functions->u.o.entries[i].val, "kind", ""), "function") == 0) n++;
    return n;
}

static void api_overview(LynApp *app, LynHttpResponse *resp) {
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    size_t comps = app->components ? app->components->u.o.len : 0, inter = app->comp_js ? app->comp_js->u.o.len : 0;
    LynVal *tables = app->db ? lyn_db_tables(app->db) : lyn_arr();
    size_t reqs = 0, errs = 0;
    pthread_mutex_lock(&app->mu);
    reqs = lyn_arr_len(app->profiler_reqs);
    for (size_t i = 0; i < reqs; i++) {
        const LynVal *e = lyn_arr_get(app->profiler_reqs, i);
        const LynVal *er = lyn_obj_get(e, "error");
        if (lyn_obj_get_int(e, "status", 200) >= 500 || (er && er->type == LYN_STR)) errs++;
    }
    pthread_mutex_unlock(&app->mu);

    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "root", app->root_dir ? app->root_dir : "");
    lyn_obj_set_str(o, "navigation", app->paths ? app->paths->navigation : "mpa");
    lyn_obj_set_int(o, "filesCount", (int64_t)app->file_count);
    lyn_obj_set_int(o, "componentsCount", (int64_t)comps);
    lyn_obj_set_int(o, "interactiveComponentsCount", (int64_t)inter);
    lyn_obj_set_int(o, "staticComponentsCount", (int64_t)(comps >= inter ? comps - inter : 0));
    lyn_obj_set_int(o, "pagesCount", (int64_t)lyn_arr_len(app->routes));
    lyn_obj_set_int(o, "endpointsCount", (int64_t)lyn_arr_len(app->endpoints));
    lyn_obj_set_int(o, "serverFunctionsCount", (int64_t)server_function_count(app));
    lyn_obj_set_bool(o, "dbConnected", app->db != NULL);
    lyn_obj_set(o, "dbDriver", app->db ? lyn_str("sqlite") : lyn_null());
    lyn_obj_set_int(o, "tablesCount", (int64_t)lyn_arr_len(tables));
    lyn_obj_set_int(o, "recentRequests", (int64_t)reqs);
    lyn_obj_set_int(o, "recentErrors", (int64_t)errs);
    lyn_obj_set(o, "lastCompile", app->last_compile ? lyn_clone(app->last_compile) : lyn_null());
    lyn_obj_set(o, "env", partly_masked_env(&app->env));
    lyn_obj_set(o, "framework", lyn_port_framework());
    lyn_obj_set(o, "features", lyn_port_studio_features());
    lyn_obj_set(o, "text", lyn_port_studio_text());
    lyn_obj_set_double(o, "refreshMs", ms_since(&t0));
    lyn_free(tables);
    reply(resp, 200, o);
}

/* =========================================================================
 * Routes, middlewares, services
 * ========================================================================= */

static bool is_protected(const LynVal *anns) {
    return lyn_obj_has(anns, "Auth") || lyn_obj_has(anns, "Permission");
}

/* The line of a byte offset in a file (files read once per answer, kept in cache) */
static int64_t line_at(const char *file, int64_t pos, LynVal *cache) {
    if (!file || !*file || pos <= 0) return 1;
    if (!lyn_obj_has(cache, file)) {
        char *src = lyn_read_file_alloc(file, NULL);
        lyn_obj_set(cache, file, lyn_str(src ? src : ""));
        free(src);
    }
    const LynVal *s = lyn_obj_get(cache, file);
    int64_t line = 1;
    for (size_t i = 0; s && i < s->u.s.len && (int64_t)i < pos; i++) if (s->u.s.ptr[i] == '\n') line++;
    return line;
}

/* The smallest _pos of a program's annotations: where it is in its file */
static int64_t first_pos(const LynVal *anns) {
    int64_t best = 0;
    for (size_t i = 0; anns && anns->type == LYN_OBJ && i < anns->u.o.len; i++) {
        int64_t p = lyn_obj_get_int(anns->u.o.entries[i].val, "_pos", 0);
        if (p > 0 && (!best || p < best)) best = p;
    }
    return best;
}

/* What the browser calls a function: its wire name when browser code calls it, else its name */
static const char *call_name(const LynApp *app, const char *name, const LynVal *fn) {
    const char *wire = lyn_obj_get_str(fn, "wire", "");
    if (*wire && strcmp(lyn_obj_get_str(app->rpc, wire, ""), name) == 0) return wire;
    return name;
}

static void api_routes(LynApp *app, LynHttpResponse *resp) {
    LynVal *pages = lyn_arr(), *eps = lyn_arr(), *fns = lyn_arr(), *cache = lyn_obj();
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        const LynVal *r = lyn_arr_get(app->routes, i);
        const char *comp = lyn_obj_get_str(r, "component", "");
        const LynVal *anns = lyn_obj_get(lyn_obj_get(app->components, comp), "annotations");
        LynVal *p = lyn_obj(), *lays = lyn_arr();
        if (app->layout_comp && !lyn_obj_has(anns, "NoLayout")) lyn_arr_push(lays, lyn_str(app->layout_comp));
        lyn_obj_set_str(p, "method", "GET");
        lyn_obj_set_str(p, "path", lyn_obj_get_str(r, "path", "/"));
        lyn_obj_set_str(p, "component", comp);
        lyn_obj_set(p, "layouts", lays);
        lyn_obj_set(p, "attributes", lyn_describe_annotations(anns));
        lyn_arr_push(pages, p);
    }
    for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
        const LynVal *e = lyn_arr_get(app->endpoints, i), *ast = lyn_obj_get(e, "ast");
        LynVal *o = lyn_obj(), *params = lyn_arr();
        /* the {name} parts of its path, then what @Params declares */
        const char *ep_path = lyn_obj_get_str(e, "path", "/");
        for (const char *b = strchr(ep_path, '{'); b; b = strchr(b + 1, '{')) {
            const char *end = strchr(b, '}');
            if (!end) break;
            size_t n = strcspn(b + 1, ":}");
            if (n) lyn_arr_push(params, lyn_strn(b + 1, n));
        }
        const LynVal *ps = lyn_obj_get(lyn_obj_get(ast, "annotations"), "Params");
        for (size_t j = 0; ps && ps->type == LYN_OBJ && j < ps->u.o.len; j++) {
            const char *k = ps->u.o.entries[j].key;
            bool seen = k[0] == '_';
            for (size_t m = 0; m < lyn_arr_len(params) && !seen; m++) seen = strcmp(lyn_as_str(lyn_arr_get(params, m), ""), k) == 0;
            if (!seen) lyn_arr_push(params, lyn_str(k));
        }
        lyn_obj_set_str(o, "method", lyn_obj_get_str(e, "method", "GET"));
        lyn_obj_set_str(o, "path", lyn_obj_get_str(e, "path", "/"));
        lyn_obj_set_str(o, "function", lyn_obj_get_str(ast, "name", ""));
        lyn_obj_set(o, "params", params);
        lyn_obj_set(o, "attributes", lyn_describe_annotations(lyn_obj_get(ast, "annotations")));
        lyn_arr_push(eps, o);
    }
    for (size_t i = 0; app->functions && i < app->functions->u.o.len; i++) {
        const char *name = app->functions->u.o.entries[i].key;
        const LynVal *f = app->functions->u.o.entries[i].val, *anns = lyn_obj_get(f, "annotations");
        if (strcmp(lyn_obj_get_str(f, "kind", ""), "function") != 0) continue;
        const char *file = lyn_obj_get_str(f, "file", "");
        const char *call = call_name(app, name, f);
        LynVal *o = lyn_obj(), *params = lyn_arr();
        LynBuf sig;
        lynbuf_init(&sig);
        lynbuf_appendf(&sig, "CALL \"%s\"", call);
        const LynVal *ps = lyn_obj_get(f, "params");
        for (size_t j = 0; j < lyn_arr_len(ps); j++) {
            const LynVal *pm = lyn_arr_get(ps, j);
            LynVal *po = lyn_obj();
            lyn_obj_set_str(po, "name", lyn_obj_get_str(pm, "name", ""));
            lyn_obj_set_str(po, "type", lyn_obj_get_str(pm, "type", "mixed"));
            lyn_obj_set_bool(po, "optional", false);
            lyn_arr_push(params, po);
            lynbuf_appendf(&sig, "%s%s: %s", j ? ", " : " USING ", lyn_obj_get_str(pm, "name", ""), lyn_obj_get_str(pm, "type", ""));
        }
        lyn_obj_set_str(o, "function", call);
        lyn_obj_set_str(o, "path", lyn_paths_rel(app->paths, file));
        lyn_obj_set_int(o, "line", line_at(file, first_pos(anns), cache));
        LynVal *callers = lyn_arr();
        if (strcmp(call, name) != 0) lyn_arr_push(callers, lyn_str("browser"));
        lyn_obj_set(o, "callers", callers);
        lyn_obj_set(o, "params", params);
        lyn_obj_set_str(o, "signature", sig.data);
        lynbuf_free(&sig);
        lyn_obj_set(o, "attributes", lyn_describe_annotations(anns));
        lyn_arr_push(fns, o);
    }
    lyn_free(cache);
    LynVal *out = lyn_obj();
    lyn_obj_set(out, "pages", pages);
    lyn_obj_set(out, "endpoints", eps);
    lyn_obj_set(out, "serverFunctions", fns);
    reply(resp, 200, out);
}

static void api_services(LynApp *app, LynHttpResponse *resp) {
    /* A COBOL app calls no remote services through a mesh: @Service only marks what lyncb split:plan would move */
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "self", lyn_obj_get_str(app->config, "name", "app"));
    lyn_obj_set(o, "services", lyn_arr());
    reply(resp, 200, o);
}

static void builtin(LynVal *list, const char *name, const char *usage, const char *description) {
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "name", name);
    lyn_obj_set_str(o, "usage", usage);
    lyn_obj_set_str(o, "description", description);
    lyn_arr_push(list, o);
}

static void matrix_row(LynVal *rows, const char *kind, const char *method, const char *target, const char *symbol, const LynVal *anns) {
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "kind", kind);
    lyn_obj_set_str(o, "method", method);
    lyn_obj_set_str(o, "target", target);
    lyn_obj_set_str(o, "symbol", symbol);
    lyn_obj_set(o, "middlewares", lyn_describe_annotations(anns));
    lyn_obj_set_bool(o, "protected", is_protected(anns));
    lyn_arr_push(rows, o);
}

static void api_middlewares(LynApp *app, LynHttpResponse *resp) {
    LynVal *b = lyn_arr(), *rows = lyn_arr();
    builtin(b, "Security headers", "(always on)", "X-Content-Type-Options, X-Frame-Options, Referrer-Policy, Cross-Origin-Opener-Policy, Permissions-Policy on every answer, and HSTS in production");
    builtin(b, "Cross-site check", "(always on)", "A request that changes something and comes from another site (Sec-Fetch-Site, Origin) is refused before any program runs");
    builtin(b, "@Public", "*> @Public", "Browser code may call this server program; without @Public, @Auth or @Permission it can't");
    builtin(b, "@Auth", "*> @Auth or *> @Auth(\"admin\")", "A signed-in account (with that role): pages answer 302 to /login or 401, functions and endpoints 401/403");
    builtin(b, "@Permission", "*> @Permission(\"loans.approve\")", "The signed-in account needs this permission object (roles, groups, deny before allow)");
    builtin(b, "@RateLimit", "*> @RateLimit(10, 60)", "At most 10 calls in 60 seconds per address; then 429 with Retry-After");
    builtin(b, "permission=\"...\"", "<button permission=\"loans.approve\">", "Shows a tag only to accounts with the permission (hides it; the server program must check too)");
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        const LynVal *r = lyn_arr_get(app->routes, i);
        const char *comp = lyn_obj_get_str(r, "component", "");
        matrix_row(rows, "page", "GET", lyn_obj_get_str(r, "path", "/"), comp, lyn_obj_get(lyn_obj_get(app->components, comp), "annotations"));
    }
    for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
        const LynVal *e = lyn_arr_get(app->endpoints, i), *ast = lyn_obj_get(e, "ast");
        matrix_row(rows, "endpoint", lyn_obj_get_str(e, "method", "GET"), lyn_obj_get_str(e, "path", "/"), lyn_obj_get_str(ast, "name", ""), lyn_obj_get(ast, "annotations"));
    }
    for (size_t i = 0; app->functions && i < app->functions->u.o.len; i++) {
        const char *name = app->functions->u.o.entries[i].key;
        const LynVal *f = app->functions->u.o.entries[i].val;
        if (strcmp(lyn_obj_get_str(f, "kind", ""), "function") != 0) continue;
        char target[300];
        snprintf(target, sizeof(target), "CALL \"%s\"", call_name(app, name, f));
        matrix_row(rows, "rpc", "RPC", target, name, lyn_obj_get(f, "annotations"));
    }
    LynVal *o = lyn_obj();
    lyn_obj_set(o, "global", lyn_arr());
    lyn_obj_set(o, "builtin", b);
    lyn_obj_set(o, "routes", rows);
    reply(resp, 200, o);
}

/* =========================================================================
 * Impersonation: the session's account is another one until stop; the real one waits in the session
 * ========================================================================= */

static LynVal *current_user(LynReqCtx *rc) {
    LynVal *u = rc->user ? lyn_clone(rc->user) : lyn_null();
    lyn_db_drop_secrets(u);
    return u;
}

static void impersonation_state(LynReqCtx *rc, LynVal *o) {
    const LynVal *by = lyn_session_get(&rc->session, "_lyn_impersonator");
    lyn_obj_set(o, "currentUser", current_user(rc));
    lyn_obj_set_bool(o, "isImpersonating", by != NULL);
    const LynVal *id = by && by->type == LYN_OBJ ? lyn_obj_get(by, "id") : NULL;
    lyn_obj_set(o, "impersonatorId", id ? lyn_clone(id) : lyn_null());
}

static void api_impersonation(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    LynVal *o = lyn_obj();
    impersonation_state(rc, o);
    lyn_obj_set(o, "accounts", lyn_accounts_list(app, 50));
    reply(resp, 200, o);
}

static bool same_text(const LynVal *a, const LynVal *b) {
    char *x = lyn_to_cstr_alloc(a), *y = lyn_to_cstr_alloc(b);
    bool same = *x && strcmp(x, y) == 0;
    free(x);
    free(y);
    return same;
}

/* Signing in as somebody else doesn't change how the session was made: one of the quick sign-in works only at this
 * computer (lyn_eval.c) */
static bool switch_to(LynReqCtx *rc, const LynVal *account) {
    const LynVal *quick = lyn_session_get(&rc->session, "_quick");
    LynVal *how = quick ? lyn_clone(quick) : NULL;
    bool in = lyn_req_login(rc, account);
    if (in && how) lyn_session_set(&rc->session, "_quick", how); else lyn_free(how);
    return in;
}

static void api_impersonate_start(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *b = body_of(rc), *id = lyn_obj_get(b, "id"), *email = lyn_obj_get(b, "email");
    bool has_id = id && id->type != LYN_NULL && !(id->type == LYN_STR && !id->u.s.len);
    bool has_email = email && email->type == LYN_STR && email->u.s.len;
    if (!has_id && !has_email) { fail(resp, 400, "Specify an account id or email to impersonate"); return; }
    LynVal *accounts = lyn_accounts_list(app, 100);
    const LynVal *target = NULL;
    for (size_t i = 0; i < lyn_arr_len(accounts) && !target; i++) {
        const LynVal *a = lyn_arr_get(accounts, i);
        if (has_id && same_text(lyn_obj_get(a, "id"), id)) target = a;
        else if (has_email && lyn_strcasecmp(lyn_obj_get_str(a, "email", ""), email->u.s.ptr) == 0) target = a;
    }
    if (!target) { lyn_free(accounts); fail(resp, 404, "There is no such account in the accounts table"); return; }
    /* The account that started it, kept until stop (also across several switches) */
    const LynVal *before = lyn_session_get(&rc->session, "_lyn_impersonator");
    LynVal *by = before ? lyn_clone(before) : rc->user ? lyn_clone(rc->user) : lyn_obj();
    lyn_db_drop_secrets(by);
    bool in = switch_to(rc, target);
    lyn_free(accounts);
    if (!in) { lyn_free(by); fail(resp, 404, "This account can't be signed in"); return; }
    lyn_session_set(&rc->session, "_lyn_impersonator", by);
    LynVal *o = ok_obj();
    impersonation_state(rc, o);
    reply(resp, 200, o);
}

static void api_impersonate_stop(LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *by = lyn_session_get(&rc->session, "_lyn_impersonator");
    if (by) {
        LynVal *back = lyn_clone(by);
        lyn_session_del(&rc->session, "_lyn_impersonator");
        if (!lyn_obj_get(back, "id") || !switch_to(rc, back)) lyn_req_logout(rc);
        lyn_free(back);
    }
    LynVal *o = ok_obj();
    impersonation_state(rc, o);
    reply(resp, 200, o);
}

/* =========================================================================
 * Database, migrations
 * ========================================================================= */

/* A table of the database, by its exact name: any name SQLite allows (spaces, quotes, emoji), as the list has it */
static bool good_table(LynApp *app, const char *t) {
    if (!t || !*t || strlen(t) > 255) return false;
    LynVal *all = lyn_db_tables(app->db);
    bool found = false;
    for (size_t i = 0; i < lyn_arr_len(all) && !found; i++) found = strcmp(lyn_as_str(lyn_arr_get(all, i), ""), t) == 0;
    lyn_free(all);
    return found;
}

/* "t" as an SQL identifier: in double quotes, each " doubled */
static char *ident(const char *t) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_putc(&b, '"');
    for (const char *p = t; *p; p++) {
        if (*p == '"') lynbuf_putc(&b, '"');
        lynbuf_putc(&b, *p);
    }
    lynbuf_putc(&b, '"');
    return lynbuf_steal(&b);
}

static int64_t count_rows(LynApp *app, const char *t) {
    char *q = ident(t);
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "SELECT COUNT(*) AS n FROM %s", q);
    LynVal *row = lyn_db_query_one(app->db, sql.data, NULL);
    int64_t n = lyn_obj_get_int(row, "n", 0);
    lyn_free(row);
    lynbuf_free(&sql);
    free(q);
    return n;
}

/* PRAGMA table_info of any table name (lyn_db_table_info takes only plain names) */
static LynVal *columns_of(LynApp *app, const char *t) {
    char *q = ident(t);
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "PRAGMA table_info(%s)", q);
    LynVal *cols = lyn_db_query(app->db, sql.data, NULL);
    lynbuf_free(&sql);
    free(q);
    return cols ? cols : lyn_arr();
}

static void api_db_tables(LynApp *app, LynHttpResponse *resp) {
    LynVal *o = lyn_obj();
    if (!app->db) {
        lyn_obj_set_bool(o, "connected", false);
        lyn_obj_set(o, "tables", lyn_arr());
        reply(resp, 200, o);
        return;
    }
    LynVal *names = lyn_db_tables(app->db), *tables = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(names); i++) {
        const char *t = lyn_as_str(lyn_arr_get(names, i), "");
        LynVal *tb = lyn_obj();
        lyn_obj_set_str(tb, "name", t);
        lyn_obj_set_int(tb, "rows", count_rows(app, t));
        lyn_obj_set(tb, "columns", columns_of(app, t));
        lyn_arr_push(tables, tb);
    }
    lyn_free(names);
    lyn_obj_set_bool(o, "connected", true);
    lyn_obj_set_str(o, "driver", "sqlite");
    lyn_obj_set(o, "tables", tables);
    reply(resp, 200, o);
}

static void api_db_rows(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    const LynVal *q = lyn_obj_get(rc->req, "query");
    const char *t = lyn_obj_get_str(q, "table", "");
    if (!good_table(app, t)) { fail(resp, 404, "Unknown table"); return; }
    /* The sessions table holds every visitor's session: not for browsing */
    if (strcmp(t, "lyn_sessions") == 0) { fail(resp, 403, "lyn_sessions holds every visitor's session and isn't shown"); return; }
    int64_t page = int_of(lyn_obj_get(q, "page"), 1), per = int_of(lyn_obj_get(q, "perPage"), 25);
    if (page < 1) page = 1;
    if (per < 1) per = 1;
    if (per > 100) per = 100;
    int64_t total = count_rows(app, t);
    char *qt = ident(t);
    LynBuf sql;
    lynbuf_init(&sql);
    lynbuf_appendf(&sql, "SELECT * FROM %s LIMIT ? OFFSET ?", qt);
    free(qt);
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_int(per));
    /* a page far beyond the rows: no rows (and no overflow) */
    lyn_arr_push(p, lyn_int(page - 1 > INT64_MAX / per ? INT64_MAX : (page - 1) * per));
    LynVal *rows = lyn_db_query(app->db, sql.data, p);
    lynbuf_free(&sql);
    lyn_free(p);
    lyn_db_drop_secrets(rows);
    LynVal *o = lyn_obj();
    lyn_obj_set(o, "items", rows);
    lyn_obj_set_int(o, "total", total);
    lyn_obj_set_int(o, "page", page);
    lyn_obj_set_int(o, "perPage", per);
    lyn_obj_set_int(o, "lastPage", total ? (total + per - 1) / per : 1);
    lyn_obj_set(o, "columns", columns_of(app, t));
    reply(resp, 200, o);
}

/* The older api/db?table=: the tables, and the first 100 rows of one (as before Studio's shared page; for scripts) */
static void api_db_first_rows(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    const char *t = lyn_obj_get_str(lyn_obj_get(rc->req, "query"), "table", "");
    LynVal *o = lyn_obj();
    lyn_obj_set(o, "tables", lyn_db_tables(app->db));
    if (*t) {
        if (!good_table(app, t) || strcmp(t, "lyn_sessions") == 0) { lyn_free(o); fail(resp, 404, "Unknown table"); return; }
        char *qt = ident(t), sql[300];
        snprintf(sql, sizeof(sql), "SELECT * FROM %s LIMIT 100", qt);
        free(qt);
        LynVal *rows = lyn_db_query(app->db, sql, NULL);
        lyn_db_drop_secrets(rows);
        lyn_obj_set(o, "columns", columns_of(app, t));
        lyn_obj_set(o, "rows", rows);
    }
    reply(resp, 200, o);
}

static void api_db_query(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    const LynVal *b = body_of(rc);
    char *sql = lyn_trim_alloc(lyn_obj_get_str(b, "sql", ""));
    bool allow_write = truthy(lyn_obj_get(b, "allowWrite"));
    if (!*sql) { free(sql); fail(resp, 400, "SQL query is required"); return; }
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    char why[600] = "";
    bool refused_ = false;
    LynVal *rows = lyn_db_query_readonly(app->db, sql, why, sizeof(why), &refused_);
    if (rows) {
        LynVal *o = lyn_obj(), *first = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(rows) && i < 200; i++) lyn_arr_push(first, lyn_clone(lyn_arr_get(rows, i)));
        lyn_obj_set_str(o, "type", "select");
        lyn_obj_set(o, "rows", first);
        lyn_obj_set_int(o, "count", (int64_t)lyn_arr_len(rows));
        lyn_obj_set_double(o, "durationMs", ms_since(&t0));
        lyn_free(rows);
        free(sql);
        reply(resp, 200, o);
        return;
    }
    if (!refused_) { free(sql); fail(resp, 400, why); return; }
    if (!allow_write) {
        char msg[800];
        snprintf(msg, sizeof(msg), "Not run, because %s. To run it anyway, enable \"Allow write queries\"", why);
        free(sql);
        fail(resp, 403, msg);
        return;
    }
    int64_t affected = 0;
    bool ok = lyn_db_run_sql(app->db, sql, &affected, why, sizeof(why));
    free(sql);
    if (!ok) { fail(resp, 400, why); return; }
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "type", "statement");
    lyn_obj_set_int(o, "affected", affected);
    lyn_obj_set_double(o, "durationMs", ms_since(&t0));
    reply(resp, 200, o);
}

static const char *migrations_dir(LynApp *app) {
    return app->paths && app->paths->migrations[0] ? app->paths->migrations : "database/migrations";
}

static void api_migrations(LynApp *app, LynHttpResponse *resp, const char *done_key, LynVal *done) {
    LynVal *o = done_key ? ok_obj() : lyn_obj();
    if (!app->db) {
        lyn_obj_set_bool(o, "connected", false);
        lyn_obj_set(o, "migrations", lyn_arr());
    } else {
        if (done_key) lyn_obj_set(o, done_key, done);
        else lyn_obj_set_bool(o, "connected", true);
        lyn_obj_set_str(o, "directory", migrations_dir(app));
        lyn_obj_set(o, "migrations", lyn_migrate_dir_status(app->db, migrations_dir(app)));
    }
    reply(resp, 200, o);
}

static void api_migrate(LynApp *app, LynHttpResponse *resp, bool back) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    LynVal *done = lyn_migrate_dir(app->db, migrations_dir(app), back);
    if (!done) { fail(resp, 500, app->db->last_err); return; }
    api_migrations(app, resp, back ? "rolledBack" : "applied", done);
}

/* =========================================================================
 * Queue: lyn_jobs, as the page shows queues (this port has one, "default")
 * ========================================================================= */

static bool has_table(LynApp *app, const char *t) {
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(t));
    LynVal *row = lyn_db_query_one(app->db, "SELECT name FROM sqlite_master WHERE type='table' AND name=?", p);
    lyn_free(p);
    bool there = row != NULL;
    lyn_free(row);
    return there;
}

static LynVal *queue_stats(LynApp *app) {
    LynVal *s = lyn_obj();
    int64_t now = (int64_t)time(NULL);
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_int(now));
    lyn_arr_push(p, lyn_int(now));
    LynVal *row = lyn_db_query_one(app->db,
        "SELECT COALESCE(SUM(status='pending' AND available_at<=?),0) AS pending, COALESCE(SUM(status='pending' AND available_at>?),0) AS delayed, "
        "COALESCE(SUM(status='running'),0) AS reserved, COALESCE(SUM(status='dead'),0) AS failed FROM lyn_jobs", p);
    lyn_free(p);
    int64_t pending = lyn_obj_get_int(row, "pending", 0), delayed = lyn_obj_get_int(row, "delayed", 0), reserved = lyn_obj_get_int(row, "reserved", 0);
    lyn_obj_set_int(s, "pending", pending);
    lyn_obj_set_int(s, "delayed", delayed);
    lyn_obj_set_int(s, "reserved", reserved);
    lyn_obj_set_int(s, "failed", lyn_obj_get_int(row, "failed", 0));
    LynVal *queues = lyn_obj();
    if (pending + delayed + reserved > 0) lyn_obj_set_int(queues, "default", pending + delayed + reserved);
    lyn_obj_set(s, "queues", queues);
    lyn_free(row);
    return s;
}

static LynVal *payload_of(const LynVal *row) {
    const char *raw = lyn_obj_get_str(row, "payload", "");
    LynVal *v = lyn_json_parse(raw, NULL, 0);
    return v ? v : lyn_str(raw);
}

static void api_queue(LynApp *app, LynHttpResponse *resp) {
    LynVal *o = lyn_obj();
    bool init = app->db && has_table(app, "lyn_jobs");
    lyn_obj_set_bool(o, "connected", app->db != NULL);
    lyn_obj_set_bool(o, "initialized", init);
    if (!init) {
        if (app->db) {
            LynVal *s = lyn_obj();
            static const char *const K[] = {"pending", "delayed", "reserved", "failed", NULL};
            for (int i = 0; K[i]; i++) lyn_obj_set_int(s, K[i], 0);
            lyn_obj_set(s, "queues", lyn_obj());
            lyn_obj_set(o, "stats", s);
        } else lyn_obj_set(o, "stats", lyn_null());
        lyn_obj_set(o, "jobs", lyn_arr());
        lyn_obj_set(o, "failed", lyn_arr());
        lyn_obj_set(o, "progress", lyn_arr());
        reply(resp, 200, o);
        return;
    }
    lyn_obj_set(o, "stats", queue_stats(app));
    LynVal *rows = lyn_db_query(app->db, "SELECT * FROM lyn_jobs WHERE status IN ('pending','running') ORDER BY priority DESC, id LIMIT 50", NULL);
    LynVal *jobs = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        bool running = strcmp(lyn_obj_get_str(r, "status", ""), "running") == 0;
        const char *key = lyn_obj_get_str(r, "unique_key", "");
        const char *err = lyn_obj_get_str(r, "last_error", "");
        LynVal *j = lyn_obj();
        lyn_obj_set_int(j, "id", lyn_obj_get_int(r, "id", 0));
        lyn_obj_set_str(j, "queue", "default");
        lyn_obj_set_str(j, "name", lyn_obj_get_str(r, "type", ""));
        lyn_obj_set(j, "payload", payload_of(r));
        lyn_obj_set_int(j, "attempts", lyn_obj_get_int(r, "attempts", 0));
        lyn_obj_set_int(j, "maxAttempts", lyn_obj_get_int(r, "max_attempts", 3));
        lyn_obj_set_int(j, "priority", lyn_obj_get_int(r, "priority", 0));
        lyn_obj_set_int(j, "availableAt", lyn_obj_get_int(r, "available_at", 0));
        lyn_obj_set(j, "reservedAt", running ? lyn_int(lyn_obj_get_int(r, "lease_until", 0) - LYN_QUEUE_LEASE) : lyn_null());
        lyn_obj_set(j, "reservedBy", running ? lyn_str("worker") : lyn_null()); /* the lease itself is the worker's secret */
        lyn_obj_set(j, "uniqueKey", key && *key ? lyn_str(key) : lyn_null());
        lyn_obj_set(j, "lastError", *err ? lyn_str(err) : lyn_null());
        lyn_obj_set_int(j, "createdAt", lyn_obj_get_int(r, "created_at", 0));
        lyn_arr_push(jobs, j);
    }
    lyn_free(rows);
    lyn_obj_set(o, "jobs", jobs);
    rows = lyn_db_query(app->db, "SELECT * FROM lyn_jobs WHERE status='dead' ORDER BY updated_at DESC, id DESC LIMIT 50", NULL);
    LynVal *failed = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        LynVal *j = lyn_obj();
        lyn_obj_set_int(j, "id", lyn_obj_get_int(r, "id", 0));
        lyn_obj_set_str(j, "queue", "default");
        lyn_obj_set_str(j, "name", lyn_obj_get_str(r, "type", ""));
        lyn_obj_set(j, "payload", payload_of(r));
        lyn_obj_set_str(j, "exception_class", "LYN-RPC-THROW");
        lyn_obj_set_str(j, "error_message", lyn_obj_get_str(r, "last_error", ""));
        lyn_obj_set_int(j, "attempts", lyn_obj_get_int(r, "attempts", 0));
        lyn_obj_set_int(j, "failed_at", lyn_obj_get_int(r, "updated_at", 0));
        lyn_arr_push(failed, j);
    }
    lyn_free(rows);
    lyn_obj_set(o, "failed", failed);
    rows = lyn_db_query(app->db, "SELECT id, type, status, progress, progress_msg, last_error, updated_at FROM lyn_jobs "
                                 "WHERE progress > 0 OR progress_msg <> '' OR status IN ('completed','dead') ORDER BY updated_at DESC, id DESC LIMIT 25", NULL);
    LynVal *progress = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        const char *st = lyn_obj_get_str(r, "status", "");
        const char *err = lyn_obj_get_str(r, "last_error", "");
        LynVal *j = lyn_obj();
        lyn_obj_set_int(j, "jobId", lyn_obj_get_int(r, "id", 0));
        lyn_obj_set_str(j, "queue", "default");
        lyn_obj_set_str(j, "name", lyn_obj_get_str(r, "type", ""));
        lyn_obj_set_str(j, "status", strcmp(st, "dead") == 0 ? "failed" : st);
        lyn_obj_set_int(j, "progress", lyn_obj_get_int(r, "progress", 0));
        lyn_obj_set_str(j, "message", lyn_obj_get_str(r, "progress_msg", ""));
        lyn_obj_set(j, "error", *err ? lyn_str(err) : lyn_null());
        lyn_obj_set_int(j, "updatedAt", lyn_obj_get_int(r, "updated_at", 0));
        lyn_arr_push(progress, j);
    }
    lyn_free(rows);
    lyn_obj_set(o, "progress", progress);
    reply(resp, 200, o);
}

static void api_queue_work(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    const char *queue = lyn_obj_get_str(body_of(rc), "queue", "");
    if (*queue && strcmp(queue, "default") != 0) { fail(resp, 422, "This app has one queue: default"); return; }
    int64_t max = int_of(lyn_obj_get(body_of(rc), "maxJobs"), 25);
    if (max < 1) max = 1;
    if (max > 100) max = 100;
    int64_t done = 0;
    while (done < max && lyn_work_one_job_locked(app)) done++;
    LynVal *o = ok_obj();
    lyn_obj_set_int(o, "processed", done);
    lyn_obj_set(o, "stats", queue_stats(app));
    reply(resp, 200, o);
}

static void api_queue_change(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp, bool retry) {
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    const LynVal *b = body_of(rc);
    bool all = truthy(lyn_obj_get(b, "all"));
    int64_t id = int_of(lyn_obj_get(b, "id"), 0);
    if (!all && id <= 0) { fail(resp, 400, "Specify a failed job id or all=true"); return; }
    int64_t n = retry ? lyn_queue_retry(&app->queue, all ? 0 : id) : lyn_queue_forget(&app->queue, all ? 0 : id);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", retry || all || n > 0);
    lyn_obj_set_int(o, retry ? "retried" : "removed", n);
    if (retry && !all && n > 0) lyn_obj_set_int(o, "jobId", id); /* the same job runs again */
    lyn_obj_set(o, "stats", queue_stats(app));
    reply(resp, 200, o);
}

/* =========================================================================
 * Cache: keys, never values
 * ========================================================================= */

static void api_cache(LynApp *app, LynHttpResponse *resp) {
    LynVal *o = lyn_obj(), *list = lyn_cache_list(&app->cache, 200);
    lyn_obj_set_str(o, "store", lyn_cache_store_name(&app->cache));
    lyn_obj_set_bool(o, "listed", list != NULL);
    lyn_obj_set(o, "entries", list ? list : lyn_arr());
    lyn_obj_set_int(o, "now", (int64_t)time(NULL));
    lyn_obj_set(o, "error", lyn_null());
    reply(resp, 200, o);
}

/* =========================================================================
 * Profiler
 * ========================================================================= */

static void api_profiler(LynApp *app, LynHttpResponse *resp) {
    LynVal *entries = lyn_arr();
    pthread_mutex_lock(&app->mu);
    for (size_t i = lyn_arr_len(app->profiler_reqs); i > 0; i--) lyn_arr_push(entries, lyn_clone(lyn_arr_get(app->profiler_reqs, i - 1)));
    pthread_mutex_unlock(&app->mu);
    LynVal *o = lyn_obj();
    lyn_obj_set(o, "entries", entries);
    reply(resp, 200, o);
}

static void api_profiler_clear(LynApp *app, LynHttpResponse *resp) {
    pthread_mutex_lock(&app->mu);
    lyn_free(app->profiler_reqs);
    app->profiler_reqs = lyn_arr();
    pthread_mutex_unlock(&app->mu);
    reply(resp, 200, ok_obj());
}

/* =========================================================================
 * The page and the dispatcher
 * ========================================================================= */

static void page(LynHttpResponse *resp) {
    const LynRuntimeFile *graph = lyn_runtime_file("ui/studio-graph.js");
    const char *keys[] = {"__STUDIO_GRAPH_JS__"};
    char *js = graph ? lyn_strndup((const char *)graph->data, graph->len) : lyn_strdup("");
    const char *vals[] = {js};
    size_t len = 0;
    char *html = lyn_ui_page("studio.html", keys, vals, 1, &len);
    free(js);
    if (!html) { fail(resp, 500, "studio.html is missing from this build"); return; }
    lyn_http_resp_set_body(resp, 200, "text/html; charset=utf-8", html, len);
    free(html);
}

bool lyn_studio_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    no_store(resp);
    int status = 403;
    char msg[600];
    const char *why = refused(app, rc, &status, msg, sizeof(msg));
    if (why) { fail(resp, status, why); return true; }

    const char *path = lyn_obj_get_str(rc->req, "path", "");
    if (strcmp(path, "/_lyn/studio") == 0 || strcmp(path, "/_lyn/studio/") == 0) { page(resp); return true; }
    if (strncmp(path, "/_lyn/studio/api/", 17) != 0) {
        lyn_http_resp_set_body(resp, 404, "text/plain; charset=utf-8", "Not Found", 9);
        return true;
    }
    const char *a = path + 17;
#define IS(x) (strcmp(a, (x)) == 0)
    if (IS("overview")) api_overview(app, resp);
    else if (IS("routes")) api_routes(app, resp);
    else if (IS("graph")) {
        LynVal *g = app->root_dir ? lyn_project_graph(app->root_dir) : NULL;
        if (!g) { g = lyn_obj(); lyn_obj_set(g, "components", lyn_arr()); lyn_obj_set(g, "contexts", lyn_arr()); lyn_obj_set(g, "problems", lyn_arr()); }
        reply(resp, 200, g);
    }
    else if (IS("services")) api_services(app, resp);
    else if (IS("middlewares")) api_middlewares(app, resp);
    else if (IS("impersonation")) api_impersonation(app, rc, resp);
    else if (IS("impersonation/start")) { if (mutation(rc, resp)) api_impersonate_start(app, rc, resp); }
    else if (IS("impersonation/stop")) { if (mutation(rc, resp)) api_impersonate_stop(rc, resp); }
    else if (IS("env/reveal")) {
        if (mutation(rc, resp)) {
            const char *key = lyn_obj_get_str(body_of(rc), "key", "");
            const LynVal *v = *key && app->env.vars ? lyn_obj_get(app->env.vars, key) : NULL;
            if (!v) fail(resp, 404, "Unknown .env variable");
            else { LynVal *o = lyn_obj(); lyn_obj_set_str(o, "key", key); lyn_obj_set(o, "value", lyn_clone(v)); reply(resp, 200, o); }
        }
    }
    else if (IS("db")) api_db_first_rows(app, rc, resp);
    else if (IS("db/tables")) api_db_tables(app, resp);
    else if (IS("db/rows")) api_db_rows(app, rc, resp);
    else if (IS("db/query")) { if (mutation(rc, resp)) api_db_query(app, rc, resp); }
    else if (IS("migrations")) api_migrations(app, resp, NULL, NULL);
    else if (IS("migrations/run")) { if (mutation(rc, resp)) api_migrate(app, resp, false); }
    else if (IS("migrations/rollback")) { if (mutation(rc, resp)) api_migrate(app, resp, true); }
    else if (IS("queue")) api_queue(app, resp);
    else if (IS("queue/work")) { if (mutation(rc, resp)) api_queue_work(app, rc, resp); }
    else if (IS("queue/retry")) { if (mutation(rc, resp)) api_queue_change(app, rc, resp, true); }
    else if (IS("queue/forget")) { if (mutation(rc, resp)) api_queue_change(app, rc, resp, false); }
    else if (IS("cache")) api_cache(app, resp);
    else if (IS("cache/forget")) {
        if (mutation(rc, resp)) {
            const char *key = lyn_obj_get_str(body_of(rc), "key", "");
            if (!*key) fail(resp, 422, "Missing key");
            else { LynVal *o = lyn_obj(); lyn_obj_set_bool(o, "ok", lyn_cache_del(&app->cache, key)); reply(resp, 200, o); }
        }
    }
    else if (IS("cache/flush")) { if (mutation(rc, resp)) { lyn_cache_flush(&app->cache); reply(resp, 200, ok_obj()); } }
    else if (IS("profiler")) api_profiler(app, resp);
    else if (IS("profiler/clear")) { if (mutation(rc, resp)) api_profiler_clear(app, resp); }
    else if (IS("diagnostics")) reply(resp, 200, lyn_project_check(app->root_dir ? app->root_dir : "."));
    else if (IS("ui/catalog")) lyn_studio_ui(app, rc, a, resp);
    else if (IS("ui/remote") || IS("ui/remote/preview")) { if (studio_call(rc, resp)) lyn_studio_ui(app, rc, a, resp); }
    else if (IS("ui/remote/demo")) { if (frame(rc, resp)) lyn_studio_ui(app, rc, a, resp); }
    else if (IS("ui/remote/install") || IS("ui/add") || IS("ui/crud") || IS("ui/export") || IS("ui/install")) {
        if (mutation(rc, resp)) lyn_studio_ui(app, rc, a, resp);
    }
    else fail(resp, 404, "Unknown studio endpoint");
#undef IS
    return true;
}
