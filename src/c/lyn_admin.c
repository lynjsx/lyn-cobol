/* The Admin Console at /_lyn/admin: the shared pages (runtime/ui/admin*.html, the same files as every Lyn port), the
 * sign-in, and the API of lyn-php's docs/studio-api.md section 3: schema, invoke, docs, Access Control.
 *
 * Who gets in, in this order (the same rules as lyn-php):
 *  - LYN_ADMIN_TOKEN (32 characters or more) sent as X-Lyn-Admin-Token: a script's key, like a guard that says yes.
 *  - lyn.json "admin": {"ability": "..."}: a signed-in account (the console's or the app's) that has it.
 *  - LYN_ADMIN_PASSWORD (10+ characters) or LYN_ADMIN_PASSWORD_HASH, or the app's users table: the console's sign-in.
 *    With the users table alone, only administrators' accounts (role admin super superadmin super_admin owner).
 *  - Otherwise, in development only: the developer at this computer (lyn_local_visitor: not through a proxy or a
 *    tunnel here either), at a local host name. With a users table too: the console's sign-in then also asks who.
 * Programs with *> @Admin are listed and run here; their own @Auth, @Permission and @RateLimit still apply. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"
#include "lyn_devtools.h"
#include "lyn_batteries.h"
#include "lyn_activity.h"

#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PREFIX "/_lyn/admin"
#define SESSION_KEY "_lyn_admin_auth"
#define MARK_KEY "_lyn_admin_auth_mark"
#define QUICK_MARK "quick:" /* and the account's own mark: a new password or role ends the session */
#define RBAC_ABILITY "admin.rbac"
#define ACCOUNT_ATTEMPTS 20
#define ACCOUNT_WINDOW 300
#define KNOWN_ADDRESS_SECONDS (30 * 86400)

static const char *const ADMIN_ROLES[] = {"admin", "super", "superadmin", "super_admin", "owner", NULL};

/* =========================================================================
 * Small helpers
 * ========================================================================= */

static void security_headers(LynHttpResponse *resp) {
    lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
    lyn_obj_set_str(resp->headers, "X-Content-Type-Options", "nosniff");
    lyn_obj_set_str(resp->headers, "X-Frame-Options", "DENY");
    lyn_obj_set_str(resp->headers, "Content-Security-Policy", "frame-ancestors 'none'");
    lyn_obj_set_str(resp->headers, "Cross-Origin-Resource-Policy", "same-origin");
    lyn_obj_set_str(resp->headers, "Referrer-Policy", "no-referrer");
}

static void reply(LynHttpResponse *resp, int status, LynVal *v) {
    lyn_http_resp_set_json(resp, status, v);
    lyn_free(v);
}

static void fail(LynHttpResponse *resp, int status, const char *msg) {
    LynVal *e = lyn_obj();
    lyn_obj_set_bool(e, "ok", false);
    lyn_obj_set_str(e, "error", msg);
    reply(resp, status, e);
}

/* A message of the app or the database: without the app's secrets */
static void fail_masked(const LynApp *app, LynHttpResponse *resp, int status, const char *msg) {
    char *m = lyn_mask_message(&app->env, msg);
    fail(resp, status, m);
    free(m);
}

/* What the database said is for the developer at this computer, as Studio is; the server's log has it for every request */
static void fail_db(const LynReqCtx *rc, LynHttpResponse *resp, const char *what, const char *why) {
    char msg[700];
    bool tell = why && *why && lyn_http_dev_allowed(rc->app, rc->req, NULL, 0);
    snprintf(msg, sizeof(msg), "%s%s%s", what, tell ? ": " : "", tell ? why : "");
    fail_masked(rc->app, resp, 500, msg);
}

#define WHERE_WHY "The server's terminal or log has the details."
#define NO_DATABASE "The database can't be read. " WHERE_WHY
#define NO_ACCOUNTS "The database can't be read, so Lyn can't tell who may come in here. " WHERE_WHY

static bool database_down(const LynReqCtx *rc, LynHttpResponse *resp) {
    if (!rc->app->db || !lyn_db_unreadable(rc->app->db)) return false;
    fail(resp, 503, NO_DATABASE);
    return true;
}

/* A list that is short of what couldn't be read isn't shown: the page would save it like that. failures: the number before */
static bool reads_failed(LynHttpResponse *resp, unsigned failures) {
    if (lyn_db_read_failures(NULL) == failures) return false;
    fail(resp, 503, NO_DATABASE);
    return true;
}

static void not_allowed(LynHttpResponse *resp, const char *allow) {
    lyn_obj_set_str(resp->headers, "Allow", allow);
    fail(resp, 405, "Method Not Allowed");
}

static const char *method_of(LynReqCtx *rc) { return lyn_obj_get_str(rc->req, "method", "GET"); }
static bool is_method(LynReqCtx *rc, const char *m) { return strcmp(method_of(rc), m) == 0; }

static const LynVal *body_of(LynReqCtx *rc) {
    const LynVal *b = lyn_obj_get(rc->req, "body");
    return b && b->type == LYN_OBJ ? b : NULL;
}

static const LynVal *headers_of(LynReqCtx *rc) { return lyn_obj_get(rc->req, "headers"); }

/* A setting of .env (or the environment), trimmed; NULL when it is empty */
static char *env_str(const LynApp *app, const char *key) {
    char *v = lyn_trim_alloc(lyn_env_get(&app->env, key, ""));
    if (!*v) { free(v); return NULL; }
    return v;
}

static const LynVal *admin_config(const LynApp *app) {
    const LynVal *a = app->config ? lyn_obj_get(app->config, "admin") : NULL;
    return a && a->type == LYN_OBJ ? a : NULL;
}

/* lyn.json "admin": {"title"}, else "<name> Admin", else "Lyn Admin" */
static const char *title_of(const LynApp *app, char *buf, size_t cap) {
    const char *t = lyn_obj_get_str(admin_config(app), "title", "");
    if (*t) return t;
    const char *name = app->config ? lyn_obj_get_str(app->config, "name", "") : "";
    if (!*name) return "Lyn Admin";
    snprintf(buf, cap, "%s Admin", name);
    return buf;
}

/* lyn.json "admin": {"ability": "..."}: who may use the console */
static const char *ability_of(const LynApp *app) {
    const char *a = lyn_obj_get_str(admin_config(app), "ability", "");
    return *a ? a : NULL;
}

static bool is_admin_role(const char *role) {
    char *r = lyn_trim_alloc(role ? role : "");
    for (char *p = r; *p; p++) *p = (char)tolower((unsigned char)*p);
    bool ok = false;
    for (int i = 0; ADMIN_ROLES[i] && !ok; i++) ok = strcmp(r, ADMIN_ROLES[i]) == 0;
    free(r);
    return ok;
}

static bool env_credentials(const LynApp *app) {
    char *hash = env_str(app, "LYN_ADMIN_PASSWORD_HASH"), *pw = env_str(app, "LYN_ADMIN_PASSWORD");
    bool ok = hash || (pw && strlen(pw) >= 10);
    free(hash);
    free(pw);
    return ok;
}

static bool token_configured(const LynApp *app) {
    char *t = env_str(app, "LYN_ADMIN_TOKEN");
    bool ok = t && strlen(t) >= 32;
    free(t);
    return ok;
}

/* X-Lyn-Admin-Token equals LYN_ADMIN_TOKEN */
static bool token_passes(const LynApp *app, LynReqCtx *rc) {
    char *t = env_str(app, "LYN_ADMIN_TOKEN");
    const char *got = lyn_http_header(headers_of(rc), "X-Lyn-Admin-Token");
    bool ok = t && strlen(t) >= 32 && got && lyn_ct_equal(got, strlen(got), t, strlen(t));
    free(t);
    return ok;
}

static bool guarded(const LynApp *app) { return env_credentials(app) || token_configured(app) || ability_of(app) != NULL; }

/* Development on this computer: no settings say who may come in, so only this computer may */
static bool loopback_dev(const LynApp *app) { return !lyn_env_is_prod(&app->env) && !guarded(app); }

/* Has the app accounts? Only the database knows. One that can't be read may have some, so it doesn't open the console to
 * everybody at this computer */
static bool users_table(const LynApp *app) {
    char t[97];
    return lyn_accounts_known(app, t) != 0;
}

/* Nobody can say who the accounts are: neither whether there are any, nor who is an administrator. Then only what needs none
 * of them lets somebody in: LYN_ADMIN_PASSWORD, LYN_ADMIN_TOKEN. (A table that isn't there is an app without accounts.) */
static bool accounts_unreadable(const LynApp *app) {
    char t[97], sql[128];
    unsigned failures = lyn_db_read_failures(NULL);
    if (lyn_accounts_known(app, t) > 0) {
        snprintf(sql, sizeof(sql), "SELECT 1 FROM \"%s\" LIMIT 1", t);
        lyn_free(lyn_db_query(app->db, sql, NULL));
    }
    return lyn_db_read_failures(NULL) != failures;
}

static bool login_required(const LynApp *app) { return env_credentials(app) || ability_of(app) || users_table(app); }

/* Signing in with the users table alone: any of the app's users would do, so ask for a role */
static bool needs_administrator(const LynApp *app) { return !ability_of(app) && !env_credentials(app) && users_table(app); }

/* What a user may do: a role named so (@Auth("admin")) or the permission (lyn_perms, with the user's role) */
static bool user_can(const LynApp *app, const LynVal *user, const char *ability) {
    if (!user || user->type != LYN_OBJ || !ability || !*ability) return false;
    const char *role = lyn_obj_get_str(user, "role", "");
    if (*role && lyn_strcasecmp(role, ability) == 0) return true;
    char *uid = lyn_to_cstr_alloc(lyn_obj_get(user, "id"));
    bool ok = *uid && app->perms && lyn_perms_can_as(app->perms, uid, role, ability);
    free(uid);
    return ok;
}

/* =========================================================================
 * The admin session and its mark (a changed password, user name or role signs it out)
 * ========================================================================= */

static const char *password_column(const LynVal *row) {
    for (size_t i = 0; row && row->type == LYN_OBJ && i < row->u.o.len; i++)
        if (lyn_strncasecmp(row->u.o.entries[i].key, "password", 8) == 0) return row->u.o.entries[i].key;
    return NULL;
}

/* The row of the accounts table with this id, password included; NULL without one */
static LynVal *account_row(const LynApp *app, const LynVal *id) {
    char tbl[97];
    if (!id || id->type == LYN_NULL || !lyn_accounts_table(app, tbl)) return NULL;
    const char *idc = lyn_accounts_id(app);
    char sql[256];
    snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" WHERE \"%s\" = ?", tbl, idc);
    LynVal *a = lyn_arr();
    lyn_arr_push(a, lyn_clone(id));
    LynVal *row = lyn_db_query_one(app->db, sql, a);
    lyn_free(a);
    if (row && strcmp(idc, "id") != 0 && lyn_obj_has(row, idc)) lyn_obj_set(row, "id", lyn_clone(lyn_obj_get(row, idc))); /* also over a column "id", which isn't theirs */
    return row;
}

