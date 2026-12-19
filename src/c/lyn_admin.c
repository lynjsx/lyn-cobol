#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The account of the settings: LYN_ADMIN_PASSWORD (10 characters or more) with the name LYN_ADMIN_USER. The session
 * keeps a hash of both, so another name or password ends it. */
static const char *env_password(LynApp *app) {
    const char *pw = lyn_env_get(&app->env, "LYN_ADMIN_PASSWORD", "");
    return strlen(pw) >= 10 ? pw : "";
}
static const char *env_user(LynApp *app) {
    const char *name = lyn_env_get(&app->env, "LYN_ADMIN_USER", "");
    return *name ? name : "admin";
}
static void env_mark(LynApp *app, char out[65]) {
    out[0] = '\0';
    if (!*env_password(app)) return;
    LynBuf b; lynbuf_init(&b);
    lynbuf_appendf(&b, "%zu:%s:%s", strlen(env_user(app)), env_user(app), env_password(app));
    lyn_sha256_hex((const uint8_t *)b.data, b.len, out);
    lynbuf_free(&b);
}
static bool is_env_admin(LynApp *app, LynReqCtx *rc) {
    char mark[65]; env_mark(app, mark);
    const char *got = lyn_as_str(lyn_session_get(&rc->session, "_lyn_admin_env"), "");
    return *mark && lyn_ct_equal(got, strlen(got), mark, strlen(mark));
}

/* The console is for administrators: a signed-in user with the role admin or superadmin or the permission
 * admin.access, the account of the settings, or a caller that knows LYN_ADMIN_TOKEN. In development it is also open to a browser on this
 * computer (lyn_http_dev_allowed: local address, local Host, not from another site, no proxy). */
static bool admin_authorized(LynApp *app, LynReqCtx *rc) {
    if (!app) return false;
    if (rc->user) {
        const char *role = lyn_obj_get_str(rc->user, "role", "");
        if (strcmp(role, "admin") == 0 || strcmp(role, "superadmin") == 0 || lyn_req_can(rc, "admin.access")) return true;
    }
    if (is_env_admin(app, rc)) return true;
    const char *tok = lyn_env_get(&app->env, "LYN_ADMIN_TOKEN", "");
    const char *got = lyn_http_header(lyn_obj_get(rc->req, "headers"), "X-Lyn-Admin-Token");
    if (got && strlen(tok) >= 32 && lyn_ct_equal(got, strlen(got), tok, strlen(tok))) return true;
    return lyn_http_dev_allowed(app, rc->req, NULL);
}

static bool require_admin_hdr(LynReqCtx *rc, LynHttpResponse *resp) {
    const char *xh = lyn_http_header(lyn_obj_get(rc->req, "headers"), "X-Lyn-Admin");
    if (!xh || strcmp(xh, "1") != 0) {
        LynVal *e = lyn_obj(); lyn_obj_set_bool(e, "ok", false);
        lyn_obj_set_str(e, "error", "Missing X-Lyn-Admin: 1 header");
        lyn_http_resp_set_json(resp, 403, e); lyn_free(e);
        return false;
    }
    return true;
}

static void answer(LynHttpResponse *resp, int status, const char *error) {
    LynVal *e = lyn_obj(); lyn_obj_set_bool(e, "ok", !error);
    if (error) lyn_obj_set_str(e, "error", error);
    lyn_http_resp_set_json(resp, status, e); lyn_free(e);
}

static char *render_signin_html(LynApp *app) {
    char *name = lyn_html_escape(app->config ? lyn_obj_get_str(app->config, "name", "Lyn COBOL App") : "Lyn COBOL App");
    LynBuf b; lynbuf_init(&b);
    lynbuf_appendf(&b,
        "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"/>"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"/><meta name=\"robots\" content=\"noindex\"/>"
        "<title>Sign in — %s</title><style>"
        "body{margin:0;min-height:100vh;display:grid;place-items:center;font-family:system-ui,-apple-system,sans-serif;background:#0f172a;color:#e2e8f0;}"
        "form{box-sizing:border-box;width:min(360px,92vw);background:#1e293b;border:1px solid #334155;border-radius:10px;padding:24px;}"
        "h1{font-size:19px;margin:0 0 4px;}p{margin:0 0 16px;color:#94a3b8;font-size:14px;}label{display:block;font-size:13px;font-weight:600;margin-bottom:12px;}"
        "input{box-sizing:border-box;width:100%%;margin-top:5px;padding:9px 11px;border-radius:6px;border:1px solid #475569;background:#0f172a;color:inherit;font:inherit;}"
        "button{width:100%%;background:#0369a1;color:#fff;border:0;border-radius:6px;padding:10px;cursor:pointer;font:inherit;font-weight:600;}"
        "#why{color:#fda4af;margin:12px 0 0;}#why:empty{display:none;}"
        "</style></head><body><form id=\"signin\"><h1>Lyn Admin Console</h1><p>%s</p>"
        "<label>Name<input name=\"username\" autocomplete=\"username\" required autofocus/></label>"
        "<label>Password<input name=\"password\" type=\"password\" autocomplete=\"current-password\" required/></label>"
        "<button>Sign in</button><p id=\"why\" role=\"alert\"></p></form>"
        "<script src=\"/_lyn/assets/admin.js\"></script></body></html>", name, name);
    free(name);
    return lynbuf_steal(&b);
}

