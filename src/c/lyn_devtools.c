#define _POSIX_C_SOURCE 200809L
#include "lyn_devtools.h"
#include "lyn_cobol_abi.h"
#include "lyn_runtime_files.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <libcob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * What differs in this port: docs/studio-api.md, "overview" and "schema"
 * ========================================================================= */

LynVal *lyn_port_framework(void) {
    char ver[80], num[24] = "";
    lyn_cob_version(ver, sizeof(ver)); /* "lyn-cobol 0.2.0 (GnuCOBOL 3.2 ...)" */
    sscanf(ver, "lyn-cobol %23s", num);
    char rt[32];
    snprintf(rt, sizeof(rt), "%d.%d.%d", __LIBCOB_VERSION, __LIBCOB_VERSION_MINOR, __LIBCOB_VERSION_PATCHLEVEL);
    LynVal *f = lyn_obj();
    lyn_obj_set_str(f, "name", "Lyn COBOL");
    lyn_obj_set_str(f, "id", "lyn-cobol");
    lyn_obj_set_str(f, "lang", "cobol");
    lyn_obj_set_str(f, "version", *num ? num : "0.0.0");
    lyn_obj_set_str(f, "fileExt", ".lyncb");
    lyn_obj_set_str(f, "runtime", "GnuCOBOL");
    lyn_obj_set_str(f, "runtimeVersion", rt);
    lyn_obj_set_str(f, "componentsRepo", LYN_COMPONENTS_REPO);
    LynVal *kw = lyn_arr();
    static const char *const K[] = {"IDENTIFICATION", "DIVISION", "PROGRAM", "PROGRAM_ID", "PROCEDURE", "DATA",
                                    "SECTION", "WORKING_STORAGE", "PIC", "VALUE", "CALL", "USING", "GIVING", "MOVE",
                                    "TO", "IF", "ELSE", "END_IF", "PERFORM", "RETURN", "GOBACK", "END", "STRING",
                                    "DELIMITED", "BY", "SIZE", "INTO", "COMPUTE", "STATE", "IS", "cobc", "lyncb", NULL};
    for (int i = 0; K[i]; i++) lyn_arr_push(kw, lyn_str(K[i]));
    lyn_obj_set(f, "keywords", kw);
    return f;
}

static LynVal *str_list(const char *const *items) {
    LynVal *a = lyn_arr();
    for (int i = 0; items[i]; i++) lyn_arr_push(a, lyn_str(items[i]));
    return a;
}

LynVal *lyn_port_studio_features(void) {
    static const char *const F[] = {
        "overview.summary", "overview.env", "overview.cache",
        "routes.pages", "routes.endpoints", "routes.rpc", "routes.services", "routes.playground",
        "graph",
        "auth.impersonation", "auth.matrix", "auth.global", "auth.builtin",
        "db.tables", "db.sql", "db.migrations", "db.queue",
        "ui.catalog", "ui.remote", "ui.crud", "ui.export", "ui.install",
        "profiler",
        "diagnostics", NULL};
    return str_list(F);
}

LynVal *lyn_port_admin_features(void) {
    static const char *const F[] = {"groups", "login", "devLogin", "rbac", "rbac.inspect", "docs", "csv.import", "csv.export", NULL};
    return str_list(F);
}

/* Trusted HTML written here, never user data: the pages put it in as it is (rpcPlaceholder and bundlePlaceholder
 * are escaped by the page) */