/* Salted and slow: LYN_ADMIN_PASSWORD is the password itself, so whoever reads the sessions mustn't guess it quickly */
static char *env_mark(const LynApp *app, const char *salt) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static char last_key[65] = "", last_mark[200] = "";
    char *hash = env_str(app, "LYN_ADMIN_PASSWORD_HASH"), *pw = env_str(app, "LYN_ADMIN_PASSWORD");
    char *email = env_str(app, "LYN_ADMIN_EMAIL"), *user = env_str(app, "LYN_ADMIN_USER");
    const char *secret = hash ? hash : pw ? pw : "", *who = email ? email : user ? user : "admin";
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s|%s|%s", salt, who, secret);
    char key[65];
    lyn_sha256_hex((const uint8_t *)b.data, b.len, key);
    char *out = NULL;
    pthread_mutex_lock(&mu);
    if (strcmp(key, last_key) == 0) out = lyn_strdup(last_mark);
    pthread_mutex_unlock(&mu);
    if (!out) {
        LynBuf in;
        lynbuf_init(&in);
        lynbuf_appendf(&in, "%s|%s", who, secret);
        uint8_t dk[32];
        lyn_pbkdf2_sha256((const uint8_t *)in.data, in.len, (const uint8_t *)salt, strlen(salt), 20000, dk, sizeof(dk));
        lynbuf_free(&in);
        char *hex = lyn_hex_encode(dk, sizeof(dk));
        LynBuf m;
        lynbuf_init(&m);
        lynbuf_appendf(&m, "%s:%s", salt, hex);
        free(hex);
        out = lynbuf_steal(&m);
        pthread_mutex_lock(&mu);
        snprintf(last_key, sizeof(last_key), "%s", key);
        snprintf(last_mark, sizeof(last_mark), "%s", out);
        pthread_mutex_unlock(&mu);
    }
    lynbuf_free(&b);
    free(hash); free(pw); free(email); free(user);
    return out;
}

/* What a session signed in as user holds to tell it is still the same password; NULL when the account is gone or
 * (with the users table alone) no administrator's any more. mark: the session's (its salt is reused), or NULL. */
static char *current_mark(const LynApp *app, const LynVal *user, const char *mark) {
    if (strcmp(lyn_obj_get_str(user, "id", ""), "env-admin") == 0) {
        if (!env_credentials(app)) return NULL;
        char salt[40] = "";
        if (mark) {
            const char *colon = strchr(mark, ':');
            snprintf(salt, sizeof(salt), "%.*s", colon && colon - mark < 39 ? (int)(colon - mark) : 0, mark);
        }
        if (!*salt) {
            char *r = lyn_random_hex(8);
            snprintf(salt, sizeof(salt), "%s", r);
            free(r);
        }
        return env_mark(app, salt);
    }
    LynVal *row = account_row(app, lyn_obj_get(user, "id"));
    if (!row || (needs_administrator(app) && !is_admin_role(lyn_obj_get_str(row, "role", "")))) { lyn_free(row); return NULL; }
    const char *col = password_column(row);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "lyn-admin|%s", col ? lyn_obj_get_str(row, col, "") : "");
    char hex[65];
    lyn_sha256_hex((const uint8_t *)b.data, b.len, hex);
    lynbuf_free(&b);
    lyn_free(row);
    hex[32] = '\0';
    return lyn_strdup(hex);
}

static bool dev_login_allowed(const LynApp *app, LynReqCtx *rc);

/* The console's own signed-in user, or NULL (and the session forgets it when its mark no longer holds).
 * Every sign-in leaves a mark: which password it was made with (see current_mark), or QUICK_MARK and the account's own
 * for the quick sign-in, which holds only while this request could sign in that way too (from this computer, with no
 * password set) and the account is as it was (still an administrator's, the same password).
 * A session without a mark is one from before marks, when the quick sign-in also worked through a tunnel: it ends. */
static const LynVal *admin_session_user(const LynApp *app, LynReqCtx *rc) {
    const LynVal *u = lyn_session_get(&rc->session, SESSION_KEY);
    if (!u || u->type != LYN_OBJ) return NULL;
    const LynVal *mark = lyn_session_get(&rc->session, MARK_KEY);
    bool valid = false;
    unsigned failures = lyn_db_read_failures(NULL);
    size_t ql = strlen(QUICK_MARK);
    if (mark && mark->type == LYN_STR && strncmp(mark->u.s.ptr, QUICK_MARK, ql) == 0) {
        char *now = dev_login_allowed(app, rc) ? current_mark(app, u, NULL) : NULL;
        valid = now && lyn_ct_equal(now, strlen(now), mark->u.s.ptr + ql, mark->u.s.len - ql);
        free(now);
    } else if (mark && mark->type == LYN_STR) {
        char *now = current_mark(app, u, mark->u.s.ptr);
        valid = now && lyn_ct_equal(now, strlen(now), mark->u.s.ptr, mark->u.s.len);
        free(now);
    }
    if (!valid && lyn_db_read_failures(NULL) != failures) return NULL; /* nobody knows: it may count again when the table can be read */
    if (!valid) {
        lyn_session_del(&rc->session, SESSION_KEY);
        lyn_session_del(&rc->session, MARK_KEY);
        return NULL;
    }
    return lyn_session_get(&rc->session, SESSION_KEY);
}

/* {id, name, email, role} of a user object or row */
static LynVal *summary(const LynVal *u) {
    if (!u || u->type != LYN_OBJ) return lyn_null();
    LynVal *o = lyn_obj();
    const LynVal *id = lyn_obj_get(u, "id");
    lyn_obj_set(o, "id", id ? lyn_clone(id) : lyn_null());
    const char *name = lyn_obj_get_str(u, "name", lyn_obj_get_str(u, "full_name", lyn_obj_get_str(u, "username", lyn_obj_get_str(u, "email", ""))));
    lyn_obj_set(o, "name", *name ? lyn_str(name) : lyn_null());
    lyn_obj_set(o, "email", lyn_obj_has(u, "email") ? lyn_str(lyn_obj_get_str(u, "email", "")) : lyn_null());
    lyn_obj_set(o, "role", lyn_obj_has(u, "role") ? lyn_str(lyn_obj_get_str(u, "role", "")) : lyn_null());
    return o;
}

/* The console's user, else the app's signed-in user, as {id, name, email, role}; null without one */
static LynVal *active_user(const LynApp *app, LynReqCtx *rc) {
    const LynVal *s = admin_session_user(app, rc);
    if (s) return lyn_clone(s);
    return summary(rc->user);
}

/* =========================================================================
 * The pages
 * ========================================================================= */

static void page(LynHttpResponse *resp, int status, const char *file, const LynApp *app, const char *extra_key, const char *extra_val, bool head) {
    LynVal *prefix = lyn_str(PREFIX);
    char *base = lyn_script_json(prefix);
    lyn_free(prefix);
    char tb[600];
    char *title = lyn_html_escape(title_of(app, tb, sizeof(tb))), *pfx = lyn_html_escape(PREFIX);
    const char *keys[] = {"__BASE_JSON__", "__ADMIN_TITLE__", "__ADMIN_PREFIX__", extra_key};
    const char *vals[] = {base, title, pfx, extra_val};
    size_t len = 0;
    char *html = lyn_ui_page(file, keys, vals, extra_key ? 4 : 3, &len);
    free(base); free(title); free(pfx);
    if (!html) { fail(resp, 500, "A page of the Admin Console is missing from this build"); return; }
    lyn_http_resp_set_body(resp, status, "text/html; charset=utf-8", html, head ? 0 : len);
    free(html);
}

/* The quick sign-in asks for no password, so it is only for the developer at this computer: in development, when
 * nothing else decides who gets in, and for a request made here to a name of this computer. A name in LYN_ADMIN_HOSTS
 * doesn't count: it may be a tunnel's. */
static bool dev_login_allowed(const LynApp *app, LynReqCtx *rc) {
    return loopback_dev(app) && lyn_quick_possible(app) && lyn_local_visitor(rc->req) && lyn_asks_for_this_computer(rc->req);
}

/* Nothing but being at this computer lets this request in: refused (403, with why) when it isn't */
static bool not_local(LynReqCtx *rc, LynHttpResponse *resp) {
    if (lyn_local_visitor(rc->req)) return false;
    char why[400], msg[600];
    lyn_local_reason(rc->req, why, sizeof(why));
    snprintf(msg, sizeof(msg), "Lyn Admin is restricted to localhost in dev mode unless LYN_ADMIN_PASSWORD, LYN_ADMIN_TOKEN or an ability is configured%s", why);
    fail(resp, 403, msg);
    return true;
}

/* The accounts with an administrator's role, for the one-click sign-in on this computer in development */
static LynVal *dev_accounts(const LynApp *app, LynReqCtx *rc) {
    LynVal *out = lyn_arr();
    if (!dev_login_allowed(app, rc)) return out;
    char condition[200] = "";
    for (int i = 0; ADMIN_ROLES[i]; i++) snprintf(condition + strlen(condition), sizeof(condition) - strlen(condition), "%s'%s'", i ? ", " : "lower(trim(\"role\")) IN (", ADMIN_ROLES[i]);
    snprintf(condition + strlen(condition), sizeof(condition) - strlen(condition), ")");
    LynVal *rows = lyn_accounts_where(app, condition, NULL, 50);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        if (is_admin_role(lyn_obj_get_str(r, "role", ""))) lyn_arr_push(out, lyn_clone(r));
    }
    lyn_free(rows);
    return out;
}

static void login_page(const LynApp *app, LynReqCtx *rc, LynHttpResponse *resp, bool head) {
    LynVal *accounts = dev_accounts(app, rc), *list = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(accounts); i++) {
        const LynVal *a = lyn_arr_get(accounts, i);
        LynVal *o = lyn_obj();
        char *id = lyn_to_cstr_alloc(lyn_obj_get(a, "id"));
        lyn_obj_set_str(o, "id", id);
        free(id);
        static const char *const K[] = {"name", "email", "role", NULL};
        for (int k = 0; K[k]; k++) lyn_obj_set(o, K[k], lyn_obj_has(a, K[k]) ? lyn_str(lyn_obj_get_str(a, K[k], "")) : lyn_null());
        lyn_arr_push(list, o);
    }
    lyn_free(accounts);
    LynVal *login = lyn_obj();
    /* Studio is only there in development */
    lyn_obj_set(login, "studioUrl", lyn_env_is_prod(&app->env) ? lyn_null() : lyn_str("/_lyn/studio"));
    lyn_obj_set(login, "devAccounts", list);
    /* the developer, at a name such as myapp.test: the page says where the quick sign-in works */
    char table[97];
    if (loopback_dev(app) && lyn_quick_possible(app) && lyn_local_visitor(rc->req) && !lyn_asks_for_this_computer(rc->req) && lyn_accounts_table(app, table))
        lyn_obj_set_bool(login, "openAtLocalhost", true);
    char *js = lyn_script_json(login);
    lyn_free(login);
    page(resp, 200, "admin-login.html", app, "__LOGIN_JSON__", js, head);
    free(js);
}

