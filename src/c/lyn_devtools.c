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
         "\n"
         "       DATA DIVISION.\n"
         "       WORKING-STORAGE SECTION.\n"
         "       01 WS-ROWS            PIC X(60000) VALUE \"[]\".\n"
         "       01 WS-ARGS            PIC X(60100) VALUE \"[]\".\n"
         "       01 WS-IMPORTED        BINARY-DOUBLE VALUE 0.\n"
         "       01 WS-OUT             PIC X(100) VALUE \"{}\".\n"
         "\n"
         "       PROCEDURE DIVISION.\n"
         "           *> The rows of the CSV, as a list of objects: [{\"name\": ..., \"email\": ..., \"role\": ...}]\n"
         "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-ROWS\n"
         "           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-ROWS\n"
         "           CALL \"LYN-DB-EXEC\" USING\n"
         "               \"INSERT OR IGNORE INTO users (name, email, role) SELECT trim(json_extract(value, '$.name')), lower(trim(json_extract(value, '$.email'))), coalesce(nullif(trim(json_extract(value, '$.role')), ''), 'member') FROM json_each(?) WHERE json_extract(value, '$.email') LIKE '%_@_%'\"\n"
         "               WS-ARGS\n"
         "           MOVE RETURN-CODE TO WS-IMPORTED\n"
         "           CALL \"LYN-JSON-SET-INT\" USING WS-OUT \"imported\" WS-IMPORTED\n"
         "           CALL \"LYN-RPC-RETURN-JSON\" USING WS-OUT\n"
         "           GOBACK.\n"
         "       END PROGRAM ADMIN-IMPORT-USERS."},
        {"discoveryAttribute", "*&gt; @Admin"},
        {"discoveryRegistered", "lyn.json"},
        {"groupSnippet",
         "*> Tab \"{name}\": every program with this group= is on it (lyn.json \"admin\": {\"groups\": {...}} sets its icon and order)\n"
         "*> @Admin(group=\"{name}\", type=\"table\", title=\"New Panel\", order={nextOrder})\n"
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

/* =========================================================================
 * Is this the developer, at this computer? (lyn-php src/Http/LocalVisitor.php)
 *
 * A connection from 127.0.0.1 isn't enough: a tunnel (ngrok, cloudflared) or a reverse proxy runs on this computer
 * too, and connects from 127.0.0.1 for a visitor anywhere. Most say whom they connect for in a header, so every
 * address in such a header has to be this computer's as well, and X-Forwarded-Host, when sent, a name of this
 * computer or the Host itself. Headers can only make a visitor less local: one who connects from elsewhere and sends
 * X-Forwarded-For: 127.0.0.1 stays remote. The address that connected ("peer") counts, never the "ip" that
 * TRUSTED_PROXIES took from a header.
 *
 * What passes on no address can't be told from a browser here: raw TCP (ssh -R, ngrok tcp, a router's port forward),
 * and a proxy that isn't set to send X-Forwarded-For, such as nginx with only proxy_pass.
 * ========================================================================= */

/* Headers in which proxies name the visitor's address, in the order they are read */
static const char *const ADDRESS_HEADERS[] = {"x-forwarded-for", "x-real-ip", "cf-connecting-ip", "true-client-ip", "x-client-ip",
                                              "x-cluster-client-ip", "fly-client-ip", NULL};

/* 127.0.0.0/8, ::1 or ::ffff:127.x.y.z, or "localhost": only a whole address (not 127.1, 2130706433 or [::1]) */
bool lyn_is_loopback(const char *address) {
    if (!address) return false;
    while (*address == ' ' || *address == '\t') address++;
    char a[64];
    size_t n = strlen(address);
    while (n && (address[n - 1] == ' ' || address[n - 1] == '\t')) n--;
    if (!n || n >= sizeof(a)) return false;
    for (size_t i = 0; i < n; i++) a[i] = (char)tolower((unsigned char)address[i]);
    a[n] = '\0';
    if (strcmp(a, "localhost") == 0) return true;
    unsigned char b[16];
    if (inet_pton(AF_INET, a, b) == 1) return b[0] == 127;
    if (inet_pton(AF_INET6, a, b) != 1) return false;
    static const unsigned char MAPPED[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff}, ONE[16] = {[15] = 1};
    return memcmp(b, ONE, 16) == 0 || (memcmp(b, MAPPED, 12) == 0 && b[12] == 127);
}

/* The name in a Host header, lowercased, without its port or IPv6 brackets; false when there is none */
static bool host_part(const char *host, size_t len, char *out, size_t cap) {
    while (len && (*host == ' ' || *host == '\t')) host++, len--;
    while (len && (host[len - 1] == ' ' || host[len - 1] == '\t')) len--;
    const char *from = host, *to = host + len;
    if (len && *host == '[') {
        const char *end = memchr(host, ']', len);
        if (!end || end == host + 1) return false;
        from = host + 1, to = end;
    } else {
        const char *colon = memchr(host, ':', len);
        if (colon && !memchr(colon + 1, ':', (size_t)(host + len - colon - 1))) to = colon;
    }
    size_t n = (size_t)(to - from);
    if (!n || n >= cap) return false;
    for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)from[i]);
    out[n] = '\0';
    return true;
}