LynVal *lyn_port_studio_text(void) {
    static const char *const T[][2] = {
        {"envEmpty", "No .env variables loaded: put them in the app's <code>.env</code> file"},
        {"cacheEmpty", "Nothing is cached. Keep a slow result with <code>CALL \"LYN-CACHE-SET\" USING key WS-VALUE 600</code> "
                       "and read it with <code>CALL \"LYN-CACHE-GET\" USING key WS-VALUE</code>."},
        {"servicesEmpty", "No remote microservices registered: a COBOL app talks to other services through "
                          "<code>*&gt; @Endpoint</code> programs. <code>*&gt; @Service</code> marks what a split would move "
                          "(<code>lyncb split:plan</code>)."},
        {"rpcPlaceholder", "Server program name (e.g. ORDER-TICKETS)"},
        {"middlewareEmpty", "No global middlewares: every request gets the built-in security headers and the cross-site check."},
        {"accountsEmpty", "No accounts discovered. Name the accounts table in lyn.json: <code>\"auth\": {\"table\": \"users\"}</code>, "
                          "or create a <code>users</code> table."},
        {"dbNotConnected", "No database connected. Set <code>\"database\": \"database/app.sqlite\"</code> in lyn.json."},
        {"queueEmpty", "No active or delayed jobs in queue. Push a job with <code>CALL \"LYN-QUEUE-PUSH\" USING \"job_name\" WS-VALUES WS-JOB</code> "
                       "and handle it in a program with <code>*&gt; @Job(\"job_name\")</code>."},
        {"queueProgressEmpty", "No tracked progress yet. Call <code>CALL \"LYN-JOB-PROGRESS\" USING WS-PERCENT \"Writing\"</code> "
                               "inside a <code>*&gt; @Job</code> program."},
        {"crudAuthLabel", "Protect with <code>*&gt; @Auth</code>"},
        {"bundlePlaceholder", "{\"schema\":\"lyn-ui/v1\",\"name\":\"MyCard\",\"source\":\"*> @Namespace(\\\"App.Components\\\") ...\"}"},
        {NULL, NULL}};
    LynVal *o = lyn_obj();
    for (int i = 0; T[i][0]; i++) lyn_obj_set_str(o, T[i][0], T[i][1]);
    return o;
}

LynVal *lyn_port_admin_text(void) {
    static const char *const T[][2] = {
        {"emptyTitle", "Quickstart — Annotate Programs &amp; Endpoints with *&gt; @Admin"},
        {"emptyIntro", "No admin programs or endpoints were discovered yet. Write <code>*&gt; @Admin(...)</code> above any server "
                       "program or <code>*&gt; @Endpoint</code> program in a <code>.lyncb</code> file (or give an endpoint a path "
                       "under <code>/api/admin/</code>):"},
        {"emptyCode",
         "*> @Admin(group=\"Users\", type=\"table\", title=\"All Users\")\n"
         "       IDENTIFICATION DIVISION.\n"
         "       PROGRAM-ID. ADMIN-USERS.\n"
         "\n"
         "       DATA DIVISION.\n"
         "       WORKING-STORAGE SECTION.\n"
         "       01 WS-ROWS            PIC X(8000) VALUE \"[]\".\n"
         "\n"
         "       PROCEDURE DIVISION.\n"
         "           CALL \"LYN-DB-QUERY\" USING \"SELECT id, name, email FROM users\" \"[]\" WS-ROWS\n"
         "           CALL \"LYN-RPC-RETURN-JSON\" USING WS-ROWS\n"
         "           GOBACK.\n"
         "       END PROGRAM ADMIN-USERS.\n"
         "\n"
         "*> @Admin(group=\"Users\", type=\"import\", title=\"Import Users CSV\", columns=\"name,email,role\")\n"
         "*> @Params(rows: array)\n"
         "       IDENTIFICATION DIVISION.\n"
         "       PROGRAM-ID. ADMIN-IMPORT-USERS.\n"
         "       ...\n"
         "       END PROGRAM ADMIN-IMPORT-USERS."},
        {"discoveryAttribute", "*&gt; @Admin"},
        {"discoveryRegistered", "lyn.json"},
        {"groupSnippet",
         "*> Tab \"{name}\": every program with group={nameJson} is on it\n"
         "*> @Admin(group={nameJson}, type=\"table\", title=\"New Panel\", icon={iconJson}, order={nextOrder})\n"
         "       IDENTIFICATION DIVISION.\n"
         "       PROGRAM-ID. ADMIN-{slugIdent}-EXAMPLE.\n"
         "\n"
         "       PROCEDURE DIVISION.\n"
         "           CALL \"LYN-RPC-RETURN-JSON\" USING \"[]\"\n"
         "           GOBACK.\n"
         "       END PROGRAM ADMIN-{slugIdent}-EXAMPLE."},
        {"permissionAttr", "*&gt; @Permission"},
        {"rbacDbWarn", "<strong>Database not connected:</strong> Discovered Permission Objects from <code>.lyncb</code> files are "
                       "shown read-only. Set <code>\"database\"</code> in lyn.json to create Roles and User Groups."},
        {"rbacNoPermissions", "No permission objects match. Add <code>&lt;div permission=\"key\"&gt;</code> in a <code>.lyncb</code> "
                              "component, <code>*&gt; @Permission(\"key\")</code> above a program, or define a custom permission "
                              "object in the Permission Objects tab."},
        {NULL, NULL}};
    LynVal *o = lyn_obj();
    for (int i = 0; T[i][0]; i++) lyn_obj_set_str(o, T[i][0], T[i][1]);
    return o;
}