static void forbidden_page(const LynApp *app, LynHttpResponse *resp, const char *reason) {
    char *r = lyn_html_escape(reason);
    page(resp, 403, "admin-forbidden.html", app, "__REASON__", r, false);
    free(r);
}

/* =========================================================================
 * Guards
 * ========================================================================= */

/* The Host: names that can't be pointed here by another site's DNS. In development also when a password is set: it doesn't
 * stop another site's page from reaching this computer under a name of its own. With an ability, the token of a script, or
 * a password on a server, only LYN_ADMIN_HOSTS counts, if it names any. */
static bool host_refused(const LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const char *raw = lyn_http_header(headers_of(rc), "Host");
    char *list = env_str(app, "LYN_ADMIN_HOSTS");
    bool have_list = list != NULL, any_name = ability_of(app) || token_passes(app, rc) || (guarded(app) && lyn_env_is_prod(&app->env));
    free(list);
    if (any_name && !have_list) return false;
    if (!raw || !*raw) return false;
    char name[256];
    lyn_host_name(raw, name, sizeof(name));
    if (*name && lyn_host_in_env_list(app, "LYN_ADMIN_HOSTS", name)) return false;
    if (*name && !any_name && lyn_host_is_local_name(name)) return false;
    char msg[600];
    snprintf(msg, sizeof(msg), "Lyn Admin does not answer to Host '%.200s'. Add LYN_ADMIN_HOSTS=%.200s to .env.", *name ? name : raw, *name ? name : raw);
    fail(resp, 403, msg);
    return true;
}

/* A call of the console's own page: X-Lyn-Admin: 1, and nothing says it came from another site */
static bool admin_call(LynReqCtx *rc, LynHttpResponse *resp) {
    const char *x = lyn_http_header(headers_of(rc), "X-Lyn-Admin");
    if (!x || strcmp(x, "1") != 0) { fail(resp, 403, "Missing X-Lyn-Admin header"); return false; }
    /* Sec-Fetch-Site other than same-origin or none, or an Origin (also "null") that isn't this host */
    if (lyn_http_is_cross_site(rc->req)) { fail(resp, 403, "Cross-site requests to Lyn Admin are not allowed"); return false; }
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
    return true;
}

static void refuse_all(const LynApp *app, LynHttpResponse *resp, bool api) {
    if (api) fail(resp, 503, NO_ACCOUNTS);
    else forbidden_page(app, resp, NO_ACCOUNTS);
}

static void unauthenticated(const LynApp *app, LynReqCtx *rc, LynHttpResponse *resp, bool api) {
    if (!env_credentials(app) && accounts_unreadable(app)) refuse_all(app, resp, api);
    else if (api) fail(resp, 401, "Unauthenticated");
    else login_page(app, rc, resp, is_method(rc, "HEAD"));
}

/* false to go on; true when the answer has been written */
static bool access_refused(const LynApp *app, LynReqCtx *rc, LynHttpResponse *resp, bool api) {
    if (token_passes(app, rc)) return false;
    const char *ability = ability_of(app);
    const LynVal *session = admin_session_user(app, rc);
    if (ability) {
        if (!session && !rc->user) { unauthenticated(app, rc, resp, api); return true; }
        /* the console's own account (LYN_ADMIN_PASSWORD) is the administrator */
        unsigned failures = lyn_db_read_failures(NULL);
        bool ok = (session && strcmp(lyn_obj_get_str(session, "id", ""), "env-admin") == 0) || user_can(app, rc->user ? rc->user : session, ability);
        if (!ok) {
            if (lyn_db_read_failures(NULL) != failures) refuse_all(app, resp, api); /* what the account may do can't be read */
            else if (api) fail(resp, 403, "Forbidden");
            else {
                char reason[300];
                snprintf(reason, sizeof(reason), "Signed-in account lacks the required '%.200s' permission.", ability);
                forbidden_page(app, resp, reason);
            }
            return true;
        }
        return false;
    }
    if (login_required(app)) {
        if (!session) { unauthenticated(app, rc, resp, api); return true; }
        return false;
    }
    if (loopback_dev(app)) return not_local(rc, resp);
    fail(resp, 403, "Forbidden");
    return true;
}

/* =========================================================================
 * Sign-in
 * ========================================================================= */

static void too_many(LynHttpResponse *resp, int retry) {
    char wait[24], msg[96];
    snprintf(wait, sizeof(wait), "%d", retry > 0 ? retry : 1);
    snprintf(msg, sizeof(msg), "Too many login attempts. Try again in %ds.", retry > 0 ? retry : 1);
    lyn_obj_set_str(resp->headers, "Retry-After", wait);
    fail(resp, 429, msg);
}

/* The users table's row for an email or user name, or NULL */
static LynVal *find_account(const LynApp *app, const char *identity) {
    char tbl[97];
    if (!lyn_accounts_table(app, tbl)) return NULL;
    LynVal *cols = lyn_db_table_info(app->db, tbl);
    bool has_email = false, has_username = false;
    for (size_t i = 0; i < lyn_arr_len(cols); i++) {
        const char *n = lyn_obj_get_str(lyn_arr_get(cols, i), "name", "");
        if (lyn_strcasecmp(n, "email") == 0) has_email = true;
        if (lyn_strcasecmp(n, "username") == 0) has_username = true;
    }
    lyn_free(cols);
    char sql[256];
    LynVal *row = NULL;
    if (has_email) {
        snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" WHERE lower(email) = lower(?) LIMIT 1", tbl);
        LynVal *a = lyn_arr();
        lyn_arr_push(a, lyn_str(identity));
        row = lyn_db_query_one(app->db, sql, a);
        lyn_free(a);
    }
    if (!row && has_username) {
        snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" WHERE username = ? LIMIT 1", tbl);
        LynVal *a = lyn_arr();
        lyn_arr_push(a, lyn_str(identity));
        row = lyn_db_query_one(app->db, sql, a);
        lyn_free(a);
    }
    const char *idc = lyn_accounts_id(app);
    if (row && strcmp(idc, "id") != 0 && lyn_obj_has(row, idc)) lyn_obj_set(row, "id", lyn_clone(lyn_obj_get(row, idc))); /* also over a column "id", which isn't theirs */
    return row;
}

/* A field of the body that isn't text (or, with number, a number): said by its name. False when it is, or isn't there */
static bool wrong_type(LynHttpResponse *resp, const LynVal *b, const char *name, bool number) {
    const LynVal *v = lyn_obj_get(b, name);
    if (!v || v->type == LYN_NULL || v->type == LYN_STR || (number && v->type == LYN_INT)) return false;
    char msg[120];
    snprintf(msg, sizeof(msg), "\"%s\" has to be %s", name, number ? "text or a number" : "text");
    fail(resp, 422, msg);
    return true;
}

static void api_login(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "POST")) { not_allowed(resp, "POST"); return; }
    char ip[64], bucket[200];
    lyn_address_key(lyn_obj_get_str(rc->req, "ip", "?"), ip);
    snprintf(bucket, sizeof(bucket), "lyn_admin_login:%s", ip);
    int retry = 0;
    if (!lyn_rl_allow(&app->rl, bucket, 10, 60, &retry)) { too_many(resp, retry); return; }

    const LynVal *b = body_of(rc);
    if (wrong_type(resp, b, "email", true) || wrong_type(resp, b, "username", true) || wrong_type(resp, b, "password", false)) return;
    if (!env_credentials(app) && accounts_unreadable(app)) { fail(resp, 503, NO_ACCOUNTS); return; }
    const LynVal *idv = lyn_obj_get(b, "email");
    if (!idv || idv->type == LYN_NULL || (idv->type == LYN_STR && !idv->u.s.len)) idv = lyn_obj_get(b, "username");
    const LynVal *pwv = lyn_obj_get(b, "password");
    char *raw = idv && (idv->type == LYN_STR || idv->type == LYN_INT) ? lyn_to_cstr_alloc(idv) : lyn_strdup("");
    char *identity = lyn_trim_alloc(raw);
    free(raw);
    const char *password = pwv && pwv->type == LYN_STR ? pwv->u.s.ptr : "";
    if (!*identity || !*password || strlen(identity) > 320 || strlen(password) > 4096) {
        free(identity);
        fail(resp, 422, "Email/username and password are required.");
        return;
    }

    /* Per account too: many addresses mustn't guess one password between them. One that signed in to the account in the
     * last 30 days isn't held up by the others, so they can't lock its owner out. */
    char *lower = lyn_strdup(identity), account[65], acct_bucket[120], known_key[300];
    for (char *p = lower; *p; p++) *p = (char)tolower((unsigned char)*p);
    lyn_sha256_hex((const uint8_t *)lower, strlen(lower), account);
    free(lower);
    snprintf(acct_bucket, sizeof(acct_bucket), "lyn_admin_login_account:%s", account);
    snprintf(known_key, sizeof(known_key), "keep|lyn_admin_known:%s:%s", account, ip);
    if (!lyn_rl_hits(&app->rl, known_key, KNOWN_ADDRESS_SECONDS) && !lyn_rl_allow(&app->rl, acct_bucket, ACCOUNT_ATTEMPTS, ACCOUNT_WINDOW, &retry)) {
        free(identity);
        too_many(resp, retry);
        return;
    }

    LynVal *user = NULL, *row = NULL;
    if (env_credentials(app)) {
        char *email = env_str(app, "LYN_ADMIN_EMAIL"), *uname = env_str(app, "LYN_ADMIN_USER");
        char *hash = env_str(app, "LYN_ADMIN_PASSWORD_HASH"), *pw = env_str(app, "LYN_ADMIN_PASSWORD");
        const char *who = email ? email : uname ? uname : "admin";
        char *a = lyn_strdup(who), *c = lyn_strdup(identity);
        for (char *p = a; *p; p++) *p = (char)tolower((unsigned char)*p);
        for (char *p = c; *p; p++) *p = (char)tolower((unsigned char)*p);
        bool user_ok = lyn_ct_equal(a, strlen(a), c, strlen(c));
        bool pass_ok = hash ? lyn_password_verify(password, hash) : (pw && lyn_ct_equal(pw, strlen(pw), password, strlen(password)));
        if (user_ok && pass_ok) {
            user = lyn_obj();
            lyn_obj_set_str(user, "id", "env-admin");
            lyn_obj_set_str(user, "name", who);
            lyn_obj_set_str(user, "email", who);
            lyn_obj_set_str(user, "role", "admin");
        }
        free(a); free(c); free(email); free(uname); free(hash); free(pw);
    } else if (users_table(app)) {
        row = find_account(app, identity);
        const char *col = password_column(row);
        if (!row || !col || lyn_obj_get(row, col)->type != LYN_STR) lyn_password_dummy_verify(password);
        else if (lyn_password_verify(password, lyn_obj_get_str(row, col, ""))) user = summary(row);
    } else {
        free(identity);
        fail(resp, 400, "No authentication backend configured. Set LYN_ADMIN_PASSWORD (10 characters or more) or "
                        "LYN_ADMIN_PASSWORD_HASH in .env, or give the app a users table.");
        return;
    }
    free(identity);
    if (!user) { lyn_free(row); fail(resp, 401, "Invalid email/username or password."); return; }
    if (needs_administrator(app) && !is_admin_role(lyn_obj_get_str(row, "role", ""))) {
        lyn_free(row);
        lyn_free(user);
        fail(resp, 403, "This account isn't an administrator's (a `role` of admin, super, superadmin, super_admin, owner). "
                        "To let others in, set \"admin\": {\"ability\": \"...\"} in lyn.json.");
        return;
    }
    const char *ability = ability_of(app);
    if (ability && row && !user_can(app, row, ability)) {
        lyn_free(row);
        lyn_free(user);
        char msg[300];
        snprintf(msg, sizeof(msg), "Account does not have the required '%.200s' permission.", ability);
        fail(resp, 403, msg);
        return;
    }
    /* A new session id, so one that somebody planted is worth nothing; with the users table the app's sign-in too */
    if (row) {
        if (!lyn_req_login(rc, row)) lyn_session_regenerate(&rc->session);
    } else lyn_session_regenerate(&rc->session);
    lyn_session_set(&rc->session, SESSION_KEY, lyn_clone(user));
    char *mark = current_mark(app, user, NULL);
    if (mark) lyn_session_set(&rc->session, MARK_KEY, lyn_str(mark));
    else lyn_session_del(&rc->session, MARK_KEY);
    free(mark);
    /* (the address's count stays: signing in to an account of your own must not buy more guesses at another) */
    lyn_rl_clear(&app->rl, acct_bucket);
    lyn_rl_clear(&app->rl, known_key);
    lyn_rl_allow(&app->rl, known_key, 1, KNOWN_ADDRESS_SECONDS, NULL); /* the 30 days begin again */
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set(o, "user", user);
    reply(resp, 200, o);
    lyn_free(row);
}