bool lyn_is_local_host(const char *host) {
    char name[256];
    if (!host || !host_part(host, strlen(host), name, sizeof(name))) return false;
    size_t n = strlen(name);
    return strcmp(name, "localhost") == 0 || (n > 10 && strcmp(name + n - 10, ".localhost") == 0) || lyn_is_loopback(name);
}

/* A header's name as servers that fold names see it: lowercase, every character but a letter or a digit '-' */
static char *folded_name(const char *name) {
    char *k = lyn_strdup(name);
    for (char *p = k; *p; p++) *p = isalnum((unsigned char)*p) ? (char)tolower((unsigned char)*p) : '-';
    return k;
}

/* 1..7 for ADDRESS_HEADERS (also glued to what a server read before it: a line without a colon, then the header),
 * 8 Forwarded, 9 X-Forwarded-Host, 10 any other */
static int rank_of(const char *key) {
    size_t n = strlen(key);
    for (int i = 0; ADDRESS_HEADERS[i]; i++) {
        size_t m = strlen(ADDRESS_HEADERS[i]);
        if (n >= m && strcmp(key + n - m, ADDRESS_HEADERS[i]) == 0) return i + 1;
    }
    return strcmp(key, "forwarded") == 0 ? 8 : strcmp(key, "x-forwarded-host") == 0 ? 9 : 10;
}

/* One hop: an address with an optional port (192.0.2.1:4711, [2001:db8::1]:4711) or a bare IPv6 address. Anything
 * else ("unknown", "_hidden", a quote left open that took in what came after it) isn't this computer. */
static bool hop_is_remote(const char *hop, size_t len) {
    while (len && (*hop == ' ' || *hop == '\t' || *hop == '"')) hop++, len--;
    while (len && (hop[len - 1] == ' ' || hop[len - 1] == '\t' || hop[len - 1] == '"')) len--;
    if (!len) return false;
    char a[300];
    if (len >= sizeof(a)) return true;
    const char *addr = hop, *rest = hop + len;
    size_t alen = len;
    if (*hop == '[') {
        const char *end = memchr(hop, ']', len);
        bool inner_ok = end && end > hop + 1 && !memchr(hop + 1, '[', (size_t)(end - hop - 1));
        if (inner_ok) addr = hop + 1, alen = (size_t)(end - hop - 1), rest = end + 1;
        else addr = hop, alen = len, rest = hop + len;
    } else {
        const char *colon = memchr(hop, ':', len);
        bool one = colon && !memchr(colon + 1, ':', (size_t)(hop + len - colon - 1)) && !memchr(hop, '[', len) && !memchr(hop, ']', len);
        if (one && colon > hop) alen = (size_t)(colon - hop), rest = colon;
        else rest = hop + len; /* no port, or a bare IPv6 address */
    }
    if (rest < hop + len) { /* ":4711" and nothing else */
        const char *p = rest;
        bool port = *p == ':' && p + 1 < hop + len;
        for (p++; port && p < hop + len; p++) port = isdigit((unsigned char)*p) != 0;
        if (!port) addr = hop, alen = len; /* not an address and a port: the whole of it */
    }
    memcpy(a, addr, alen);
    a[alen] = '\0';
    return !lyn_is_loopback(a);
}

static bool list_has_remote(const char *v) {
    for (const char *p = v;;) {
        const char *c = strchr(p, ',');
        size_t n = c ? (size_t)(c - p) : strlen(p);
        if (hop_is_remote(p, n)) return true;
        if (!c) return false;
        p = c + 1;
    }
}

/* for=<value> at p (after ^ or a ; or ,): where the value starts and ends */
static bool for_at(const char *v, size_t len, size_t p, size_t *from, size_t *to) {
    while (p < len && isspace((unsigned char)v[p])) p++;
    if (p + 3 > len || lyn_strncasecmp(v + p, "for", 3) != 0) return false;
    p += 3;
    while (p < len && isspace((unsigned char)v[p])) p++;
    if (p >= len || v[p] != '=') return false;
    p++;
    while (p < len && isspace((unsigned char)v[p])) p++;
    *from = p;
    const char *close = p < len && v[p] == '"' ? memchr(v + p + 1, '"', len - p - 1) : NULL;
    if (close) p = (size_t)(close - v) + 1;
    else while (p < len && v[p] != ';' && v[p] != ',' && !isspace((unsigned char)v[p])) p++; /* an open quote takes in the rest */
    *to = p;
    return true;
}