LynVal *lyn_port_admin_docs(void) {
    const LynRuntimeFile *f = lyn_runtime_file("port/admin-docs.json");
    LynVal *d = f ? lyn_json_parse_ex((const char *)f->data, f->len, 4 * 1024 * 1024, 64, NULL, 0) : NULL;
    if (!d || d->type != LYN_OBJ) {
        lyn_free(d);
        d = lyn_obj();
        lyn_obj_set(d, "sections", lyn_arr());
    }
    return d;
}

/* Annotations as the source writes them: @Auth("admin"), @RateLimit(10, 60), @Params(id: int) */
LynVal *lyn_describe_annotations(const LynVal *anns) {
    LynVal *out = lyn_arr();
    for (size_t i = 0; anns && anns->type == LYN_OBJ && i < anns->u.o.len; i++) {
        const char *name = anns->u.o.entries[i].key;
        const LynVal *a = anns->u.o.entries[i].val, *args = lyn_obj_get(a, "_args");
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "@%s", name);
        bool open = false;
        for (size_t j = 0; j < lyn_arr_len(args); j++) {
            const LynVal *v = lyn_arr_get(args, j);
            lynbuf_puts(&b, open ? ", " : "(");
            open = true;
            if (v->type == LYN_STR && strcmp(name, "Endpoint") == 0 && j == 0) lynbuf_puts(&b, v->u.s.ptr);
            else { char *js = lyn_json_stringify(v); lynbuf_puts(&b, js); free(js); }
        }
        for (size_t j = 0; a && a->type == LYN_OBJ && j < a->u.o.len; j++) {
            const char *k = a->u.o.entries[j].key;
            const LynVal *v = a->u.o.entries[j].val;
            if (k[0] == '_') continue;
            lynbuf_puts(&b, open ? ", " : "(");
            open = true;
            if (strcmp(name, "Params") == 0) lynbuf_appendf(&b, "%s: %s", k, lyn_as_str(v, ""));
            else { char *js = lyn_json_stringify(v); lynbuf_appendf(&b, "%s=%s", k, js); free(js); }
        }
        if (open) lynbuf_putc(&b, ')');
        lyn_arr_push(out, lyn_str(b.data));
        lynbuf_free(&b);
    }
    return out;
}

/* =========================================================================
 * The shared pages
 * ========================================================================= */

char *lyn_ui_page(const char *file, const char *const *keys, const char *const *vals, size_t n, size_t *len_out) {
    char name[128];
    snprintf(name, sizeof(name), "ui/%s", file);
    const LynRuntimeFile *f = lyn_runtime_file(name);
    if (!f) return NULL;
    const char *s = (const char *)f->data, *end = s + f->len;
    LynBuf b;
    lynbuf_init_cap(&b, f->len + 4096);
    /* one pass: a value that contains a placeholder's name stays as it is */
    while (s < end) {
        const char *hit = NULL;
        size_t which = 0;
        for (const char *p = s; p < end && !hit; p++) {
            if (*p != '_' || p + 1 >= end || p[1] != '_') continue;
            for (size_t i = 0; i < n; i++) {
                size_t kl = strlen(keys[i]);
                if ((size_t)(end - p) >= kl && memcmp(p, keys[i], kl) == 0) { hit = p; which = i; break; }
            }
        }
        if (!hit) { lynbuf_append(&b, s, (size_t)(end - s)); break; }
        lynbuf_append(&b, s, (size_t)(hit - s));
        lynbuf_puts(&b, vals[which]);
        s = hit + strlen(keys[which]);
    }
    if (len_out) *len_out = b.len;
    return b.data ? lynbuf_steal(&b) : lyn_strdup("");
}