static void api_logout(LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "POST")) { not_allowed(resp, "POST"); return; }
    lyn_session_del(&rc->session, SESSION_KEY);
    lyn_session_del(&rc->session, MARK_KEY);
    lyn_req_logout(rc);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    reply(resp, 200, o);
}

static void api_dev_login(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "POST")) { not_allowed(resp, "POST"); return; }
    if (!dev_login_allowed(app, rc)) { fail(resp, 403, "Quick admin picker is only available on localhost in development"); return; }
    if (wrong_type(resp, body_of(rc), "id", true)) return;
    if (accounts_unreadable(app)) { fail(resp, 503, NO_ACCOUNTS); return; }
    const LynVal *idv = lyn_obj_get(body_of(rc), "id");
    char *id = idv && (idv->type == LYN_STR || idv->type == LYN_INT) ? lyn_to_cstr_alloc(idv) : lyn_strdup("");
    if (!*id) { free(id); fail(resp, 422, "Specify an admin account id"); return; }
    LynVal *accounts = dev_accounts(app, rc);
    const LynVal *picked = NULL;
    for (size_t i = 0; i < lyn_arr_len(accounts) && !picked; i++) {
        char *other = lyn_to_cstr_alloc(lyn_obj_get(lyn_arr_get(accounts, i), "id"));
        if (strcmp(other, id) == 0) picked = lyn_arr_get(accounts, i);
        free(other);
    }
    free(id);
    if (!picked) { lyn_free(accounts); fail(resp, 403, "Admin account not found or does not have an admin role"); return; }
    if (!lyn_req_login_quick(rc, picked)) lyn_session_regenerate(&rc->session);
    LynVal *user = summary(picked);
    lyn_session_set(&rc->session, SESSION_KEY, lyn_clone(user));
    char *own = current_mark(app, user, NULL), quick[120];
    snprintf(quick, sizeof(quick), "%s%s", QUICK_MARK, own ? own : "");
    free(own);
    lyn_session_set(&rc->session, MARK_KEY, lyn_str(quick));
    lyn_free(accounts);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set(o, "user", user);
    reply(resp, 200, o);
}

/* =========================================================================
 * Discovery: what the console lists
 * ========================================================================= */

static char *humanize(const char *text) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    bool up = true, space = false;
    for (const char *p = text; *p; p++) {
        char c = *p;
        if (p > text && islower((unsigned char)p[-1]) && isupper((unsigned char)c)) space = true;
        if (c == '_' || c == '-' || c == '.' || c == ' ') { space = true; continue; }
        if (space && b.len) { lynbuf_putc(&b, ' '); up = true; }
        space = false;
        lynbuf_putc(&b, up ? (char)toupper((unsigned char)c) : (char)tolower((unsigned char)c));
        up = false;
    }
    return lynbuf_steal(&b);
}

static char *slug_of(const char *text) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    bool dash = false;
    for (const char *p = text; *p; p++) {
        if (isalnum((unsigned char)*p)) {
            if (dash && b.len) lynbuf_putc(&b, '-');
            lynbuf_putc(&b, (char)tolower((unsigned char)*p));
            dash = false;
        } else dash = true;
    }
    if (!b.len) lynbuf_puts(&b, "general");
    return lynbuf_steal(&b);
}

static bool any_of(const char *s, const char *const *words) {
    for (int i = 0; words[i]; i++) if (strstr(s, words[i])) return true;
    return false;
}

static bool starts_any(const char *s, const char *const *words) {
    for (int i = 0; words[i]; i++) if (strncmp(s, words[i], strlen(words[i])) == 0) return true;
    return false;
}

/* The type from the program's name, as lyn-php guesses it (ADMIN-LIST-USERS -> admin_list_users) */
static const char *guess_type(const char *name, const char *method, bool has_params, bool *danger) {
    char lower[256];
    size_t n = 0;
    for (const char *p = name; *p && n + 1 < sizeof(lower); p++) lower[n++] = *p == '-' ? '_' : (char)tolower((unsigned char)*p);
    lower[n] = '\0';
    /* without a leading admin_: ADMIN-LIST-USERS lists */
    const char *s = strncmp(lower, "admin_", 6) == 0 ? lower + 6 : lower;
    static const char *const IMPORT[] = {"import_", "csv_import", "bulk_import", NULL};
    static const char *const STATS[] = {"stats", "metrics", "kpi", "summary", "overview", "counts", NULL};
    static const char *const LOG[] = {"audit", "log", "activity", "activities", "events", "feed", "history", NULL};
    static const char *const CHART[] = {"chart", "breakdown", "series", "trend", "distribution", NULL};
    static const char *const DETAIL[] = {"health", "status", "info", "config", "detail", "inspect", NULL};
    static const char *const DETAIL_START[] = {"get_", "show_", NULL};
    static const char *const LIST[] = {"list_", "all_", "search_", "find_", "browse_", "fetch_", NULL};
    static const char *const ACT[] = {"delete_", "remove_", "purge_", "prune_", "clear_", "reset_", "flush_", "run_", "trigger_",
                                      "dispatch_", "revoke_", "suspend_", "ban_", NULL};
    static const char *const DANGER[] = {"delete", "remove", "purge", "prune", "flush", "revoke", "reset", "drop", "destroy", "ban", "suspend", NULL};
    *danger = strcmp(method, "DELETE") == 0 || any_of(lower, DANGER);
    if (starts_any(s, IMPORT)) return "import";
    if (any_of(lower, STATS)) return "stats";
    if (any_of(lower, LOG)) return "log";
    if (any_of(lower, CHART)) return "chart";
    if (any_of(lower, DETAIL) || starts_any(s, DETAIL_START)) return "detail";
    if (strcmp(method, "GET") == 0 || starts_any(s, LIST)) return "table";
    if (strcmp(method, "DELETE") == 0 || starts_any(s, ACT)) return "action";
    return has_params ? "form" : "action";
}

/* @Admin(renderer=...) of older apps */
static const char *renderer_type(const char *r) {
    static const char *const M[][2] = {{"stats", "stats"}, {"table", "table"}, {"cards", "table"}, {"chart", "chart"}, {"timeline", "log"},
                                       {"kv", "detail"}, {"json", "custom"}, {"markdown", "custom"}, {"html", "custom"}, {NULL, NULL}};
    for (int i = 0; M[i][0]; i++) if (strcmp(M[i][0], r) == 0) return M[i][1];
    return NULL;
}

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static const char *input_of(const char *name, const char *vt) {
    if (strcmp(vt, "bool") == 0) return "checkbox";
    if (strcmp(vt, "int") == 0 || strcmp(vt, "float") == 0) return "number";
    if (strcmp(vt, "array") == 0 || strcmp(vt, "mixed") == 0) return "json";
    char lower[128];
    size_t n = 0;
    for (const char *p = name; *p && n + 1 < sizeof(lower); p++) lower[n++] = (char)tolower((unsigned char)*p);
    lower[n] = '\0';
    static const char *const PW[] = {"password", "passwd", "secret", "token", NULL};
    static const char *const DATE[] = {"due_date", "start_date", "end_date", NULL};
    static const char *const URL[] = {"website", "endpoint", "webhook", NULL};
    static const char *const TEXT[] = {"body", "content", "description", "notes", "bio", "message", "reason", "sql", "json", "payload",
                                       "markdown", "html", NULL};
    if (any_of(lower, PW)) return "password";
    if (strstr(lower, "email")) return "email";
    if (strcmp(lower, "date") == 0 || ends_with(lower, "_date") || any_of(lower, DATE)) return "date";
    if (strcmp(lower, "url") == 0 || ends_with(lower, "_url") || any_of(lower, URL)) return "url";
    if (any_of(lower, TEXT)) return "textarea";
    return "text";
}

/* @Params(name: type) in order: [{name, type}] */
static LynVal *declared_params(const LynVal *anns) {
    LynVal *out = lyn_arr();
    const LynVal *ps = lyn_obj_get(anns, "Params");
    for (size_t i = 0; ps && ps->type == LYN_OBJ && i < ps->u.o.len; i++) {
        if (ps->u.o.entries[i].key[0] == '_') continue;
        LynVal *p = lyn_obj();
        lyn_obj_set_str(p, "name", ps->u.o.entries[i].key);
        lyn_obj_set_str(p, "type", lyn_as_str(ps->u.o.entries[i].val, "string"));
        lyn_arr_push(out, p);
    }
    return out;
}

static const char *value_type(const char *t) {
    if (strcmp(t, "int") == 0 || strcmp(t, "float") == 0 || strcmp(t, "bool") == 0 || strcmp(t, "string") == 0 || strcmp(t, "array") == 0) return t;
    return "mixed";
}