/* The for= values of a Forwarded header (RFC 7239), as lyn-php reads them: (?:^|[;,])\s*for\s*=\s*("[^"]*"|[^;,\s]*) */
static bool forwarded_has_remote(const char *v) {
    size_t len = strlen(v), o = 0, from = 0, to = 0;
    for (;;) {
        bool found = false;
        for (size_t p = o; p <= len && !found; p++)
            found = (p == 0 && for_at(v, len, 0, &from, &to)) || (p < len && (v[p] == ';' || v[p] == ',') && for_at(v, len, p + 1, &from, &to));
        if (!found) return false;
        if (hop_is_remote(v + from, to - from)) return true;
        o = to;
    }
}

/* X-Forwarded-Host: a name other than this computer's and the Host's is the name the visitor used */
static bool other_host(const char *v, const char *host_header) {
    char host[256], name[256];
    bool have_host = host_header && host_part(host_header, strlen(host_header), host, sizeof(host));
    for (const char *p = v;;) {
        const char *c = strchr(p, ',');
        size_t n = c ? (size_t)(c - p) : strlen(p);
        while (n && (*p == ' ' || *p == '\t' || *p == '"')) p++, n--;
        while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '"')) n--;
        if (n) {
            char one[300];
            snprintf(one, sizeof(one), "%.*s", (int)(n < 299 ? n : 299), p);
            bool named = host_part(one, strlen(one), name, sizeof(name));
            if (!lyn_is_local_host(one) && !(named && have_host && strcmp(name, host) == 0)) return true;
        }
        if (!c) return false;
        p = c + 1;
    }
}

bool lyn_remote_header(const LynVal *req, char *why, size_t cap) {
    const LynVal *hdrs = lyn_obj_get(req, "headers");
    if (why && cap) why[0] = '\0';
    if (!hdrs || hdrs->type != LYN_OBJ) return false;
    const char *host = lyn_http_header(hdrs, "Host");
    for (int rank = 1; rank <= 10; rank++) {
        for (size_t i = 0; i < hdrs->u.o.len; i++) {
            const char *raw = hdrs->u.o.entries[i].key;
            const LynVal *val = hdrs->u.o.entries[i].val;
            char *key = folded_name(raw);
            if (rank_of(key) != rank || !val || val->type != LYN_STR) { free(key); continue; }
            const char *v = val->u.s.ptr;
            while (*v == ' ' || *v == '\t') v++;
            bool remote = false;
            if (*v) {
                /* no header has a name with a space: a server that made one of a folded line and the header after it */
                if (strpbrk(raw, " \t")) remote = true;
                else if (rank <= 7) remote = list_has_remote(v);
                else if (rank == 8) remote = forwarded_has_remote(v);
                else if (rank == 9) remote = other_host(v, host);
            }
            if (remote && why && cap) {
                /* "X-Forwarded-For: 203.0.113.7", at most 100 characters, printable ASCII only (it goes into JSON) */
                size_t w = 0;
                for (const char *k = key; *k && w + 1 < cap; k++) why[w++] = (k == key || k[-1] == '-') ? (char)toupper((unsigned char)*k) : *k;
                for (const char *t = ": "; *t && w + 1 < cap; t++) why[w++] = *t;
                for (size_t j = 0; v[j] && j < 100 && w + 1 < cap; j++) why[w++] = (unsigned char)v[j] >= 32 && (unsigned char)v[j] < 127 ? v[j] : '?';
                why[w] = '\0';
            }
            free(key);
            if (remote) return true;
        }
    }
    return false;
}

bool lyn_local_visitor(const LynVal *req) {
    return lyn_is_loopback(lyn_obj_get_str(req, "peer", "")) && !lyn_remote_header(req, NULL, 0);
}

void lyn_local_reason(const LynVal *req, char *out, size_t cap) {
    char header[200];
    if (!cap) return;
    out[0] = '\0';
    if (!lyn_remote_header(req, header, sizeof(header))) return;
    size_t n = strlen(header);
    const char *why = n >= 9 && strcmp(header + n - 9, ": unknown") == 0 ? "which gave another host name or hid the address" : header;
    snprintf(out, cap, ". This request is from another computer, or came through a proxy or tunnel (%s): open it at localhost, on the port `lyncb serve` shows", why);
}

bool lyn_asks_for_this_computer(const LynVal *req) {
    const char *host = lyn_http_header(lyn_obj_get(req, "headers"), "Host");
    if (!host) return true;
    const char *p = host;
    while (*p == ' ' || *p == '\t') p++;
    return !*p || lyn_is_local_host(host);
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