static void sign_in(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const char *pw = env_password(app), *name = env_user(app);
    if (!*pw) { answer(resp, 404, "This app has no sign-in here: set LYN_ADMIN_PASSWORD"); return; }
    char who[160]; int retry = 0;
    snprintf(who, sizeof(who), "admin-login|%s", lyn_obj_get_str(rc->req, "ip", "?"));
    if (!lyn_rl_allow(&app->rl, who, 10, 60, &retry)) {
        char wait[24]; snprintf(wait, sizeof(wait), "%d", retry > 0 ? retry : 1);
        lyn_obj_set_str(resp->headers, "Retry-After", wait);
        answer(resp, 429, "Too many tries. Wait a minute."); return;
    }
    LynVal *body = lyn_obj_get(rc->req, "body");
    const char *u = lyn_obj_get_str(body, "username", ""), *p = lyn_obj_get_str(body, "password", "");
    bool same_name = lyn_ct_equal(u, strlen(u), name, strlen(name)), same_pw = lyn_ct_equal(p, strlen(p), pw, strlen(pw));
    if (!same_name || !same_pw) { answer(resp, 401, "Wrong name or password"); return; }
    char mark[65]; env_mark(app, mark);
    lyn_req_logout(rc); /* a new session, so one that somebody planted is worth nothing */
    lyn_session_set(&rc->session, "_lyn_admin_env", lyn_str(mark));
    answer(resp, 200, NULL);
}

static char *render_admin_html(LynApp *app, bool signed_in) {
    char cver[80]; lyn_cob_version(cver, sizeof(cver));
    char *app_name = lyn_html_escape(app && app->config ? lyn_obj_get_str(app->config, "name", "Lyn COBOL App") : "Lyn COBOL App");
    size_t n = app && app->admin_items ? lyn_arr_len(app->admin_items) : 0;
    LynBuf b; lynbuf_init(&b);
    lynbuf_appendf(&b,
        "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"/>"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"/>"
        "<title>Admin Console — %s</title>"
        "<style>"
        "body{margin:0;font-family:system-ui,-apple-system,sans-serif;background:#0f172a;color:#e2e8f0;}"
        ".bar{display:flex;justify-content:space-between;align-items:center;padding:14px 24px;background:#1e293b;border-bottom:1px solid #334155;}"
        ".wrap{max-width:1200px;margin:24px auto;padding:0 20px;}"
        ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:16px;margin-bottom:24px;}"
        ".card{background:#1e293b;border:1px solid #334155;border-radius:10px;padding:18px;}"
        ".badge{display:inline-block;padding:2px 8px;border-radius:999px;font-size:12px;background:#334155;color:#38bdf8;}"
        "table{width:100%%;border-collapse:collapse;font-size:14px;}th,td{text-align:left;padding:8px 10px;border-bottom:1px solid #334155;}"
        "section{margin-bottom:16px;}section h3{display:inline-block;margin:0 14px 0 0;}.out{margin-top:12px;overflow:auto;}.bar:empty{height:12px;padding:0;background:#0284c7;border:0;min-width:1px;}iframe{width:100%%;background:#fff;border:0;}"
        "button{background:#0284c7;color:#fff;border:0;border-radius:6px;padding:7px 14px;cursor:pointer;font-weight:600;}"
        "</style></head><body>"
        "<div class=\"bar\"><div><strong>Lyn Admin Console</strong> — %s <span class=\"badge\">%s</span></div>"
        "<div><a href=\"/\" style=\"color:#94a3b8;text-decoration:none;margin-right:16px;\">App</a>"
        "<a href=\"/_lyn/studio\" style=\"color:#38bdf8;text-decoration:none;\">Studio</a>%s</div></div>"
        "<div class=\"wrap\">"
        "<p>%zu views: programs with <code>*&gt; @Admin</code></p>",
        app_name, app_name, cver, signed_in ? " <button type=\"button\" id=\"signout\" style=\"margin-left:16px\">Sign out</button>" : "", n);

    /* Group by group, in the order in which the groups come */
    for (size_t i = 0; i < n; i++) {
        const char *group = lyn_obj_get_str(lyn_arr_get(app->admin_items, i), "group", "");
        bool seen = false;
        for (size_t j = 0; j < i && !seen; j++) seen = strcmp(group, lyn_obj_get_str(lyn_arr_get(app->admin_items, j), "group", "")) == 0;
        if (seen) continue;
        lynbuf_puts(&b, "<h2>");
        lyn_html_escape_into(group, strlen(group), &b);
        lynbuf_puts(&b, "</h2>");
        for (size_t j = i; j < n; j++) {
            LynVal *it = lyn_arr_get(app->admin_items, j);
            if (strcmp(group, lyn_obj_get_str(it, "group", "")) != 0) continue;
            static const char *const K[][2] = {{"label", "<section class=\"card\"><h3>"}, {"name", "</h3><button type=\"button\" data-view=\""}, {"renderer", "\" data-renderer=\""}};
            for (int k = 0; k < 3; k++) {
                const char *v = lyn_obj_get_str(it, K[k][0], "");
                lynbuf_puts(&b, K[k][1]);
                lyn_html_escape_into(v, strlen(v), &b);
            }
            lynbuf_puts(&b, "\">Show</button><div class=\"out\"></div></section>");
        }
    }
    free(app_name);
    lynbuf_puts(&b, "</div><script src=\"/_lyn/assets/admin.js\"></script></body></html>");
    return lynbuf_steal(&b);
}