/* {id} segments of a path */
static LynVal *placeholders_of(const char *path) {
    LynVal *out = lyn_arr();
    for (const char *p = path; (p = strchr(p, '{')) != NULL; p++) {
        const char *e = strchr(p, '}');
        if (!e) break;
        char name[64];
        snprintf(name, sizeof(name), "%.*s", (int)(e - p - 1 < 63 ? e - p - 1 : 63), p + 1);
        char *colon = strchr(name, ':');
        if (colon) *colon = '\0';
        if (*name) lyn_arr_push(out, lyn_str(name));
    }
    return out;
}

static LynVal *param_object(const char *name, const char *type, const char *source) {
    const char *vt = value_type(type);
    LynVal *p = lyn_obj();
    char *label = humanize(name);
    lyn_obj_set_str(p, "name", name);
    lyn_obj_set_str(p, "label", label);
    lyn_obj_set_str(p, "valueType", vt);
    lyn_obj_set_str(p, "input", input_of(name, vt));
    lyn_obj_set_str(p, "source", source);
    lyn_obj_set_bool(p, "required", true);
    lyn_obj_set_bool(p, "nullable", false);
    lyn_obj_set(p, "default", lyn_null());
    lyn_obj_set_str(p, "placeholder", "");
    lyn_obj_set_str(p, "help", "");
    lyn_obj_set(p, "options", lyn_arr());
    lyn_obj_set(p, "min", lyn_null());
    lyn_obj_set(p, "max", lyn_null());
    lyn_obj_set(p, "step", strcmp(vt, "int") == 0 ? lyn_str("1") : strcmp(vt, "float") == 0 ? lyn_str("any") : lyn_null());
    lyn_obj_set_int(p, "rows", 3);
    free(label);
    return p;
}

static int64_t line_in(const char *file, const LynVal *anns) {
    int64_t pos = 0;
    for (size_t i = 0; anns && anns->type == LYN_OBJ && i < anns->u.o.len; i++) {
        int64_t p = lyn_obj_get_int(anns->u.o.entries[i].val, "_pos", 0);
        if (p > 0 && (!pos || p < pos)) pos = p;
    }
    if (!file || !*file || pos <= 0) return 1;
    char *src = lyn_read_file_alloc(file, NULL);
    int64_t line = 1;
    for (int64_t i = 0; src && src[i] && i < pos; i++) if (src[i] == '\n') line++;
    free(src);
    return line;
}

/* The item's ability: @Permission's key, else @Auth's first role */
static const char *ability_in(const LynVal *anns) {
    const char *perm = lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_obj_get(anns, "Permission"), "_args"), 0), "");
    if (*perm) return perm;
    const char *role = lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_obj_get(anns, "Auth"), "_args"), 0), "");
    return *role ? role : NULL;
}

static LynVal *build_item(const LynApp *app, const char *id, const char *kind, const char *fn, const char *prog, const LynVal *anns,
                          const char *method, const char *path, const char *file, const char *discovery) {
    const LynVal *ad = lyn_obj_get(anns, "Admin");
    LynVal *declared = declared_params(anns), *params = lyn_arr(), *phs = path ? placeholders_of(path) : lyn_arr();
    bool takes_body = method && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0);
    for (size_t i = 0; i < lyn_arr_len(declared); i++) {
        const LynVal *d = lyn_arr_get(declared, i);
        const char *name = lyn_obj_get_str(d, "name", "");
        bool in_path = false;
        for (size_t j = 0; j < lyn_arr_len(phs) && !in_path; j++) in_path = strcmp(lyn_as_str(lyn_arr_get(phs, j), ""), name) == 0;
        const char *source = !path ? "arg" : in_path ? "path" : takes_body ? "body" : "query";
        lyn_arr_push(params, param_object(name, lyn_obj_get_str(d, "type", "string"), source));
    }
    /* a path's {id} that @Params doesn't name: the endpoint reads it with LYN-PARAM-GET */
    for (size_t j = 0; j < lyn_arr_len(phs); j++) {
        const char *ph = lyn_as_str(lyn_arr_get(phs, j), "");
        bool named = false;
        for (size_t i = 0; i < lyn_arr_len(declared) && !named; i++) named = strcmp(lyn_obj_get_str(lyn_arr_get(declared, i), "name", ""), ph) == 0;
        if (!named) lyn_arr_push(params, param_object(ph, "string", "path"));
    }
    lyn_free(declared);
    bool has_params = lyn_arr_len(params) > 0, danger = false;
    const char *type = lyn_obj_get_str(ad, "type", "");
    const char *dot = strrchr(prog, '.');
    const char *short_name = dot ? dot + 1 : prog;
    const char *guessed = guess_type(short_name, method ? method : "POST", has_params, &danger);
    if (!*type && *lyn_obj_get_str(ad, "renderer", "")) type = renderer_type(lyn_obj_get_str(ad, "renderer", ""));
    if (!type || !*type) type = guessed;
    if (ad && lyn_obj_has(ad, "danger")) danger = strcmp(lyn_obj_get_str(ad, "danger", "false"), "true") == 0;
    char *short_title = humanize(short_name);
    const char *title = lyn_obj_get_str(ad, "title", lyn_obj_get_str(ad, "label", ""));
    /* Group: @Admin(group=...), else an endpoint's first segment after api/admin, else General */
    char group[128] = "General";
    if (*lyn_obj_get_str(ad, "group", "")) snprintf(group, sizeof(group), "%s", lyn_obj_get_str(ad, "group", ""));
    else if (path) {
        const char *p = path;
        for (;;) {
            while (*p == '/') p++;
            size_t n = strcspn(p, "/");
            if (!n) break;
            if ((n == 3 && lyn_strncasecmp(p, "api", 3) == 0) || (n == 5 && lyn_strncasecmp(p, "admin", 5) == 0) || *p == '{') { p += n; continue; }
            char seg[128];
            snprintf(seg, sizeof(seg), "%.*s", (int)(n < 120 ? n : 120), p);
            char *h = humanize(seg);
            snprintf(group, sizeof(group), "%s", h);
            free(h);
            break;
        }
    }
    char *gslug = slug_of(group);
    bool read_type = strcmp(type, "table") == 0 || strcmp(type, "stats") == 0 || strcmp(type, "log") == 0 || strcmp(type, "detail") == 0 || strcmp(type, "chart") == 0;
    /* @Params are all required: a program with any doesn't run before the form is filled in */
    bool auto_load = ad && lyn_obj_has(ad, "autoLoad") ? strcmp(lyn_obj_get_str(ad, "autoLoad", "false"), "true") == 0 : read_type && !has_params;
    const char *submit = *lyn_obj_get_str(ad, "submitLabel", "") ? lyn_obj_get_str(ad, "submitLabel", "")
                         : strcmp(type, "table") == 0 || strcmp(type, "log") == 0 ? "Load"
                         : strcmp(type, "stats") == 0 || strcmp(type, "chart") == 0 || strcmp(type, "detail") == 0 ? "Fetch"
                         : strcmp(type, "form") == 0 ? "Submit" : strcmp(type, "action") == 0 ? "Run Action"
                         : strcmp(type, "import") == 0 ? "Import CSV" : "Execute";
    LynVal *columns = lyn_arr();
    char *cols = lyn_strdup(lyn_obj_get_str(ad, "columns", "")), *save = NULL;
    for (char *t = strtok_r(cols, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        char *c = lyn_trim_alloc(t);
        if (*c) lyn_arr_push(columns, lyn_str(c));
        free(c);
    }
    free(cols);
    LynVal *it = lyn_obj();
    lyn_obj_set_str(it, "id", id);
    lyn_obj_set_str(it, "kind", kind);
    lyn_obj_set_str(it, "group", group);
    lyn_obj_set_str(it, "groupSlug", gslug);
    lyn_obj_set(it, "groupOrder", ad && lyn_obj_has(ad, "groupOrder") ? lyn_int(lyn_obj_get_int(ad, "groupOrder", 0)) : lyn_null());
    lyn_obj_set_str(it, "type", type);
    lyn_obj_set_str(it, "title", *title ? title : short_title);
    lyn_obj_set_str(it, "description", lyn_obj_get_str(ad, "description", ""));
    lyn_obj_set_str(it, "icon", lyn_obj_get_str(ad, "icon", ""));
    lyn_obj_set_int(it, "order", ad && lyn_obj_has(ad, "order") ? lyn_obj_get_int(ad, "order", 100) : 100);
    const char *ability = ability_in(anns);
    lyn_obj_set(it, "ability", ability ? lyn_str(ability) : lyn_null());
    lyn_obj_set_str(it, "method", method ? method : "POST");
    lyn_obj_set(it, "path", path ? lyn_str(path) : lyn_null());
    lyn_obj_set_str(it, "fn", fn);
    lyn_obj_set(it, "placeholders", phs);
    lyn_obj_set_bool(it, "hasUpload", false);
    lyn_obj_set(it, "params", params);
    lyn_obj_set(it, "columns", columns);
    lyn_obj_set(it, "attributes", lyn_describe_annotations(anns));
    char src[PATH_MAX + 32];
    snprintf(src, sizeof(src), "%s:%lld", app->paths && file ? lyn_paths_rel(app->paths, file) : (file ? file : ""), (long long)line_in(file, anns));
    lyn_obj_set_str(it, "source", src);
    const char *confirm = lyn_obj_get_str(ad, "confirm", "");
    if (*confirm) lyn_obj_set_str(it, "confirm", confirm);
    else if (danger) {
        char q[300];
        snprintf(q, sizeof(q), "Are you sure you want to run %.250s?", *title ? title : short_title);
        lyn_obj_set_str(it, "confirm", q);
    } else lyn_obj_set(it, "confirm", lyn_null());
    lyn_obj_set_bool(it, "danger", danger);
    lyn_obj_set_bool(it, "autoLoad", auto_load);
    lyn_obj_set_str(it, "submitLabel", submit);
    lyn_obj_set_str(it, "discovery", discovery);
    free(short_title);
    free(gslug);
    return it;
}

static bool admin_path(const char *path) {
    char lower[512];
    size_t n = 0;
    for (const char *p = path; *p && n + 1 < sizeof(lower); p++) lower[n++] = (char)tolower((unsigned char)*p);
    lower[n] = '\0';
    return strcmp(lower, "/admin") == 0 || strncmp(lower, "/admin/", 7) == 0 || strcmp(lower, "/api/admin") == 0 ||
           strncmp(lower, "/api/admin/", 11) == 0 || strstr(lower, "/admin/") != NULL;
}

/* A program the browser calls that is for administrators by its name or its @Auth */
static bool admin_by_convention(const char *name, const LynVal *anns) {
    if (strncmp(name, "ADMIN-", 6) == 0 || strstr(name, "-ADMIN-")) return true;
    const LynVal *roles = lyn_obj_get(lyn_obj_get(anns, "Auth"), "_args");
    for (size_t i = 0; i < lyn_arr_len(roles); i++) {
        char *r = lyn_strdup(lyn_as_str(lyn_arr_get(roles, i), ""));
        for (char *p = r; *p; p++) *p = (char)tolower((unsigned char)*p);
        bool hit = strstr(r, "admin") != NULL;
        free(r);
        if (hit) return true;
    }
    return false;
}