char *lyn_script_json(const LynVal *v) {
    char *js = lyn_json_stringify(v);
    LynBuf b;
    lynbuf_init(&b);
    bool in_str = false;
    for (const char *p = js; p && *p; p++) {
        char c = *p;
        if (in_str && c == '\\') {
            if (p[1] == '"') { lynbuf_puts(&b, "\\u0022"); p++; continue; }
            lynbuf_putc(&b, c);
            if (p[1]) lynbuf_putc(&b, *++p);
            continue;
        }
        if (c == '"') { in_str = !in_str; lynbuf_putc(&b, c); continue; }
        if (c == '<') lynbuf_puts(&b, "\\u003C");
        else if (c == '>') lynbuf_puts(&b, "\\u003E");
        else if (c == '&') lynbuf_puts(&b, "\\u0026");
        else if (c == '\'') lynbuf_puts(&b, "\\u0027");
        else lynbuf_putc(&b, c);
    }
    free(js);
    return b.data ? lynbuf_steal(&b) : lyn_strdup("null");
}

/* =========================================================================
 * Host, Origin and peer
 * ========================================================================= */

void lyn_host_name(const char *host, char *out, size_t cap) {
    size_t w = 0;
    out[0] = '\0';
    if (!host) return;
    while (*host == ' ') host++;
    if (*host == '[') {
        const char *close = strchr(host, ']');
        if (!close) { snprintf(out, cap, "%s", host); return; }
        for (const char *p = host + 1; p < close && w + 1 < cap; p++) out[w++] = (char)tolower((unsigned char)*p);
    } else {
        const char *colon = strchr(host, ':');
        /* more than one ':' without brackets: an IPv6 address as it is */
        const char *stop = colon && !strchr(colon + 1, ':') ? colon : host + strlen(host);
        for (const char *p = host; p < stop && w + 1 < cap; p++) out[w++] = (char)tolower((unsigned char)*p);
    }
    while (w && (out[w - 1] == '.' || out[w - 1] == ' ')) w--;
    out[w] = '\0';
}

bool lyn_host_is_local_name(const char *name) {
    if (!*name) return false;
    size_t n = strlen(name);
    if (strcmp(name, "localhost") == 0 || (n > 10 && strcmp(name + n - 10, ".localhost") == 0)) return true;
    unsigned char buf[16];
    return inet_pton(AF_INET, name, buf) == 1 || inet_pton(AF_INET6, name, buf) == 1;
}

bool lyn_host_in_env_list(const LynApp *app, const char *env_key, const char *name) {
    const char *list = app ? lyn_env_get(&app->env, env_key, "") : getenv(env_key);
    if (!list || !*name) return false;
    char item[256];
    for (const char *p = list; *p;) {
        while (*p == ',' || *p == ' ') p++;
        size_t n = 0;
        while (p[n] && p[n] != ',') n++;
        size_t w = 0;
        for (size_t i = 0; i < n && w + 1 < sizeof(item); i++) if (p[i] != ' ') item[w++] = (char)tolower((unsigned char)p[i]);
        item[w] = '\0';
        char clean[256];
        lyn_host_name(item, clean, sizeof(clean));
        if (*clean && strcmp(clean, name) == 0) return true;
        p += n;
    }
    return false;
}

/* "http://Host:8080" -> host "host", port 8080 */
static bool split_origin(const char *origin, char *host, size_t cap, int *port) {
    const char *sep = strstr(origin, "://");
    if (!sep) return false;
    bool https = (size_t)(sep - origin) == 5 && lyn_strncasecmp(origin, "https", 5) == 0;
    bool http = (size_t)(sep - origin) == 4 && lyn_strncasecmp(origin, "http", 4) == 0;
    if (!https && !http) return false;
    const char *h = sep + 3;
    char raw[300];
    size_t n = strcspn(h, "/?#");
    if (n >= sizeof(raw)) return false;
    memcpy(raw, h, n);
    raw[n] = '\0';
    lyn_host_name(raw, host, cap);
    const char *pc = raw[0] == '[' ? strstr(raw, "]:") : strrchr(raw, ':');
    if (raw[0] == '[' && pc) pc++;
    if (pc && raw[0] != '[' && strchr(raw, ':') != pc) pc = NULL;
    *port = pc ? atoi(pc + 1) : (https ? 443 : 80);
    return *host != '\0';
}

