/* What differs between Lyn ports, and what Studio and the Admin Console share. The pages are runtime/ui/. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_devtools.h"
#include "lyn_cobol_abi.h"
#include "lyn_lang.h"
#include "lyn_runtime_files.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <libcob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

/* =========================================================================
 * What differs in this port: docs/studio-api.md, "overview" and "schema"
 * ========================================================================= */

LynVal *lyn_port_framework(const LynApp *app) {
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
    lyn_obj_set_str(f, "fileExt", app && app->paths && app->paths->ext[0] ? app->paths->ext : LYN_EXT);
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
        "activity.live", "activity.schedules", "activity.mail",
        "diagnostics", "diagnostics.files", NULL};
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
        {"liveEmpty", "No channels. Pages may follow one after <code>CALL \"LYN-LIVE-ALLOW\" USING \"orders\" \"auth\"</code> in a "
                      "program with <code>*&gt; @Init</code>."},
        {"liveEventsEmpty", "No events yet. The app sends one with <code>CALL \"LYN-LIVE-EMIT\" USING \"orders\" WS-VALUES</code>."},
        {"schedulesEmpty", "No scheduled tasks. Write <code>*&gt; @Scheduled(\"0 3 * * *\")</code> above a program in a <code>.lyncb</code> file."},
        {"schedulesNote", "<code>lyncb serve</code> runs due tasks itself, unless <code>LYN_JOBS=off</code> is in .env. Run now runs a "
                          "task in a process of its own, and is skipped while the task runs in this server. Another server of the same app "
                          "doesn't know of that."},
        {"mailEmpty", "No mail yet. Mail sent with <code>CALL \"LYN-MAIL-SEND\" USING \"ann@example.com\" \"Hello\" \"Welcome\" WS-SENT</code> "
                      "shows here, also when <code>lyncb queue:work</code> sends it."},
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

bool lyn_env_key_is_secret(const char *k) {
    char low[128];
    size_t i = 0;
    for (; k[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)k[i]);
    low[i] = '\0';
    return strstr(low, "secret") || strstr(low, "pass") || strstr(low, "token") || strstr(low, "key") ||
           strstr(low, "private") || strstr(low, "credential") || strstr(low, "auth") || strstr(low, "dsn");
}

void lyn_close_rest(int from) {
    long most = sysconf(_SC_OPEN_MAX);
    if (most < 1024 || most > 65536) most = 65536;
    for (int fd = from; fd < (int)most; fd++) close(fd);
}

bool lyn_own_path(char *out, size_t cap) {
#if defined(__APPLE__)
    uint32_t room = (uint32_t)cap;
    return _NSGetExecutablePath(out, &room) == 0;
#else
    return snprintf(out, cap, "/proc/self/exe") < (int)cap && access(out, X_OK) == 0;
#endif
}