static int cmp_items(const void *a, const void *b) {
    const LynVal *x = *(LynVal *const *)a, *y = *(LynVal *const *)b;
    int64_t ox = lyn_obj_get_int(x, "order", 100), oy = lyn_obj_get_int(y, "order", 100);
    if (ox != oy) return ox < oy ? -1 : 1;
    int c = lyn_strcasecmp(lyn_obj_get_str(x, "title", ""), lyn_obj_get_str(y, "title", ""));
    return c ? c : strcmp(lyn_obj_get_str(x, "id", ""), lyn_obj_get_str(y, "id", ""));
}

/* Every admin item of the app, in order */
static LynVal *discover(const LynApp *app) {
    LynVal *items = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
        const LynVal *e = lyn_arr_get(app->endpoints, i), *ast = lyn_obj_get(e, "ast"), *anns = lyn_obj_get(ast, "annotations");
        const char *path = lyn_obj_get_str(e, "path", "/"), *method = lyn_obj_get_str(e, "method", "GET");
        bool attr = lyn_obj_has(anns, "Admin");
        if (!attr && !admin_path(path)) continue;
        char id[700];
        snprintf(id, sizeof(id), "endpoint:%s:%.600s", method, path);
        const char *name = lyn_obj_get_str(ast, "name", "");
        lyn_arr_push(items, build_item(app, id, "endpoint", name, name, anns, method, path, lyn_obj_get_str(e, "file", ""), attr ? "attribute" : "convention"));
    }
    for (size_t i = 0; app->functions && i < app->functions->u.o.len; i++) {
        const char *name = app->functions->u.o.entries[i].key;
        const LynVal *fn = app->functions->u.o.entries[i].val, *anns = lyn_obj_get(fn, "annotations");
        bool attr = lyn_obj_has(anns, "Admin");
        /* the name browser code calls it by, when it does */
        const char *wire = NULL;
        for (size_t j = 0; app->rpc && j < app->rpc->u.o.len && !wire; j++)
            if (strcmp(lyn_as_str(app->rpc->u.o.entries[j].val, ""), name) == 0) wire = app->rpc->u.o.entries[j].key;
        char id[400];
        if (wire && (attr || admin_by_convention(name, anns))) {
            snprintf(id, sizeof(id), "rpc:%.380s", name);
            lyn_arr_push(items, build_item(app, id, "rpc", wire, name, anns, NULL, NULL, lyn_obj_get_str(fn, "file", ""), attr ? "attribute" : "convention"));
        } else if (attr) {
            snprintf(id, sizeof(id), "admin_rpc:%.380s", name);
            lyn_arr_push(items, build_item(app, id, "admin_rpc", name, name, anns, NULL, NULL, lyn_obj_get_str(fn, "file", ""), "attribute"));
        }
    }
    if (lyn_arr_len(items) > 1) qsort(items->u.a.items, lyn_arr_len(items), sizeof(LynVal *), cmp_items);
    return items;
}

/* How many items the console lists (lyncb list) */
size_t lyn_admin_count(const LynApp *app) {
    LynVal *items = discover(app);
    size_t n = lyn_arr_len(items);
    lyn_free(items);
    return n;
}

/* May this user use the item? Its @Permission or @Auth role */
static bool may_use(const LynApp *app, LynReqCtx *rc, const LynVal *item) {
    const char *ability = lyn_obj_get_str(item, "ability", "");
    if (!*ability) return true;
    if (ability_of(app) || rc->user) return user_can(app, rc->user, ability);
    /* the console's own account, a script with the token or this computer in development: listed; the program's own
     * guards still run when it is called */
    return admin_session_user(app, rc) != NULL || loopback_dev(app) || token_passes(app, rc);
}

static int cmp_groups(const void *a, const void *b) {
    const LynVal *x = *(LynVal *const *)a, *y = *(LynVal *const *)b;
    int64_t ox = lyn_obj_get_int(x, "order", 100), oy = lyn_obj_get_int(y, "order", 100);
    if (ox != oy) return ox < oy ? -1 : 1;
    return lyn_strcasecmp(lyn_obj_get_str(x, "name", ""), lyn_obj_get_str(y, "name", ""));
}

/* lyn.json "admin": {"groups": {"Users": {"icon": "users", "order": 1, "description": "..."}}} */
static const LynVal *group_config(const LynApp *app, const char *name) {
    const LynVal *gs = lyn_obj_get(admin_config(app), "groups");
    for (size_t i = 0; gs && gs->type == LYN_OBJ && i < gs->u.o.len; i++)
        if (lyn_strcasecmp(gs->u.o.entries[i].key, name) == 0 && gs->u.o.entries[i].val->type == LYN_OBJ) return gs->u.o.entries[i].val;
    return NULL;
}

static LynVal *groups_of(const LynApp *app, const LynVal *items) {
    LynVal *map = lyn_obj(), *list = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(items); i++) {
        const LynVal *it = lyn_arr_get(items, i);
        const char *name = lyn_obj_get_str(it, "group", "General");
        char key[200];
        snprintf(key, sizeof(key), "%s", name);
        for (char *p = key; *p; p++) *p = (char)tolower((unsigned char)*p);
        const LynVal *cfg = group_config(app, name);
        LynVal *g = lyn_obj_get(map, key);
        const LynVal *go = lyn_obj_get(it, "groupOrder");
        int64_t item_order = go && go->type == LYN_INT ? go->u.i : lyn_obj_get_int(it, "order", 100);
        if (!g) {
            g = lyn_obj();
            lyn_obj_set_str(g, "name", name);
            lyn_obj_set_str(g, "slug", lyn_obj_get_str(it, "groupSlug", "general"));
            lyn_obj_set_str(g, "icon", lyn_obj_get_str(cfg, "icon", ""));
            const LynVal *co = lyn_obj_get(cfg, "order");
            lyn_obj_set_int(g, "order", co && (co->type == LYN_INT || co->type == LYN_DOUBLE) ? lyn_as_int(co, 100) : item_order);
            lyn_obj_set_str(g, "description", lyn_obj_get_str(cfg, "description", ""));
            lyn_obj_set_int(g, "count", 0);
            lyn_obj_set(g, "types", lyn_obj());
            lyn_obj_set(map, key, g);
        } else if (!lyn_obj_get(cfg, "order") && go && go->type == LYN_INT && go->u.i < lyn_obj_get_int(g, "order", 100)) {
            lyn_obj_set_int(g, "order", go->u.i);
        }
        lyn_obj_set_int(g, "count", lyn_obj_get_int(g, "count", 0) + 1);
        LynVal *types = lyn_obj_get(g, "types");
        const char *t = lyn_obj_get_str(it, "type", "custom");
        lyn_obj_set_int(types, t, lyn_obj_get_int(types, t, 0) + 1);
    }
    for (size_t i = 0; i < map->u.o.len; i++) lyn_arr_push(list, lyn_clone(map->u.o.entries[i].val));
    lyn_free(map);
    if (lyn_arr_len(list) > 1) qsort(list->u.a.items, lyn_arr_len(list), sizeof(LynVal *), cmp_groups);
    return list;
}

/* =========================================================================
 * schema, invoke, docs
 * ========================================================================= */

static void api_schema(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "GET")) { not_allowed(resp, "GET"); return; }
    LynVal *all = discover(app), *items = lyn_arr();
    bool filter = ability_of(app) != NULL || token_configured(app);
    for (size_t i = 0; i < lyn_arr_len(all); i++) {
        const LynVal *it = lyn_arr_get(all, i);
        if (!filter || may_use(app, rc, it)) lyn_arr_push(items, lyn_clone(it));
    }
    lyn_free(all);
    LynVal *by_type = lyn_obj();
    int64_t endpoints = 0, rpcs = 0, admin_rpcs = 0;
    for (size_t i = 0; i < lyn_arr_len(items); i++) {
        const LynVal *it = lyn_arr_get(items, i);
        const char *t = lyn_obj_get_str(it, "type", ""), *k = lyn_obj_get_str(it, "kind", "");
        lyn_obj_set_int(by_type, t, lyn_obj_get_int(by_type, t, 0) + 1);
        if (strcmp(k, "endpoint") == 0) endpoints++;
        else if (strcmp(k, "rpc") == 0) rpcs++;
        else admin_rpcs++;
    }
    LynVal *groups = groups_of(app, items);
    LynVal *perms = lyn_rbac_permissions(app), *roles = lyn_rbac_roles(app->db), *ugroups = lyn_rbac_groups(app->db);
    LynVal *rbac = lyn_obj();
    lyn_obj_set_int(rbac, "permissions", (int64_t)lyn_arr_len(perms));
    lyn_obj_set_int(rbac, "roles", (int64_t)lyn_arr_len(roles));
    lyn_obj_set_int(rbac, "groups", (int64_t)lyn_arr_len(ugroups));
    lyn_free(perms); lyn_free(roles); lyn_free(ugroups);
    LynVal *counts = lyn_obj();
    lyn_obj_set_int(counts, "total", (int64_t)lyn_arr_len(items));
    lyn_obj_set_int(counts, "groups", (int64_t)lyn_arr_len(groups));
    lyn_obj_set_int(counts, "endpoints", endpoints);
    lyn_obj_set_int(counts, "rpcs", rpcs);
    lyn_obj_set_int(counts, "adminRpcs", admin_rpcs);
    lyn_obj_set(counts, "byType", by_type);
    LynVal *user = active_user(app, rc);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    char tb[600];
    lyn_obj_set_str(o, "title", title_of(app, tb, sizeof(tb)));
    lyn_obj_set_str(o, "prefix", PREFIX);
    lyn_obj_set(o, "framework", lyn_port_framework(app));
    lyn_obj_set(o, "features", lyn_port_admin_features());
    lyn_obj_set(o, "text", lyn_port_admin_text());
    lyn_obj_set_str(o, "rpcPath", "/_lyn/rpc");
    lyn_obj_set(o, "studioUrl", lyn_env_is_prod(&app->env) ? lyn_null() : lyn_str("/_lyn/studio"));
    /* production is never the open mode of this computer: without settings the console refuses, or asks to sign in */
    lyn_obj_set_str(o, "mode", guarded(app) || lyn_env_is_prod(&app->env) ? "guarded" : "dev-loopback");
    lyn_obj_set_bool(o, "loggedIn", user->type == LYN_OBJ);
    lyn_obj_set_bool(o, "loginAvailable", env_credentials(app) || users_table(app));
    lyn_obj_set(o, "user", user);
    lyn_obj_set(o, "rbacSummary", rbac);
    lyn_obj_set(o, "counts", counts);
    lyn_obj_set(o, "groups", groups);
    lyn_obj_set(o, "items", items);
    reply(resp, 200, o);
}