bool lyn_admin_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const char *path = lyn_obj_get_str(rc->req, "path", "");
    const char *method = lyn_obj_get_str(rc->req, "method", "GET");

    /* Dev-only quick login (blocked in prod) */
    if (strcmp(path, "/_lyn/admin/api/dev-login") == 0 && strcmp(method, "POST") == 0) {
        if (!lyn_http_dev_allowed(app, rc->req, NULL)) {
            LynVal *e = lyn_obj(); lyn_obj_set_str(e, "error", "Quick sign-in is for development, on this computer");
            lyn_http_resp_set_json(resp, 403, e); lyn_free(e); return true;
        }
        if (!require_admin_hdr(rc, resp)) return true;
        /* Only for an app without accounts of its own: with a users table, sign in as one of them */
        LynVal *u = lyn_obj();
        lyn_obj_set_str(u, "id", "admin");
        lyn_obj_set_str(u, "name", "Dev Admin");
        lyn_obj_set_str(u, "role", "admin");
        bool in = lyn_req_login(rc, u);
        lyn_free(u);
        LynVal *ok = lyn_obj(); lyn_obj_set_bool(ok, "ok", in);
        if (!in) lyn_obj_set_str(ok, "error", "This app has its own accounts: sign in with one of them");
        lyn_http_resp_set_json(resp, in ? 200 : 409, ok); lyn_free(ok);
        return true;
    }

    lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
    bool is_page = strcmp(path, "/_lyn/admin") == 0 || strcmp(path, "/_lyn/admin/") == 0;
    if (strcmp(method, "POST") == 0 && (strcmp(path, "/_lyn/admin/api/login") == 0 || strcmp(path, "/_lyn/admin/api/logout") == 0)) {
        if (!require_admin_hdr(rc, resp)) return true;
        if (lyn_http_is_cross_site(rc->req)) { answer(resp, 403, "Not from another site"); return true; }
        if (strcmp(path, "/_lyn/admin/api/login") == 0) sign_in(app, rc, resp);
        else { lyn_session_del(&rc->session, "_lyn_admin_env"); lyn_req_logout(rc); answer(resp, 200, NULL); }
        return true;
    }

    /* Fail-closed auth check */
    if (!admin_authorized(app, rc)) {
        if (is_page && app && *env_password(app)) {
            char *html = render_signin_html(app);
            lyn_http_resp_set_body(resp, 401, "text/html; charset=utf-8", html, strlen(html));
            free(html);
            return true;
        }
        LynVal *e = lyn_obj(); lyn_obj_set_bool(e, "ok", false);
        lyn_obj_set_str(e, "error", "Admin Console access denied");
        lyn_http_resp_set_json(resp, 403, e); lyn_free(e);
        return true;
    }

    if (is_page) {
        char *html = render_admin_html(app, rc->user || is_env_admin(app, rc));
        lyn_http_resp_set_body(resp, 200, "text/html; charset=utf-8", html, strlen(html));
        free(html);
        return true;
    }

    if (strcmp(path, "/_lyn/admin/api/schema") == 0) {
        LynVal *out = lyn_obj();
        lyn_obj_set_bool(out, "ok", true);
        lyn_obj_set(out, "views", app->admin_items ? lyn_clone(app->admin_items) : lyn_arr());
        lyn_http_resp_set_json(resp, 200, out); lyn_free(out);
        return true;
    }

    /* Invoke an @Admin function */
    if (strcmp(path, "/_lyn/admin/api/call") == 0 && strcmp(method, "POST") == 0) {
        if (!require_admin_hdr(rc, resp)) return true;
        LynVal *body = lyn_obj_get(rc->req, "body");
        const char *fn = lyn_obj_get_str(body, "fn", "");
        LynVal *args = lyn_obj_get(body, "args");
        int st = 200; char eb[256] = "";
        LynVal *res = lyn_call_function(rc, fn, args, LYN_CALL_ADMIN, &st, eb, sizeof(eb));
        LynVal *out = lyn_obj();
        if (res) { lyn_obj_set_bool(out, "ok", true); lyn_obj_set(out, "result", res); }
        else { lyn_obj_set_bool(out, "ok", false); lyn_obj_set_str(out, "error", eb); }
        lyn_http_resp_set_json(resp, res ? 200 : st, out); lyn_free(out);
        return true;
    }

    /* CSV Export of a DB table */
    if (strcmp(path, "/_lyn/admin/api/export.csv") == 0 && app->db) {
        const char *tbl = lyn_obj_get_str(lyn_obj_get(rc->req, "query"), "table", "");
        bool valid = tbl[0] != '\0';
        for (const char *p = tbl; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_') valid = false;
        if (strcmp(tbl, "lyn_sessions") == 0 || strlen(tbl) > 64) valid = false;
        if (!valid) { lyn_http_resp_set_body(resp, 400, "text/plain", "Invalid table", 13); return true; }
        char sql[128]; snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" LIMIT 5000", tbl);
        LynVal *rows = lyn_db_query(app->db, sql, NULL);
        lyn_db_drop_secrets(rows);
        char *csv = lyn_csv_from_rows(rows);
        lyn_free(rows);
        lyn_obj_set_str(resp->headers, "Content-Disposition", "attachment; filename=\"export.csv\"");
        lyn_http_resp_set_body(resp, 200, "text/csv; charset=utf-8", csv, strlen(csv));
        free(csv);
        return true;
    }

    /* Granular RBAC Manager API */
    if (strcmp(path, "/_lyn/admin/api/rbac") == 0 && app->perms) {
        LynVal *out = lyn_obj();
        lyn_obj_set_bool(out, "ok", true);
        lyn_obj_set(out, "rbac", lyn_perms_snapshot(app->perms));
        lyn_http_resp_set_json(resp, 200, out); lyn_free(out);
        return true;
    }
    if (strcmp(path, "/_lyn/admin/api/rbac/inspect") == 0 && app->perms) {
        LynVal *q = lyn_obj_get(rc->req, "query");
        LynVal *insp = lyn_perms_inspect(app->perms, lyn_obj_get_str(q, "user", ""), lyn_obj_get_str(q, "perm", ""));
        lyn_http_resp_set_json(resp, 200, insp); lyn_free(insp);
        return true;
    }
    if (strcmp(path, "/_lyn/admin/api/rbac/mutate") == 0 && strcmp(method, "POST") == 0 && app->perms) {
        if (!require_admin_hdr(rc, resp)) return true;
        LynVal *b = lyn_obj_get(rc->req, "body");
        const char *op = lyn_obj_get_str(b, "op", "");
        bool ok = false;
        if (strcmp(op, "define_role") == 0)
            ok = lyn_perms_define_role(app->perms, lyn_obj_get_str(b, "role", ""), lyn_obj_get_str(b, "description", ""));
        else if (strcmp(op, "grant_role") == 0)
            ok = lyn_perms_grant_role(app->perms, lyn_obj_get_str(b, "role", ""), lyn_obj_get_str(b, "perm", ""));
        else if (strcmp(op, "deny_role") == 0)
            ok = lyn_perms_deny_role(app->perms, lyn_obj_get_str(b, "role", ""), lyn_obj_get_str(b, "perm", ""));
        else if (strcmp(op, "assign_role") == 0)
            ok = lyn_perms_assign_user_role(app->perms, lyn_obj_get_str(b, "user", ""), lyn_obj_get_str(b, "role", ""));
        else if (strcmp(op, "grant_user") == 0)
            ok = lyn_perms_grant_user(app->perms, lyn_obj_get_str(b, "user", ""), lyn_obj_get_str(b, "perm", ""));
        else if (strcmp(op, "deny_user") == 0)
            ok = lyn_perms_deny_user(app->perms, lyn_obj_get_str(b, "user", ""), lyn_obj_get_str(b, "perm", ""));
        LynVal *out = lyn_obj(); lyn_obj_set_bool(out, "ok", ok);
        lyn_http_resp_set_json(resp, ok ? 200 : 400, out); lyn_free(out);
        return true;
    }

    LynVal *e = lyn_obj(); lyn_obj_set_str(e, "error", "Unknown admin endpoint");
    lyn_http_resp_set_json(resp, 404, e); lyn_free(e);
    return true;
}