/* The length of the UTF-8 character at s, or 0 when these bytes are none */
size_t lyn_utf8_at(const unsigned char *s, size_t left) {
    if (s[0] < 0x80) return 1;
    size_t n = s[0] >= 0xF0 && s[0] <= 0xF4 ? 4 : s[0] >= 0xE0 && s[0] < 0xF0 ? 3 : s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : 0;
    if (!n || n > left) return 0;
    for (size_t i = 1; i < n; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    if ((s[0] == 0xE0 && s[1] < 0xA0) || (s[0] == 0xED && s[1] > 0x9F) || (s[0] == 0xF0 && s[1] < 0x90) || (s[0] == 0xF4 && s[1] > 0x8F)) return 0;
    return n;
}

/* JavaScript has whole numbers up to 2^53 - 1: a larger one, such as an id, goes as text, which nothing rounds */
static void large_ints_as_text(LynVal *v) {
    if (!v) return;
    if (v->type == LYN_ARR) for (size_t i = 0; i < v->u.a.len; i++) large_ints_as_text(v->u.a.items[i]);
    else if (v->type == LYN_OBJ) for (size_t i = 0; i < v->u.o.len; i++) large_ints_as_text(v->u.o.entries[i].val);
    else if (v->type == LYN_INT && (v->u.i > 9007199254740991 || v->u.i < -9007199254740991)) {
        char t[24];
        snprintf(t, sizeof(t), "%lld", (long long)v->u.i);
        v->type = LYN_STR; /* (a number holds nothing that has to be freed) */
        v->u.s.ptr = lyn_strdup(t);
        v->u.s.len = strlen(t);
    }
}

void lyn_dev_reply(LynHttpResponse *resp, int status, LynVal *v) {
    large_ints_as_text(v);
    char *js = lyn_json_stringify(v);
    lyn_http_resp_set_body(resp, status, "application/json; charset=utf-8", js, strlen(js));
    free(js);
    lyn_free(v);
}

static LynVal *shown_cell(const char *column, const LynVal *v) {
    if (v->type == LYN_NULL) return NULL;
    if (lyn_db_is_secret_column(column)) return lyn_str("[hidden]");
    if (v->type != LYN_STR) return NULL;
    const unsigned char *s = (const unsigned char *)v->u.s.ptr;
    size_t len = v->u.s.len, i = 0;
    while (i < len) { size_t n = lyn_utf8_at(s + i, len - i); if (!n) break; i += n; }
    if (i == len) return NULL;
    char digits[24], out[160];
    int nd = snprintf(digits, sizeof(digits), "%zu", len), w = snprintf(out, sizeof(out), "binary, ");
    for (int k = 0; k < nd; k++) { if (k && (nd - k) % 3 == 0) out[w++] = ','; out[w++] = digits[k]; }
    w += snprintf(out + w, sizeof(out) - (size_t)w, " bytes: 0x");
    for (size_t k = 0; k < len && k < 32; k++) w += snprintf(out + w, sizeof(out) - (size_t)w, "%02x", s[k]);
    if (len > 32) snprintf(out + w, sizeof(out) - (size_t)w, "...");
    return lyn_str(out);
}

void lyn_dev_cells(LynVal *rows) {
    for (size_t i = 0; rows && rows->type == LYN_ARR && i < rows->u.a.len; i++) {
        LynVal *row = rows->u.a.items[i];
        for (size_t c = 0; row->type == LYN_OBJ && c < row->u.o.len; c++) {
            LynVal *other = shown_cell(row->u.o.entries[c].key, row->u.o.entries[c].val);
            if (other) lyn_obj_set(row, row->u.o.entries[c].key, other);
        }
    }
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
 * Host and Origin (who is at this computer: lyn_visitor.c)
 * ========================================================================= */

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
 * What a call sends
 * ========================================================================= */

bool lyn_body_is_object(LynVal *req) {
    const LynVal *raw = lyn_obj_get(req, "raw_body");
    if (!raw || raw->type != LYN_STR) return true; /* (made by a test, not read from a connection) */
    size_t at = 0;
    while (at < raw->u.s.len && isspace((unsigned char)raw->u.s.ptr[at])) at++;
    LynVal *b = at == raw->u.s.len ? lyn_obj() : lyn_json_parse_ex(raw->u.s.ptr, raw->u.s.len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
    bool ok = b && b->type == LYN_OBJ;
    if (ok) lyn_obj_set(req, "body", b); else lyn_free(b);
    return ok;
}

const LynVal *lyn_body(const LynVal *req) {
    static LynVal EMPTY = {.type = LYN_OBJ};
    const LynVal *b = lyn_obj_get(req, "body");
    return b && b->type == LYN_OBJ ? b : &EMPTY;
}

char *lyn_body_text(const LynVal *body, const char *key, char *err, size_t cap) {
    const LynVal *v = lyn_obj_get(body, key);
    if (!v || v->type == LYN_NULL) return lyn_strdup("");
    if (v->type == LYN_STR && strlen(v->u.s.ptr) == v->u.s.len) return lyn_trim_alloc(v->u.s.ptr);
    if (v->type == LYN_INT || v->type == LYN_DOUBLE) return lyn_to_cstr_alloc(v);
    if (!*err) snprintf(err, cap, v->type == LYN_STR ? "\"%s\" can't hold a NUL character" : "\"%s\" has to be text", key);
    return lyn_strdup("");
}

bool lyn_body_flag(const LynVal *body, const char *key, char *err, size_t cap) {
    const LynVal *v = lyn_obj_get(body, key);
    if (!v || v->type == LYN_NULL) return false;
    if (v->type == LYN_BOOL) return v->u.b;
    if (v->type == LYN_INT && (v->u.i == 0 || v->u.i == 1)) return v->u.i == 1;
    if (!*err) snprintf(err, cap, "\"%s\" has to be true or false", key);
    return false;
}

int64_t lyn_body_int(const LynVal *body, const char *key, int64_t fallback, int64_t min, char *err, size_t cap) {
    const LynVal *v = lyn_obj_get(body, key);
    if (!v || v->type == LYN_NULL || (v->type == LYN_STR && !v->u.s.len)) return fallback;
    if (v->type == LYN_INT && v->u.i >= min) return v->u.i;
    if (v->type == LYN_STR && strlen(v->u.s.ptr) == v->u.s.len && (isdigit((unsigned char)*v->u.s.ptr) || *v->u.s.ptr == '-')) {
        char *end = NULL;
        errno = 0;
        long long n = strtoll(v->u.s.ptr, &end, 10);
        if (!errno && !*end && n >= min) return (int64_t)n;
    }
    if (!*err) snprintf(err, cap, "\"%s\" has to be a whole number, %lld or more", key, (long long)min);
    return fallback;
}

/* =========================================================================
 * The app's accounts, found as its own sign-in finds them: a table or a view, in any case, with any name that fits in quotes
 * ========================================================================= */

int lyn_accounts_known(const LynApp *app, char out[97]) {
    out[0] = '\0';
    if (!app || !app->db) return 0;
    const char *t = lyn_obj_get_str(lyn_obj_get(app->config, "auth"), "table", "");
    if (!*t) t = "users";
    if (strlen(t) > 96 || strchr(t, '"')) return -1;
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(t));
    LynVal *row = lyn_db_query_one(app->db, "SELECT COUNT(*) AS n FROM sqlite_master WHERE type IN ('table', 'view') AND name = ? COLLATE NOCASE", p);
    lyn_free(p);
    int known = !row ? -1 : lyn_obj_get_int(row, "n", 0) > 0;
    lyn_free(row);
    if (known > 0) snprintf(out, 97, "%s", t);
    return known;
}

bool lyn_accounts_table(const LynApp *app, char out[97]) { return lyn_accounts_known(app, out) > 0; }

const char *lyn_accounts_id(const LynApp *app) {
    const char *col = lyn_obj_get_str(lyn_obj_get(app->config, "auth"), "id", "id");
    return *col ? col : "id";
}

LynVal *lyn_accounts_list(const LynApp *app, int limit) { return lyn_accounts_where(app, "1", NULL, limit); }

LynVal *lyn_accounts_one(const LynApp *app, const char *id, const char *email) {
    char condition[300];
    if (*id) snprintf(condition, sizeof(condition), "\"%s\" = ?1 OR CAST(\"%s\" AS TEXT) = ?1", lyn_accounts_id(app), lyn_accounts_id(app));
    else snprintf(condition, sizeof(condition), "lower(\"email\") = lower(?1)");
    LynVal *p = lyn_arr(), *found = NULL;
    lyn_arr_push(p, lyn_str(*id ? id : email));
    LynVal *some = lyn_accounts_where(app, condition, p, 50);
    for (size_t i = 0; i < lyn_arr_len(some) && !found; i++) { /* ("7.0" is 7 to SQLite) */
        const LynVal *a = lyn_arr_get(some, i);
        char *has = *id ? lyn_to_cstr_alloc(lyn_obj_get(a, "id")) : lyn_strdup(lyn_obj_get_str(a, "email", ""));
        if (*id ? strcmp(has, id) == 0 : lyn_strcasecmp(has, email) == 0) found = lyn_clone(a);
        free(has);
    }
    lyn_free(some);
    lyn_free(p);
    return found;
}

LynVal *lyn_accounts_where(const LynApp *app, const char *condition, const LynVal *values, int limit) {
    char tbl[97];
    if (!lyn_accounts_table(app, tbl)) return lyn_arr();
    const char *idc = lyn_accounts_id(app);
    char sql[800];
    snprintf(sql, sizeof(sql), "SELECT * FROM \"%s\" WHERE %s ORDER BY \"%s\" ASC LIMIT %d", tbl, condition, idc, limit > 0 ? limit : 50);
    LynVal *rows = lyn_db_query(app->db, sql, values);
    lyn_db_drop_secrets(rows);
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *r = lyn_arr_get(rows, i);
        const LynVal *id = lyn_obj_get(r, idc);
        if (!id || id->type == LYN_NULL) continue; /* nobody could be signed in with it */
        if (strcmp(idc, "id") != 0) lyn_obj_set(r, "id", lyn_clone(id)); /* also when there is a column "id", which isn't theirs */
        if (!lyn_obj_has(r, "name")) {
            if (lyn_obj_has(r, "full_name")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "full_name")));
            else if (lyn_obj_has(r, "username")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "username")));
            else if (lyn_obj_has(r, "email")) lyn_obj_set(r, "name", lyn_clone(lyn_obj_get(r, "email")));
        }
        lyn_arr_push(out, lyn_clone(r));
    }
    lyn_free(rows);
    return out;
}