static void api_invoke(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "POST")) { not_allowed(resp, "POST"); return; }
    const LynVal *b = body_of(rc), *idv = lyn_obj_get(b, "id");
    if (wrong_type(resp, b, "id", false)) return;
    char *id = idv && idv->type == LYN_STR ? lyn_trim_alloc(idv->u.s.ptr) : lyn_strdup("");
    if (!*id) { free(id); fail(resp, 400, "Specify an admin item id"); return; }
    const LynVal *args = lyn_obj_get(b, "args");
    /* an empty list is how some clients write "no values" */
    if (args && args->type == LYN_ARR && lyn_arr_len(args) == 0) args = NULL;
    if (args && args->type != LYN_OBJ && args->type != LYN_NULL) {
        free(id);
        fail(resp, 422, "\"args\" must be an object of the form's values");
        return;
    }
    LynVal *all = discover(app);
    const LynVal *item = NULL;
    for (size_t i = 0; i < lyn_arr_len(all) && !item; i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(all, i), "id", ""), id) == 0) item = lyn_arr_get(all, i);
    if (!item) {
        char msg[300];
        snprintf(msg, sizeof(msg), "Unknown admin action '%.200s'", id);
        free(id); lyn_free(all);
        fail(resp, 404, msg);
        return;
    }
    free(id);
    if (!may_use(app, rc, item)) { lyn_free(all); fail(resp, 403, "Forbidden"); return; }
    const char *kind = lyn_obj_get_str(item, "kind", "");
    if (strcmp(kind, "endpoint") == 0) {
        char msg[700];
        snprintf(msg, sizeof(msg), "This is an endpoint: call it at its own URL, %s %.600s", lyn_obj_get_str(item, "method", "GET"), lyn_obj_get_str(item, "path", ""));
        lyn_free(all);
        fail(resp, 422, msg);
        return;
    }
    const char *fn = lyn_obj_get_str(item, "fn", "");
    const char *prog = strchr(lyn_obj_get_str(item, "id", ""), ':') + 1;
    const LynVal *params = lyn_obj_get(lyn_obj_get(app->functions, prog), "params");
    char bad[128] = "";
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    LynVal *list = lyn_args_from_object(params, args, bad, sizeof(bad));
    if (!list) {
        LynVal *o = lyn_obj(), *errs = lyn_obj(), *msgs = lyn_arr();
        char msg[256];
        snprintf(msg, sizeof(msg), "%s has the wrong type", bad);
        lyn_arr_push(msgs, lyn_str(msg));
        lyn_obj_set(errs, bad, msgs);
        lyn_obj_set_bool(o, "ok", false);
        lyn_obj_set_int(o, "status", 422);
        lyn_obj_set_str(o, "error", msg);
        lyn_obj_set(o, "errors", errs);
        lyn_obj_set_double(o, "durationMs", 0);
        lyn_free(all);
        reply(resp, 422, o);
        return;
    }
    int status = 200;
    char err[512] = "";
    LynVal *result = lyn_call_function(rc, fn, list, strcmp(kind, "rpc") == 0 ? LYN_CALL_BROWSER : LYN_CALL_ADMIN, &status, err, sizeof(err));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    ms = (double)(int64_t)(ms * 100.0 + 0.5) / 100.0;
    lyn_free(list);
    LynVal *o = lyn_obj();
    if (result) {
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set_int(o, "status", 200);
        lyn_obj_set(o, "result", result);
        lyn_obj_set_double(o, "durationMs", ms);
        reply(resp, 200, o);
    } else {
        if (status < 400) status = 500;
        if (rc->retry_after > 0) {
            char wait[24];
            snprintf(wait, sizeof(wait), "%d", rc->retry_after);
            lyn_obj_set_str(resp->headers, "Retry-After", wait);
        }
        lyn_obj_set_bool(o, "ok", false);
        lyn_obj_set_int(o, "status", status);
        char *said = lyn_mask_message(&app->env, *err ? err : "The program failed");
        lyn_obj_set_str(o, "error", said);
        free(said);
        if (status == 422) lyn_obj_set(o, "errors", lyn_obj());
        lyn_obj_set_double(o, "durationMs", ms);
        reply(resp, status, o);
    }
    lyn_free(all);
}

/* =========================================================================
 * Access Control
 * ========================================================================= */

/* May change every role and group, rather than only hand out what they hold */
static bool unlimited(LynApp *app, LynReqCtx *rc) {
    if (!ability_of(app)) return true; /* LYN_ADMIN_PASSWORD, an administrator of the users table, or this computer */
    if (token_passes(app, rc)) return true;
    const LynVal *s = admin_session_user(app, rc);
    if (s && strcmp(lyn_obj_get_str(s, "id", ""), "env-admin") == 0) return true;
    const LynVal *u = rc->user;
    return u && (is_admin_role(lyn_obj_get_str(u, "role", "")) || user_can(app, u, "*"));
}

static bool may_use_rbac(LynApp *app, LynReqCtx *rc) { return unlimited(app, rc) || user_can(app, rc->user, RBAC_ABILITY); }

/* Someone who isn't an administrator may hand out only the permissions they hold */
static bool grantable(LynApp *app, LynReqCtx *rc, const LynVal *keys, LynHttpResponse *resp) {
    if (unlimited(app, rc)) return true;
    char *uid = lyn_to_cstr_alloc(lyn_obj_get(rc->user, "id"));
    bool ok = true;
    for (size_t i = 0; i < lyn_arr_len(keys) && ok; i++) {
        char *k = lyn_to_cstr_alloc(lyn_arr_get(keys, i));
        if (!(ok = lyn_rbac_holds(app->db, uid, lyn_obj_get_str(rc->user, "role", ""), k))) {
            char msg[300];
            snprintf(msg, sizeof(msg), "This needs the '%.200s' permission, which your account doesn't have.", k);
            fail(resp, 403, msg);
        }
        free(k);
    }
    free(uid);
    return ok; /* (keys may be short of what couldn't be read: then lyn_rbac_end keeps nothing) */
}

static bool need_db(const LynReqCtx *rc, LynHttpResponse *resp) {
    if (!rc->app->db) fail(resp, 422, "Access Control needs a database: set \"database\" in lyn.json");
    else if (!database_down(rc, resp)) return true;
    return false;
}

/* Fields that are what they have to be: texts, a whole number as id, lists of texts or numbers. A list that is none would
 * otherwise look like one that wasn't sent, and an id that is none like a new role. */
static const LynVal *rbac_body(LynReqCtx *rc, LynHttpResponse *resp) {
    static const char *const TEXTS[] = {"key", "label", "category", "name", "slug", "description", NULL}, *const LISTS[] = {"permissions", "roleIds", "memberIds", NULL};
    const LynVal *b = body_of(rc);
    char err[160] = "";
    if (!b) { fail(resp, 400, "JSON payload required"); return NULL; }
    for (int i = 0; TEXTS[i]; i++) {
        const LynVal *v = lyn_obj_get(b, TEXTS[i]);
        free(lyn_body_text(b, TEXTS[i], err, sizeof(err)));
        if (v && (v->type == LYN_INT || v->type == LYN_DOUBLE) && !*err) snprintf(err, sizeof(err), "\"%s\" has to be text", TEXTS[i]);
    }
    lyn_body_int(b, "id", 0, 1, err, sizeof(err));
    for (int i = 0; LISTS[i] && !*err; i++) {
        const LynVal *l = lyn_obj_get(b, LISTS[i]);
        bool ok = !l || l->type == LYN_NULL || l->type == LYN_ARR;
        for (size_t j = 0; ok && l && l->type == LYN_ARR && j < lyn_arr_len(l); j++) ok = lyn_arr_get(l, j)->type == LYN_STR || lyn_arr_get(l, j)->type == LYN_INT;
        if (!ok) snprintf(err, sizeof(err), "\"%s\" has to be a list of texts or numbers", LISTS[i]);
    }
    if (!*err) return b;
    fail(resp, 422, err);
    return NULL;
}

/* What is checked is still so when it is changed: check and change are one transaction, from here to end_change */
static bool begin_change(const LynReqCtx *rc, LynHttpResponse *resp) {
    if (lyn_rbac_begin(rc->app->db)) return true;
    fail_db(rc, resp, "Nothing was saved", lyn_rbac_error());
    return false;
}

/* Keeps the change and answers with {ok, key: value}; without a value it was refused, and err (when it isn't answered) says why */
static void end_change(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp, const char *action, const char *target, const char *key, LynVal *value, const char *err) {
    if (value && !(value->type == LYN_BOOL && !value->u.b)) {
        const LynVal *s = admin_session_user(app, rc), *u = s ? s : rc->user;
        char *id = u && u->type == LYN_OBJ ? lyn_to_cstr_alloc(lyn_obj_get(u, "id")) : lyn_strdup(token_passes(app, rc) ? "token" : "local");
        const char *mail = lyn_obj_get_str(u, "email", "");
        lyn_rbac_audit(app->db, *mail ? mail : id, action, target, "");
        free(id);
    }
    if (value && lyn_rbac_end(app->db, true)) {
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set(o, key, value);
        reply(resp, 200, o);
        return;
    }
    lyn_free(value);
    lyn_rbac_end(app->db, false);
    if (lyn_rbac_error()) fail_db(rc, resp, "Nothing was saved", lyn_rbac_error());
    else if (err) fail(resp, 422, err);
}

static void api_rbac(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "GET")) { not_allowed(resp, "GET"); return; }
    if (app->db && !need_db(rc, resp)) return;
    unsigned failures = lyn_db_read_failures(NULL);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set_bool(o, "dbAvailable", app->db != NULL);
    lyn_obj_set(o, "permissions", lyn_rbac_permissions(app));
    lyn_obj_set(o, "roles", lyn_rbac_roles(app->db));
    lyn_obj_set(o, "groups", lyn_rbac_groups(app->db));
    lyn_obj_set(o, "users", lyn_rbac_users(app));
    if (reads_failed(resp, failures)) lyn_free(o);
    else reply(resp, 200, o);
}

/* The id of a DELETE: in the JSON body, else the query; 0 for what is none ("7x", -1) */
static int64_t delete_id(LynReqCtx *rc) {
    const LynVal *b = body_of(rc);
    char err[160] = "";
    return lyn_body_int(b && lyn_obj_has(b, "id") ? b : lyn_obj_get(rc->req, "query"), "id", 0, 1, err, sizeof(err));
}