bool lyn_origin_mismatch(const LynVal *req) {
    LynVal *hdrs = lyn_obj_get(req, "headers");
    const char *origin = lyn_http_header(hdrs, "Origin");
    if (!origin || !*origin || strcmp(origin, "null") == 0) return false;
    char oh[256], hh[256];
    int op = 0;
    if (!split_origin(origin, oh, sizeof(oh), &op)) return true;
    const char *host = lyn_http_header(hdrs, "Host");
    if (!host || !*host) return true;
    lyn_host_name(host, hh, sizeof(hh));
    const char *pc = host[0] == '[' ? strstr(host, "]:") : strrchr(host, ':');
    if (host[0] == '[' && pc) pc++;
    if (pc && host[0] != '[' && strchr(host, ':') != pc) pc = NULL;
    bool https = lyn_strncasecmp(origin, "https:", 6) == 0;
    int hp = pc ? atoi(pc + 1) : (https ? 443 : 80);
    return strcmp(oh, hh) != 0 || op != hp;
}

static bool loopback_ip(const char *ip) {
    if (!ip) return false;
    return strncmp(ip, "127.", 4) == 0 || strcmp(ip, "::1") == 0 || strncmp(ip, "::ffff:127.", 11) == 0;
}

bool lyn_peer_is_loopback(const LynVal *req) {
    LynVal *hdrs = lyn_obj_get(req, "headers");
    if (!loopback_ip(lyn_obj_get_str(req, "peer", lyn_obj_get_str(req, "ip", ""))) || !loopback_ip(lyn_obj_get_str(req, "ip", ""))) return false;
    /* through a proxy on this computer the request comes from somewhere else */
    return !(lyn_http_header(hdrs, "X-Forwarded-For") || lyn_http_header(hdrs, "Forwarded") ||
             lyn_http_header(hdrs, "X-Real-IP") || lyn_http_header(hdrs, "X-Forwarded-Host") || lyn_http_header(hdrs, "Via"));
}

/* =========================================================================
 * The app's accounts
 * ========================================================================= */

static bool table_exists(LynDb *db, const char *name) {
    if (!db) return false;
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(name));
    LynVal *row = lyn_db_query_one(db, "SELECT name FROM sqlite_master WHERE type='table' AND name=?", p);
    lyn_free(p);
    bool there = row != NULL;
    lyn_free(row);
    return there;
}

bool lyn_accounts_table(const LynApp *app, char out[97]) {
    out[0] = '\0';
    if (!app || !app->db) return false;
    const char *t = lyn_obj_get_str(lyn_obj_get(app->config, "auth"), "table", "");
    if (!*t) t = "users";
    for (const char *p = t; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_') return false;
    if (strlen(t) > 96 || !table_exists(app->db, t)) return false;
    snprintf(out, 97, "%s", t);
    return true;
}

LynVal *lyn_accounts_list(const LynApp *app, int limit) {
    char tbl[97];
    if (!lyn_accounts_table(app, tbl)) return lyn_arr();
    const char *idc = lyn_obj_get_str(lyn_obj_get(app->config, "auth"), "id", "id");
    for (const char *p = idc; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_') idc = "id";
    char sql[320];
    snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" ORDER BY \"%s\" ASC LIMIT %d", tbl, idc, limit > 0 ? limit : 50);
    LynVal *rows = lyn_db_query(app->db, sql, NULL);
    lyn_db_drop_secrets(rows);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *r = lyn_arr_get(rows, i);
        if (strcmp(idc, "id") != 0 && !lyn_obj_has(r, "id")) lyn_obj_set(r, "id", lyn_clone(lyn_obj_get(r, idc)));
        if (!lyn_obj_has(r, "name")) {
            if (lyn_obj_has(r, "full_name")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "full_name")));
            else if (lyn_obj_has(r, "username")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "username")));
            else if (lyn_obj_has(r, "email")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "email")));
        }
    }
    return rows;
}