static void api_rbac_permissions(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    bool del = is_method(rc, "DELETE");
    if (!del && !is_method(rc, "POST")) { not_allowed(resp, "POST, DELETE"); return; }
    const LynVal *b = del ? body_of(rc) : rbac_body(rc, resp);
    if (!del && !b) return;
    if (!need_db(rc, resp)) return;
    char *key = lyn_trim_alloc(!del || (b && lyn_obj_has(b, "key")) ? lyn_obj_get_str(b, "key", "") : lyn_obj_get_str(lyn_obj_get(rc->req, "query"), "key", ""));
    if (del && !*key) fail(resp, 400, "Permission key is required");
    else if (begin_change(rc, resp)) {
        char err[400] = "";
        LynVal *keys = lyn_arr(), *done = NULL;
        lyn_arr_push(keys, lyn_str(key));
        if (!del && !*key) lyn_free(lyn_rbac_save_permission(app->db, b, err, sizeof(err))); /* says what a key is */
        else if (grantable(app, rc, keys, resp)) done = del ? lyn_bool(lyn_rbac_delete_permission(app->db, key)) : lyn_rbac_save_permission(app->db, b, err, sizeof(err));
        lyn_free(keys);
        end_change(app, rc, resp, del ? "delete_permission" : "save_permission", key, del ? "deleted" : "permission", done, *err ? err : NULL);
    }
    free(key);
}

static void push_all(LynVal *to, const LynVal *from) {
    for (size_t i = 0; from && from->type == LYN_ARR && i < lyn_arr_len(from); i++) lyn_arr_push(to, lyn_clone(lyn_arr_get(from, i)));
}

static void api_rbac_roles(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    bool del = is_method(rc, "DELETE");
    if (!del && !is_method(rc, "POST")) { not_allowed(resp, "POST, DELETE"); return; }
    const LynVal *b = del ? NULL : rbac_body(rc, resp);
    if (!del && !b) return;
    int64_t id = del ? delete_id(rc) : lyn_as_int(lyn_obj_get(b, "id"), 0);
    if (del && id <= 0) { fail(resp, 400, "Role id is required"); return; }
    if (!need_db(rc, resp) || !begin_change(rc, resp)) return;
    /* whoever changes a role changes it for all that have it: they need what it had and what it gets */
    char err[400] = "";
    LynVal *keys = lyn_arr(), *old = lyn_rbac_role(app->db, id), *done = NULL;
    if (old) lyn_rbac_role_keys(app->db, id, keys);
    push_all(keys, lyn_obj_get(b, "permissions"));
    char *slug = lyn_strdup(lyn_obj_get_str(old, "slug", ""));
    if (grantable(app, rc, keys, resp)) {
        done = del ? lyn_bool(lyn_rbac_delete_role(app->db, id)) : lyn_rbac_save_role(app->db, b, err, sizeof(err));
        if (!del && done) { free(slug); slug = lyn_strdup(lyn_obj_get_str(done, "slug", "")); }
    }
    lyn_free(keys);
    end_change(app, rc, resp, del ? "delete_role" : old ? "update_role" : "create_role", slug, del ? "deleted" : "role", done, *err ? err : NULL);
    lyn_free(old);
    free(slug);
}

static void api_rbac_groups(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    bool del = is_method(rc, "DELETE");
    if (!del && !is_method(rc, "POST")) { not_allowed(resp, "POST, DELETE"); return; }
    const LynVal *b = del ? NULL : rbac_body(rc, resp);
    if (!del && !b) return;
    int64_t id = del ? delete_id(rc) : lyn_as_int(lyn_obj_get(b, "id"), 0);
    if (del && id <= 0) { fail(resp, 400, "User group id is required"); return; }
    if (!need_db(rc, resp) || !begin_change(rc, resp)) return;
    /* what the group's roles say, and what they said before */
    char err[400] = "";
    LynVal *keys = lyn_arr(), *old = id > 0 ? lyn_rbac_group(app->db, id) : NULL, *done = NULL;
    const LynVal *lists[] = {lyn_obj_get(old, "roleIds"), lyn_obj_get(b, "roleIds")};
    for (int l = 0; l < 2; l++)
        for (size_t i = 0; lists[l] && lists[l]->type == LYN_ARR && i < lyn_arr_len(lists[l]); i++)
            lyn_rbac_role_keys(app->db, lyn_as_int(lyn_arr_get(lists[l], i), 0), keys);
    char *slug = lyn_strdup(lyn_obj_get_str(old, "slug", ""));
    if (grantable(app, rc, keys, resp)) {
        done = del ? lyn_bool(lyn_rbac_delete_group(app->db, id)) : lyn_rbac_save_group(app->db, b, err, sizeof(err));
        if (!del && done) { free(slug); slug = lyn_strdup(lyn_obj_get_str(done, "slug", "")); }
    }
    lyn_free(keys);
    end_change(app, rc, resp, del ? "delete_group" : old ? "update_group" : "create_group", slug, del ? "deleted" : "group", done, *err ? err : NULL);
    lyn_free(old);
    free(slug);
}

static void api_rbac_inspect(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "GET")) { not_allowed(resp, "GET"); return; }
    const LynVal *q = lyn_obj_get(rc->req, "query");
    char *uid = lyn_trim_alloc(lyn_obj_get_str(q, "userId", ""));
    if (!*uid) { free(uid); fail(resp, 400, "Specify userId"); return; }
    if (app->db && !need_db(rc, resp)) { free(uid); return; }
    char *check = lyn_trim_alloc(lyn_obj_get_str(q, "check", ""));
    unsigned failures = lyn_db_read_failures(NULL);
    LynVal *o = lyn_rbac_inspect(app, uid, check);
    if (reads_failed(resp, failures)) lyn_free(o);
    else if (o) reply(resp, 200, o);
    else {
        char msg[300];
        snprintf(msg, sizeof(msg), "No user has the id %.200s", uid);
        fail(resp, 404, msg);
    }
    free(uid);
    free(check);
}

/* A table as CSV, for scripts (the page makes its CSV itself): up to 5,000 rows, without passwords, tokens and other
 * secrets; a cell that a spreadsheet would take for a formula starts with ' */
static void api_export_csv(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!is_method(rc, "GET")) { not_allowed(resp, "GET"); return; }
    if (!app->db) { fail(resp, 400, "Database is not connected"); return; }
    if (database_down(rc, resp)) return;
    const char *t = lyn_obj_get_str(lyn_obj_get(rc->req, "query"), "table", "");
    bool valid = *t && strlen(t) <= 64 && strcmp(t, "lyn_sessions") != 0;
    for (const char *p = t; *p && valid; p++) valid = isalnum((unsigned char)*p) || *p == '_';
    if (!valid) { fail(resp, 400, "Invalid table"); return; }
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(t));
    LynVal *there = lyn_db_query_one(app->db, "SELECT 1 AS x FROM sqlite_master WHERE type IN ('table', 'view') AND name = ?", p);
    lyn_free(p);
    bool known = there != NULL;
    lyn_free(there);
    if (!known) { fail(resp, 404, "Unknown table"); return; }
    char sql[128];
    snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" LIMIT 5000", t);
    unsigned failures = lyn_db_read_failures(NULL);
    LynVal *rows = lyn_db_query(app->db, sql, NULL);
    if (reads_failed(resp, failures)) { lyn_free(rows); return; }
    lyn_db_drop_secrets(rows);
    char *csv = lyn_csv_from_rows(rows);
    lyn_free(rows);
    lyn_obj_set_str(resp->headers, "Content-Disposition", "attachment; filename=\"export.csv\"");
    lyn_http_resp_set_body(resp, 200, "text/csv; charset=utf-8", csv, strlen(csv));
    free(csv);
}

static void api(LynApp *app, LynReqCtx *rc, const char *action, LynHttpResponse *resp) {
    if ((strcmp(action, "rbac") == 0 || strncmp(action, "rbac/", 5) == 0) && !may_use_rbac(app, rc)) {
        fail(resp, 403, "Access Control is for administrators and accounts with the 'admin.rbac' permission.");
        return;
    }
    if (strcmp(action, "schema") == 0) api_schema(app, rc, resp);
    else if (strcmp(action, "docs") == 0) {
        if (!is_method(rc, "GET")) { not_allowed(resp, "GET"); return; }
        LynVal *d = lyn_port_admin_docs(), *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set(o, "sections", lyn_clone(lyn_obj_get(d, "sections")));
        lyn_free(d);
        reply(resp, 200, o);
    } else if (strcmp(action, "export.csv") == 0) api_export_csv(app, rc, resp);
    else if (strcmp(action, "invoke") == 0) api_invoke(app, rc, resp);
    else if (strcmp(action, "rbac") == 0) api_rbac(app, rc, resp);
    else if (strcmp(action, "rbac/permissions") == 0) api_rbac_permissions(app, rc, resp);
    else if (strcmp(action, "rbac/roles") == 0) api_rbac_roles(app, rc, resp);
    else if (strcmp(action, "rbac/groups") == 0) api_rbac_groups(app, rc, resp);
    else if (strcmp(action, "rbac/inspect") == 0) api_rbac_inspect(app, rc, resp);
    else fail(resp, 404, "Unknown admin API endpoint");
}

/* =========================================================================
 * The dispatcher
 * ========================================================================= */

bool lyn_admin_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    security_headers(resp);
    if (!app) { fail(resp, 503, "The app isn't loaded"); return true; }
    const char *path = lyn_obj_get_str(rc->req, "path", "");
    const char *sub = path + strlen(PREFIX);
    bool is_api = strncmp(sub, "/api/", 5) == 0;

    if (host_refused(app, rc, resp)) return true;
    /* In development the console is a dev tool: nothing of it for another site, not even its page */
    if (!lyn_env_is_prod(&app->env) && lyn_http_is_cross_site(rc->req)) {
        fail(resp, 403, "Lyn dev tools do not answer requests from other sites. Open the URL directly.");
        return true;
    }
    if (loopback_dev(app) && not_local(rc, resp)) return true;
    if (strcmp(sub, "/login") == 0) {
        if (!is_method(rc, "GET") && !is_method(rc, "HEAD")) { not_allowed(resp, "GET, HEAD"); return true; }
        login_page(app, rc, resp, is_method(rc, "HEAD"));
        return true;
    }
    if (strcmp(sub, "/api/login") == 0 || strcmp(sub, "/api/logout") == 0 || strcmp(sub, "/api/dev-login") == 0) {
        if (!admin_call(rc, resp)) return true;
        if (strcmp(sub, "/api/login") == 0) api_login(app, rc, resp);
        else if (strcmp(sub, "/api/dev-login") == 0) api_dev_login(app, rc, resp);
        else api_logout(rc, resp);
        return true;
    }
    if (access_refused(app, rc, resp, is_api)) return true;
    if (!*sub || strcmp(sub, "/") == 0) {
        if (!is_method(rc, "GET") && !is_method(rc, "HEAD")) { not_allowed(resp, "GET, HEAD"); return true; }
        page(resp, 200, "admin.html", app, NULL, NULL, is_method(rc, "HEAD"));
        return true;
    }
    if (is_api) {
        if (!admin_call(rc, resp)) return true;
        api(app, rc, sub + 5, resp);
        return true;
    }
    lyn_http_resp_set_body(resp, 404, "text/plain; charset=utf-8", "Not Found", 9);
    return true;
}
