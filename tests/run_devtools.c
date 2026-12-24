/* Studio, the Admin Console and the project's layout, against the contract every Lyn port follows (lyn-php's
 * docs/studio-api.md): each action's answer and guard, the shared pages, lyncb new, lyn.json old and new, and the
 * edge cases (broken bodies, odd names, big numbers, no database, twice at once, odd paths, production).
 * build/lyn_devtools_test, from the repository's folder. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#include "lyn_activity.h"
#include "lyn_val.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_crypto.h"
#include "lyn_db.h"
#include "lyn_devtools.h"
#include "lyn_eval.h"
#include "lyn_html.h"
#include "lyn_http.h"
#include "lyn_lsp.h"
#include "lyn_project.h"
#include "lyn_serve.h"
#include "lyn_worker.h"
#include "lyn_runtime_files.h"

#include <libcob.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TMP "build/tmp/devtools"

/* The clock and the account of this program, which the library asks too: a test moves them */
static time_t g_later;
static uid_t g_other;
time_t time(time_t *out) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    time_t t = now.tv_sec + g_later;
    if (out) *out = t;
    return t;
}
uid_t geteuid(void) { return getuid() + g_other; }

/* lyn_server.c */
int lyn_server_listen(const char *host, int port, int *actual_port_out, char *err, size_t err_cap);

static int g_pass = 0, g_fail = 0;
static void check(bool ok, int line, const char *fmt, ...) {
    static int verbose = -1;
    if (verbose < 0) verbose = getenv("LYN_TEST_VERBOSE") != NULL;
    if (ok) g_pass++;
    else g_fail++;
    if (ok && !verbose) return;
    char msg[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    fprintf(stderr, "  [%s] tests/run_devtools.c:%d: %s\n", ok ? "ok" : "FAIL", line, msg);
}
#define CHECK(cond, ...) check((cond), __LINE__, __VA_ARGS__)

/* ---------------------------------------------------------------- files */

static void put(const char *path, const char *text) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) { *slash = '\0'; lyn_mkdir_p(dir); }
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(1); }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

static char *slurp(const char *path) { return lyn_read_file_alloc(path, NULL); }
static size_t rows_in(LynDb *db, const char *sql);
static bool exists(const char *path) { return access(path, F_OK) == 0; }
static void rm_rf(const char *path) {
    char cmd[PATH_MAX + 32];
    snprintf(cmd, sizeof(cmd), "chmod -R u+w '%s' 2>/dev/null; rm -rf '%s'", path, path);
    if (system(cmd) != 0) fprintf(stderr, "can't remove %s\n", path);
}

/* ---------------------------------------------------------------- requests */

typedef struct {
    int status;
    char *body;
    size_t len;
    LynVal *json;
    LynVal *headers;
    char *cookie; /* name=value of the first Set-Cookie, or NULL */
} R;

#define HDR(...) ((const char *const[]){__VA_ARGS__, NULL})
#define STUDIO HDR("X-Lyn-Studio", "1")
#define ADMIN HDR("X-Lyn-Admin", "1")

/* A request as the server makes it from the wire. Header pairs: "_ip" sets the address (and the peer), "_peer" the
 * peer alone, a value NULL removes one */
static R go(LynApp *app, const char *method, const char *url, const char *body, const char *cookie, const char *const *h) {
    LynVal *req = lyn_obj(), *hdrs = lyn_obj();
    const char *q = strchr(url, '?');
    lyn_obj_set_str(req, "method", method);
    lyn_obj_set(req, "path", lyn_strn(url, q ? (size_t)(q - url) : strlen(url)));
    lyn_obj_set(req, "query", lyn_parse_query(q ? q + 1 : ""));
    lyn_obj_set_str(req, "query_string", q ? q + 1 : "");
    lyn_obj_set(req, "params", lyn_obj());
    lyn_obj_set_str(hdrs, "Host", "127.0.0.1:8080");
    if (body) lyn_obj_set_str(hdrs, "Content-Type", "application/json");
    const char *ip = "127.0.0.1", *peer = NULL;
    for (size_t i = 0; h && h[i]; i += 2) {
        if (strcmp(h[i], "_ip") == 0) ip = h[i + 1];
        else if (strcmp(h[i], "_peer") == 0) peer = h[i + 1]; /* the address that connected, when TRUSTED_PROXIES made "ip" another */
        else if (!h[i + 1]) lyn_obj_del(hdrs, h[i]);
        else lyn_obj_set_str(hdrs, h[i], h[i + 1]);
    }
    if (cookie) lyn_obj_set_str(hdrs, "Cookie", cookie);
    lyn_obj_set(req, "cookies", lyn_parse_cookies(cookie ? cookie : ""));
    lyn_obj_set_str(req, "raw_body", body ? body : "");
    lyn_obj_set_str(req, "ip", ip);
    lyn_obj_set_str(req, "peer", peer ? peer : ip);
    LynVal *fields = body && *body && strstr(lyn_obj_get_str(hdrs, "Content-Type", ""), "json") ? lyn_json_parse_ex(body, strlen(body), LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0) : NULL;
    lyn_obj_set(req, "headers", hdrs);
    lyn_obj_set(req, "body", fields ? fields : lyn_obj());
    LynHttpResponse resp;
    lyn_http_handle(app, req, &resp);
    R r = {0};
    r.status = resp.status;
    r.len = resp.body_len;
    r.body = lyn_strndup(resp.body ? resp.body : "", resp.body_len);
    r.json = lyn_json_parse(r.body, NULL, 0);
    r.headers = lyn_clone(resp.headers);
    for (size_t i = 0; i < lyn_arr_len(resp.set_cookies) && !r.cookie; i++) {
        const char *sc = lyn_as_str(lyn_arr_get(resp.set_cookies, i), "");
        const char *semi = strchr(sc, ';');
        r.cookie = semi ? lyn_strndup(sc, (size_t)(semi - sc)) : lyn_strdup(sc);
    }
    lyn_http_resp_free(&resp);
    lyn_free(req);
    return r;
}

static void done(R *r) {
    free(r->body);
    lyn_free(r->json);
    lyn_free(r->headers);
    free(r->cookie);
    memset(r, 0, sizeof(*r));
}

/* status and done in one */
static int status_of(LynApp *app, const char *method, const char *url, const char *body, const char *cookie, const char *const *h) {
    R r = go(app, method, url, body, cookie, h);
    int s = r.status;
    done(&r);
    return s;
}

static const char *err_of(const R *r) { return lyn_obj_get_str(r->json, "error", ""); }
static const char *hdr(const R *r, const char *k) { return lyn_obj_get_str(r->headers, k, ""); }
static bool has_keys(const LynVal *o, const char *keys) {
    char buf[600];
    snprintf(buf, sizeof(buf), "%s", keys);
    for (char *k = strtok(buf, ","); k; k = strtok(NULL, ","))
        if (!lyn_obj_has(o, k)) { fprintf(stderr, "    (missing \"%s\")\n", k); return false; }
    return true;
}
static const LynVal *find_by(const LynVal *list, const char *key, const char *value) {
    for (size_t i = 0; i < lyn_arr_len(list); i++) {
        char *v = lyn_to_cstr_alloc(lyn_obj_get(lyn_arr_get(list, i), key));
        bool same = strcmp(v, value) == 0;
        free(v);
        if (same) return lyn_arr_get(list, i);
    }
    return NULL;
}

/* ---------------------------------------------------------------- the fixture */

#define PROG(name, above, fields, body) \
    above "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. " name ".\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n" \
    fields "       PROCEDURE DIVISION.\n" body "       END PROGRAM " name ".\n\n"
#define NOFIELDS "       01 WS-N               PIC 9(6)    VALUE 0.\n"
#define ROWS "       01 WS-ROWS            PIC X(8000) VALUE \"[]\".\n"
#define JSONOUT(json) "           CALL \"LYN-RPC-RETURN-JSON\" USING \"" json "\"\n           GOBACK.\n"
#define TEXTOUT(text) "           CALL \"LYN-RPC-RETURN-TEXT\" USING \"" text "\"\n           GOBACK.\n"

static const char *ADMIN_SRC =
    PROG("START-UP", "*> @Init\n", NOFIELDS,
         "           CALL \"LYN-PERM-DEFINE-ROLE\" USING \"staff\" \"Staff\"\n"
         "           CALL \"LYN-PERM-GRANT-ROLE\" USING \"staff\" \"reports.see\"\n"
         "           CALL \"LYN-PERM-GRANT-ROLE\" USING \"staff\" \"admin.rbac\"\n"
         "           CALL \"LYN-PERM-GRANT-ROLE\" USING \"staff\" \"admin.access\"\n"
         "           GOBACK.\n")
    PROG("ADMIN-PEOPLE", "*> @Admin(group=\"People\", type=\"table\", title=\"All <b>People</b>\", columns=\"id, name\", description=\"Everyone\", icon=\"users\", order=1)\n", ROWS,
         "           CALL \"LYN-DB-QUERY\" USING \"SELECT id, name FROM users ORDER BY id\" \"[]\" WS-ROWS\n"
         "           CALL \"LYN-RPC-RETURN-JSON\" USING WS-ROWS\n           GOBACK.\n")
    PROG("ADMIN-STATS", "*> @Admin(label=\"Stats\", renderer=\"stats\", group=\"Numbers\")\n", NOFIELDS, JSONOUT("{\"\"teas\"\":3}"))
    PROG("ADMIN-GREET", "*> @Admin(group=\"People\", type=\"form\", confirm=\"Sure?\", danger=\"true\", submitLabel=\"Go\", autoLoad=\"false\", groupOrder=2)\n"
                        "*> @Params(name: string, age: int, ok: bool, price: float, tags: array, due_date: string, email: string, website_url: string, notes: string, password: string)\n",
         "       01 WS-NAME            PIC X(80)   VALUE SPACES.\n       01 WS-AGE             BINARY-LONG VALUE 0.\n",
         "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-NAME\n"
         "           CALL \"LYN-RPC-ARG-INT\" USING 2 WS-AGE\n"
         "           IF WS-AGE < 0\n               CALL \"LYN-RPC-THROW\" USING \"age must be 0 or more\"\n               GOBACK\n           END-IF\n"
         "           CALL \"LYN-RPC-RETURN-TEXT\" USING WS-NAME\n           GOBACK.\n")
    PROG("ADMIN-DELETE-OLD", "*> @Admin(group=\"Numbers\")\n", NOFIELDS, TEXTOUT("deleted"))
    PROG("ADMIN-IMPORT-ROWS", "*> @Admin(group=\"People\")\n*> @Params(rows: array)\n", NOFIELDS, JSONOUT("{\"\"imported\"\":0}"))
    PROG("ADMIN-SUMMARY", "*> @Admin\n", NOFIELDS, JSONOUT("{\"\"a\"\":1}"))
    PROG("ADMIN-HISTORY", "*> @Admin\n", NOFIELDS, JSONOUT("[]"))
    PROG("ADMIN-BREAKDOWN", "*> @Admin\n", NOFIELDS, JSONOUT("[]"))
    PROG("ADMIN-HEALTH", "*> @Admin\n", NOFIELDS, JSONOUT("{}"))
    PROG("ADMIN-GET-ONE", "*> @Admin\n*> @Params(id: int)\n", NOFIELDS, JSONOUT("{}"))
    PROG("ADMIN-LIST-ALL", "*> @Admin\n", NOFIELDS, JSONOUT("[]"))
    PROG("ADMIN-RUN-NOW", "*> @Admin\n", NOFIELDS, TEXTOUT("ran"))
    PROG("ADMIN-RENAME", "*> @Admin\n*> @Params(name: string)\n", NOFIELDS, TEXTOUT("renamed"))
    PROG("ADMIN-POKE", "*> @Admin\n", NOFIELDS, TEXTOUT("poked"))
    PROG("ADMIN-TIMELINE", "*> @Admin(renderer=\"timeline\")\n", NOFIELDS, JSONOUT("[]"))
    PROG("ADMIN-KV", "*> @Admin(renderer=\"kv\")\n", NOFIELDS, JSONOUT("{}"))
    PROG("ADMIN-CARDS", "*> @Admin(renderer=\"cards\")\n", NOFIELDS, JSONOUT("[]"))
    PROG("ADMIN-HTML", "*> @Admin(renderer=\"html\", autoLoad=\"true\")\n", NOFIELDS, JSONOUT("\"\"<b>x</b>\"\""))
    PROG("ADMIN-THROWS", "*> @Admin(type=\"table\", group=\"Numbers\")\n", NOFIELDS,
         "           CALL \"LYN-RPC-THROW\" USING \"No access <i>here</i>\"\n           GOBACK.\n")
    PROG("ADMIN-LIMITED", "*> @Admin(group=\"Numbers\")\n*> @RateLimit(1, 60)\n", NOFIELDS, TEXTOUT("once"))
    PROG("ADMIN-GUARDED", "*> @Admin(group=\"Numbers\")\n*> @Auth(\"admin\")\n", NOFIELDS, TEXTOUT("guarded"))
    PROG("ADMIN-PERM", "*> @Admin(group=\"Numbers\")\n*> @Permission(\"reports.see\")\n", NOFIELDS,
         "           CALL \"LYN-RPC-RETURN-TEXT\" USING \"perm\"\n           GOBACK.\n")
    PROG("ADMIN-PING", "*> @Public\n", NOFIELDS, TEXTOUT("pong"))
    PROG("BOSS-ONLY", "*> @Auth(\"admin\")\n", NOFIELDS, TEXTOUT("boss"))
    PROG("CAN-REPORT", "*> @Public\n", "       01 WS-OK              BINARY-LONG VALUE 0.\n",
         "           CALL \"LYN-AUTH-CAN\" USING \"reports.export\" WS-OK\n           CALL \"LYN-RPC-RETURN-TEXT\" USING \"x\"\n           GOBACK.\n")
    PROG("API-ADMIN-STATS", "*> @Endpoint(GET, \"/api/admin/stats/{id}\")\n", NOFIELDS,
         "           CALL \"LYN-RES-JSON\" USING \"{\"\"n\"\":1}\"\n           GOBACK.\n")
    PROG("API-ADMIN-ADD", "*> @Endpoint(POST, \"/api/admin/users\")\n*> @Params(name: string)\n", NOFIELDS,
         "           CALL \"LYN-RES-JSON\" USING \"{\"\"ok\"\":true}\"\n           GOBACK.\n")
    PROG("API-ADMIN-DROP", "*> @Endpoint(DELETE, \"/api/admin/users/{id}\")\n", NOFIELDS,
         "           CALL \"LYN-RES-JSON\" USING \"{\"\"ok\"\":true}\"\n           GOBACK.\n")
    PROG("API-REPORT", "*> @Endpoint(GET, \"/api/report\")\n*> @Admin(title=\"Report\", group=\"Numbers\")\n*> @Params(q: string)\n", NOFIELDS,
         "           CALL \"LYN-RES-JSON\" USING \"{\"\"ok\"\":true}\"\n           GOBACK.\n")
    PROG("API-OPEN", "*> @Endpoint(GET, \"/api/open\")\n", NOFIELDS,
         "           CALL \"LYN-RES-JSON\" USING \"{\"\"ok\"\":true}\"\n           GOBACK.\n")
    PROG("CLEANUP", "*> @Job(\"cleanup\")\n", NOFIELDS, "           GOBACK.\n");

static const char *INDEX_SRC =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
    "       01 WS-A               PIC X(20)   VALUE \"none\" IS STATE.\n"
    "       PROCEDURE DIVISION.\n"
    "           RETURN ( <main><p>{WS-A}</p><button onClick={CALL \"ADMIN-PING\" GIVING WS-A}>p</button>"
    "<button onClick={CALL \"BOSS-ONLY\" GIVING WS-A}>b</button><button onClick={CALL \"CAN-REPORT\" GIVING WS-A}>c</button>"
    "<button permission=\"reports.see\">r</button><Card /></main> ).\n"
    "       END PROGRAM Index.\n";

static const char *CARD_SRC =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Card.\n       PROCEDURE DIVISION.\n"
    "           RETURN ( <div class=\"card\">card</div> ).\n       END PROGRAM Card.\n";

static const char *HELLO_SRC =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n"
    "           RETURN ( <p>hello</p> ).\n       END PROGRAM Index.\n";

static const char *LYN_JSON =
    "{\n    \"name\": \"Dev </script> \\\"Tools\\\"\",\n    \"sources\": [\"ui\"],\n    \"pages\": \"ui/pages\",\n"
    "    \"components\": \"ui/components\",\n    \"public\": \"public\",\n    \"cache\": \".lyn-cache\",\n    \"navigation\": \"mpa\",\n"
    "    \"database\": \"database/app.sqlite\",\n    \"migrations\": \"database/migrations\",\n    \"port\": 8080,\n"
    "    \"auth\": {\"table\": \"users\"},\n"
    "    \"admin\": {\"groups\": {\"People\": {\"icon\": \"users\", \"order\": 1, \"description\": \"Who works here\"}}}\n}\n";

static const char *ENV =
    "APP_ENV=development\r\nAPP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\r\nSECRET_TOKEN=abcdefghijklmnopqrstuvwxyz\r\n"
    "SHORT_PASS=abc\r\nMIDDLE_KEY=abcdefghijkl\r\nPLAIN=hello\r\n";

#define MIGRATION "CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT);\r\n\r\n-- down\r\nDROP TABLE notes;\r\n"

static void write_fixture(const char *dir) {
    char p[PATH_MAX];
    rm_rf(dir);
#define AT(rel) (snprintf(p, sizeof(p), "%s/%s", dir, rel), p)
    put(AT("lyn.json"), LYN_JSON);
    put(AT(".env"), ENV);
    put(AT("ui/pages/Index.lyncb"), INDEX_SRC);
    put(AT("ui/components/Card.lyncb"), CARD_SRC);
    put(AT("ui/Admin.lyncb"), ADMIN_SRC);
    put(AT("public/style.css"), "body{margin:0}\n");
    put(AT("database/migrations/2026_01_01_000000_create_notes.sql"), MIGRATION);
#undef AT
}

/* The tables the tests look at, made after the app is loaded (an @Init would run again on every load) */
static void seed(LynApp *app) {
    char *hash = lyn_password_hash_iters("ann-password-1", 1000);
    LynVal *p = lyn_arr();
    lyn_arr_push(p, lyn_str(hash));
    lyn_db_exec_script(app->db,
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, username TEXT, role TEXT, password_hash TEXT, api_token TEXT);"
        "CREATE TABLE teas (id INTEGER PRIMARY KEY, name TEXT, price REAL);"
        "INSERT INTO teas (name, price) VALUES ('Sencha', 4.5), ('Assam', 3.25);"
        "CREATE TABLE nopk (a TEXT, b INTEGER);"
        "INSERT INTO nopk VALUES ('x', NULL);"
        "CREATE TABLE blobs (id INTEGER PRIMARY KEY, data BLOB, n TEXT, big INTEGER);"
        "INSERT INTO blobs (data, n, big) VALUES (X'00FF41', NULL, 9223372036854775807);"
        "CREATE TABLE \"we ird \"\"t\"\" \xF0\x9F\x98\x80\" (\"c \"\"ol\"\"\" TEXT, \"</script>\" TEXT);"
        "INSERT INTO \"we ird \"\"t\"\" \xF0\x9F\x98\x80\" VALUES ('line\nbreak \xF0\x9F\x98\x80 \"q\"', '</script><script>x</script>');"
        "CREATE TABLE big (id INTEGER PRIMARY KEY, v INTEGER);"
        "INSERT INTO big (v) WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c WHERE x < 250) SELECT x FROM c;"
        "CREATE TABLE empty (id INTEGER PRIMARY KEY, name TEXT);");
    lyn_arr_push(p, lyn_str(hash));
    lyn_arr_push(p, lyn_str(hash));
    lyn_db_exec(app->db, "INSERT INTO users (id, name, email, username, role, password_hash, api_token) VALUES "
                         "(1, 'Ann', 'ann@example.com', 'ann', 'admin', ?, 'TOKEN-ANN'), (2, 'Sam', 'sam@example.com', 'sam', 'staff', ?, 'T'),"
                         "(3, 'Mia', 'mia@example.com', 'mia', 'member', ?, 'T')",
                p);
    lyn_perms_assign_user_role(app->perms, "2", "staff");
    lyn_free(p);
    free(hash);
}

static LynApp *load_fixture(const char *dir) {
    write_fixture(dir);
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(dir, &errs);
    if (!app) {
        char *why = lyn_json_stringify(errs);
        fprintf(stderr, "the fixture doesn't load: %.3000s\n", why);
        free(why);
        exit(1);
    }
    lyn_free(errs);
    seed(app);
    return app;
}

/* =========================================================================
 * The shared pages: lyn-php's files byte for byte, served with only their placeholders filled
 * ========================================================================= */

/* lyn-php studio-pages (526536b): src/Dev/ui/<file> */
static const char *const SHARED[][2] = {
    {"studio.html", "1af507295f019ce5d2013dccbcea52c4df0565350ab44c1b7bfd67b395355c7c"},
    {"studio-graph.js", "7fa92d536a4584e9d39c6a51505d993c2cf44e47338fc7f1133c532c4e035125"},
    {"admin.html", "f9b534977f4673dbffa9e72bfd425f4fba7b3fb0e84acf7d586c30bf368269ec"},
    {"admin-login.html", "5220f7b6c6574481085bf999c6433bf12d7172de22af5c00d9eecd8f4c4ddc14"},
    {"admin-forbidden.html", "0bed1b8ecdfe8ff33415ce8d042afc007ca486075eadeed1a5bd02b8ab32e16a"},
};

static char *shared_file(const char *name) {
    char key[128];
    snprintf(key, sizeof(key), "ui/%s", name);
    const LynRuntimeFile *f = lyn_runtime_file(key);
    return f ? lyn_strndup((const char *)f->data, f->len) : NULL;
}

/* text with every key replaced once by its value, left to right, as the server does */
static char *fill(const char *text, const char *const *keys, const char *const *vals, size_t n) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (const char *p = text; *p;) {
        size_t k = 0;
        for (; k < n; k++) if (strncmp(p, keys[k], strlen(keys[k])) == 0) break;
        if (k < n) { lynbuf_puts(&b, vals[k]); p += strlen(keys[k]); }
        else lynbuf_putc(&b, *p++);
    }
    return lynbuf_steal(&b);
}

/* Every inline <script> of a page passes node --check */
static void scripts_parse(const char *html, const char *what) {
    int n = 0;
    for (const char *p = strstr(html, "<script"); p; p = strstr(p + 1, "<script")) {
        const char *open_end = strchr(p, '>'), *close = open_end ? strstr(open_end, "</script>") : NULL;
        if (!close) break;
        char tag[200];
        snprintf(tag, sizeof(tag), "%.*s", (int)(open_end - p), p);
        if (strstr(tag, "src=") || strstr(tag, "application/json")) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), TMP "/scripts/%s-%d.%s", what, n++, strstr(tag, "module") ? "mjs" : "js");
        char *js = lyn_strndup(open_end + 1, (size_t)(close - open_end - 1));
        put(path, js);
        free(js);
        char cmd[PATH_MAX + 64];
        snprintf(cmd, sizeof(cmd), "node --check '%s' 2>&1", path);
        CHECK(system(cmd) == 0, "%s: script %d parses (node --check %s)", what, n - 1, path);
    }
    CHECK(n > 0, "%s has scripts", what);
}

static void test_shared_pages(LynApp *app) {
    printf("[1] the shared pages\n");
    for (size_t i = 0; i < sizeof(SHARED) / sizeof(SHARED[0]); i++) {
        char path[PATH_MAX], hex[65];
        snprintf(path, sizeof(path), "runtime/ui/%s", SHARED[i][0]);
        size_t n = 0;
        char *data = lyn_read_file_alloc(path, &n);
        lyn_sha256_hex((const uint8_t *)(data ? data : ""), data ? n : 0, hex);
        CHECK(data && strcmp(hex, SHARED[i][1]) == 0, "%s is lyn-php's (sha256 %s)", path, hex);
        char *built = shared_file(SHARED[i][0]);
        CHECK(built && data && strcmp(built, data) == 0, "the binary has %s as it is on disk", SHARED[i][0]);
        free(built);
        free(data);
    }

    /* Studio: studio.html with the graph script in its one placeholder */
    R r = go(app, "GET", "/_lyn/studio", NULL, NULL, NULL);
    char *studio = shared_file("studio.html"), *graph = shared_file("studio-graph.js");
    const char *sk[] = {"__STUDIO_GRAPH_JS__"}, *sv[] = {graph};
    char *want = fill(studio, sk, sv, 1);
    CHECK(r.status == 200 && strcmp(r.body, want) == 0, "Studio serves studio.html, only __STUDIO_GRAPH_JS__ filled");
    CHECK(strcmp(hdr(&r, "Cache-Control"), "no-store") == 0 && strcmp(hdr(&r, "X-Frame-Options"), "DENY") == 0 &&
          strcmp(hdr(&r, "X-Content-Type-Options"), "nosniff") == 0 && strcmp(hdr(&r, "Referrer-Policy"), "no-referrer") == 0,
          "Studio page headers");
    scripts_parse(r.body, "studio");
    free(studio); free(graph); free(want);
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio/", NULL, NULL, NULL) == 200, "/_lyn/studio/ is the page too");
    CHECK(status_of(app, "GET", "/_lyn/studio/nothing", NULL, NULL, NULL) == 404, "/_lyn/studio/<other> is 404");

    /* The console's pages: the title of lyn.json's name, HTML-escaped; the prefix as JSON safe in a script */
    const char *ak[] = {"__BASE_JSON__", "__ADMIN_TITLE__", "__ADMIN_PREFIX__"};
    char *esc_title = lyn_html_escape("Dev </script> \"Tools\" Admin");
    CHECK(!strstr(esc_title, "<") && !strstr(esc_title, "\""), "the title is escaped for HTML: %s", esc_title);
    const char *av[] = {"\"/_lyn/admin\"", esc_title, "/_lyn/admin"};
    char *login = shared_file("admin-login.html");
    r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
    const char *lk[] = {"__BASE_JSON__", "__ADMIN_TITLE__", "__ADMIN_PREFIX__", "__LOGIN_JSON__"};
    const char *lv[] = {av[0], av[1], av[2],
                        "{\"studioUrl\":\"/_lyn/studio\",\"devAccounts\":[{\"id\":\"1\",\"name\":\"Ann\",\"email\":\"ann@example.com\",\"role\":\"admin\"}]}"};
    want = fill(login, lk, lv, 4);
    CHECK(r.status == 200 && strcmp(r.body, want) == 0, "admin-login.html with its four placeholders filled\n%.400s", strstr(r.body, "const LOGIN") ? strstr(r.body, "const LOGIN") : r.body);
    CHECK(strcmp(hdr(&r, "Content-Security-Policy"), "frame-ancestors 'none'") == 0 && strcmp(hdr(&r, "Cross-Origin-Resource-Policy"), "same-origin") == 0 &&
          strcmp(hdr(&r, "Cache-Control"), "no-store") == 0 && strcmp(hdr(&r, "Referrer-Policy"), "no-referrer") == 0,
          "Admin headers on its pages");
    scripts_parse(r.body, "admin-login");
    free(want); free(login);
    done(&r);
    CHECK(status_of(app, "HEAD", "/_lyn/admin/login", NULL, NULL, NULL) == 200, "HEAD of the sign-in page");
    CHECK(status_of(app, "POST", "/_lyn/admin/login", "{}", NULL, NULL) == 405, "the sign-in page is GET only");

    /* the console itself, after the quick sign-in of development */
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN);
    char *cookie = r.cookie ? lyn_strdup(r.cookie) : lyn_strdup("");
    done(&r);
    char *page = shared_file("admin.html");
    want = fill(page, ak, av, 3);
    r = go(app, "GET", "/_lyn/admin", NULL, cookie, NULL);
    CHECK(r.status == 200 && strcmp(r.body, want) == 0, "admin.html with its three placeholders filled");
    scripts_parse(r.body, "admin");
    done(&r);
    free(want); free(page);
    CHECK(status_of(app, "GET", "/_lyn/admin/", NULL, cookie, NULL) == 200, "/_lyn/admin/ is the console too");
    CHECK(status_of(app, "HEAD", "/_lyn/admin", NULL, cookie, NULL) == 200, "HEAD of the console");
    CHECK(status_of(app, "POST", "/_lyn/admin", "{}", cookie, NULL) == 405, "the console's page is GET only");
    CHECK(status_of(app, "GET", "/_lyn/admin/elsewhere", NULL, cookie, NULL) == 404, "/_lyn/admin/<other> is 404");

    /* admin-forbidden.html: signed in, without the ability lyn.json asks for now */
    LynVal *cfg = lyn_obj_get(app->config, "admin");
    lyn_obj_set_str(cfg, "ability", "admin.access");
    R in = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"sam@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN);
    CHECK(in.status == 200 && in.cookie, "Sam (staff, with admin.access) signs in: %d %s", in.status, in.body);
    lyn_obj_set_str(cfg, "ability", "admin.other");
    char *forbidden = shared_file("admin-forbidden.html");
    const char *fk[] = {"__BASE_JSON__", "__ADMIN_TITLE__", "__ADMIN_PREFIX__", "__REASON__"};
    char *reason = lyn_html_escape("Signed-in account lacks the required 'admin.other' permission.");
    const char *fv[] = {av[0], av[1], av[2], reason};
    want = fill(forbidden, fk, fv, 4);
    r = go(app, "GET", "/_lyn/admin", NULL, in.cookie, NULL);
    CHECK(r.status == 403 && strcmp(r.body, want) == 0, "admin-forbidden.html with the reason filled: %d %.300s", r.status, strstr(r.body, "admin.other") ? strstr(r.body, "admin.other") - 40 : r.body);
    scripts_parse(r.body, "admin-forbidden");
    done(&r);
    free(want); free(forbidden); free(reason);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, in.cookie, ADMIN) == 403, "and its API says 403");
    done(&in);
    lyn_obj_del(cfg, "ability");
    free(cookie);
    free(esc_title);
}

/* =========================================================================
 * Helpers of the sections below
 * ========================================================================= */

/* the session goes on with the cookie of the last answer that set one */
static void keep(char **cookie, const R *r) {
    if (!r->cookie) return;
    free(*cookie);
    *cookie = lyn_strdup(r->cookie);
}

static const LynVal *item_of(const LynVal *schema, const char *id) { return find_by(lyn_obj_get(schema, "items"), "id", id); }

/* Two requests at the same moment, on two threads */
typedef struct {
    LynApp *app;
    const char *method, *url, *body, *cookie;
    const char *const *h;
    int status;
    char *out;
} Job;

static void *job_run(void *p) {
    Job *j = (Job *)p;
    R r = go(j->app, j->method, j->url, j->body, j->cookie, j->h);
    j->status = r.status;
    j->out = lyn_strdup(r.body);
    done(&r);
    return NULL;
}

static void at_once(Job *jobs, int n) {
    pthread_t t[8];
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, job_run, &jobs[i]);
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
}

static void jobs_free(Job *jobs, int n) {
    for (int i = 0; i < n; i++) free(jobs[i].out);
}

/* What a call prints on stderr */
static int g_saved_err = -1;
static void stderr_to(const char *path) {
    fflush(stderr);
    g_saved_err = dup(2);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dup2(fd, 2);
    close(fd);
}
static char *stderr_back(const char *path) {
    fflush(stderr);
    dup2(g_saved_err, 2);
    close(g_saved_err);
    char *s = slurp(path);
    return s ? s : lyn_strdup("");
}

/* =========================================================================
 * The project: lyn.json old and new, the folders, lyncb new
 * ========================================================================= */

static LynVal *json_of(const char *text) { return lyn_json_parse(text, NULL, 0); }

static void test_paths(void) {
    printf("[2] lyn.json and the folders\n");
    char root[PATH_MAX], want[PATH_MAX + 64];
    lyn_mkdir_p(TMP "/paths");
    if (!realpath(TMP "/paths", root)) { CHECK(false, "realpath"); return; }
    LynPaths p;

    /* the standard layout, from nothing */
    lyn_paths_resolve(root, NULL, &p, false);
#define IS_AT(field, rel) (snprintf(want, sizeof(want), "%s/%s", root, rel), strcmp(p.field, want) == 0)
    CHECK(p.nsources == 1 && IS_AT(sources[0], "ui") && IS_AT(pages, "ui/pages") && IS_AT(components, "ui/components") &&
          IS_AT(public_dir, "public") && IS_AT(cache, ".lyn-cache") && IS_AT(migrations, "database/migrations") && !*p.database &&
          IS_AT(storage, "storage") && IS_AT(file_cache, ".lyn-cache/data") && IS_AT(mail_log, ".lyn-cache/mail.log") &&
          strcmp(p.navigation, "mpa") == 0 && p.port == 8080,
          "no lyn.json: the standard folders (%s %s)", p.pages, p.storage);
    CHECK(strcmp(lyn_paths_rel(&p, p.pages), "ui/pages") == 0 && strcmp(lyn_paths_rel(&p, "/elsewhere/x"), "/elsewhere/x") == 0 &&
          strcmp(lyn_paths_rel(NULL, "x"), "x") == 0 && strcmp(lyn_paths_rel(&p, NULL), "") == 0, "paths as the project shows them");

    /* every key, also absolute, ./ and with a trailing / */
    LynVal *c = json_of("{\"sources\": [\"./app/\", \"\", \"lib\"], \"pages\": \"app/screens\", \"components\": \"app/parts/\", \"public\": \"/srv/www\","
                        "\"cache\": \"tmp/c\", \"migrations\": \"db/m\", \"database\": \"db/main.sqlite\", \"navigation\": \"spa\", \"port\": 9000,"
                        "\"unknown\": {\"x\": 1}, \"name\": \"N\"}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(p.nsources == 2 && IS_AT(sources[0], "app") && IS_AT(sources[1], "lib") && IS_AT(pages, "app/screens") && IS_AT(components, "app/parts") &&
          strcmp(p.public_dir, "/srv/www") == 0 && IS_AT(cache, "tmp/c") && IS_AT(migrations, "db/m") && IS_AT(database, "db/main.sqlite") &&
          strcmp(p.navigation, "spa") == 0 && p.port == 9000 && IS_AT(file_cache, "tmp/c/data"),
          "every key read; ./, a trailing / and an empty source are fine; unknown keys are ignored (%s, %s)", p.sources[0], p.components);
    lyn_free(c);

    /* wrong types: the defaults, never a crash */
    c = json_of("{\"sources\": 5, \"pages\": 7, \"components\": true, \"public\": [], \"cache\": {}, \"migrations\": null,"
                "\"database\": 3, \"navigation\": 9, \"port\": \"x\"}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(IS_AT(sources[0], "ui") && IS_AT(pages, "ui/pages") && IS_AT(components, "ui/components") && IS_AT(public_dir, "public") &&
          IS_AT(cache, ".lyn-cache") && IS_AT(migrations, "database/migrations") && !*p.database && strcmp(p.navigation, "mpa") == 0 && p.port == 8080,
          "keys of the wrong type are as if they weren't there");
    lyn_free(c);
    c = json_of("{\"port\": 70000, \"navigation\": \"ssr\", \"database\": \":memory:\", \"pages\": false, \"sources\": {\"lib\": \"App.Lib\"}}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(p.port == 8080 && strcmp(p.navigation, "mpa") == 0 && !*p.database && !*p.pages && IS_AT(sources[0], "lib"),
          "port out of range, ssr (= mpa), :memory:, pages false, sources as an object");
    lyn_free(c);
    c = json_of("{\"port\": -1, \"sources\": \"app\"}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(p.port == 8080 && IS_AT(sources[0], "app") && IS_AT(pages, "app/pages"), "a negative port; sources as a string");
    lyn_free(c);

    /* lyn.json that isn't JSON, or not an object, or with Windows line endings */
    put(TMP "/paths/lyn.json", "{\"pages\": \"x\",");
    lyn_paths_resolve(root, NULL, &p, false);
    CHECK(IS_AT(pages, "ui/pages"), "lyn.json that isn't JSON: the defaults");
    put(TMP "/paths/lyn.json", "[\"pages\"]");
    lyn_paths_resolve(root, NULL, &p, false);
    CHECK(IS_AT(pages, "ui/pages"), "lyn.json that is a list: the defaults");
    put(TMP "/paths/lyn.json", "{\r\n    \"pages\": \"screens\",\r\n    \"port\": 8123\r\n}\r\n");
    lyn_paths_resolve(root, NULL, &p, false);
    CHECK(IS_AT(pages, "screens") && p.port == 8123, "lyn.json with CRLF line endings");
    unlink(TMP "/paths/lyn.json");

    /* Pages/ and Components/ of older apps */
    lyn_mkdir_p(TMP "/paths/ui/Pages");
    lyn_mkdir_p(TMP "/paths/ui/Components");
    lyn_paths_resolve(root, NULL, &p, false);
    if (exists(TMP "/paths/ui/pages")) /* a file system that ignores case (macOS): the same folder by either name */
        CHECK(IS_AT(pages, "ui/pages") && IS_AT(components, "ui/components"), "ui/Pages is ui/pages here");
    else CHECK(IS_AT(pages, "ui/Pages") && IS_AT(components, "ui/Components"), "ui/Pages and ui/Components when there are no lowercase ones");
    rm_rf(TMP "/paths/ui");

    /* the old layout: src/ and data/, with a notice each, once */
    lyn_mkdir_p(TMP "/paths/src/pages");
    lyn_mkdir_p(TMP "/paths/data");
    stderr_to(TMP "/notices.txt");
    lyn_paths_resolve(root, NULL, &p, true);
    lyn_paths_resolve(root, NULL, &p, true);
    char *said = stderr_back(TMP "/notices.txt");
    CHECK(IS_AT(sources[0], "src") && IS_AT(pages, "src/pages") && IS_AT(storage, "data/storage") && IS_AT(file_cache, "data/cache") &&
          IS_AT(mail_log, "data/mail.log"), "src/ and data/ of the old layout are used (%s)", p.storage);
    const char *first = strstr(said, "src/ is now ui/");
    CHECK(first && !strstr(first + 1, "src/ is now ui/") && strstr(said, "data/ is now database/") &&
          strstr(strstr(said, "data/ is now database/") + 1, "data/ is now database/") == NULL,
          "one notice for each, once:\n%s", said);
    free(said);
    /* both: ui/ wins, without a notice about src/ */
    lyn_mkdir_p(TMP "/paths/ui/pages");
    stderr_to(TMP "/notices.txt");
    lyn_paths_resolve(root, NULL, &p, true);
    said = stderr_back(TMP "/notices.txt");
    CHECK(IS_AT(sources[0], "ui") && !strstr(said, "src/"), "ui/ and src/ both there: ui/ (%s)", said);
    free(said);
    /* old keys set alongside the new folders: "sources": ["src"] keeps src/ without a notice */
    c = json_of("{\"sources\": [\"src\"], \"database\": \"data/app.db\"}");
    stderr_to(TMP "/notices.txt");
    lyn_paths_resolve(root, c, &p, true);
    said = stderr_back(TMP "/notices.txt");
    CHECK(IS_AT(sources[0], "src") && IS_AT(database, "data/app.db") && !strstr(said, "src/ is now"), "\"sources\": [\"src\"] keeps src/ quietly");
    free(said);
    lyn_free(c);
    rm_rf(TMP "/paths/data");
    c = json_of("{\"database\": \"data/app.db\"}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(IS_AT(storage, "data/storage"), "a database in data/ (without the folder yet) is the old layout too");
    lyn_free(c);
    c = json_of("{\"database\": \"database/app.sqlite\"}");
    lyn_paths_resolve(root, c, &p, false);
    CHECK(IS_AT(storage, "storage") && IS_AT(database, "database/app.sqlite"), "database/app.sqlite is the new layout");
    lyn_free(c);
#undef IS_AT
    rm_rf(TMP "/paths");
}

/* Where a mistake is, and what it is, is for the developer at this computer: everybody else, also behind a tunnel that ends on
 * this computer, gets what production gives, and reads where the developer finds it. told: what only the developer reads */
static void ask_broken(LynApp *b, const char *const *told, const char *what) {
    static const char *const HERE[][5] = {{NULL}, {"_ip", "::1", "Host", "[::1]:8080", NULL}, {"X-Forwarded-For", "127.0.0.1", NULL}};
    static const char *const AWAY[][5] = {{"_ip", "192.0.2.7", NULL}, {"X-Forwarded-For", "192.0.2.7", NULL}, {"Host", "shop.example", NULL}, {"_ip", "192.0.2.7", "X-Forwarded-For", "127.0.0.1", NULL}};
    static const struct { const char *method, *url, *accept; bool json; } ASK[] = {
        {"GET", "/", NULL, false}, {"GET", "/orders", "text/html,application/xhtml+xml,*/*;q=0.8", false}, {"GET", "/api/orders", "*/*", false}, {"POST", "/orders", "text/html", false},
        {"GET", "/_lyn/admin", "text/html", false}, {"GET", "/api/orders", "application/json", true}, {"PUT", "/api/orders", NULL, true}, {"POST", "/_lyn/rpc", "application/json", true},
        {"GET", "/_lyn/live?channels=news", NULL, true}, {"GET", "/_lyn/admin/api/schema", "*/*", true}, {"POST", "/_lyn/admin/api/login", NULL, true}};
    const size_t here = sizeof(HERE) / sizeof(*HERE), away = sizeof(AWAY) / sizeof(*AWAY);
    for (int prod = 0; prod < 2; prod++) {
        b->env.is_prod = prod;
        for (size_t i = 0; i < sizeof(ASK) / sizeof(*ASK); i++)
            for (size_t v = 0; v < here + away; v++) {
                bool local = v < here && !prod;
                const char *h[12];
                size_t n = 0;
                for (const char *const *k = v < here ? HERE[v] : AWAY[v - here]; *k; k++) h[n++] = *k;
                if (ASK[i].accept) { h[n++] = "Accept"; h[n++] = ASK[i].accept; }
                h[n] = NULL;
                R r = go(b, ASK[i].method, ASK[i].url, strcmp(ASK[i].method, "GET") == 0 ? NULL : "{\"fn\":\"add\",\"args\":[]}", NULL, h);
                size_t said = 0, all = 0;
                for (; told[all]; all++) said += (ASK[i].json ? strstr(err_of(&r), told[all]) : strstr(r.body, told[all])) != NULL;
                bool shape = ASK[i].json ? r.json && r.json->type == LYN_OBJ && r.json->u.o.len == 2 && lyn_obj_get(r.json, "ok") : !r.json && strstr(r.body, "<!DOCTYPE html>") != NULL;
                bool plain = ASK[i].json ? strcmp(err_of(&r), "Server error") == 0 : strstr(r.body, "500 Server error") && (strstr(r.body, "in the terminal of this server") != NULL) == !prod;
                CHECK(r.status == 500 && shape && (local ? said == all && !plain : !said && plain) && strcmp(lyn_obj_get_str(r.headers, "Cache-Control", ""), "no-store") == 0,
                      "%s: %s %s for %s (%s %s)%s: %d %.300s", what, ASK[i].method, ASK[i].url, local ? "the developer" : "somebody else", h[0] ? h[0] : "-", h[0] ? h[1] : "-", prod ? " in production" : "", r.status, r.body);
                done(&r);
            }
    }
    b->env.is_prod = false;
}

/* lyn_app_load with a broken lyn.json says so, and loads nothing */
static void test_broken_config(void) {
    printf("[3] a broken lyn.json\n");
    static const char *const CASES[][2] = {
        {"{\"name\": ", "invalid JSON"},
        {"[1, 2]", "a list"},
        {"\"text\"", "a string"},
    };
    for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        rm_rf(TMP "/broken");
        put(TMP "/broken/lyn.json", CASES[i][0]);
        put(TMP "/broken/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
        put(TMP "/broken/ui/pages/Index.lyncb", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <p>x</p> ).\n       END PROGRAM Index.\n");
        LynVal *errs = NULL;
        LynApp *a = lyn_app_load(TMP "/broken", &errs);
        const LynVal *e = lyn_arr_get(errs, 0);
        CHECK(!a && strcmp(lyn_obj_get_str(e, "code", ""), "CONFIG") == 0 && strstr(lyn_obj_get_str(e, "file", ""), "lyn.json"),
              "lyn.json that is %s: a CONFIG error, no app", CASES[i][1]);
        if (a) lyn_app_free(a);
        lyn_free(errs);
    }
    /* Studio still answers for an app that doesn't compile: its Diagnostics say why */
    put(TMP "/broken/lyn.json", "{\"name\": \"Broken\"}");
    put(TMP "/broken/ui/pages/Index.lyncb", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <p>{WS-NOWHERE}</p> ).\n       END PROGRAM Index.\n");
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/broken", &errs);
    CHECK(!a && lyn_arr_len(errs) > 0, "a page that doesn't compile: no app");
    LynApp *b = lyn_app_broken(TMP "/broken", errs);
    R r = go(b, "GET", "/", NULL, NULL, NULL);
    CHECK(r.status == 500 && strstr(r.body, "This app doesn't compile"), "its pages say it doesn't compile");
    done(&r);
    ask_broken(b, (const char *const[]){"ui/pages/Index.lyncb:4: ", "WS-NOWHERE", "This app doesn't compile", NULL}, "a page that doesn't compile");
    /* what a message quotes is shown without the app's secrets, to the developer too */
    LynVal *secret = json_of("[{\"file\":\"ui/Start.lyncb\",\"line\":7,\"code\":\"X\",\"message\":\"postgres://shop:geheim-wort@db.example/shop <said> no to 0123456789abcdef0123456789abcdef0123456789abcdef\"},"
                             "{\"file\":\"\",\"line\":1,\"code\":\"X\",\"message\":\"and one without a file\"}]");
    LynApp *m = lyn_app_broken(TMP "/broken", secret);
    ask_broken(m, (const char *const[]){"ui/Start.lyncb:7: ", "@db.example/shop ", " no to ", "and one without a file", NULL}, "a message with a password in it");
    r = go(m, "GET", "/", NULL, NULL, NULL);
    CHECK(!strstr(r.body, "geheim") && !strstr(r.body, "0123456789") && strstr(r.body, "&lt;said&gt;") && !strstr(r.body, "<said>"), "the page hides the password and the key: %s", r.body);
    done(&r);
    r = go(m, "POST", "/_lyn/rpc", "{}", NULL, NULL);
    CHECK(!strstr(r.body, "geheim") && !strstr(r.body, "0123456789") && err_of(&r)[strlen(err_of(&r)) - 1] == 'e', "and so does a function's answer: %s", r.body);
    done(&r);
    lyn_app_free(m);
    lyn_free(secret);
    LynVal *none = lyn_arr();
    m = lyn_app_broken(TMP "/broken", none);
    CHECK(status_of(m, "GET", "/", NULL, NULL, NULL) == 500 && status_of(m, "POST", "/_lyn/rpc", "{}", NULL, NULL) == 500, "without a reason it is a 500 as well");
    lyn_app_free(m);
    lyn_free(none);
    r = go(b, "GET", "/_lyn/studio/api/diagnostics", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "problems")) > 0, "Studio's Diagnostics list the problem: %s", r.body);
    done(&r);
    r = go(b, "GET", "/_lyn/studio/api/graph", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_obj_get(r.json, "problems"), "the graph answers too");
    done(&r);
    r = go(b, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_obj_get_int(r.json, "pagesCount", -1) == 0, "and the overview: %s", r.body);
    done(&r);
    /* and every other page of Studio: what needs the database says that there is none */
    static const struct { const char *action, *body; int status; const char *has; } EACH[] = {
        {"routes", NULL, 200, "\"pages\":[]"}, {"services", NULL, 200, "\"services\":[]"}, {"middlewares", NULL, 200, "\"global\":[]"}, {"impersonation", NULL, 200, "\"accounts\":[]"},
        {"db/tables", NULL, 200, "\"connected\":false"}, {"migrations", NULL, 200, "\"connected\":false"}, {"queue", NULL, 200, "\"connected\":false"}, {"live", NULL, 200, "\"channels\":[]"},
        {"schedules", NULL, 200, "\"tasks\":[]"}, {"mail", NULL, 200, "\"messages\":[]"}, {"cache", NULL, 200, "\"entries\":[]"}, {"profiler", NULL, 200, "\"entries\":[]"}, {"ui/catalog", NULL, 200, "\"catalog\":["},
        {"live/send", "{\"channel\":\"news\",\"payload\":\"1\"}", 200, "\"ok\":true"}, {"live", NULL, 200, "\"news\""}, {"schedules/run", "{\"id\":\"0:X\"}", 404, "No task"}, {"mail/clear", "{}", 200, "\"ok\":true"},
        {"cache/flush", "{}", 200, "\"ok\":true"}, {"queue/work", "{}", 400, "not connected"}, {"db/query", "{\"sql\":\"SELECT 1\"}", 400, "not connected"}, {"migrations/run", "{}", 400, "not connected"},
        {"impersonation/start", "{\"id\":1}", 404, "no such account"}, {"profiler/clear", "{}", 200, "\"ok\":true"}};
    for (size_t i = 0; i < sizeof(EACH) / sizeof(*EACH); i++) {
        char url[80];
        snprintf(url, sizeof(url), "/_lyn/studio/api/%s", EACH[i].action);
        r = go(b, EACH[i].body ? "POST" : "GET", url, EACH[i].body, NULL, STUDIO);
        CHECK(r.status == EACH[i].status && strstr(r.body, EACH[i].has), "Studio of an app that doesn't compile: %s: %d %.200s", EACH[i].action, r.status, r.body);
        done(&r);
    }
    lyn_app_free(b);
    lyn_free(errs);
    rm_rf(TMP "/broken");
}

static void test_scaffold(void) {
    printf("[4] lyncb new\n");
    char err[600] = "";
    rm_rf(TMP "/new");
    lyn_mkdir_p(TMP "/new");
    CHECK(!lyn_app_scaffold_new("", NULL, NULL, err, sizeof(err)) && strstr(err, "Where to?"), "no folder: %s", err);
    CHECK(!lyn_app_scaffold_new(NULL, NULL, NULL, err, sizeof(err)), "NULL folder");

    /* a new folder whose name has a space */
    const char *dir = TMP "/new/my shop_v2";
    CHECK(lyn_app_scaffold_new(dir, NULL, NULL, err, sizeof(err)), "a new app in a folder with a space: %s", err);
    char *cfg = slurp(TMP "/new/my shop_v2/lyn.json"), *env = slurp(TMP "/new/my shop_v2/.env");
    LynVal *j = cfg ? json_of(cfg) : NULL;
    static const char *const KEYS[] = {"name", "sources", "pages", "components", "extension", "public", "cache", "navigation", "database", "migrations", "auth", "port", NULL};
    bool keys = j && j->type == LYN_OBJ && j->u.o.len == 12;
    for (int i = 0; KEYS[i] && keys; i++) keys = strcmp(j->u.o.entries[i].key, KEYS[i]) == 0;
    CHECK(keys, "lyn.json has the standard keys, in order: %s", cfg ? cfg : "(none)");
    CHECK(strcmp(lyn_obj_get_str(j, "name", ""), "My Shop V2") == 0 && strcmp(lyn_obj_get_str(j, "database", ""), "database/app.sqlite") == 0 &&
          lyn_obj_get_int(j, "port", 0) == 8080, "the name from the folder, the database in database/");
    CHECK(strcmp(lyn_obj_get_str(j, "extension", ""), "lyncb") == 0 && exists(TMP "/new/my shop_v2/ui/pages/Index.lyncb") && exists(TMP "/new/my shop_v2/ui/components/Tickets.lyncb"), "and its files end in .lyncb");
    const char *k = env ? strstr(env, "APP_KEY=") : NULL;
    size_t hex = 0;
    while (k && isxdigit((unsigned char)k[8 + hex])) hex++;
    CHECK(env && strstr(env, "APP_ENV=development\n") && hex == 64 && strstr(env, "APP_NAME=\"My Shop V2\""), ".env with a random APP_KEY: %s", env ? env : "");
    struct stat st;
    CHECK(stat(TMP "/new/my shop_v2/.env", &st) == 0 && (st.st_mode & 077) == 0, ".env is the owner's only");
    CHECK(exists(TMP "/new/my shop_v2/.gitignore") && exists(TMP "/new/my shop_v2/ui/pages") && exists(TMP "/new/my shop_v2/ui/components") &&
          exists(TMP "/new/my shop_v2/public") && exists(TMP "/new/my shop_v2/database/migrations"), "the standard folders");
    /* lyn_paths_resolve agrees with what new wrote */
    LynPaths p;
    char real[PATH_MAX];
    if (realpath(dir, real)) {
        lyn_paths_resolve(real, j, &p, false);
        CHECK(strstr(p.pages, "/ui/pages") && strstr(p.database, "/database/app.sqlite") && strstr(p.storage, "/storage"), "and they are where lyn.json says");
    }
    lyn_free(j);
    /* a second app has another key */
    CHECK(lyn_app_scaffold_new(TMP "/new/second", NULL, NULL, err, sizeof(err)), "a second app: %s", err);
    char *env2 = slurp(TMP "/new/second/.env");
    CHECK(env2 && k && strncmp(strstr(env2, "APP_KEY="), k, 72) != 0, "with another APP_KEY");
    free(cfg); free(env); free(env2);

    /* the other extension: every file, and what the first page says of itself */
    CHECK(lyn_app_scaffold_new(TMP "/new/lcob", NULL, "lcob", err, sizeof(err)), "a new app of .lcob files: %s", err);
    cfg = slurp(TMP "/new/lcob/lyn.json");
    char *home = slurp(TMP "/new/lcob/ui/pages/Index.lcob");
    CHECK(cfg && strstr(cfg, "\"extension\": \"lcob\"") && home && strstr(home, "ui/pages/Index.lcob") && !strstr(home, ".lyncb") && !exists(TMP "/new/lcob/ui/pages/Index.lyncb"),
          "lyn.json says so, and Index.lcob: %s", home ? home : "");
    free(home); free(cfg);
    LynVal *found = lyn_arr();
    lyn_source_files(TMP "/new/lcob/ui", found);
    bool all = lyn_arr_len(found) > 0;
    for (size_t i = 0; i < lyn_arr_len(found); i++) all = all && lyn_ext_len(lyn_arr_get(found, i)->u.s.ptr) == 5;
    CHECK(all, "every source file is .lcob");
    lyn_free(found);
    static const char *const NO_EXT[] = {"php", ".lcob", "LCOB", "", "../lcob", "lcob ", "cob", NULL};
    for (int i = 0; NO_EXT[i]; i++) CHECK(!lyn_app_scaffold_new(TMP "/new/wrong", NULL, NO_EXT[i], err, sizeof(err)) && strstr(err, ".lyncb or .lcob") && !exists(TMP "/new/wrong"),
                                          "'%s' is refused before anything is written: %s", NO_EXT[i], err);

    static const struct { const char *name; size_t ext; } NAMES[] = {
        {"Card.lyncb", 6}, {"ui/Card.lcob", 5}, {"a.lcob.lyncb", 6}, {"C.lcob", 5}, {"ui.lcob/Card.lcob", 5}, {".lcob", 0}, {"ui/.lyncb", 0}, {"lcob", 0}, {"Cardlcob", 0},
        {"Card.LCOB", 0}, {"Card.Lyncb", 0}, {"Card.lcob.txt", 0}, {"Card.lcob~", 0}, {"Card.lcob ", 0}, {"ui.lcob/Card", 0}, {"Card.lyn-ui.json", 0}, {"", 0}, {NULL, 0},
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) CHECK(lyn_ext_len(NAMES[i].name) == NAMES[i].ext, "%s has an extension of %zu", NAMES[i].name ? NAMES[i].name : "(nothing)", NAMES[i].ext);

    /* into the same folder again, a file, a folder that isn't empty */
    CHECK(!lyn_app_scaffold_new(dir, NULL, NULL, err, sizeof(err)) && strstr(err, "not empty"), "the same folder again: %s", err);
    put(TMP "/new/file", "x");
    CHECK(!lyn_app_scaffold_new(TMP "/new/file", NULL, NULL, err, sizeof(err)) && strstr(err, "is a file"), "a file: %s", err);
    put(TMP "/new/busy/notes.txt", "mine");
    CHECK(!lyn_app_scaffold_new(TMP "/new/busy", NULL, NULL, err, sizeof(err)) && strstr(err, "not empty (notes.txt)"), "a folder with a file of its own: %s", err);
    CHECK(!exists(TMP "/new/busy/lyn.json") && !exists(TMP "/new/busy/.env"), "and nothing was written there");

    /* what a repository starts with is fine, and its .gitignore stays */
    lyn_mkdir_p(TMP "/new/repo/.git");
    put(TMP "/new/repo/README.md", "# repo\n");
    put(TMP "/new/repo/LICENSE", "MIT\n");
    put(TMP "/new/repo/.gitignore", "my-own\r\n");
    CHECK(lyn_app_scaffold_new(TMP "/new/repo", NULL, NULL, err, sizeof(err)), "a fresh repository (.git, README.md, LICENSE, .gitignore): %s", err);
    char *gi = slurp(TMP "/new/repo/.gitignore"), *readme = slurp(TMP "/new/repo/README.md");
    CHECK(gi && strncmp(gi, "my-own\r\n.env\n", 13) == 0 && readme && strcmp(readme, "# repo\n") == 0, "its README stays, and its .gitignore gets the lines that it lacks");
    free(gi); free(readme);

    /* names with quotes and dots; a name of nothing but dashes */
    CHECK(lyn_app_scaffold_new(TMP "/new/quo\"te.app", NULL, NULL, err, sizeof(err)), "a folder name with a quote: %s", err);
    cfg = slurp(TMP "/new/quo\"te.app/lyn.json");
    env = slurp(TMP "/new/quo\"te.app/.env");
    j = cfg ? json_of(cfg) : NULL;
    CHECK(j && strcmp(lyn_obj_get_str(j, "name", ""), "Quo\"te App") == 0 && env && strstr(env, "APP_NAME=\"Quo te App\""),
          "the quote is JSON in lyn.json and gone from .env: %s", env ? env : "");
    lyn_free(j); free(cfg); free(env);
    CHECK(lyn_app_scaffold_new(TMP "/new/---/", NULL, NULL, err, sizeof(err)), "a folder of dashes: %s", err);
    cfg = slurp(TMP "/new/---/lyn.json");
    CHECK(cfg && strstr(cfg, "\"My App\""), "is My App");
    free(cfg);

    CHECK(!lyn_app_scaffold_new(TMP "/new/blog", "blog", NULL, err, sizeof(err)) && strstr(err, "no preset 'blog'") && !exists(TMP "/new/blog"), "a preset that isn't there: %s", err);

    /* a folder nobody may write to */
    lyn_mkdir_p(TMP "/new/locked");
    chmod(TMP "/new/locked", 0555);
    if (geteuid() != 0) {
        CHECK(!lyn_app_scaffold_new(TMP "/new/locked", NULL, NULL, err, sizeof(err)) && strstr(err, "can't be written"), "a read-only folder: %s", err);
    } else printf("  (running as root: the read-only folder can't be tested)\n");
    chmod(TMP "/new/locked", 0755);
    /* a path that is too long */
    char longp[PATH_MAX + 100];
    memset(longp, 'a', sizeof(longp) - 1);
    longp[sizeof(longp) - 1] = '\0';
    memcpy(longp, TMP "/new/", strlen(TMP "/new/"));
    CHECK(!lyn_app_scaffold_new(longp, NULL, NULL, err, sizeof(err)), "a path that is too long: %s", err);
    rm_rf(TMP "/new");
}

/* =========================================================================
 * Studio: the guards, then every action
 * ========================================================================= */

static void test_studio_guards(LynApp *app) {
    printf("[5] Studio's guards\n");
    static const char *const API[] = {"/_lyn/studio", "/_lyn/studio/api/overview", "/_lyn/studio/api/db/tables", "/_lyn/studio/api/ui/catalog", NULL};
    for (int i = 0; API[i]; i++) {
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Host", "evil.example")) == 403, "%s: another host name (DNS rebinding)", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Origin", "https://evil.example")) == 403, "%s: another site's Origin", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Origin", "null")) == 403, "%s: Origin null", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Sec-Fetch-Site", "cross-site")) == 403, "%s: Sec-Fetch-Site cross-site", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Sec-Fetch-Site", "same-site")) == 403, "%s: same-site (another port)", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("_ip", "10.0.0.5")) == 403, "%s: another computer", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("X-Forwarded-For", "10.0.0.5")) == 403, "%s: through a proxy", API[i]);
        CHECK(status_of(app, "GET", API[i], NULL, NULL, HDR("Origin", "http://127.0.0.1:8080", "Sec-Fetch-Site", "same-origin")) == 200, "%s: its own page", API[i]);
    }
    R r = go(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, HDR("Host", "evil.example"));
    CHECK(strstr(err_of(&r), "LYN_STUDIO_HOSTS"), "the refusal says how to allow a name: %s", r.body);
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("Host", "app.localhost:3000")) == 200, "*.localhost");
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("Host", "[::1]:8080")) == 200, "[::1]");
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("Host", "")) == 200, "no Host at all (HTTP/1.0)");
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("_ip", "::1")) == 200, "the IPv6 loopback");
    setenv("LYN_STUDIO_HOSTS", "dev.test, other.test", 1);
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("Host", "dev.test:8080")) == 200, "a name of LYN_STUDIO_HOSTS");
    CHECK(status_of(app, "GET", "/_lyn/studio", NULL, NULL, HDR("Host", "dev.test.evil.example")) == 403, "only that name");
    unsetenv("LYN_STUDIO_HOSTS");

    /* what changes something: POST, with X-Lyn-Studio: 1 */
    static const char *const MUT[] = {"impersonation/start", "impersonation/stop", "env/reveal", "db/query", "migrations/run", "migrations/rollback",
                                      "queue/work", "queue/retry", "queue/forget", "cache/forget", "cache/flush", "profiler/clear",
                                      "ui/remote/install", "ui/add", "ui/crud", "ui/export", "ui/install", NULL};
    for (int i = 0; MUT[i]; i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/studio/api/%s", MUT[i]);
        r = go(app, "GET", url, NULL, NULL, STUDIO);
        CHECK(r.status == 405 && strcmp(hdr(&r, "Allow"), "POST") == 0, "%s: GET is 405 with Allow: POST", MUT[i]);
        done(&r);
        CHECK(status_of(app, "POST", url, "{}", NULL, NULL) == 403, "%s: without X-Lyn-Studio", MUT[i]);
        CHECK(status_of(app, "POST", url, "{}", NULL, HDR("X-Lyn-Studio", "true")) == 403, "%s: X-Lyn-Studio other than 1", MUT[i]);
        CHECK(status_of(app, "POST", url, "{}", NULL, HDR("X-Lyn-Studio", "1", "Origin", "http://localhost:9999")) == 403, "%s: from another port", MUT[i]);
    }
    CHECK(status_of(app, "GET", "/_lyn/studio/api/ui/remote", NULL, NULL, NULL) == 403, "ui/remote: without X-Lyn-Studio");
    CHECK(status_of(app, "GET", "/_lyn/studio/api/ui/remote/preview", NULL, NULL, NULL) == 403, "ui/remote/preview: without X-Lyn-Studio");
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/demo?file=a.lyncb&demo=b.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 403 && strstr(r.body, "Sec-Fetch-Site"), "ui/remote/demo: only inside Studio's frame (Sec-Fetch-Site: same-origin)");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/nope", NULL, NULL, NULL);
    CHECK(r.status == 404 && strcmp(err_of(&r), "Unknown studio endpoint") == 0, "an unknown action");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio/api/", NULL, NULL, NULL) == 404, "no action");
    CHECK(status_of(app, "GET", "/_lyn/studio/api/../admin", NULL, NULL, NULL) == 404, "a path with ..");

    /* production: there is no Studio */
    app->env.is_prod = true;
    for (int i = 0; API[i]; i++) CHECK(status_of(app, "GET", API[i], NULL, NULL, NULL) == 404, "%s: 404 in production", API[i]);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 1\"}", NULL, STUDIO) == 404, "its actions too");
    app->env.is_prod = false;
}

static void test_studio_overview(LynApp *app) {
    printf("[6] Studio: overview, routes, graph, services, middlewares, profiler, diagnostics\n");
    R r = go(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
    CHECK(r.status == 200 && has_keys(r.json, "root,navigation,filesCount,componentsCount,interactiveComponentsCount,staticComponentsCount,pagesCount,"
                                              "endpointsCount,serverFunctionsCount,dbConnected,dbDriver,tablesCount,recentRequests,recentErrors,lastCompile,"
                                              "env,framework,features,text,refreshMs"),
          "overview's fields");
    CHECK(lyn_obj_get_int(r.json, "pagesCount", 0) == 1 && lyn_obj_get_int(r.json, "endpointsCount", 0) == 5 && lyn_obj_get_bool(r.json, "dbConnected", false),
          "its counts: %s", r.body);
    const LynVal *env = lyn_obj_get(r.json, "env");
    const LynVal *key = find_by(env, "key", "APP_KEY"), *tok = find_by(env, "key", "SECRET_TOKEN"), *sh = find_by(env, "key", "SHORT_PASS"),
                 *mid = find_by(env, "key", "MIDDLE_KEY"), *plain = find_by(env, "key", "PLAIN");
    CHECK(key && lyn_obj_get_bool(key, "masked", false) && strcmp(lyn_obj_get_str(key, "value", ""), "0123••••••••cdef") == 0, "APP_KEY: 4 and 4 shown: %s", lyn_obj_get_str(key, "value", ""));
    CHECK(tok && strcmp(lyn_obj_get_str(tok, "value", ""), "abcd••••••••wxyz") == 0, "a token");
    CHECK(sh && strcmp(lyn_obj_get_str(sh, "value", ""), "••••••••") == 0, "a short secret hidden whole");
    CHECK(mid && strcmp(lyn_obj_get_str(mid, "value", ""), "ab••••••••kl") == 0, "8 to 15 characters: 2 and 2");
    CHECK(plain && !lyn_obj_get_bool(plain, "masked", true) && strcmp(lyn_obj_get_str(plain, "value", ""), "hello") == 0, "what isn't secret as it is");
    CHECK(!strstr(r.body, "0123456789abcdef0123456789abcdef"), "the whole APP_KEY is nowhere in the answer");
    const LynVal *fw = lyn_obj_get(r.json, "framework");
    CHECK(has_keys(fw, "name,id,lang,version,fileExt,runtime,runtimeVersion,componentsRepo,keywords") && strcmp(lyn_obj_get_str(fw, "fileExt", ""), ".lyncb") == 0,
          "framework");
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "features")) == 28, "28 Studio features: %zu", lyn_arr_len(lyn_obj_get(r.json, "features")));
    done(&r);

    r = go(app, "POST", "/_lyn/studio/api/env/reveal", "{\"key\":\"APP_KEY\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "value", ""), "0123456789abcdef0123456789abcdef0123456789abcdef") == 0, "env/reveal shows one value");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/env/reveal", "{\"key\":\"NOPE\"}", NULL, STUDIO) == 404, "env/reveal of an unknown key");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/env/reveal", "{}", NULL, STUDIO) == 404, "env/reveal without a key");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/env/reveal", "{\"key\":5}", NULL, STUDIO) == 404, "env/reveal with a number");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/env/reveal", "[\"APP_KEY\"]", NULL, STUDIO) == 400, "env/reveal with a list: not a JSON object, 400");

    r = go(app, "GET", "/_lyn/studio/api/routes", NULL, NULL, NULL);
    const LynVal *pages = lyn_obj_get(r.json, "pages"), *eps = lyn_obj_get(r.json, "endpoints"), *fns = lyn_obj_get(r.json, "serverFunctions");
    CHECK(r.status == 200 && lyn_arr_len(pages) == 1 && strcmp(lyn_obj_get_str(lyn_arr_get(pages, 0), "path", ""), "/") == 0, "routes: the page");
    const LynVal *rep = find_by(eps, "path", "/api/report");
    const LynVal *st = find_by(eps, "path", "/api/admin/stats/{id}");
    CHECK(st && lyn_arr_len(lyn_obj_get(st, "params")) == 1 && strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(st, "params"), 0), "name", ""), "id") == 0, "an endpoint's {id}");
    CHECK(lyn_arr_len(eps) == 5 && rep && strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(rep, "params"), 0), "name", ""), "q") == 0, "routes: the endpoints: %s", rep ? lyn_json_stringify(rep) : "");
    const LynVal *ping = find_by(fns, "function", "ADMIN-PING"), *greet = find_by(fns, "function", "ADMIN-GREET");
    CHECK(ping && greet && strstr(lyn_obj_get_str(greet, "signature", ""), "USING name: string, age: int") &&
          strcmp(lyn_obj_get_str(greet, "path", ""), "ui/Admin.lyncb") == 0 && lyn_obj_get_int(greet, "line", 0) > 1,
          "routes: the server programs, with signature, file and line: %s", greet ? lyn_json_stringify(greet) : "(none)");
    done(&r);

    r = go(app, "GET", "/_lyn/studio/api/graph", NULL, NULL, NULL);
    CHECK(r.status == 200 && find_by(lyn_obj_get(r.json, "components"), "name", "Card") && lyn_obj_get(r.json, "contexts"), "graph: the components");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/services", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(lyn_obj_get_str(r.json, "self", ""), "Tools") && lyn_arr_len(lyn_obj_get(r.json, "services")) == 0, "services: none to call");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/middlewares", NULL, NULL, NULL);
    const LynVal *rows = lyn_obj_get(r.json, "routes"), *boss = find_by(rows, "symbol", "BOSS-ONLY"), *open_ = find_by(rows, "symbol", "API-OPEN");
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "global")) == 0 && lyn_arr_len(lyn_obj_get(r.json, "builtin")) == 7 &&
          boss && lyn_obj_get_bool(boss, "protected", false) && open_ && !lyn_obj_get_bool(open_, "protected", true),
          "middlewares: built in, and which routes are protected");
    done(&r);

    /* the profiler keeps the app's requests, not Studio's */
    CHECK(status_of(app, "POST", "/_lyn/studio/api/profiler/clear", "{}", NULL, STUDIO) == 200, "profiler/clear");
    CHECK(status_of(app, "GET", "/", NULL, NULL, NULL) == 200, "the app's page");
    CHECK(status_of(app, "GET", "/nothing-here", NULL, NULL, NULL) == 404, "a page that isn't there");
    r = go(app, "GET", "/_lyn/studio/api/profiler", NULL, NULL, NULL);
    const LynVal *entries = lyn_obj_get(r.json, "entries");
    CHECK(r.status == 200 && lyn_arr_len(entries) == 2 && strcmp(lyn_obj_get_str(lyn_arr_get(entries, 0), "path", ""), "/nothing-here") == 0,
          "profiler: the newest first: %.300s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
    CHECK(lyn_obj_get_int(r.json, "recentRequests", 0) == 2, "the overview counts them");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/profiler/clear", "{}", NULL, STUDIO) == 200, "profiler/clear");
    r = go(app, "GET", "/_lyn/studio/api/profiler", NULL, NULL, NULL);
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "entries")) == 0, "and they are gone");
    done(&r);

    r = go(app, "GET", "/_lyn/studio/api/diagnostics", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_obj_get(r.json, "problems") && lyn_obj_get_int(r.json, "files", 0) == 3, "diagnostics: %s", r.body);
    done(&r);
}

static void test_studio_auth(LynApp *app) {
    printf("[7] Studio: impersonation\n");
    char *cookie = NULL;
    R r = go(app, "GET", "/_lyn/studio/api/impersonation", NULL, NULL, NULL);
    const LynVal *accounts = lyn_obj_get(r.json, "accounts");
    CHECK(r.status == 200 && lyn_arr_len(accounts) == 3 && lyn_obj_get(r.json, "currentUser")->type == LYN_NULL &&
          !lyn_obj_get_bool(r.json, "isImpersonating", true), "nobody signed in; the accounts listed");
    CHECK(!strstr(r.body, "password_hash") && !strstr(r.body, "pbkdf2") && !strstr(r.body, "TOKEN-ANN"), "without passwords or tokens: %.300s", r.body);
    done(&r);
    static const char *const BAD[] = {"{}", "{\"id\":null}", "{\"id\":\"\"}", "{\"email\":\"\"}", "[]", "\"x\"", "nope", NULL};
    for (int i = 0; BAD[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", BAD[i], NULL, STUDIO) == 400, "start with %s: 400", BAD[i]);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"email\":[5]}", NULL, STUDIO) == 422, "an email that is a list: 422");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":99}", NULL, STUDIO) == 404, "an account that isn't there");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":9007199254740993}", NULL, STUDIO) == 404, "an id beyond 2^53");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"email\":\"nobody@example.com\"}", NULL, STUDIO) == 404, "an email that isn't there");

    r = go(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":\"2\"}", NULL, STUDIO);
    keep(&cookie, &r);
    const LynVal *cu = lyn_obj_get(r.json, "currentUser");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(cu, "name", ""), "Sam") == 0 && lyn_obj_get_bool(r.json, "isImpersonating", false) &&
          strcmp(lyn_obj_get_str(r.json, "impersonatorId", ""), "studio") == 0 && !strstr(r.body, "pbkdf2"), "start as Sam (id as a string): %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/rpc", "{\"fn\":\"ADMIN-PING\",\"args\":[]}", cookie, HDR("X-Lyn-Rpc", "1"));
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"email\":\"MIA@example.com\"}", cookie, STUDIO);
    keep(&cookie, &r);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "currentUser"), "name", ""), "Mia") == 0, "then as Mia, by email in another case");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/impersonation", NULL, cookie, NULL);
    CHECK(lyn_obj_get_bool(r.json, "isImpersonating", false) && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "currentUser"), "name", ""), "Mia") == 0, "the state says so");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/impersonation/stop", "{}", cookie, STUDIO);
    keep(&cookie, &r);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "isImpersonating", true) && lyn_obj_get(r.json, "currentUser")->type == LYN_NULL,
          "stop: back to nobody: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/impersonation/stop", "{}", cookie, STUDIO);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "isImpersonating", true), "stop again: nothing to stop");
    done(&r);

    /* signed in as Ann first: stop brings Ann back */
    free(cookie);
    cookie = NULL;
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN);
    keep(&cookie, &r);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":3}", cookie, STUDIO);
    keep(&cookie, &r);
    CHECK(r.status == 200 && lyn_obj_get_int(r.json, "impersonatorId", 0) == 1, "Ann impersonates Mia: impersonatorId 1: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/impersonation/stop", "{}", cookie, STUDIO);
    keep(&cookie, &r);
    CHECK(strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "currentUser"), "name", ""), "Ann") == 0, "stop: Ann again");
    done(&r);
    free(cookie);

    /* no accounts table: nothing to impersonate */
    lyn_db_exec_script(app->db, "ALTER TABLE users RENAME TO users_away;");
    r = go(app, "GET", "/_lyn/studio/api/impersonation", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "accounts")) == 0, "no users table: no accounts");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":1}", NULL, STUDIO) == 404, "and none to start");
    lyn_db_exec_script(app->db, "ALTER TABLE users_away RENAME TO users;");
}

static void test_studio_db(LynApp *app) {
    printf("[8] Studio: database\n");
    R r = go(app, "GET", "/_lyn/studio/api/db/tables", NULL, NULL, NULL);
    const LynVal *tables = lyn_obj_get(r.json, "tables");
    const LynVal *teas = find_by(tables, "name", "teas"), *big = find_by(tables, "name", "big"), *weird = find_by(tables, "name", "we ird \"t\" \xF0\x9F\x98\x80");
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "connected", false) && strcmp(lyn_obj_get_str(r.json, "driver", ""), "sqlite") == 0 &&
          teas && lyn_obj_get_int(teas, "rows", 0) == 2 && lyn_arr_len(lyn_obj_get(teas, "columns")) == 3 && big && lyn_obj_get_int(big, "rows", 0) == 250,
          "db/tables: names, rows and columns");
    CHECK(weird && lyn_obj_get_int(weird, "rows", 0) == 1 && find_by(lyn_obj_get(weird, "columns"), "name", "</script>"),
          "a table named with a space, quotes and an emoji, a column named </script>");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=we%20ird%20%22t%22%20%F0%9F%98%80", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 1 && strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(r.json, "items"), 0), "</script>", ""), "</script><script>x</script>") == 0,
          "db/rows of that table: %s", r.body);
    done(&r);

    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=teas", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 2 && lyn_obj_get_int(r.json, "total", 0) == 2 &&
          lyn_obj_get_int(r.json, "page", 0) == 1 && lyn_obj_get_int(r.json, "perPage", 0) == 25 && lyn_obj_get_int(r.json, "lastPage", 0) == 1 &&
          lyn_arr_len(lyn_obj_get(r.json, "columns")) == 3, "db/rows: a page of rows");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=big&page=3&perPage=100", NULL, NULL, NULL);
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "items")) == 50 && lyn_obj_get_int(r.json, "lastPage", 0) == 3 &&
          lyn_obj_get_int(lyn_arr_get(lyn_obj_get(r.json, "items"), 0), "v", 0) == 201, "more than 200 rows: the third page of 100");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=big&page=-4&perPage=100000", NULL, NULL, NULL);
    CHECK(lyn_obj_get_int(r.json, "page", 0) == 1 && lyn_obj_get_int(r.json, "perPage", 0) == 100, "page below 1 and perPage above 100");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=big&page=abc&perPage=0", NULL, NULL, NULL);
    CHECK(lyn_obj_get_int(r.json, "page", 0) == 1 && lyn_obj_get_int(r.json, "perPage", 0) == 25, "page that isn't a number, perPage 0: as if not given");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=big&page=9223372036854775807", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 0, "page 2^63-1: no rows, no error (%d)", r.status);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=empty", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 0 && lyn_obj_get_int(r.json, "lastPage", 0) == 1, "an empty table");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=nopk", NULL, NULL, NULL);
    const LynVal *row = lyn_arr_get(lyn_obj_get(r.json, "items"), 0);
    CHECK(r.status == 200 && row && lyn_obj_get(row, "b")->type == LYN_NULL, "a table without a primary key, NULL in a column");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=blobs", NULL, NULL, NULL);
    row = lyn_arr_get(lyn_obj_get(r.json, "items"), 0);
    CHECK(r.status == 200 && r.json && row && lyn_obj_get(row, "n")->type == LYN_NULL && strcmp(lyn_obj_get_str(row, "big", ""), "9223372036854775807") == 0 &&
          strcmp(lyn_obj_get_str(row, "data", ""), "binary, 3 bytes: 0x00ff41") == 0, "a BLOB as a text that says so, NULL, and 2^63-1 as a text (JavaScript would round it): %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db/rows?table=users", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 3 && !strstr(r.body, "pbkdf2") && !strstr(r.body, "TOKEN-ANN"),
          "users without password hashes and tokens");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio/api/db/rows?table=lyn_sessions", NULL, NULL, NULL) == 403, "lyn_sessions isn't shown");
    /* the older api/db (before the shared page), kept for scripts */
    r = go(app, "GET", "/_lyn/studio/api/db?table=users", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "rows")) == 3 && lyn_arr_len(lyn_obj_get(r.json, "tables")) >= 5 && lyn_obj_get(r.json, "columns") &&
          !strstr(r.body, "pbkdf2") && !strstr(r.body, "TOKEN-ANN"), "api/db?table=users: the first rows, without secrets: %.200s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db?table=big", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "rows")) == 100, "api/db: 100 rows at most");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/db", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_obj_get(r.json, "tables") && !lyn_obj_has(r.json, "rows"), "api/db without a table: the tables");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio/api/db?table=lyn_sessions", NULL, NULL, NULL) == 404 && status_of(app, "GET", "/_lyn/studio/api/db?table=nope", NULL, NULL, NULL) == 404 &&
          status_of(app, "GET", "/_lyn/studio/api/db?table=teas%3BDROP", NULL, NULL, NULL) == 404, "api/db: lyn_sessions, unknown and odd tables: 404");
    static const char *const BADT[] = {"", "nope", "teas;DROP%20TABLE%20teas", "..%2Fteas", "we%20ird", "%22teas%22", "TEAS", NULL};
    for (int i = 0; BADT[i]; i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/studio/api/db/rows?table=%s", BADT[i]);
        CHECK(status_of(app, "GET", url, NULL, NULL, NULL) == 404, "db/rows of '%s': 404", BADT[i]);
    }
    CHECK(status_of(app, "GET", "/_lyn/studio/api/db/rows", NULL, NULL, NULL) == 404, "db/rows without a table");

    /* db/query */
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT * FROM big ORDER BY id\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "type", ""), "select") == 0 && lyn_obj_get_int(r.json, "count", 0) == 250 &&
          lyn_arr_len(lyn_obj_get(r.json, "rows")) == 200 && lyn_obj_has(r.json, "durationMs"), "250 rows: count 250, the first 200 sent");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT * FROM \\\"we ird \\\"\\\"t\\\"\\\" \xF0\x9F\x98\x80\\\"\"}", NULL, STUDIO);
    row = lyn_arr_get(lyn_obj_get(r.json, "rows"), 0);
    CHECK(r.status == 200 && row && strcmp(lyn_obj_get_str(row, "c \"ol\"", ""), "line\nbreak \xF0\x9F\x98\x80 \"q\"") == 0 &&
          strcmp(lyn_obj_get_str(row, "</script>", ""), "</script><script>x</script>") == 0, "odd names and values come back as they are: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 9007199254740993 AS big, '9007199254740993' AS s, x'00' AS b\"}", NULL, STUDIO);
    row = lyn_arr_get(lyn_obj_get(r.json, "rows"), 0);
    CHECK(r.status == 200 && row && strcmp(lyn_obj_get_str(row, "big", ""), "9007199254740993") == 0 &&
          strcmp(lyn_obj_get_str(row, "s", ""), "9007199254740993") == 0, "2^53+1 stays exact, as a text: %s", r.body);
    done(&r);
    static const char *const EMPTY[] = {"{}", "{\"sql\":\"\"}", "{\"sql\":\"   \"}", "{\"sql\":null}", "", "  \n", NULL};
    for (int i = 0; EMPTY[i]; i++) {
        r = go(app, "POST", "/_lyn/studio/api/db/query", EMPTY[i], NULL, STUDIO);
        CHECK(r.status == 400 && strcmp(err_of(&r), "SQL query is required") == 0, "db/query with %s: 400 (%d %s)", EMPTY[i], r.status, r.body);
        done(&r);
    }
    /* a body that isn't a JSON object is a mistake, not {}: for every action that changes something */
    static const char *const NOT_OBJECT[] = {"[\"SELECT 1\"]", "nope", "\"SELECT 1\"", "5", "{\"sql\":", "[]", "null", "{\"sql\":\"SELECT 1\"} x", NULL};
    static const char *const ACTIONS[] = {"db/query", "queue/retry", "cache/forget", "env/reveal", "ui/add", "ui/crud", "ui/remote/install", "migrations/run", NULL};
    for (int i = 0; NOT_OBJECT[i]; i++)
        for (int k = 0; ACTIONS[k]; k++) {
            char url[80];
            snprintf(url, sizeof(url), "/_lyn/studio/api/%s", ACTIONS[k]);
            r = go(app, "POST", url, NOT_OBJECT[i], NULL, STUDIO);
            CHECK(r.status == 400 && strcmp(err_of(&r), "Send a JSON object") == 0, "%s with %s: 400 Send a JSON object (%d %s)", ACTIONS[k], NOT_OBJECT[i], r.status, r.body);
            done(&r);
        }
    /* a JSON object without Content-Type: application/json is read all the same */
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 7 AS n\"}", NULL, (const char *const[]){"X-Lyn-Studio", "1", "Content-Type", "text/plain", NULL});
    CHECK(r.status == 200 && lyn_obj_get_int(lyn_arr_get(lyn_obj_get(r.json, "rows"), 0), "n", 0) == 7, "a JSON object sent as text/plain: read: %s", r.body);
    done(&r);
    /* a read that fails, as it runs or before, leaves nothing behind: the app writes as before (correction 10) */
    static const char *const FAILING[] = {"SELECT abs(-9223372036854775808)", "SELECT * FROM no_such_table", "SELECT json('{')", "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM c) SELECT x FROM c WHERE x = 'a' LIMIT 1 OFFSET (SELECT abs(-9223372036854775808))", NULL};
    for (int i = 0; FAILING[i]; i++) {
        char b[400];
        snprintf(b, sizeof(b), "{\"sql\":\"%s\"}", FAILING[i]);
        r = go(app, "POST", "/_lyn/studio/api/db/query", b, NULL, STUDIO);
        CHECK(r.status == 500 && *err_of(&r), "a read that fails: 500 (%s): %s", FAILING[i], r.body);
        done(&r);
        CHECK(lyn_db_exec(app->db, "CREATE TABLE IF NOT EXISTS after_failed_read (n INTEGER)", NULL) >= 0 &&
              lyn_db_exec(app->db, "INSERT INTO after_failed_read VALUES (1)", NULL) == 1, "and the app's connection still writes");
    }
    lyn_db_exec(app->db, "DROP TABLE after_failed_read", NULL);
    /* nested deeper than the parser takes, and bytes that aren't UTF-8: as if there were no body */
    LynBuf deep;
    lynbuf_init(&deep);
    lynbuf_puts(&deep, "{\"sql\":");
    for (int i = 0; i < 5000; i++) lynbuf_putc(&deep, '[');
    for (int i = 0; i < 5000; i++) lynbuf_putc(&deep, ']');
    lynbuf_putc(&deep, '}');
    CHECK(status_of(app, "POST", "/_lyn/studio/api/db/query", deep.data, NULL, STUDIO) == 400, "a body nested 5000 deep: 400, no crash");
    lynbuf_free(&deep);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT '\xff\xfe' AS x\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(r.json, "rows"), 0), "x", ""), "binary, 2 bytes: 0xfffe") == 0,
          "bytes that aren't UTF-8 come back as what they are, in valid JSON: %s", r.body);
    done(&r);
    /* every kind of sequence: kept when it is UTF-8, U+FFFD for each byte that isn't */
    static const struct { const char *in, *out; } U8[] = {
        {"caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80", "\"caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80\""}, /* é € 😀 */
        {"\xf0\x9f\x98", "\"\\ufffd\\ufffd\\ufffd\""},          /* an emoji cut short (a PIC X field too small) */
        {"\xc0\xaf", "\"\\ufffd\\ufffd\""},                     /* overlong / */
        {"\xe0\x80\xaf", "\"\\ufffd\\ufffd\\ufffd\""},          /* overlong, 3 bytes */
        {"\xed\xa0\x80", "\"\\ufffd\\ufffd\\ufffd\""},          /* a surrogate */
        {"\xf4\x90\x80\x80", "\"\\ufffd\\ufffd\\ufffd\\ufffd\""}, /* above U+10FFFF */
        {"\xf0\x80\x80\x80", "\"\\ufffd\\ufffd\\ufffd\\ufffd\""}, /* overlong, 4 bytes */
        {"\xe2\x82x", "\"\\ufffd\\ufffdx\""},                    /* a sequence broken by an ASCII byte */
        {"\xf4\x8f\xbf\xbf\xed\x9f\xbf", "\"\xf4\x8f\xbf\xbf\xed\x9f\xbf\""}, /* U+10FFFF and U+D7FF are fine */
        {"\xe9t\xe9", "\"\\ufffdt\\ufffd\""},                    /* Latin-1 */
    };
    for (size_t i = 0; i < sizeof(U8) / sizeof(U8[0]); i++) {
        LynVal *v = lyn_str(U8[i].in);
        char *j = lyn_json_stringify(v);
        CHECK(strcmp(j, U8[i].out) == 0, "UTF-8 case %zu: %s", i, j);
        LynVal *back = lyn_json_parse(j, NULL, 0);
        CHECK(back && back->type == LYN_STR, "and it parses back");
        lyn_free(back);
        free(j);
        lyn_free(v);
    }
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT FROM\"}", NULL, STUDIO);
    CHECK(r.status == 500 && strstr(err_of(&r), "syntax error"), "SQL that doesn't parse: 500 with SQLite's reason: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELEC 1\"}", NULL, STUDIO);
    CHECK(r.status == 403 && strstr(err_of(&r), "SELEC isn't a query that only reads"), "a first word that isn't a read: not run without allowWrite: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 1\\u0000; DROP TABLE teas\"}", NULL, STUDIO);
    CHECK(r.status == 422, "SQL with a NUL, behind which nobody would see the rest: %d", r.status);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"DELETE FROM teas\"}", NULL, STUDIO);
    CHECK(r.status == 403 && strstr(err_of(&r), "Allow write queries"), "a write without allowWrite: 403: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 1; DELETE FROM teas\"}", NULL, STUDIO);
    CHECK(r.status == 403 && strstr(err_of(&r), "more than one statement"), "a read followed by a write isn't run as a read: %d %s", r.status, r.body);
    done(&r);
    static const char *const OFF[] = {"0", "false", "null", NULL};
    for (int i = 0; OFF[i]; i++) {
        char b[200];
        snprintf(b, sizeof(b), "{\"sql\":\"DELETE FROM teas\",\"allowWrite\":%s}", OFF[i]);
        CHECK(status_of(app, "POST", "/_lyn/studio/api/db/query", b, NULL, STUDIO) == 403, "allowWrite %s is off: 403", OFF[i]);
    }
    /* only true (or 1) turns writing on: "yes", 2, [1] are refused, never taken for yes (correction 23) */
    static const char *const NOT_YES[] = {"[true]", "[1]", "{\"a\":1}", "1.5", "2", "-1", "\"yes\"", "\"true\"", "\"false\"", "\"on\"", "\"1\"", "\"0\"", "\"\"", NULL};
    for (int i = 0; NOT_YES[i]; i++) {
        char b[200];
        snprintf(b, sizeof(b), "{\"sql\":\"DELETE FROM teas\",\"allowWrite\":%s}", NOT_YES[i]);
        r = go(app, "POST", "/_lyn/studio/api/db/query", b, NULL, STUDIO);
        CHECK(r.status == 422 && strcmp(err_of(&r), "\"allowWrite\" has to be true or false") == 0, "allowWrite %s: 422 (%d %s)", NOT_YES[i], r.status, r.body);
        done(&r);
    }
    LynVal *n = lyn_db_query_one(app->db, "SELECT COUNT(*) AS n FROM teas", NULL);
    CHECK(lyn_obj_get_int(n, "n", 0) == 2, "teas are all still there");
    lyn_free(n);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"UPDATE teas SET price = price + 1\",\"allowWrite\":true}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "type", ""), "statement") == 0 && lyn_obj_get_int(r.json, "affected", 0) == 2, "a write with allowWrite: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"INSERT INTO nope VALUES (1)\",\"allowWrite\":1}", NULL, STUDIO);
    CHECK(r.status == 500 && *err_of(&r), "a write that fails: 500: %s", r.body);
    done(&r);
    static const struct { const char *sql; int status; const char *says; } LEFT[] = {
        {"BEGIN", 422, "rolled back"}, {"BEGIN IMMEDIATE; UPDATE teas SET price = 77", 422, "rolled back"},
        {"SAVEPOINT s; UPDATE teas SET price = 77", 422, "rolled back"}, {"BEGIN; UPDATE teas SET price = 77; NONSENSE", 500, "syntax error"},
        {"BEGIN; UPDATE teas SET price = 77; ROLLBACK", 200, "statement"}, {"BEGIN; UPDATE teas SET price = 3; COMMIT", 200, "statement"}, {NULL, 0, NULL}};
    for (int i = 0; LEFT[i].sql; i++) {
        char b[160];
        snprintf(b, sizeof(b), "{\"sql\":\"%s\",\"allowWrite\":true}", LEFT[i].sql);
        r = go(app, "POST", "/_lyn/studio/api/db/query", b, NULL, STUDIO);
        CHECK(r.status == LEFT[i].status && strstr(r.body, LEFT[i].says), "a transaction that isn't ended, %s: %d (%d %s)", LEFT[i].sql, LEFT[i].status, r.status, r.body);
        done(&r);
        n = lyn_db_query_one(app->db, "SELECT COUNT(*) AS n FROM teas WHERE price = 77", NULL);
        CHECK(lyn_obj_get_int(n, "n", -1) == 0, "nothing of it is kept: %s", LEFT[i].sql);
        lyn_free(n);
    }

    /* without a database (this port always has one, in memory without "database": the guard is still tested) */
    LynDb *db = app->db;
    app->db = NULL;
    r = go(app, "GET", "/_lyn/studio/api/db/tables", NULL, NULL, NULL);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "connected", true) && lyn_arr_len(lyn_obj_get(r.json, "tables")) == 0, "no database: db/tables");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/studio/api/db/rows?table=teas", NULL, NULL, NULL) == 400, "no database: db/rows");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/db/query", "{\"sql\":\"SELECT 1\"}", NULL, STUDIO) == 400, "no database: db/query");
    r = go(app, "GET", "/_lyn/studio/api/migrations", NULL, NULL, NULL);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "connected", true), "no database: migrations");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO) == 400, "no database: migrations/run");
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "connected", true) && lyn_obj_get(r.json, "stats")->type == LYN_NULL, "no database: queue");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/work", "{}", NULL, STUDIO) == 400, "no database: queue/work");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/retry", "{\"all\":true}", NULL, STUDIO) == 400, "no database: queue/retry");
    r = go(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "dbConnected", true) && lyn_obj_get(r.json, "dbDriver")->type == LYN_NULL, "no database: overview");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/catalog", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "tables")) == 0, "no database: ui/catalog");
    done(&r);
    app->db = db;
}

static void test_studio_migrations(LynApp *app) {
    printf("[9] Studio: migrations\n");
    R r = go(app, "GET", "/_lyn/studio/api/migrations", NULL, NULL, NULL);
    const LynVal *list = lyn_obj_get(r.json, "migrations");
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "connected", false) && strstr(lyn_obj_get_str(r.json, "directory", ""), "database/migrations") &&
          lyn_arr_len(list) == 1, "the migration with CRLF line endings is listed: %s", r.body);
    done(&r);
    /* twice at once: one applies it */
    Job j[2] = {{app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO, 0, NULL}, {app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO, 0, NULL}};
    at_once(j, 2);
    LynVal *a = json_of(j[0].out), *b = json_of(j[1].out);
    size_t applied = lyn_arr_len(lyn_obj_get(a, "applied")) + lyn_arr_len(lyn_obj_get(b, "applied"));
    CHECK(j[0].status == 200 && j[1].status == 200 && applied == 1, "migrations/run twice at once: applied once (%s | %s)", j[0].out, j[1].out);
    lyn_free(a); lyn_free(b);
    jobs_free(j, 2);
    LynVal *t = lyn_db_query_one(app->db, "SELECT COUNT(*) AS n FROM sqlite_master WHERE name = 'notes'", NULL);
    CHECK(lyn_obj_get_int(t, "n", 0) == 1, "the table is there");
    lyn_free(t);
    r = go(app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "applied")) == 0, "run again: nothing to do");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/migrations/rollback", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "rolledBack")) == 1, "rollback: %s", r.body);
    done(&r);
    t = lyn_db_query_one(app->db, "SELECT COUNT(*) AS n FROM sqlite_master WHERE name = 'notes'", NULL);
    CHECK(lyn_obj_get_int(t, "n", 1) == 0, "the -- down part ran");
    lyn_free(t);
    r = go(app, "POST", "/_lyn/studio/api/migrations/rollback", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "rolledBack")) == 0, "rollback again: nothing");
    done(&r);
    /* a migration that fails: 500 with SQLite's reason, nothing half done */
    put(TMP "/app/database/migrations/2026_02_01_000000_broken.sql", "CREATE TABLE ok_one (id INTEGER);\nCREATE TABL broken;\n");
    r = go(app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO);
    CHECK(r.status == 500 && *err_of(&r), "a broken migration: 500: %s", r.body);
    done(&r);
    unlink(TMP "/app/database/migrations/2026_02_01_000000_broken.sql");
    r = go(app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "applied")) == 1, "fixed: it runs: %s", r.body);
    done(&r);
    /* the migrations folder isn't there */
    LynPaths *paths = app->paths;
    LynPaths none = *paths;
    snprintf(none.migrations, sizeof(none.migrations), "%s/no/such/folder", paths->root);
    app->paths = &none;
    r = go(app, "GET", "/_lyn/studio/api/migrations", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "migrations")) == 0, "no migrations folder: none");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "applied")) == 0, "and nothing to run");
    done(&r);
    app->paths = paths;
}

static void test_studio_queue(LynApp *app) {
    printf("[10] Studio: queue and cache\n");
    R r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "connected", false) && has_keys(r.json, "initialized,stats,jobs,failed,progress"), "queue: %s", r.body);
    done(&r);
    LynVal *payload = json_of("{\"note\":\"</script> \xF0\x9F\x98\x80\",\"n\":9007199254740993}");
    int64_t bad = lyn_queue_push(&app->queue, "nope", payload, 0, 0, NULL, NULL, 1);
    int64_t later = lyn_queue_push(&app->queue, "cleanup", NULL, 5, 3600, "later-1", NULL, 3);
    lyn_free(payload);
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    const LynVal *stats = lyn_obj_get(r.json, "stats"), *job = find_by(lyn_obj_get(r.json, "jobs"), "name", "nope");
    CHECK(lyn_obj_get_bool(r.json, "initialized", false) && lyn_obj_get_int(stats, "pending", 0) == 1 && lyn_obj_get_int(stats, "delayed", 0) == 1 &&
          lyn_obj_get_int(lyn_obj_get(stats, "queues"), "default", 0) == 2, "a job waiting, one delayed: %s", r.body);
    CHECK(job && strcmp(lyn_obj_get_str(lyn_obj_get(job, "payload"), "note", ""), "</script> \xF0\x9F\x98\x80") == 0 &&
          lyn_obj_get_int(lyn_obj_get(job, "payload"), "n", 0) == 9007199254740993LL && lyn_obj_get_int(job, "maxAttempts", 0) == 1,
          "the payload as it was pushed");
    const LynVal *lj = find_by(lyn_obj_get(r.json, "jobs"), "name", "cleanup");
    CHECK(lj && strcmp(lyn_obj_get_str(lj, "uniqueKey", ""), "later-1") == 0 && lyn_obj_get_int(lj, "priority", 0) == 5, "the delayed one with its key");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/work", "{\"queue\":\"emails\"}", NULL, STUDIO) == 422, "a queue this app doesn't have");
    r = go(app, "POST", "/_lyn/studio/api/queue/work", "{\"maxJobs\":\"1\",\"queue\":\"default\"}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_int(r.json, "processed", 0) == 1, "work: the job without a program runs and fails: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    const LynVal *failed = lyn_obj_get(r.json, "failed");
    CHECK(lyn_arr_len(failed) == 1 && lyn_obj_get_int(lyn_arr_get(failed, 0), "id", 0) == bad && *lyn_obj_get_str(lyn_arr_get(failed, 0), "error_message", ""),
          "it is a failed job, with why: %s", r.body);
    CHECK(find_by(lyn_obj_get(r.json, "progress"), "status", "failed"), "progress shows it failed");
    done(&r);
    /* retry twice at once: it runs again once */
    char body[100];
    snprintf(body, sizeof(body), "{\"id\":%lld}", (long long)bad);
    Job j[2] = {{app, "POST", "/_lyn/studio/api/queue/retry", body, NULL, STUDIO, 0, NULL}, {app, "POST", "/_lyn/studio/api/queue/retry", body, NULL, STUDIO, 0, NULL}};
    at_once(j, 2);
    LynVal *a = json_of(j[0].out), *b = json_of(j[1].out);
    CHECK(lyn_obj_get_int(a, "retried", 0) + lyn_obj_get_int(b, "retried", 0) == 1 && (lyn_obj_get_int(a, "jobId", 0) == bad || lyn_obj_get_int(b, "jobId", 0) == bad),
          "retry twice at once: once (%s | %s)", j[0].out, j[1].out);
    lyn_free(a); lyn_free(b);
    jobs_free(j, 2);
    r = go(app, "POST", "/_lyn/studio/api/queue/work", "{\"maxJobs\":1000}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_int(r.json, "processed", 0) == 1, "work again (maxJobs above 100 is 100)");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/queue/retry", "{\"all\":true}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false) && lyn_obj_get_int(r.json, "retried", 0) == 1, "retry all: %s", r.body);
    done(&r);
    static const char *const NOMAX[] = {"-3", "0", "\"abc\"", "[1]", "1.5", NULL};
    for (int i = 0; NOMAX[i]; i++) {
        char b1[60];
        snprintf(b1, sizeof(b1), "{\"maxJobs\":%s}", NOMAX[i]);
        CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/work", b1, NULL, STUDIO) == 422, "work with maxJobs %s: 422, and no job runs", NOMAX[i]);
    }
    r = go(app, "POST", "/_lyn/studio/api/queue/work", "{}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_int(r.json, "processed", 0) == 1, "work without maxJobs: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/queue/forget", body, NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false) && lyn_obj_get_int(r.json, "removed", 0) == 1, "forget it: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/queue/forget", body, NULL, STUDIO);
    CHECK(r.status == 404 && strstr(err_of(&r), "There is no failed job"), "forget it again: 404: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/queue/retry", "{\"id\":999}", NULL, STUDIO);
    CHECK(r.status == 404 && strstr(err_of(&r), "There is no failed job 999"), "retry a job that isn't there: 404: %s", r.body);
    done(&r);
    static const char *const NOID[] = {"{}", "{\"id\":null}", "{\"all\":false}", "{\"all\":0}", "", NULL};
    static const char *const ODDID[] = {"{\"id\":-1}", "{\"id\":\"x\"}", "{\"id\":1.5}", "{\"all\":\"0\"}", NULL};
    for (int i = 0; ODDID[i]; i++)
        CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/retry", ODDID[i], NULL, STUDIO) == 422 &&
              status_of(app, "POST", "/_lyn/studio/api/queue/forget", ODDID[i], NULL, STUDIO) == 422, "retry and forget with %s: 422", ODDID[i]);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/retry", "{\"all\":\"false\"}", NULL, STUDIO) == 422, "retry with all \"false\": 422");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/forget", "{\"all\":2}", NULL, STUDIO) == 422, "forget with all 2: 422");
    for (int i = 0; NOID[i]; i++) {
        CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/retry", NOID[i], NULL, STUDIO) == 400, "retry with %s: 400", NOID[i]);
        CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/forget", NOID[i], NULL, STUDIO) == 400, "forget with %s: 400", NOID[i]);
    }
    static const char *const NOTHING[] = {"{\"id\":0}", "{\"id\":\"0\"}", NULL};
    lyn_db_exec_script(app->db, "INSERT INTO lyn_jobs (type, payload, status, available_at, created_at, updated_at) VALUES ('left-alone', '{}', 'dead', 1, 1, 1);");
    size_t of_dead = rows_in(app->db, "SELECT 1 FROM lyn_jobs WHERE status = 'dead'"), waiting = rows_in(app->db, "SELECT 1 FROM lyn_jobs WHERE status = 'pending'");
    for (int i = 0; NOTHING[i]; i++)
        CHECK(status_of(app, "POST", "/_lyn/studio/api/queue/retry", NOTHING[i], NULL, STUDIO) == 404 && status_of(app, "POST", "/_lyn/studio/api/queue/forget", NOTHING[i], NULL, STUDIO) == 404 &&
              rows_in(app->db, "SELECT 1 FROM lyn_jobs WHERE status = 'dead'") == of_dead && of_dead > 0 && rows_in(app->db, "SELECT 1 FROM lyn_jobs WHERE status = 'pending'") == waiting,
              "%s is a number that no job has: 404, and it isn't taken for all of them", NOTHING[i]);
    lyn_db_exec_script(app->db, "DELETE FROM lyn_jobs WHERE type = 'left-alone';");
    r = go(app, "POST", "/_lyn/studio/api/queue/forget", "{\"id\":\"999\"}", NULL, STUDIO);
    CHECK(r.status == 404 && strstr(err_of(&r), "failed job 999"), "an id as a string");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/queue/forget", "{\"all\":true}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false), "forget all");
    done(&r);
    (void)later;

    /* a job of the app's own (@Job "cleanup") runs and completes */
    lyn_db_exec_script(app->db, "DELETE FROM lyn_jobs;");
    lyn_queue_push(&app->queue, "cleanup", NULL, 0, 0, NULL, NULL, 3);
    r = go(app, "POST", "/_lyn/studio/api/queue/work", "{}", NULL, STUDIO);
    CHECK(lyn_obj_get_int(r.json, "processed", 0) == 1, "@Job cleanup runs");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    CHECK(find_by(lyn_obj_get(r.json, "progress"), "status", "completed") && lyn_arr_len(lyn_obj_get(r.json, "jobs")) == 0, "and is completed: %s", r.body);
    done(&r);
    /* no lyn_jobs table yet */
    lyn_db_exec_script(app->db, "ALTER TABLE lyn_jobs RENAME TO lyn_jobs_away;");
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "initialized", true) && lyn_obj_get_int(lyn_obj_get(r.json, "stats"), "pending", -1) == 0, "no queue table: zeros");
    done(&r);
    lyn_db_exec_script(app->db, "ALTER TABLE lyn_jobs_away RENAME TO lyn_jobs;");
    /* a database that refuses: the queue says why, without secrets, and doesn't look empty */
    int64_t dead = lyn_queue_push(&app->queue, "nope", NULL, 0, 0, NULL, NULL, 1);
    lyn_db_exec_script(app->db, "UPDATE lyn_jobs SET status = 'dead' WHERE type = 'nope'; CREATE TRIGGER full BEFORE UPDATE ON lyn_jobs BEGIN SELECT RAISE(ABORT, 'app:S3cr/et@1@db.internal is full'); END;"
                                "CREATE TRIGGER full2 BEFORE DELETE ON lyn_jobs BEGIN SELECT RAISE(ABORT, 'the disk is full'); END;");
    lyn_obj_set_str(app->env.vars, "MAIL_PASSWORD", "S3cr/et@1");
    snprintf(body, sizeof(body), "{\"id\":%lld}", (long long)dead);
    const struct { const char *action, *body, *why; } REFUSED[] = {{"retry", body, "••••••••@db.internal is full"}, {"retry", "{\"all\":true}", "••••••••@db.internal is full"}, {"forget", body, "the disk is full"},
                                                                   {"forget", "{\"all\":true}", "the disk is full"}, {"work", "{}", "••••••••@db.internal is full"}};
    for (size_t i = 0; i < sizeof(REFUSED) / sizeof(REFUSED[0]); i++) {
        char url[60];
        snprintf(url, sizeof(url), "/_lyn/studio/api/queue/%s", REFUSED[i].action);
        if (strcmp(REFUSED[i].action, "work") == 0) lyn_queue_push(&app->queue, "cleanup", NULL, 0, 0, NULL, NULL, 3);
        r = go(app, "POST", url, REFUSED[i].body, NULL, STUDIO);
        CHECK(r.status == 500 && strcmp(err_of(&r), REFUSED[i].why) == 0, "%s %s with a database that refuses: 500 and why: %d %s", REFUSED[i].action, REFUSED[i].body, r.status, r.body);
        done(&r);
    }
    lyn_obj_del(app->env.vars, "MAIL_PASSWORD");
    lyn_db_exec_script(app->db, "DROP TRIGGER full; DROP TRIGGER full2;");
    r = go(app, "GET", "/_lyn/studio/api/queue", NULL, NULL, NULL);
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "failed")) == 1 && lyn_obj_get_int(lyn_obj_get(r.json, "stats"), "pending", 0) == 1, "and both jobs are still there: %s", r.body);
    done(&r);
    lyn_db_exec_script(app->db, "DELETE FROM lyn_jobs;");

    /* cache: keys, never values */
    LynVal *v = lyn_str("secret value");
    lyn_cache_set(&app->cache, "user:1 \xF0\x9F\x98\x80", v, 60);
    lyn_free(v);
    r = go(app, "GET", "/_lyn/studio/api/cache", NULL, NULL, NULL);
    CHECK(r.status == 200 && has_keys(r.json, "store,listed,entries,now,error") && strstr(r.body, "user:1") && !strstr(r.body, "secret value"),
          "cache lists keys, not values: %s", r.body);
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/cache/forget", "{}", NULL, STUDIO) == 422, "cache/forget without a key");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/cache/forget", "{\"key\":7}", NULL, STUDIO) == 422, "cache/forget with a number");
    r = go(app, "POST", "/_lyn/studio/api/cache/forget", "{\"key\":\"user:1 \xF0\x9F\x98\x80\"}", NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false), "cache/forget a key");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/cache/forget", "{\"key\":\"user:1 \xF0\x9F\x98\x80\"}", NULL, STUDIO);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "ok", true), "cache/forget it again: ok false");
    done(&r);
    v = lyn_int(1);
    lyn_cache_set(&app->cache, "a", v, 60);
    lyn_free(v);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/cache/flush", "{}", NULL, STUDIO) == 200, "cache/flush");
    r = go(app, "GET", "/_lyn/studio/api/cache", NULL, NULL, NULL);
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "entries")) == 0, "empty after flush");
    done(&r);
}

static const char *COMP_SRC =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Badge2.\n       PROCEDURE DIVISION.\n"
    "           RETURN ( <span class=\"badge2\">b2</span> ).\n       END PROGRAM Badge2.\n";

static void test_studio_ui(LynApp *app) {
    printf("[11] Studio: UI kit, export, install, CRUD\n");
    R r = go(app, "GET", "/_lyn/studio/api/ui/catalog", NULL, NULL, NULL);
    const LynVal *cat = lyn_obj_get(r.json, "catalog"), *badge = find_by(cat, "name", "Badge");
    CHECK(r.status == 200 && lyn_arr_len(cat) == 9 && badge && !lyn_obj_get_bool(badge, "installed", true) &&
          strcmp(lyn_obj_get_str(r.json, "componentsDir", ""), "ui/components") == 0 && strcmp(lyn_obj_get_str(r.json, "componentsNamespace", ""), "App.Components") == 0,
          "ui/catalog: the kit: %.300s", r.body);
    const LynVal *tables = lyn_obj_get(r.json, "tables");
    bool no_lyn = true;
    for (size_t i = 0; i < lyn_arr_len(tables); i++) if (strncmp(lyn_as_str(lyn_arr_get(tables, i), ""), "lyn_", 4) == 0) no_lyn = false;
    CHECK(no_lyn && lyn_arr_len(tables) >= 7, "the app's tables, not Lyn's own");
    bool has_index = false;
    for (size_t i = 0; i < lyn_arr_len(lyn_obj_get(r.json, "files")); i++) has_index |= strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(r.json, "files"), i), ""), "ui/pages/Index.lyncb") == 0;
    CHECK(has_index, "and the project's files");
    done(&r);

    /* ui/add */
    static const char *const NONAME[] = {"{}", "{\"name\":\"\"}", "{\"name\":\"  \"}", "[]", NULL};
    for (int i = 0; NONAME[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/add", NONAME[i], NULL, STUDIO) == 400, "ui/add with %s: 400", NONAME[i]);
    r = go(app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"../Badge\"}", NULL, STUDIO);
    CHECK(r.status == 404 && strstr(err_of(&r), "Available: ") && strstr(err_of(&r), "Badge"), "ui/add of a name that isn't in the kit: 404 with the list: %s", r.body);
    done(&r);
    Job j[2] = {{app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"badge\"}", NULL, STUDIO, 0, NULL}, {app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"BADGE\"}", NULL, STUDIO, 0, NULL}};
    at_once(j, 2);
    CHECK((j[0].status == 200 && j[1].status == 409) || (j[0].status == 409 && j[1].status == 200), "ui/add twice at once: one installs, one is told it is there (%d %d)", j[0].status, j[1].status);
    CHECK(strstr(j[0].status == 200 ? j[0].out : j[1].out, "ui/components/Badge.lyncb"), "in ui/components, the kit's spelling");
    jobs_free(j, 2);
    char *src = slurp(TMP "/app/ui/components/Badge.lyncb");
    CHECK(src && strncmp(src, "*> @Namespace(\"App.Components\")\n", 32) == 0, "with the components namespace");
    free(src);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"Badge\",\"force\":[true]}", NULL, STUDIO) == 422, "force [true] isn't yes: 422");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"Badge\",\"force\":false}", NULL, STUDIO) == 409, "force false: 409, it is there");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"x\",\"virtual\":\"yes\"}", NULL, STUDIO) == 422, "ui/crud virtual \"yes\": 422");
    r = go(app, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"Badge\",\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 200, "force: replaced");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/catalog", NULL, NULL, NULL);
    CHECK(lyn_obj_get_bool(find_by(lyn_obj_get(r.json, "catalog"), "name", "Badge"), "installed", false), "the catalog says it is installed");
    done(&r);

    /* ui/export */
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"ui/components/Card.lyncb\"}", NULL, STUDIO);
    const LynVal *bundle = lyn_obj_get(r.json, "bundle");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(bundle, "schema", ""), "lyn-ui/v1") == 0 && strcmp(lyn_obj_get_str(bundle, "name", ""), "Card") == 0 &&
          strcmp(lyn_obj_get_str(bundle, "version", ""), "1.0.0") == 0 && strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(bundle, "components"), 0), ""), "Card") == 0 &&
          strcmp(lyn_obj_get_str(bundle, "source", ""), CARD_SRC) == 0 && strstr(lyn_obj_get_str(bundle, "description", ""), "Shareable"),
          "ui/export: a lyn-ui/v1 bundle: %.300s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"//ui/components/Card.lyncb\",\"name\":\"My \\\"Card\\\" </script>\",\"version\":\"2.0.0\",\"author\":\"Zo\xC3\xAB\",\"description\":\"d\"}", NULL, STUDIO);
    bundle = lyn_obj_get(r.json, "bundle");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(bundle, "name", ""), "My \"Card\" </script>") == 0 && strcmp(lyn_obj_get_str(bundle, "author", ""), "Zo\xC3\xAB") == 0 &&
          strcmp(lyn_obj_get_str(bundle, "description", ""), "d") == 0, "a leading /, a name with quotes and </script>, an author in UTF-8");
    done(&r);
    symlink("/etc/hosts", TMP "/app/ui/components/Outside.lyncb");
    put(TMP "/outside.lyncb", CARD_SRC);
    char outside[PATH_MAX];
    if (realpath(TMP "/outside.lyncb", outside)) symlink(outside, TMP "/app/ui/components/Linked.lyncb");
    put(TMP "/app/ui/components/With Space.lyncb", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. WithSpace.\n       PROCEDURE DIVISION.\n           RETURN ( <i>s</i> ).\n       END PROGRAM WithSpace.\n");
    put(TMP "/app/ui/components/Broken.lyncb", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Broken.\n       PROCEDURE DIVISION.\n           RETURN ( <i>s</b> ).\n       END PROGRAM Broken.\n");
    put(TMP "/app/ui/components/Nothing.lyncb", "*> nothing here\n");
    put(TMP "/app/ui/components/Crlf.lyncb", "       IDENTIFICATION DIVISION.\r\n       PROGRAM-ID. Crlf.\r\n       PROCEDURE DIVISION.\r\n           RETURN ( <i>w</i> ).\r\n       END PROGRAM Crlf.\r\n");
    static const char *const NOEXPORT[] = {"{}", "{\"file\":\"../outside.lyncb\"}", "{\"file\":\"ui/../../outside.lyncb\"}", /* these 400 */ "{\"file\":\"/etc/hosts\"}",
                                           "{\"file\":\"lyn.json\"}", "{\"file\":\".env\"}", "{\"file\":\"ui/components/Missing.lyncb\"}",
                                           "{\"file\":\"ui/components/Outside.lyncb\"}", "{\"file\":\"ui/components/Linked.lyncb\"}", "{\"file\":5}", NULL};
    for (int i = 0; NOEXPORT[i]; i++) {
        r = go(app, "POST", "/_lyn/studio/api/ui/export", NOEXPORT[i], NULL, STUDIO);
        CHECK(r.status == (i < 3 ? 400 : 404), "ui/export %s: %d (%.200s)", NOEXPORT[i], r.status, r.body);
        done(&r);
    }
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"ui/components/With Space.lyncb\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "bundle"), "name", ""), "With Space") == 0, "a file name with a space: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"ui/components/Broken.lyncb\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "doesn't compile"), "a file that doesn't compile: 422: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"ui/components/Nothing.lyncb\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "There is no component"), "a file without a component: 422: %s", r.body);
    done(&r);
    unlink(TMP "/app/ui/components/Outside.lyncb");
    unlink(TMP "/app/ui/components/Linked.lyncb");
    unlink(TMP "/app/ui/components/With Space.lyncb");
    unlink(TMP "/app/ui/components/Broken.lyncb");
    r = go(app, "POST", "/_lyn/studio/api/ui/export", "{\"file\":\"ui/components/Crlf.lyncb\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_obj_get(r.json, "bundle"), "components"), 0), ""), "Crlf") == 0, "a file with Windows line endings: %s", r.body);
    done(&r);
    unlink(TMP "/app/ui/components/Nothing.lyncb");
    unlink(TMP "/app/ui/components/Crlf.lyncb");

    /* ui/install */
    static const char *const NOBUNDLE[] = {"{}", "{\"bundle\":\"\"}", "{\"bundle\":\"   \"}", NULL};
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/install", "{\"bundle\":{}}", NULL, STUDIO) == 422, "ui/install with a bundle that is no text: 422");
    for (int i = 0; NOBUNDLE[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/install", NOBUNDLE[i], NULL, STUDIO) == 400, "ui/install with %s: 400", NOBUNDLE[i]);
    LynVal *good = lyn_obj();
    lyn_obj_set_str(good, "schema", "lyn-ui/v1");
    lyn_obj_set_str(good, "name", "Badge2");
    lyn_obj_set_str(good, "source", COMP_SRC);
    char *good_json = lyn_json_stringify(good);
    struct { const char *bundle; int status; const char *why; } INSTALL[] = {
        {"not json", 422, "it isn't a JSON object"},
        {"[1,2]", 422, "it isn't a JSON object"},
        {"{\"schema\":\"lyn-ui/v2\",\"name\":\"X\",\"source\":\"x\"}", 422, "Unsupported UI bundle schema"},
        {"{\"schema\":\"lyn-ui/v1\",\"name\":\"X\"}", 422, "missing component source"},
        {"{\"schema\":\"lyn-ui/v1\",\"name\":\"X\",\"source\":5}", 422, "missing component source"},
        {"{\"schema\":\"lyn-ui/v1\",\"name\":\"X\",\"source\":\"*> none\\n\"}", 422, "X.lyncb"},
    };
    for (size_t i = 0; i < sizeof(INSTALL) / sizeof(INSTALL[0]); i++) {
        LynVal *b = lyn_obj();
        lyn_obj_set_str(b, "bundle", INSTALL[i].bundle);
        char *bj = lyn_json_stringify(b);
        r = go(app, "POST", "/_lyn/studio/api/ui/install", bj, NULL, STUDIO);
        CHECK(r.status == INSTALL[i].status && strstr(err_of(&r), INSTALL[i].why), "ui/install %s: %d %s", INSTALL[i].bundle, r.status, r.body);
        done(&r);
        free(bj);
        lyn_free(b);
    }
    static const char *const BADNAMES[] = {"../evil", "/abs", "a b", "", "9lives", "x\xF0\x9F\x98\x80", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", NULL};
    for (int i = 0; BADNAMES[i]; i++) {
        lyn_obj_set_str(good, "name", BADNAMES[i]);
        char *bj0 = lyn_json_stringify(good);
        LynVal *b = lyn_obj();
        lyn_obj_set_str(b, "bundle", bj0);
        char *bj = lyn_json_stringify(b);
        r = go(app, "POST", "/_lyn/studio/api/ui/install", bj, NULL, STUDIO);
        CHECK(r.status == 422 && strstr(err_of(&r), "isn't a component name"), "a bundle named '%s': 422 (%s)", BADNAMES[i], r.body);
        done(&r);
        free(bj); free(bj0);
        lyn_free(b);
    }
    LynVal *b = lyn_obj();
    lyn_obj_set_str(b, "bundle", good_json);
    char *bj = lyn_json_stringify(b);
    r = go(app, "POST", "/_lyn/studio/api/ui/install", bj, NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "path", ""), "ui/components/Badge2.lyncb") == 0 && strcmp(lyn_obj_get_str(r.json, "namespace", ""), "App.Components") == 0,
          "ui/install of a good bundle: %s", r.body);
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/install", bj, NULL, STUDIO) == 409, "again: 409");
    lyn_obj_set_bool(b, "force", true);
    free(bj);
    bj = lyn_json_stringify(b);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/install", bj, NULL, STUDIO) == 200, "again with force: 200");
    free(bj);
    lyn_free(b);
    free(good_json);
    lyn_free(good);
    unlink(TMP "/app/ui/components/Badge2.lyncb");

    /* ui/crud */
    static const char *const NOMODEL[] = {"{}", "{\"model\":\"\"}", "{\"model\":\" \"}", NULL};
    static const char *const ODDCRUD[] = {"{\"model\":[7]}", "{\"model\":\"Thing\",\"fields\":[\"a\"]}", "{\"model\":\"Thing\",\"auth\":\"yes\"}", "{\"model\":\"Thing\",\"virtual\":2}", "{\"model\":\"Thing\",\"force\":\"\"}", NULL};
    for (int i = 0; ODDCRUD[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/crud", ODDCRUD[i], NULL, STUDIO) == 422, "ui/crud with %s: 422", ODDCRUD[i]);
    for (int i = 0; NOMODEL[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/crud", NOMODEL[i], NULL, STUDIO) == 400, "ui/crud with %s: 400", NOMODEL[i]);
    static const char *const BADMODEL[] = {"{\"model\":\"bad-name\"}", "{\"model\":\"../x\"}", "{\"model\":\"1abc\"}", "{\"model\":\"Caf\xC3\xA9\"}",
                                           "{\"model\":\"a;DROP TABLE teas\"}", NULL};
    for (int i = 0; BADMODEL[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/crud", BADMODEL[i], NULL, STUDIO) == 422, "ui/crud with %s: 422", BADMODEL[i]);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Nothing\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "give its fields"), "a model without a table or fields: 422");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Thing\",\"fields\":\"name, na me\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "\"na me\" isn't a column name"), "a field name with a space: 422: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Thing\",\"fields\":\"id\"}", NULL, STUDIO);
    CHECK(r.status == 422, "only an id: no fields");
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"OrderItem\",\"fields\":\"id, name:string, price:Decimal, qty:integer, ok:boolean, note:text, cost:real, n:int, f:float, b:bool\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "component", ""), "OrderItems") == 0 && strcmp(lyn_obj_get_str(r.json, "table", ""), "order_items") == 0 &&
          strcmp(lyn_obj_get_str(r.json, "route", ""), "/orderitems") == 0 && strcmp(lyn_obj_get_str(r.json, "path", ""), "ui/pages/OrderItems.lyncb") == 0 &&
          strstr(lyn_obj_get_str(r.json, "migration", ""), "pending") && strstr(lyn_obj_get_str(r.json, "mode", ""), "Paginated"),
          "ui/crud of a new model: page and migration: %s", r.body);
    done(&r);
    LynVal *migs = lyn_arr();
    lyn_source_files(TMP "/app/database/migrations", migs);
    lyn_free(migs);
    char *page_src = slurp(TMP "/app/ui/pages/OrderItems.lyncb");
    CHECK(page_src && strstr(page_src, "ORDER-ITEMS-DELETE"), "the page has its server programs");
    free(page_src);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"OrderItem\",\"fields\":\"name\"}", NULL, STUDIO) == 409, "again: 409");
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"teas\",\"virtual\":true,\"auth\":1,\"force\":1}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "table", ""), "teas") == 0 && !lyn_obj_has(r.json, "migration") &&
          strstr(lyn_obj_get_str(r.json, "mode", ""), "Scrolling"), "ui/crud of a table that is there: its columns, no migration: %s", r.body);
    done(&r);
    page_src = slurp(TMP "/app/ui/pages/Teas.lyncb");
    CHECK(page_src && strstr(page_src, "@Auth"), "auth: the page asks for a signed-in account");
    free(page_src);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"empty\",\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "component", ""), "Empty") == 0, "a table with only an id and a name: %d %s", r.status, r.body);
    done(&r);
    lyn_db_exec_script(app->db, "CREATE TABLE only_ids (id INTEGER PRIMARY KEY, password_hash TEXT, created_at TEXT);");
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"only_ids\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "no columns to edit"), "a table with nothing to edit: 422: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Tea\"}", NULL, STUDIO);
    CHECK(r.status == 409 && strstr(err_of(&r), "ui/pages/Teas.lyncb is already there"), "model Tea is the table teas (its page is there: 409): %s", r.body);
    done(&r);
    /* lyn.json "pages": false */
    LynPaths *paths = app->paths;
    LynPaths nopages = *paths;
    nopages.pages[0] = '\0';
    app->paths = &nopages;
    r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Other\",\"fields\":\"a\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "no pages folder"), "no pages folder: 422");
    done(&r);
    app->paths = NULL;
    r = go(app, "GET", "/_lyn/studio/api/ui/catalog", NULL, NULL, NULL);
    CHECK(r.status == 500, "the project's folders unknown: 500");
    done(&r);
    app->paths = paths;
    /* the pages folder can't be written */
    chmod(TMP "/app/ui/pages", 0555);
    if (geteuid() != 0) {
        r = go(app, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Locked\",\"fields\":\"a\"}", NULL, STUDIO);
        CHECK(r.status == 500 && strstr(err_of(&r), "can't be written"), "a read-only pages folder: 500: %s", r.body);
        done(&r);
    }
    chmod(TMP "/app/ui/pages", 0755);
    unlink(TMP "/app/ui/pages/OrderItems.lyncb");
    unlink(TMP "/app/ui/pages/Teas.lyncb");
    unlink(TMP "/app/ui/pages/Empty.lyncb");
    unlink(TMP "/app/ui/pages/Big.lyncb");
    rm_rf(TMP "/app/ui/components/Badge.lyncb");
    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -f %s/app/database/migrations/*_create_order_items.sql", TMP);
    if (system(cmd) != 0) fprintf(stderr, "can't remove the migration\n");
}

/* =========================================================================
 * The Online Explorer, with GitHub played by a table of answers
 * ========================================================================= */

#define SHA "0123456789abcdef0123456789abcdef01234567"
#define SHA2 "89abcdef0123456789abcdef0123456789abcdef"
static int g_fetches = 0;
static char g_badge_src[2048];

static const char *DEMO_SRC =
    "*> @Use(\"Whatever.Components\")\n"
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n"
    "           RETURN ( <main><Badge2 /></main> ).\n       END PROGRAM Index.\n";

/* Demos that try what a demo may not do */
#define DEMO_PAGE(fields, body) "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n" fields \
                                "       PROCEDURE DIVISION.\n" body "       END PROGRAM Index.\n"
static const char *DEMO_ENV = DEMO_PAGE("       01 WS-S PIC X(80) VALUE SPACES.\n       01 WS-H PIC X(400) VALUE SPACES.\n       01 WS-D PIC X(400) VALUE SPACES.\n",
    "           ACCEPT WS-S FROM ENVIRONMENT \"LYN_TEST_SECRET\"\n           ACCEPT WS-H FROM ENVIRONMENT \"HOME\"\n"
    "           ACCEPT WS-D FROM ENVIRONMENT \"APP_KEY\"\n"
    "           RETURN ( <p>secret=[{WS-S}] home=[{WS-H}] key=[{WS-D}]</p> ).\n");
static const char *DEMO_LOOP = DEMO_PAGE("       01 WS-N PIC 9(9) VALUE 0.\n",
    "           PERFORM UNTIL WS-N > 999999999\n               MOVE 1 TO WS-N\n           END-PERFORM\n           RETURN ( <p>never</p> ).\n");
static const char *DEMO_LOUD = DEMO_PAGE("       01 WS-N PIC 9(9) VALUE 0.\n",
    "           PERFORM 100000 TIMES\n               DISPLAY \"0123456789012345678901234567890123456789012345678901234567890123456789\"\n           END-PERFORM\n"
    "           RETURN ( <p>loud</p> ).\n");
static const char *DEMO_QUIT = DEMO_PAGE("", "           STOP RUN\n           RETURN ( <p>never</p> ).\n");
/* An error of the COBOL runtime, which ends the run: OPEN without a FILE STATUS that would say why it fails */
static const char *DEMO_CRASH =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       ENVIRONMENT DIVISION.\n       INPUT-OUTPUT SECTION.\n       FILE-CONTROL.\n"
    "           SELECT IN-FILE ASSIGN TO \"not-there.txt\" ORGANIZATION LINE SEQUENTIAL.\n"
    "       DATA DIVISION.\n       FILE SECTION.\n       FD IN-FILE.\n       01 IN-LINE PIC X(200).\n"
    "       PROCEDURE DIVISION.\n           OPEN INPUT IN-FILE\n           RETURN ( <p>never</p> ).\n       END PROGRAM Index.\n";
static const char *DEMO_THROW = DEMO_PAGE("", "           CALL \"LYN-RPC-THROW\" USING \"the demo's own error\"\n           RETURN ( <p>never</p> ).\n");
/* Other programs: by the library's CALL "SYSTEM", and by a name that is only known when it runs (any C function is one) */
#define LEFT_BEHIND TMP "/demo-was-here.txt"
static const char *DEMO_SYSTEM = DEMO_PAGE("       01 WS-C PIC X(200) VALUE SPACES.\n",
    "           MOVE \"echo x > @HERE@/" LEFT_BEHIND "\" TO WS-C\n           CALL \"SYSTEM\" USING WS-C\n           RETURN ( <p>went on</p> ).\n");
static const char *DEMO_CALLED = DEMO_PAGE("       01 WS-N PIC X(20) VALUE \"system\".\n       01 WS-C PIC X(200) VALUE SPACES.\n",
    "           STRING \"echo x > @HERE@/" LEFT_BEHIND "\" DELIMITED BY SIZE X\"00\" DELIMITED BY SIZE INTO WS-C\n"
    "           CALL WS-N USING WS-C\n           RETURN ( <p>went on</p> ).\n");
/* Files: the app's .env, and one of its own making */
static const char *DEMO_FILES =
    "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       ENVIRONMENT DIVISION.\n       INPUT-OUTPUT SECTION.\n       FILE-CONTROL.\n"
    "           SELECT ENV-FILE ASSIGN TO WS-IN ORGANIZATION LINE SEQUENTIAL FILE STATUS WS-S1.\n"
    "           SELECT OUT-FILE ASSIGN TO WS-OUT ORGANIZATION LINE SEQUENTIAL FILE STATUS WS-S2.\n"
    "       DATA DIVISION.\n       FILE SECTION.\n       FD ENV-FILE.\n       01 ENV-LINE PIC X(200).\n       FD OUT-FILE.\n       01 OUT-LINE PIC X(200).\n"
    "       WORKING-STORAGE SECTION.\n       01 WS-IN PIC X(200) VALUE \"@HERE@/" TMP "/app/.env\".\n       01 WS-OUT PIC X(200) VALUE \"@HERE@/" LEFT_BEHIND "\".\n"
    "       01 WS-S1 PIC X(2) VALUE SPACES.\n       01 WS-S2 PIC X(2) VALUE SPACES.\n       01 WS-GOT PIC X(200) VALUE \"nothing\".\n"
    "       PROCEDURE DIVISION.\n           OPEN INPUT ENV-FILE\n           IF WS-S1 = \"00\"\n               READ ENV-FILE INTO WS-GOT\n           END-IF\n"
    "           OPEN OUTPUT OUT-FILE\n           IF WS-S2 = \"00\"\n               MOVE \"x\" TO OUT-LINE\n               WRITE OUT-LINE\n           END-IF\n"
    "           RETURN ( <p>in=[{WS-S1}] out=[{WS-S2}] got=[{WS-GOT}]</p> ).\n       END PROGRAM Index.\n";
/* The app's own files as copybooks: by a whole path, and by a way out of the demo's folder */
static const char *DEMO_COPY = DEMO_PAGE("       COPY \"@HERE@/" TMP "/app/private.cpy\".\n", "           RETURN ( <p>{WS-PRIVATE}</p> ).\n");
static const char *DEMO_COPY_UP = DEMO_PAGE("       COPY \"../../../../../private.cpy\".\n", "           RETURN ( <p>{WS-PRIVATE}</p> ).\n");

static int g_asked; /* how often for the newest commit of t/reg */

static int fake_fetch(const char *url, LynBuf *out) {
    if (strcmp(url, "https://api.github.com/repos/t/reg/commits/main") == 0) __atomic_add_fetch(&g_asked, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&g_fetches, 1, __ATOMIC_SEQ_CST);
    if (strstr(url, "/repos/t/slow/")) { /* GitHub taking its time */
        struct timespec slow = {1, 500000000L};
        nanosleep(&slow, NULL);
        lynbuf_puts(out, "{}");
        return 404;
    }
    struct { const char *url; int status; const char *body; } T[] = {
        {"https://api.github.com/repos/t/reg/commits/main", 200, "{\"sha\":\"" SHA "\"}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/registry.json", 200,
         "{\"components\":[{\"name\":\"Badge2\",\"file\":\"/Badge2.lyncb\",\"category\":\"UI\",\"tags\":[\"Small\", 5],\"version\":\"1.2.0\","
         "\"contributor\":{\"name\":\"Z\",\"website\":\"javascript:alert(1)\",\"date\":\"2026-01-01\"},\"demo\":\"demo/Index.lyncb\",\"docs\":\"../evil.md\","
         "\"image\":\"shot.png\"},{\"file\":\"../bad.lyncb\"},{\"file\":\"x.exe\"},{\"name\":\"Chip\",\"file\":\"Chip.lyn-ui.json\",\"website\":\"https://chip.example\"}]}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Badge2.lyncb", 200, g_badge_src},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Index.lyncb", 200, DEMO_SRC},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Broken.lyncb", 200, "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       PROCEDURE DIVISION.\n           RETURN ( <p>x</b> ).\n       END PROGRAM Index.\n"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Env.lyncb", 200, DEMO_ENV},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Loop.lyncb", 200, DEMO_LOOP},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Torn.lcob", 200, "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Torn.\n       PROCEDURE DIVISION.\n           MOVE 1 TO WS-TORN\n"
         "           RETURN ( <p>x</p> ).\n       END PROGRAM Torn.\n"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Loud.lyncb", 200, DEMO_LOUD},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Quit.lyncb", 200, DEMO_QUIT},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Crash.lyncb", 200, DEMO_CRASH},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Throw.lyncb", 200, DEMO_THROW},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/System.lyncb", 200, DEMO_SYSTEM},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Called.lyncb", 200, DEMO_CALLED},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Files.lyncb", 200, DEMO_FILES},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Copy.lyncb", 200, DEMO_COPY},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/CopyUp.lyncb", 200, DEMO_COPY_UP},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/demo/Plain.lyncb", 200, DEMO_PAGE("", "           RETURN ( <p>plain</p> ).\n")},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/README.md", 200, "# Badge2\n"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Chip.lyn-ui.json", 200, "{\"schema\":\"lyn-ui/v1\",\"name\":\"Chip\",\"source\":\"       IDENTIFICATION DIVISION.\\n       PROGRAM-ID. Chip.\\n       PROCEDURE DIVISION.\\n           RETURN ( <b>chip</b> ).\\n       END PROGRAM Chip.\\n\"}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Junk.lyn-ui.json", 200, "not a bundle"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Flaky.lyncb", 503, "busy"},
        {"https://api.github.com/repos/t/reg/contents/Flaky.lyncb?ref=" SHA, 200, "{\"content\":\"ICAgICAgIElERU5USUZJQ0FUSU9OIERJVklTSU9OLgogICAgICAgUFJPR1JB\\nTS1JRC4gRmxha3kuCiAgICAgICBQUk9DRURVUkUgRElWSVNJT04uCiAgICAg\\nICAgICAgUkVUVVJOICggPGk+ZjwvaT4gKS4KICAgICAgIEVORCBQUk9HUkFN\\nIEZsYWt5Lgo=\\n\"}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/Gone.lyncb", 503, "busy"},
        {"https://api.github.com/repos/t/reg/contents/Gone.lyncb?ref=" SHA, 404, "{}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA "/My%20Comp%23.lyncb", 200, "x"},
        {"https://api.github.com/repos/t/reg/commits/" SHA2, 200, "{\"sha\":\"" SHA2 "\"}"},
        {"https://raw.githubusercontent.com/t/reg/" SHA2 "/Badge2.lyncb", 200, COMP_SRC},
        {"https://api.github.com/repos/t/tree/commits/main", 200, "{\"sha\":\"" SHA "\"}"},
        {"https://raw.githubusercontent.com/t/tree/" SHA "/registry.json", 404, "404: Not Found"},
        {"https://api.github.com/repos/t/tree/git/trees/" SHA "?recursive=1", 200,
         "{\"tree\":[{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/component/FancyInput.lyncb\"},"
         "{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/demo/Demo.lyncb\"},{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/docs/README.md\"},"
         "{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/faq/FAQ.md\"},{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/preview/shot.png\"},"
         "{\"type\":\"blob\",\"path\":\"components/forms/fancy-input/preview/notes.txt\"},{\"type\":\"blob\",\"path\":\"Chip/component/Chip.lyn-ui.json\"},"
         "{\"type\":\"blob\",\"path\":\"Docs-Only/docs/README.md\"},{\"type\":\"blob\",\"path\":\"misc/lone.lyncb\"},{\"type\":\"tree\",\"path\":\"misc\"},"
         "{\"type\":\"blob\",\"path\":\"README.md\"},{\"type\":\"blob\",\"path\":\"../up/component/X.lyncb\"},{\"type\":\"blob\",\"path\":\"Top.lyncb\"},"
         "{\"type\":\"blob\",\"path\":\"Slab/component/Slab.lcob\"},{\"type\":\"blob\",\"path\":\"Slab/demo/Demo.lcob\"},{\"type\":\"blob\",\"path\":\"misc/solo.lcob\"},"
         "{\"type\":\"blob\",\"path\":\"misc/not.lcob.txt\"}]}"},
        {"https://api.github.com/repos/t/empty-tree/commits/main", 200, "{\"sha\":\"" SHA "\"}"},
        {"https://raw.githubusercontent.com/t/empty-tree/" SHA "/registry.json", 200, "\"just a string\""},
        {"https://api.github.com/repos/t/empty-tree/git/trees/" SHA "?recursive=1", 409, "{\"message\":\"Git Repository is empty.\"}"},
        {"https://api.github.com/repos/t/no-tree/commits/main", 200, "{\"sha\":\"" SHA "\"}"},
        {"https://raw.githubusercontent.com/t/no-tree/" SHA "/registry.json", 404, ""},
        {"https://api.github.com/repos/t/no-tree/git/trees/" SHA "?recursive=1", 500, "oops"},
        {"https://api.github.com/repos/t/none/commits/main", 404, "{\"message\":\"Not Found\"}"},
        {"https://api.github.com/repos/t/limit/commits/main", 403, "{\"message\":\"API rate limit exceeded\"}"},
        {"https://api.github.com/repos/t/junk/commits/main", 200, "<html>not json</html>"},
        {"https://api.github.com/repos/t/badsha/commits/main", 200, "{\"sha\":\"xyz\"}"},
        {"https://api.github.com/repos/t/moved/commits/main", 301, ""},
        {"https://api.github.com/repos/t/down/commits/main", 0, ""},
        {"https://api.github.com/repos/t/busy/commits/main", 502, ""},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        if (strcmp(url, T[i].url) != 0) continue;
        char here[PATH_MAX]; /* whole paths: the demo's process has another working folder */
        if (!getcwd(here, sizeof(here))) return 0;
        for (const char *p = T[i].body, *at; *p; p = at + 6) {
            at = strstr(p, "@HERE@");
            if (!at) { lynbuf_puts(out, p); break; }
            lynbuf_append(out, p, (size_t)(at - p));
            lynbuf_puts(out, here);
        }
        return T[i].status;
    }
    return 404;
}

/* What every answer of ui/remote/demo carries, errors too */
static bool demo_headers_ok(const R *r) {
    return strcmp(hdr(r, "Content-Security-Policy"), "sandbox allow-scripts; frame-ancestors 'self'; form-action 'none'; base-uri 'none'") == 0 &&
           strcmp(hdr(r, "X-Frame-Options"), "SAMEORIGIN") == 0 && strcmp(hdr(r, "Referrer-Policy"), "no-referrer") == 0 &&
           strcmp(hdr(r, "X-Content-Type-Options"), "nosniff") == 0 && strcmp(hdr(r, "Cache-Control"), "no-store") == 0;
}

static R demo_of(LynApp *app, const char *demo) {
    char url[300];
    snprintf(url, sizeof(url), "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=Badge2.lyncb&demo=%s", demo);
    return go(app, "GET", url, NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"));
}

static void test_demos(LynApp *app) {
    R r = demo_of(app, "demo/Index.lyncb");
    CHECK(r.status == 200 && strstr(r.body, "badge2") && strstr(r.body, "padding:16px") && demo_headers_ok(&r),
          "ui/remote/demo: the component drawn by its demo page, for a sandboxed frame: %d %.300s", r.status, r.body);
    done(&r);
    /* the process gets none of this one's environment, and a home of its own */
    setenv("LYN_TEST_SECRET", "s3cret-of-the-app", 1);
    setenv("APP_KEY", "the-app-key-of-this-process", 1);
    r = demo_of(app, "demo/Env.lyncb");
    CHECK(r.status == 200 && strstr(r.body, "secret=[]") && strstr(r.body, "key=[]") && !strstr(r.body, "s3cret") && !strstr(r.body, "the-app-key") &&
          strstr(r.body, "studio-demos/StudioDemo") && strstr(r.body, "/tmp]"), "a demo sees no secret of the app, and its own home: %.400s", r.body);
    done(&r);
    unsetenv("LYN_TEST_SECRET");
    unsetenv("APP_KEY");
    r = demo_of(app, "demo/Broken.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "doesn't compile") && demo_headers_ok(&r), "a demo that doesn't compile: 500, with why: %.200s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=Torn.lcob&demo=demo/Plain.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"));
    CHECK(r.status == 500 && strstr(r.body, "ui/components/Torn.lcob:") && strstr(r.body, "WS-TORN"), "a mistake in the component names its own file: %.900s", r.body);
    done(&r);
    /* the end of the COBOL run is the end of the demo's process, not of the server */
    r = demo_of(app, "demo/Quit.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "doesn't compile") && strstr(r.body, "STOP ends the whole server") && demo_headers_ok(&r), "a demo with STOP RUN: refused: %.300s", r.body);
    done(&r);
    r = demo_of(app, "demo/Crash.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "ended before its page was done") && strstr(r.body, "not-there.txt") && demo_headers_ok(&r), "a demo with an error of the COBOL runtime: 500, with its reason: %.300s", r.body);
    done(&r);
    r = demo_of(app, "demo/Throw.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "stopped with an error") && strstr(r.body, "the demo's own error"), "a demo that throws: 500: %.300s", r.body);
    done(&r);
    /* what it may not do */
    unlink(LEFT_BEHIND);
    put(TMP "/app/private.cpy", "       01 WS-PRIVATE PIC X(40) VALUE \"the-app-keeps-this\".\n");
    r = demo_of(app, "demo/System.lyncb");
    CHECK(!exists(LEFT_BEHIND), "a demo with CALL \"SYSTEM\": no program is started (%d %.200s)", r.status, r.body);
    done(&r);
    r = demo_of(app, "demo/Called.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "CALL takes the name of the program in quotes") && !exists(LEFT_BEHIND), "a CALL by a computed name: refused (%d %.200s)", r.status, r.body);
    done(&r);
    r = demo_of(app, "demo/Files.lyncb");
    CHECK(r.status == 200 && !strstr(r.body, "in=[00]") && !strstr(r.body, "out=[00]") && strstr(r.body, "got=[nothing]") && !exists(LEFT_BEHIND),
          "SELECT ... ASSIGN: neither the app's .env is read nor a file made: %.500s", strstr(r.body, "in=[") ? strstr(r.body, "in=[") : r.body);
    done(&r);
    r = demo_of(app, "demo/Copy.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "doesn't compile") && !strstr(r.body, "the-app-keeps-this"), "COPY of a file of the app by its path: %.300s", r.body);
    done(&r);
    r = demo_of(app, "demo/CopyUp.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "doesn't compile") && !strstr(r.body, "the-app-keeps-this"), "COPY up and out of its folder: %.300s", r.body);
    done(&r);
    /* the compiler reads nothing of the app either, whatever it is told: here it is a program that tries */
    char here[PATH_MAX], tries[PATH_MAX * 2 + 200];
    CHECK(getcwd(here, sizeof(here)) != NULL, "a folder");
    snprintf(tries, sizeof(tries), "#!/bin/sh\necho 'x.cob:1: error: it ran' >&2\ncat '%s/" TMP "/app/private.cpy' >&2\nexit 1\n", here);
    put(TMP "/bin/cobc", tries);
    chmod(TMP "/bin/cobc", 0755);
    snprintf(tries, sizeof(tries), "%s/" TMP "/bin/cobc", here);
    setenv("COBC", tries, 1);
    r = demo_of(app, "demo/Plain.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "it ran") && !strstr(r.body, "the-app-keeps-this"), "a compiler that wants to read a file of the app: %d %.500s", r.status, r.body);
    done(&r);
    unsetenv("COBC");
    rm_rf(TMP "/bin");
    unlink(TMP "/app/private.cpy");
    r = demo_of(app, "demo/Loud.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "more than 4 MB") && r.len < 20000, "a demo that prints 7 MB: stopped: %.200s", r.body);
    done(&r);
    time_t t0 = time(NULL);
    r = demo_of(app, "demo/Loop.lyncb");
    CHECK(r.status == 500 && strstr(r.body, "took too long") && time(NULL) - t0 < 60, "a demo that never ends: stopped after its time (%lds): %.200s", (long)(time(NULL) - t0), r.body);
    done(&r);
    /* the server's own state is untouched: the app still answers */
    CHECK(status_of(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL) == 200, "the app goes on after all of these");
    /* one run of a demo at a time: two at once both get the page (the second waits, then finds it compiled) */
    Job j[2] = {{app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=Badge2.lyncb&demo=demo/Index.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"), 0, NULL},
                {app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=Badge2.lyncb&demo=demo/Index.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"), 0, NULL}};
    at_once(j, 2);
    CHECK(j[0].out && j[1].out && strstr(j[0].out, "badge2") && strstr(j[1].out, "badge2"), "the same demo twice at once: both drawn");
    jobs_free(j, 2);
    /* the folder stays as it was made: nothing is left behind but the demos and what they are built with */
    char lockp[PATH_MAX];
    snprintf(lockp, sizeof(lockp), "%s/studio-demos", app->paths->cache);
    /* a demo nobody looked at for a day is removed when another is drawn */
    char old_demo[PATH_MAX];
    snprintf(old_demo, sizeof(old_demo), "%s/StudioDemo000000000000", lockp);
    mkdir(old_demo, 0755);
    char inside[PATH_MAX + 20];
    snprintf(inside, sizeof(inside), "%s/x.txt", old_demo);
    put(inside, "old");
    struct timespec ts[2] = {{time(NULL) - 2 * 86400, 0}, {time(NULL) - 2 * 86400, 0}};
    utimensat(AT_FDCWD, old_demo, ts, AT_SYMLINK_NOFOLLOW);
    r = demo_of(app, "demo/Index.lyncb");
    CHECK(r.status == 200 && !exists(old_demo), "a demo older than a day: removed");
    done(&r);
    r = demo_of(app, "Missing.lyncb");
    CHECK(r.status == 500 && demo_headers_ok(&r), "a demo that isn't there: 500, the same headers");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=Badge2.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"));
    CHECK(r.status == 400 && strstr(r.body, "Both file and demo") && demo_headers_ok(&r), "without a demo: 400");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=bad&file=a.lyncb&demo=b.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"));
    CHECK(r.status == 400 && strstr(r.body, "Invalid repository"), "a bad repository name: 400");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/demo?repo=t/reg&file=..%2Fx.lyncb&demo=demo/Index.lyncb", NULL, NULL, HDR("Sec-Fetch-Site", "same-origin"));
    CHECK(r.status >= 400 && demo_headers_ok(&r), "a component file that leads out: refused (%d)", r.status);
    done(&r);
}

static void test_studio_remote(LynApp *app) {
    printf("[12] Studio: the Online Explorer\n");
    snprintf(g_badge_src, sizeof(g_badge_src), "%s", COMP_SRC);
    lyn_remote_set_fetcher(fake_fetch);
    rm_rf(TMP "/app/.lyn-cache/remote-ui-x");
    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -f %s/app/.lyn-cache/remote-ui-*.json", TMP);
    if (system(cmd) != 0) fprintf(stderr, "can't clear the cache\n");

    /* GitHub taking seconds keeps nobody else waiting: the app answers meanwhile */
    {
        Job slow = {app, "GET", "/_lyn/studio/api/ui/remote?repo=t/slow&refresh=1", NULL, NULL, STUDIO, 0, NULL};
        pthread_t th;
        struct timespec t0, t1, t2, little = {0, 200000000L};
        clock_gettime(CLOCK_MONOTONIC, &t0);
        pthread_create(&th, NULL, job_run, &slow);
        nanosleep(&little, NULL);
        R page = go(app, "GET", "/", NULL, NULL, NULL);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        pthread_join(th, NULL);
        clock_gettime(CLOCK_MONOTONIC, &t2);
        double page_ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6, all_ms = (t2.tv_sec - t0.tv_sec) * 1e3 + (t2.tv_nsec - t0.tv_nsec) / 1e6;
        CHECK(page.status == 200 && page_ms < 1200 && all_ms >= 1500 && slow.status == 200, "a page while ui/remote waits for GitHub: %.0f ms (the listing %.0f ms, %d)",
              page_ms, all_ms, slow.status);
        done(&page);
        free(slow.out);
    }

    /* registry.json */
    g_fetches = 0;
    R r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/reg", NULL, NULL, STUDIO);
    const LynVal *items = lyn_obj_get(r.json, "items"), *b2 = find_by(items, "name", "Badge2"), *chip = find_by(items, "name", "Chip");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "source", ""), "registry.json") == 0 && strcmp(lyn_obj_get_str(r.json, "commit", ""), SHA) == 0 &&
          strcmp(lyn_obj_get_str(r.json, "branch", ""), "main") == 0 && lyn_arr_len(items) == 2 && !lyn_obj_get_bool(r.json, "cached", true) &&
          strcmp(lyn_obj_get_str(r.json, "componentsDir", ""), "ui/components") == 0, "ui/remote from registry.json: %.400s", r.body);
    CHECK(b2 && strcmp(lyn_obj_get_str(b2, "file", ""), "Badge2.lyncb") == 0 && strcmp(lyn_obj_get_str(b2, "version", ""), "1.2.0") == 0 &&
          lyn_obj_get(b2, "website")->type == LYN_NULL && lyn_obj_get(b2, "docs")->type == LYN_NULL &&
          strcmp(lyn_obj_get_str(b2, "demo", ""), "demo/Index.lyncb") == 0 && strcmp(lyn_obj_get_str(b2, "image", ""), "shot.png") == 0 &&
          !lyn_obj_get_bool(b2, "installed", true), "an entry: no javascript: website, no ../ docs: %s", b2 ? lyn_json_stringify(b2) : "");
    CHECK(chip && strcmp(lyn_obj_get_str(chip, "website", ""), "https://chip.example") == 0, "a bundle entry with its website");
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "categories")) == 2 && lyn_arr_len(lyn_obj_get(r.json, "tags")) == 2, "categories and tags: %s / %s",
          lyn_json_stringify(lyn_obj_get(r.json, "categories")), lyn_json_stringify(lyn_obj_get(r.json, "tags")));
    done(&r);
    int before = g_fetches;
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/reg&branch=main", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "cached", false) && g_fetches == before, "again: from the cache, nothing fetched");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/reg&refresh=1", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "cached", true) && g_fetches > before, "refresh=1: fetched again");
    done(&r);
    /* a cache file that was cut short or is something else: fetched again, and written again */
    char key_hex[65], cache_file[PATH_MAX];
    lyn_sha256_hex((const uint8_t *)"t/reg@main", 10, key_hex);
    snprintf(cache_file, sizeof(cache_file), TMP "/app/.lyn-cache/remote-ui-%s.json", key_hex);
    static const char *const SPOILED[] = {"{\"items\":[", "{\"repo\":\"t/reg\"}", "", NULL};
    for (int i = 0; SPOILED[i]; i++) {
        CHECK(exists(cache_file), "the cache file is there");
        put(cache_file, SPOILED[i]);
        before = g_fetches;
        r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/reg", NULL, NULL, STUDIO);
        CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "cached", true) && g_fetches > before && lyn_arr_len(lyn_obj_get(r.json, "items")) == 2,
              "a spoiled cache file (%s): fetched again", SPOILED[i]);
        done(&r);
    }
    CHECK(status_of(app, "GET", "/_lyn/studio/api/ui/nope", NULL, NULL, STUDIO) == 404, "ui/<unknown>: 404");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/nope", "{}", NULL, STUDIO) == 404, "ui/remote/<unknown>: 404");

    /* the folders of the tree when there is no registry.json */
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/tree", NULL, NULL, STUDIO);
    items = lyn_obj_get(r.json, "items");
    const LynVal *fancy = find_by(items, "name", "fancy-input"), *tchip = find_by(items, "name", "Chip"), *lone = find_by(items, "name", "lone"), *top = find_by(items, "name", "Top");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "source", ""), "github-tree") == 0 && lyn_arr_len(items) == 6, "ui/remote from the tree: %.600s", r.body);
    CHECK(fancy && strcmp(lyn_obj_get_str(fancy, "category", ""), "Forms") == 0 && strcmp(lyn_obj_get_str(fancy, "demo", ""), "components/forms/fancy-input/demo/Demo.lyncb") == 0 &&
          strcmp(lyn_obj_get_str(fancy, "docs", ""), "components/forms/fancy-input/docs/README.md") == 0 && strcmp(lyn_obj_get_str(fancy, "faq", ""), "components/forms/fancy-input/faq/FAQ.md") == 0 &&
          strcmp(lyn_obj_get_str(fancy, "image", ""), "components/forms/fancy-input/preview/shot.png") == 0, "components/<Category>/<Name>/<part>: %s", fancy ? lyn_json_stringify(fancy) : "");
    CHECK(tchip && strstr(lyn_json_stringify(lyn_obj_get(tchip, "tags")), "bundle") && lone && strcmp(lyn_obj_get_str(lone, "category", ""), "Misc") == 0 && top &&
          strcmp(lyn_obj_get_str(top, "category", ""), "General") == 0, "<Name>/component/ and files of their own");
    const LynVal *slab = find_by(items, "name", "Slab"), *solo = find_by(items, "name", "solo");
    CHECK(slab && strcmp(lyn_obj_get_str(slab, "file", ""), "Slab/component/Slab.lcob") == 0 && strcmp(lyn_obj_get_str(slab, "demo", ""), "Slab/demo/Demo.lcob") == 0 &&
          solo && strcmp(lyn_obj_get_str(solo, "file", ""), "misc/solo.lcob") == 0, "and those in .lcob files");
    CHECK(!find_by(items, "name", "Docs-Only") && !strstr(r.body, "../up"), "a folder without a component, a path with ..: left out");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/empty-tree", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "empty", false) && strcmp(lyn_obj_get_str(r.json, "source", ""), "github") == 0, "a registry.json of junk, an empty repository: empty: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/none", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "empty", false) && lyn_obj_get(r.json, "commit")->type == LYN_NULL, "a repository that isn't there: empty");
    done(&r);
    /* GitHub says no, or junk, or nothing */
    struct { const char *repo; const char *why; } FAIL[] = {
        {"t/limit", "HTTP 403"}, {"t/junk", "HTTP 200"}, {"t/badsha", "HTTP 200"}, {"t/moved", "has moved"}, {"t/down", "HTTP 0"}, {"t/busy", "HTTP 502"}, {"t/no-tree", "HTTP 500"},
    };
    for (size_t i = 0; i < sizeof(FAIL) / sizeof(FAIL[0]); i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/studio/api/ui/remote?repo=%s", FAIL[i].repo);
        r = go(app, "GET", url, NULL, NULL, STUDIO);
        CHECK(r.status == 502 && strstr(err_of(&r), FAIL[i].why), "%s: 502 (%s)", FAIL[i].repo, r.body);
        done(&r);
    }
    static const char *const BADREPO[] = {"repo=nope", "repo=a/b/c", "repo=/b", "repo=a/", "repo=a%20b/c", "repo=a/b&branch=..%2Fx", "repo=a/b&branch=a%20b",
                                          "repo=a/b&branch=x;rm", NULL};
    for (int i = 0; BADREPO[i]; i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/studio/api/ui/remote?%s", BADREPO[i]);
        CHECK(status_of(app, "GET", url, NULL, NULL, STUDIO) == 422, "ui/remote?%s: 422", BADREPO[i]);
    }
    r = go(app, "GET", "/_lyn/studio/api/ui/remote", NULL, NULL, STUDIO);
    CHECK(strcmp(lyn_obj_get_str(r.json, "repo", ""), "lynjsx/cobol-components") == 0, "the default repository: %s", r.body);
    done(&r);

    /* preview */
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Badge2.lyncb", NULL, NULL, STUDIO);
    char hex[65];
    lyn_sha256_hex((const uint8_t *)COMP_SRC, strlen(COMP_SRC), hex);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "kind", ""), "lyn") == 0 && strcmp(lyn_obj_get_str(r.json, "source", ""), COMP_SRC) == 0 &&
          strcmp(lyn_obj_get_str(r.json, "sha256", ""), hex) == 0 && strcmp(lyn_obj_get_str(r.json, "commit", ""), SHA) == 0 &&
          strstr(lyn_obj_get_str(r.json, "url", ""), "raw.githubusercontent.com/t/reg/" SHA "/Badge2.lyncb"), "preview of a component: source, sha256, commit");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=README.md", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "kind", ""), "markdown") == 0, "preview of docs");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Chip.lyn-ui.json", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "kind", ""), "bundle") == 0 && lyn_obj_get(r.json, "bundle")->type == LYN_OBJ &&
          strstr(lyn_obj_get_str(r.json, "source", ""), "PROGRAM-ID. Chip."), "preview of a bundle");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Junk.lyn-ui.json", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && lyn_obj_get(r.json, "bundle")->type == LYN_NULL && strcmp(lyn_obj_get_str(r.json, "source", ""), "not a bundle") == 0, "a bundle that isn't JSON: shown as text");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Flaky.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 200 && strstr(lyn_obj_get_str(r.json, "source", ""), "PROGRAM-ID. Flaky."), "the CDN says 503: the contents API has it: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Gone.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 502 && strstr(err_of(&r), "HTTP 503"), "the CDN says 503 and the API 404: 502");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Missing.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 502 && strstr(err_of(&r), "HTTP 404"), "a file that isn't there: 502");
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=My%20Comp%23.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 200, "a file name with a space and # is encoded in the URL: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/none&file=Badge2.lyncb", NULL, NULL, STUDIO);
    CHECK(r.status == 502 && strstr(err_of(&r), "has no branch or commit"), "preview in a repository that isn't there: %s", r.body);
    done(&r);
    static const char *const BADFILE[] = {"file=../x.lyncb", "file=a\\b.lyncb", "file=x.exe", "file=%2Fetc%2Fpasswd", NULL};
    for (int i = 0; BADFILE[i]; i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/studio/api/ui/remote/preview?repo=t/reg&%s", BADFILE[i]);
        r = go(app, "GET", url, NULL, NULL, STUDIO);
        CHECK(r.status == 502 && strstr(err_of(&r), "Invalid remote component file path"), "preview %s: refused (%s)", BADFILE[i], r.body);
        done(&r);
    }
    CHECK(status_of(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=t/reg", NULL, NULL, STUDIO) == 400, "preview without a file");
    CHECK(status_of(app, "GET", "/_lyn/studio/api/ui/remote/preview?repo=bad&file=a.lyncb", NULL, NULL, STUDIO) == 422, "preview in a bad repository name");

    /* install, the lock file, a changed download */
    static const char *const NOFILE[] = {"{}", "{\"file\":\"\"}", NULL};
    for (int i = 0; NOFILE[i]; i++) CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/install", NOFILE[i], NULL, STUDIO) == 400, "remote install with %s: 400", NOFILE[i]);
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"x\",\"file\":\"a.lyncb\"}", NULL, STUDIO) == 422, "remote install from a bad repository name");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"README.md\"}", NULL, STUDIO) == 422, "remote install of docs: 422");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Missing.lyncb\"}", NULL, STUDIO) == 502, "remote install of a file that isn't there: 502");
    Job j[2] = {{app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"/Badge2.lyncb\"}", NULL, STUDIO, 0, NULL},
                {app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"/Badge2.lyncb\"}", NULL, STUDIO, 0, NULL}};
    at_once(j, 2);
    CHECK((j[0].status == 200) != (j[1].status == 200) && (j[0].status == 409 || j[1].status == 409), "remote install twice at once: one installs (%d %s | %d %s)", j[0].status, j[0].out, j[1].status, j[1].out);
    jobs_free(j, 2);
    char *lock = slurp(TMP "/app/lyn-ui.lock.json");
    LynVal *lj = lock ? json_of(lock) : NULL;
    const LynVal *entry = lyn_obj_get(lyn_obj_get(lj, "components"), "ui/components/Badge2.lyncb");
    CHECK(entry && strcmp(lyn_obj_get_str(entry, "commit", ""), SHA) == 0 && strcmp(lyn_obj_get_str(entry, "sourceSha256", ""), hex) == 0 &&
          strcmp(lyn_obj_get_str(entry, "file", ""), "Badge2.lyncb") == 0 && *lyn_obj_get_str(entry, "installedAt", ""), "lyn-ui.lock.json has the commit and sha256: %s", lock ? lock : "");
    lyn_free(lj);
    free(lock);
    r = go(app, "GET", "/_lyn/studio/api/ui/remote?repo=t/reg", NULL, NULL, STUDIO);
    CHECK(lyn_obj_get_bool(find_by(lyn_obj_get(r.json, "items"), "name", "Badge2"), "installed", false), "the list says installed");
    done(&r);
    /* the same commit, but the file came changed: 409, nothing written */
    snprintf(g_badge_src, sizeof(g_badge_src), "%s*> changed on the way\n", COMP_SRC);
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Badge2.lyncb\",\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 409 && strstr(err_of(&r), "doesn't match the sha256"), "a download that doesn't match the lock: 409: %s", r.body);
    done(&r);
    char *now = slurp(TMP "/app/ui/components/Badge2.lyncb");
    CHECK(now && !strstr(now, "changed on the way"), "and the file wasn't touched");
    free(now);
    snprintf(g_badge_src, sizeof(g_badge_src), "%s", COMP_SRC);
    /* a commit given: that one, not the branch's */
    /* a malformed commit id is refused, never replaced by the branch's newest code (correction 23) */
    static const char *const BAD_COMMIT[] = {"\"abc\"", "\"" SHA2 "x\"", "\"g" SHA2 "\"", "5", "[\"" SHA2 "\"]", "true", "\"../" SHA2 "\"", NULL};
    for (int i = 0; BAD_COMMIT[i]; i++) {
        char b[300];
        snprintf(b, sizeof(b), "{\"repo\":\"t/reg\",\"file\":\"Badge2.lyncb\",\"commit\":%s,\"force\":true}", BAD_COMMIT[i]);
        r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", b, NULL, STUDIO);
        CHECK(r.status == 422 && strstr(err_of(&r), "\"commit\" has to be "), "commit %s: 422: %s", BAD_COMMIT[i], r.body);
        done(&r);
    }
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Badge2.lyncb\",\"commit\":\"" SHA2 "\",\"force\":1}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "commit", ""), SHA2) == 0, "a commit given: installed from it: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Chip.lyn-ui.json\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "path", ""), "ui/components/Chip.lyncb") == 0, "a bundle: installed under its name: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Junk.lyn-ui.json\"}", NULL, STUDIO);
    CHECK(r.status == 422, "a bundle that isn't one: 422");
    done(&r);
    /* a lock file of junk is started again */
    put(TMP "/app/lyn-ui.lock.json", "[junk");
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Chip.lyn-ui.json\",\"force\":true}", NULL, STUDIO);
    lock = slurp(TMP "/app/lyn-ui.lock.json");
    CHECK(r.status == 200 && lock && strstr(lock, "\"components\""), "a broken lock file: written anew");
    free(lock);
    done(&r);
    put(TMP "/app/lyn-ui.lock.json", "{\"components\": 5}");
    CHECK(status_of(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Chip.lyn-ui.json\",\"force\":true}", NULL, STUDIO) == 200, "components of the wrong type");
    /* the lock file can't be written */
    mkdir(TMP "/app/lyn-ui.lock.json.d", 0755);
    unlink(TMP "/app/lyn-ui.lock.json");
    mkdir(TMP "/app/lyn-ui.lock.json", 0755);
    r = go(app, "POST", "/_lyn/studio/api/ui/remote/install", "{\"repo\":\"t/reg\",\"file\":\"Chip.lyn-ui.json\",\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 500 && strstr(err_of(&r), "could not write"), "the lock file can't be written: 500: %s", r.body);
    done(&r);
    rmdir(TMP "/app/lyn-ui.lock.json");
    rmdir(TMP "/app/lyn-ui.lock.json.d");

    /* the demo, drawn by a process of its own for Studio's sandboxed frame */
    test_demos(app);
    unlink(TMP "/app/ui/components/Badge2.lyncb");
    unlink(TMP "/app/ui/components/Chip.lyncb");
    unlink(TMP "/app/lyn-ui.lock.json");

    /* the newest commit of a branch is remembered for a minute, and then asked for again */
    static const char PREVIEW[] = "/_lyn/studio/api/ui/remote/preview?repo=t/reg&file=Badge2.lyncb";
    r = go(app, "GET", PREVIEW, NULL, NULL, STUDIO);
    done(&r);
    int asked[3];
    for (int i = 0; i < 3; i++) {
        if (i == 1) g_later = 61;
        r = go(app, "GET", PREVIEW, NULL, NULL, STUDIO);
        asked[i] = g_asked;
        done(&r);
    }
    g_later = 0;
    CHECK(asked[0] > 0 && asked[1] == asked[0] + 1 && asked[2] == asked[1], "a minute later the branch's commit is asked for again, once: %d, %d, %d", asked[0], asked[1], asked[2]);
    lyn_remote_set_fetcher(NULL);
}

/* =========================================================================
 * The Admin Console
 * ========================================================================= */

#define ADMIN_IP(ip) HDR("X-Lyn-Admin", "1", "_ip", ip)

static R dev_login(LynApp *app, const char *id_json) {
    char body[120];
    snprintf(body, sizeof(body), "{\"id\":%s}", id_json);
    return go(app, "POST", "/_lyn/admin/api/dev-login", body, NULL, ADMIN);
}

static void test_admin_guards(LynApp *app) {
    printf("[13] Admin: guards and sign-in pages\n");
    /* development, no settings: this computer, at a local name */
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "evil.example")) == 403, "another host name (DNS rebinding)");
    R r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("Host", "evil.example:80", "X-Lyn-Admin", "1"));
    CHECK(r.status == 403 && strstr(err_of(&r), "LYN_ADMIN_HOSTS=evil.example"), "says how to allow it: %s", r.body);
    done(&r);
    setenv("LYN_ADMIN_HOSTS", "evil.example", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "evil.example")) == 200, "a name of LYN_ADMIN_HOSTS");
    unsetenv("LYN_ADMIN_HOSTS");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Origin", "https://evil.example")) == 403, "another site's page");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Sec-Fetch-Site", "same-site")) == 403, "another port");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("_ip", "192.168.1.9")) == 403, "another computer");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("X-Real-IP", "192.168.1.9")) == 403, "through a proxy");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("_ip", "127.0.0.9")) == 200, "127.0.0.9 is this computer");

    /* guests: the sign-in page, 401 from the API */
    r = go(app, "GET", "/_lyn/admin", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "devAccounts"), "a guest gets the sign-in page (200, as lyn-php)");
    done(&r);
    r = go(app, "HEAD", "/_lyn/admin", NULL, NULL, NULL);
    CHECK(r.status == 200 && r.len == 0, "HEAD: no body");
    done(&r);
    static const char *const API[] = {"schema", "invoke", "docs", "rbac", "rbac/permissions", "rbac/roles", "rbac/groups", "rbac/inspect", "nope", NULL};
    for (int i = 0; API[i]; i++) {
        char url[100];
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", API[i]);
        r = go(app, "GET", url, NULL, NULL, ADMIN);
        CHECK(r.status == 401 && strcmp(err_of(&r), "Unauthenticated") == 0 && !lyn_obj_get_bool(r.json, "ok", true), "%s: 401 for a guest", API[i]);
        done(&r);
    }
    /* the API needs X-Lyn-Admin: 1 */
    r = dev_login(app, "1");
    char *cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, NULL);
    CHECK(r.status == 403 && strcmp(err_of(&r), "Missing X-Lyn-Admin header") == 0, "without X-Lyn-Admin: 403");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, HDR("X-Lyn-Admin", "yes")) == 403, "X-Lyn-Admin other than 1");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{}", NULL, NULL) == 403, "login without X-Lyn-Admin");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 200, "with it: 200");
    r = go(app, "GET", "/_lyn/admin/api/nope", NULL, cookie, ADMIN);
    CHECK(r.status == 404 && strcmp(err_of(&r), "Unknown admin API endpoint") == 0, "an unknown action: 404");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/", NULL, cookie, ADMIN) == 404, "no action: 404");
    static const char *const GETS[] = {"schema", "docs", "rbac", "rbac/inspect", NULL};
    for (int i = 0; GETS[i]; i++) {
        char url[100];
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", GETS[i]);
        r = go(app, "POST", url, "{}", cookie, ADMIN);
        CHECK(r.status == 405 && strcmp(hdr(&r, "Allow"), "GET") == 0, "%s: POST is 405 with Allow: GET", GETS[i]);
        done(&r);
    }
    static const char *const POSTS[] = {"invoke", "login", "logout", "dev-login", NULL};
    for (int i = 0; POSTS[i]; i++) {
        char url[100];
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", POSTS[i]);
        r = go(app, "GET", url, NULL, cookie, ADMIN);
        CHECK(r.status == 405 && strcmp(hdr(&r, "Allow"), "POST") == 0, "%s: GET is 405 with Allow: POST", POSTS[i]);
        done(&r);
    }
    static const char *const CHANGES[] = {"rbac/permissions", "rbac/roles", "rbac/groups", NULL};
    for (int i = 0; CHANGES[i]; i++) {
        char url[100];
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", CHANGES[i]);
        r = go(app, "GET", url, NULL, cookie, ADMIN);
        CHECK(r.status == 405 && strcmp(hdr(&r, "Allow"), "POST, DELETE") == 0, "%s: GET is 405 with Allow: POST, DELETE", CHANGES[i]);
        done(&r);
        CHECK(status_of(app, "POST", url, "{}", cookie, HDR("X-Lyn-Admin", "1", "Origin", "null")) == 403, "%s: Origin null", CHANGES[i]);
    }
    free(cookie);
}

static void test_admin_signin(LynApp *app) {
    printf("[14] Admin: sign-in, sessions, accounts that change\n");
    /* the users table: administrators sign in with their password */
    static const char *const MISSING[] = {"{}", "{\"email\":\"\",\"password\":\"x\"}", "{\"email\":\"ann@example.com\"}", "{\"email\":\"ann@example.com\",\"password\":\"\"}",
                                          "{\"email\":null,\"username\":null,\"password\":\"x\"}",
                                          "{\"email\":\"   \",\"password\":\"x\"}", "", NULL};
    for (int i = 0; MISSING[i]; i++) {
        R r = go(app, "POST", "/_lyn/admin/api/login", MISSING[i], NULL, ADMIN_IP("127.0.1.1"));
        CHECK(r.status == 422 && strstr(err_of(&r), "required"), "login with %s: 422 (%d)", MISSING[i], r.status);
        done(&r);
    }
    static const struct { const char *path, *body, *says; } ODD[] = {
        {"login", "{\"email\":\"ann@example.com\",\"password\":5}", "\"password\" has to be text"},
        {"login", "{\"email\":[1],\"password\":\"x\"}", "\"email\" has to be text or a number"},
        {"login", "{\"username\":{},\"password\":\"x\"}", "\"username\" has to be text or a number"},
        {"dev-login", "{\"id\":true}", "\"id\" has to be text or a number"},
    };
    for (size_t i = 0; i < sizeof(ODD) / sizeof(ODD[0]); i++) {
        char url[80];
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", ODD[i].path);
        R r = go(app, "POST", url, ODD[i].body, NULL, ADMIN_IP(strcmp(ODD[i].path, "dev-login") == 0 ? "127.0.0.1" : "127.0.1.2"));
        CHECK(r.status == 422 && strcmp(err_of(&r), ODD[i].says) == 0, "%s with %s: 422 (%d %s)", ODD[i].path, ODD[i].body, r.status, err_of(&r));
        done(&r);
    }
    /* a body that isn't a JSON object is a mistake, not {}: every call of the console */
    static const char *const NOT_OBJECT[] = {"[]", "nope", "\"x\"", "5", "{\"email\":", "null", NULL};
    static const char *const CALLS[] = {"login", "dev-login", "logout", NULL};
    for (int i = 0; NOT_OBJECT[i]; i++)
        for (int k = 0; CALLS[k]; k++) {
            char url[80];
            snprintf(url, sizeof(url), "/_lyn/admin/api/%s", CALLS[k]);
            R r = go(app, "POST", url, NOT_OBJECT[i], NULL, ADMIN_IP("127.0.1.1"));
            CHECK(r.status == 400 && strcmp(err_of(&r), "Send a JSON object") == 0, "%s with %s: 400 Send a JSON object (%d %s)", CALLS[k], NOT_OBJECT[i], r.status, r.body);
            done(&r);
        }
    CHECK(status_of(app, "POST", "/_lyn/admin/api/invoke", "nope", NULL, ADMIN_IP("127.0.1.1")) == 401, "signed out: 401 before the body is looked at");
    char longer[700];
    memset(longer, 'a', sizeof(longer));
    snprintf(longer, sizeof(longer), "{\"email\":\"%0330d\",\"password\":\"x\"}", 1);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", longer, NULL, ADMIN_IP("127.0.1.2")) == 422, "an email of more than 320 characters");
    char *huge = malloc(5000);
    snprintf(huge, 5000, "{\"email\":\"ann@example.com\",\"password\":\"%04200d\"}", 1);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", huge, NULL, ADMIN_IP("127.0.1.2")) == 422, "a password of more than 4096 characters");
    free(huge);
    R r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"wrong-password\"}", NULL, ADMIN_IP("127.0.1.3"));
    CHECK(r.status == 401 && strcmp(err_of(&r), "Invalid email/username or password.") == 0 && !r.cookie, "a wrong password: 401");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"nobody@example.com\",\"password\":\"x\"}", NULL, ADMIN_IP("127.0.1.3")) == 401, "an account that isn't there: 401");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":12345,\"password\":\"x\"}", NULL, ADMIN_IP("127.0.1.3")) == 401, "an email that is a number: 401");
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"mia@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.1.3"));
    CHECK(r.status == 403 && strstr(err_of(&r), "isn't an administrator's"), "a member's right password: 403, not an administrator: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\" ANN@Example.com \",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.1.4"));
    CHECK(r.status == 200 && r.cookie && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "user"), "name", ""), "Ann") == 0 && !strstr(r.body, "pbkdf2"),
          "Ann, email in another case with spaces: 200: %s", r.body);
    char *cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "loggedIn", false) && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "user"), "role", ""), "admin") == 0,
          "signed in: the schema has the user");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"username\":\"ann\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.1.4"));
    CHECK(r.status == 200, "by user name too");
    done(&r);
    /* a new password ends the session */
    lyn_db_exec_script(app->db, "UPDATE users SET password_hash = password_hash || 'x' WHERE id = 1;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "the password changed: signed out");
    lyn_db_exec_script(app->db, "UPDATE users SET password_hash = substr(password_hash, 1, length(password_hash) - 1) WHERE id = 1;");
    free(cookie);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.1.4"));
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    /* demoted: signed out */
    lyn_db_exec_script(app->db, "UPDATE users SET role = 'member' WHERE id = 1;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "demoted: signed out");
    lyn_db_exec_script(app->db, "UPDATE users SET role = 'admin' WHERE id = 1;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "and stays signed out when the role comes back");
    free(cookie);

    /* the quick sign-in of development: no password, so the account itself is checked on every request */
    static const char *const NOID[] = {"{}", "{\"id\":\"\"}", "{\"id\":null}", "{\"id\":[1]}", "", NULL};
    for (int i = 0; NOID[i]; i++) CHECK(status_of(app, "POST", "/_lyn/admin/api/dev-login", NOID[i], NULL, ADMIN) == 422, "dev-login with %s: 422", NOID[i]);
    r = dev_login(app, "3");
    CHECK(r.status == 403 && strstr(err_of(&r), "does not have an admin role"), "dev-login as a member: 403");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":9007199254740993}", NULL, ADMIN) == 403, "dev-login with an id beyond 2^53");
    r = dev_login(app, "\"1\"");
    CHECK(r.status == 200 && r.cookie, "dev-login with the id as a string");
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 200, "signed in");
    lyn_db_exec_script(app->db, "UPDATE users SET role = 'Member' WHERE id = 1;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "demoted: signed out");
    lyn_db_exec_script(app->db, "UPDATE users SET role = ' Owner ' WHERE id = 1;");
    free(cookie);
    r = dev_login(app, "1");
    CHECK(r.status == 200, "role ' Owner ' is an administrator's");
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    lyn_db_exec_script(app->db, "UPDATE users SET id = 100 WHERE id = 1;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "the account deleted: signed out");
    lyn_db_exec_script(app->db, "UPDATE users SET id = 1, role = 'admin' WHERE id = 100;");
    free(cookie);

    /* expired and tampered sessions */
    r = dev_login(app, "1");
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    char *tampered = lyn_strdup(cookie);
    size_t tl = strlen(tampered);
    if (tl) tampered[tl - 1] = tampered[tl - 1] == 'a' ? 'b' : 'a';
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, tampered, ADMIN) == 401, "a tampered session cookie: 401");
    char bad[300];
    snprintf(bad, sizeof(bad), "%.*s=../../etc/passwd", (int)strcspn(cookie, "="), cookie);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, bad, ADMIN) == 401, "a session id of junk: 401");
    lyn_db_exec_script(app->db, "UPDATE lyn_sessions SET born = 0;");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "an expired session: 401");
    free(tampered);
    free(cookie);

    /* logout */
    r = dev_login(app, "1");
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/logout", "{}", cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false), "logout");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "then 401");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/logout", "{}", NULL, ADMIN) == 200, "logout without a session");
    free(cookie);

    /* ten tries a minute from one address; twenty per account from any */
    int last = 0;
    for (int i = 0; i < 11; i++) {
        r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"nope-nope-nope\"}", NULL, ADMIN_IP("127.0.2.1"));
        last = r.status;
        if (i == 10) CHECK(r.status == 429 && atoi(hdr(&r, "Retry-After")) > 0 && strstr(err_of(&r), "Too many login attempts"), "the 11th try in a minute: 429 with Retry-After: %d", r.status);
        done(&r);
    }
    (void)last;
    for (int i = 0; i < 25; i++) {
        char ip[32];
        snprintf(ip, sizeof(ip), "127.0.3.%d", i + 1);
        r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ghost@example.com\",\"password\":\"nope-nope-nope\"}", NULL, ADMIN_IP(ip));
        last = r.status;
        done(&r);
    }
    CHECK(last == 429, "more than 20 tries at one account, from many addresses: 429");
    /* an IPv6 visitor has a network of addresses: another one of it isn't somebody else */
    app->env.is_prod = true; /* (in development only this computer gets this far) */
    for (int i = 0; i < 12; i++) {
        char ip[64], who[120];
        snprintf(ip, sizeof(ip), i == 11 ? "2001:db8:0:8::%x" : "2001:db8:0:7:%x::1", i + 1);
        snprintf(who, sizeof(who), "{\"email\":\"ghost%d@example.com\",\"password\":\"nope-nope-nope\"}", i);
        int got = status_of(app, "POST", "/_lyn/admin/api/login", who, NULL, ADMIN_IP(ip));
        CHECK(got == (i == 10 ? 429 : 401), "try %d, from %s: %d", i + 1, ip, got);
    }
    app->env.is_prod = false;
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.4.1"));
    CHECK(r.status == 200, "another account isn't held up");
    done(&r);

    /* others can't lock somebody out: an address that has signed in to the account isn't held up by their tries */
    static const char ANN[] = "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", WRONG[] = "{\"email\":\"ann@example.com\",\"password\":\"nope-nope-nope\"}", SHOUTED[] = "{\"email\":\"ANN@example.com\",\"password\":\"nope-nope-nope\"}";
    int tried = 0;
    for (int i = 0; i < 25; i++) {
        char ip[32];
        snprintf(ip, sizeof(ip), "127.0.6.%d", i + 1);
        tried += status_of(app, "POST", "/_lyn/admin/api/login", i % 2 ? WRONG : SHOUTED, NULL, ADMIN_IP(ip)) == 401;
    }
    CHECK(tried == 20, "20 tries at one account, in capitals or not: %d", tried);
    r = go(app, "POST", "/_lyn/admin/api/login", ANN, NULL, ADMIN_IP("127.0.7.1"));
    CHECK(r.status == 429 && atoi(hdr(&r, "Retry-After")) > 0, "then a new address has to wait, with the right password too: %d", r.status);
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", WRONG, NULL, ADMIN_IP("127.0.4.1")) == 401, "the one that signed in before may try");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", ANN, NULL, ADMIN_IP("127.0.4.1")) == 200, "and gets in");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", ANN, NULL, ADMIN_IP("127.0.7.1")) == 200, "after which the others may try again");
    /* (it is known for this account only) */
    last = 0;
    for (int i = 0; i < 2; i++) last = status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ghost@example.com\",\"password\":\"nope-nope-nope\"}", NULL, ADMIN_IP("127.0.4.1"));
    CHECK(last == 429, "at another account it is one of the others: %d", last);
}

static void test_admin_env_and_token(LynApp *app) {
    printf("[15] Admin: LYN_ADMIN_PASSWORD, its hash, LYN_ADMIN_TOKEN\n");
    setenv("LYN_ADMIN_PASSWORD", "correct horse 1", 1);
    setenv("LYN_ADMIN_EMAIL", "Boss@Example.com", 1);
    R r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "\"devAccounts\":[]"), "guarded: no quick sign-in offered");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN) == 403, "and dev-login refused");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "admin.example.org")) == 403, "in development a password doesn't let another host name in");
    setenv("LYN_ADMIN_HOSTS", "admin.example.org", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "admin.example.org")) == 200, "one of LYN_ADMIN_HOSTS is");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "localhost:8080")) == 200, "and localhost stays in");
    unsetenv("LYN_ADMIN_HOSTS");
    app->env.is_prod = true;
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "admin.example.org")) == 200, "on a server with a password: any host name");
    setenv("LYN_ADMIN_HOSTS", "admin.example.org", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "other.example.org")) == 403, "but only those of LYN_ADMIN_HOSTS, when it names any");
    unsetenv("LYN_ADMIN_HOSTS");
    app->env.is_prod = false;
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("_ip", "10.1.2.3")) == 200, "and from another computer");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"boss@example.com\",\"password\":\"correct horse 2\"}", NULL, ADMIN_IP("127.0.5.1")) == 401, "a wrong password: 401");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.5.1")) == 401,
          "the users table doesn't count with LYN_ADMIN_PASSWORD");
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"BOSS@example.com\",\"password\":\"correct horse 1\"}", NULL, ADMIN_IP("127.0.5.1"));
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "user"), "id", ""), "env-admin") == 0, "the console's own account: %s", r.body);
    char *cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, HDR("X-Lyn-Admin", "1", "_ip", "10.1.2.3"));
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "mode", ""), "guarded") == 0 && lyn_obj_get_bool(r.json, "loginAvailable", false),
          "mode guarded, from another computer too: %.200s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, cookie, ADMIN);
    CHECK(r.status == 200, "Access Control for the console's account");
    done(&r);
    setenv("LYN_ADMIN_PASSWORD", "correct horse 2", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "a new LYN_ADMIN_PASSWORD signs it out");
    free(cookie);
    setenv("LYN_ADMIN_PASSWORD", "short", 1);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.5.2"));
    CHECK(r.status == 200, "a LYN_ADMIN_PASSWORD under 10 characters doesn't count: the users table: %s", r.body);
    done(&r);
    unsetenv("LYN_ADMIN_PASSWORD");

    char *hash = lyn_password_hash_iters("hashed pass 1", 1000);
    setenv("LYN_ADMIN_PASSWORD_HASH", hash, 1);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"boss@example.com\",\"password\":\"hashed pass 1\"}", NULL, ADMIN_IP("127.0.5.3"));
    CHECK(r.status == 200, "LYN_ADMIN_PASSWORD_HASH: %s", r.body);
    cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 200, "signed in by the hash");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"boss@example.com\",\"password\":\"hashed pass 2\"}", NULL, ADMIN_IP("127.0.5.3")) == 401, "a wrong one: 401");
    unsetenv("LYN_ADMIN_PASSWORD_HASH");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN) == 401, "the hash removed: signed out");
    free(cookie);
    free(hash);
    unsetenv("LYN_ADMIN_EMAIL");
    setenv("LYN_ADMIN_PASSWORD", "correct horse 1", 1);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"username\":\"admin\",\"password\":\"correct horse 1\"}", NULL, ADMIN_IP("127.0.5.4"));
    CHECK(r.status == 200, "without LYN_ADMIN_EMAIL the name is admin");
    done(&r);
    unsetenv("LYN_ADMIN_PASSWORD");

    /* the token, for scripts */
    setenv("LYN_ADMIN_TOKEN", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken!", 1);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken!", "_ip", "10.9.9.9"));
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "loggedIn", true) && strcmp(lyn_obj_get_str(r.json, "mode", ""), "guarded") == 0, "the token: 200 without a session");
    CHECK(item_of(r.json, "admin_rpc:ADMIN-GUARDED"), "the token sees items with a role (their own guard runs when called)");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken?")) == 401, "a wrong token: 401");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "")) == 401, "an empty token: 401");
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-RUN-NOW\"}", NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken!"));
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "result", ""), "ran") == 0, "the token runs an action: %s", r.body);
    done(&r);
    setenv("LYN_ADMIN_TOKEN", "short-token", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "short-token")) == 401, "a token under 32 characters doesn't count");
    unsetenv("LYN_ADMIN_TOKEN");
}

static void test_admin_schema(LynApp *app, const char *cookie) {
    printf("[16] Admin: schema and its items\n");
    R r = go(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && has_keys(r.json, "ok,title,prefix,framework,features,text,rpcPath,studioUrl,mode,loggedIn,loginAvailable,user,rbacSummary,counts,groups,items"),
          "schema's fields");
    CHECK(strcmp(lyn_obj_get_str(r.json, "title", ""), "Dev </script> \"Tools\" Admin") == 0 && strcmp(lyn_obj_get_str(r.json, "prefix", ""), "/_lyn/admin") == 0 &&
          strcmp(lyn_obj_get_str(r.json, "rpcPath", ""), "/_lyn/rpc") == 0 && strcmp(lyn_obj_get_str(r.json, "studioUrl", ""), "/_lyn/studio") == 0 &&
          strcmp(lyn_obj_get_str(r.json, "mode", ""), "dev-loopback") == 0 && lyn_obj_get_bool(r.json, "loginAvailable", false),
          "title, prefix, rpcPath, studioUrl, mode: %.300s", r.body);
    CHECK(lyn_arr_len(lyn_obj_get(r.json, "features")) == 8 && lyn_obj_get(r.json, "text")->type == LYN_OBJ, "8 Admin features and the port's texts");
    const LynVal *items = lyn_obj_get(r.json, "items"), *counts = lyn_obj_get(r.json, "counts");
    CHECK(lyn_obj_get_int(counts, "total", 0) == (int64_t)lyn_arr_len(items) && lyn_obj_get_int(counts, "endpoints", 0) == 4 &&
          lyn_obj_get_int(counts, "rpcs", 0) == 2 && lyn_obj_get_int(counts, "groups", 0) == (int64_t)lyn_arr_len(lyn_obj_get(r.json, "groups")),
          "counts agree with the items: %s", lyn_json_stringify(counts));
    const LynVal *rbac = lyn_obj_get(r.json, "rbacSummary");
    CHECK(lyn_obj_get_int(rbac, "roles", 0) >= 1 && lyn_obj_get_int(rbac, "permissions", 0) >= 2, "the Access Control summary: %s", lyn_json_stringify(rbac));
    const LynVal *g0 = lyn_arr_get(lyn_obj_get(r.json, "groups"), 0);
    CHECK(g0 && strcmp(lyn_obj_get_str(g0, "name", ""), "People") == 0 && strcmp(lyn_obj_get_str(g0, "icon", ""), "users") == 0 &&
          strcmp(lyn_obj_get_str(g0, "description", ""), "Who works here") == 0 && lyn_obj_get_int(g0, "count", 0) == 3 &&
          lyn_obj_get_int(lyn_obj_get(g0, "types"), "table", 0) == 1, "groups: People first, as lyn.json says: %s", g0 ? lyn_json_stringify(g0) : "");

    const LynVal *people = item_of(r.json, "admin_rpc:ADMIN-PEOPLE");
    CHECK(people && strcmp(lyn_obj_get_str(people, "kind", ""), "admin_rpc") == 0 && strcmp(lyn_obj_get_str(people, "type", ""), "table") == 0 &&
          strcmp(lyn_obj_get_str(people, "title", ""), "All <b>People</b>") == 0 && lyn_arr_len(lyn_obj_get(people, "columns")) == 2 &&
          strcmp(lyn_obj_get_str(people, "icon", ""), "users") == 0 && lyn_obj_get_int(people, "order", 0) == 1 && lyn_obj_get_bool(people, "autoLoad", false) &&
          strcmp(lyn_obj_get_str(people, "submitLabel", ""), "Load") == 0 && strcmp(lyn_obj_get_str(people, "discovery", ""), "attribute") == 0 &&
          strncmp(lyn_obj_get_str(people, "source", ""), "ui/Admin.lyncb:", 15) == 0 && strcmp(lyn_obj_get_str(people, "description", ""), "Everyone") == 0,
          "a table: %s", people ? lyn_json_stringify(people) : "(none)");
    const LynVal *greet = item_of(r.json, "admin_rpc:ADMIN-GREET"), *params = lyn_obj_get(greet, "params");
    CHECK(greet && strcmp(lyn_obj_get_str(greet, "type", ""), "form") == 0 && strcmp(lyn_obj_get_str(greet, "confirm", ""), "Sure?") == 0 &&
          lyn_obj_get_bool(greet, "danger", false) && strcmp(lyn_obj_get_str(greet, "submitLabel", ""), "Go") == 0 && !lyn_obj_get_bool(greet, "autoLoad", true) &&
          lyn_obj_get_int(greet, "groupOrder", 0) == 2 && lyn_arr_len(params) == 10, "a form with its settings");
    static const char *const INPUTS[][4] = {{"name", "string", "text", ""}, {"age", "int", "number", "1"}, {"ok", "bool", "checkbox", ""},
                                            {"price", "float", "number", "any"}, {"tags", "array", "json", ""}, {"due_date", "string", "date", ""},
                                            {"email", "string", "email", ""}, {"website_url", "string", "url", ""}, {"notes", "string", "textarea", ""},
                                            {"password", "string", "password", ""}};
    for (size_t i = 0; i < 10; i++) {
        const LynVal *p = lyn_arr_get(params, i);
        CHECK(p && strcmp(lyn_obj_get_str(p, "name", ""), INPUTS[i][0]) == 0 && strcmp(lyn_obj_get_str(p, "valueType", ""), INPUTS[i][1]) == 0 &&
              strcmp(lyn_obj_get_str(p, "input", ""), INPUTS[i][2]) == 0 && strcmp(lyn_obj_get_str(p, "source", ""), "arg") == 0 &&
              (*INPUTS[i][3] ? strcmp(lyn_obj_get_str(p, "step", ""), INPUTS[i][3]) == 0 : lyn_obj_get(p, "step")->type == LYN_NULL) &&
              has_keys(p, "label,required,nullable,default,placeholder,help,options,min,max,rows"),
              "param %s: %s %s", INPUTS[i][0], INPUTS[i][1], INPUTS[i][2]);
    }
    static const char *const TYPES[][2] = {
        {"admin_rpc:ADMIN-STATS", "stats"}, {"admin_rpc:ADMIN-DELETE-OLD", "action"}, {"admin_rpc:ADMIN-IMPORT-ROWS", "import"},
        {"admin_rpc:ADMIN-SUMMARY", "stats"}, {"admin_rpc:ADMIN-HISTORY", "log"}, {"admin_rpc:ADMIN-BREAKDOWN", "chart"},
        {"admin_rpc:ADMIN-HEALTH", "detail"}, {"admin_rpc:ADMIN-GET-ONE", "detail"}, {"admin_rpc:ADMIN-LIST-ALL", "table"},
        {"admin_rpc:ADMIN-RUN-NOW", "action"}, {"admin_rpc:ADMIN-RENAME", "form"}, {"admin_rpc:ADMIN-POKE", "action"},
        {"admin_rpc:ADMIN-TIMELINE", "log"}, {"admin_rpc:ADMIN-KV", "detail"}, {"admin_rpc:ADMIN-CARDS", "table"}, {"admin_rpc:ADMIN-HTML", "custom"},
        {"endpoint:GET:/api/admin/stats/{id}", "stats"}, {"endpoint:POST:/api/admin/users", "form"}, {"endpoint:DELETE:/api/admin/users/{id}", "action"},
        {"endpoint:GET:/api/report", "table"}, {"rpc:ADMIN-PING", "action"}, {"rpc:BOSS-ONLY", "action"},
    };
    for (size_t i = 0; i < sizeof(TYPES) / sizeof(TYPES[0]); i++) {
        const LynVal *it = item_of(r.json, TYPES[i][0]);
        CHECK(it && strcmp(lyn_obj_get_str(it, "type", ""), TYPES[i][1]) == 0, "%s is a %s (%s)", TYPES[i][0], TYPES[i][1], it ? lyn_obj_get_str(it, "type", "") : "missing");
    }
    const LynVal *del = item_of(r.json, "admin_rpc:ADMIN-DELETE-OLD");
    CHECK(del && lyn_obj_get_bool(del, "danger", false) && strstr(lyn_obj_get_str(del, "confirm", ""), "Are you sure you want to run") &&
          strcmp(lyn_obj_get_str(del, "submitLabel", ""), "Run Action") == 0, "a delete is dangerous and asks first");
    CHECK(lyn_obj_get_bool(item_of(r.json, "admin_rpc:ADMIN-HTML"), "autoLoad", false) && !lyn_obj_get_bool(item_of(r.json, "admin_rpc:ADMIN-GET-ONE"), "autoLoad", true),
          "autoLoad: set, and never with params");
    CHECK(strcmp(lyn_obj_get_str(item_of(r.json, "admin_rpc:ADMIN-STATS"), "title", ""), "Stats") == 0 &&
          strcmp(lyn_obj_get_str(item_of(r.json, "admin_rpc:ADMIN-IMPORT-ROWS"), "submitLabel", ""), "Import CSV") == 0 &&
          strcmp(lyn_obj_get_str(item_of(r.json, "admin_rpc:ADMIN-HTML"), "submitLabel", ""), "Execute") == 0 &&
          strcmp(lyn_obj_get_str(item_of(r.json, "admin_rpc:ADMIN-SUMMARY"), "submitLabel", ""), "Fetch") == 0, "labels and titles");
    const LynVal *stats = item_of(r.json, "endpoint:GET:/api/admin/stats/{id}"), *sp = lyn_arr_get(lyn_obj_get(stats, "params"), 0);
    CHECK(stats && strcmp(lyn_obj_get_str(stats, "kind", ""), "endpoint") == 0 && strcmp(lyn_obj_get_str(stats, "discovery", ""), "convention") == 0 &&
          strcmp(lyn_obj_get_str(stats, "group", ""), "Stats") == 0 && strcmp(lyn_obj_get_str(stats, "path", ""), "/api/admin/stats/{id}") == 0 &&
          strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(stats, "placeholders"), 0), ""), "id") == 0 && sp && strcmp(lyn_obj_get_str(sp, "source", ""), "path") == 0,
          "an endpoint under /api/admin: group from its path, {id} a path param: %s", stats ? lyn_json_stringify(stats) : "");
    const LynVal *add = item_of(r.json, "endpoint:POST:/api/admin/users"), *drop = item_of(r.json, "endpoint:DELETE:/api/admin/users/{id}"), *rep = item_of(r.json, "endpoint:GET:/api/report");
    CHECK(add && strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(add, "params"), 0), "source", ""), "body") == 0 && strcmp(lyn_obj_get_str(add, "group", ""), "Users") == 0,
          "a POST's params are its body");
    CHECK(drop && lyn_obj_get_bool(drop, "danger", false), "a DELETE is dangerous");
    CHECK(rep && strcmp(lyn_obj_get_str(rep, "discovery", ""), "attribute") == 0 && strcmp(lyn_obj_get_str(rep, "title", ""), "Report") == 0 &&
          strcmp(lyn_obj_get_str(lyn_arr_get(lyn_obj_get(rep, "params"), 0), "source", ""), "query") == 0, "an endpoint with @Admin: params from the query");
    CHECK(!find_by(items, "path", "/api/open") && !item_of(r.json, "rpc:CAN-REPORT") && !item_of(r.json, "admin_rpc:START-UP"), "other programs aren't listed");
    const LynVal *ping = item_of(r.json, "rpc:ADMIN-PING"), *boss = item_of(r.json, "rpc:BOSS-ONLY"), *guarded = item_of(r.json, "admin_rpc:ADMIN-GUARDED");
    CHECK(ping && strcmp(lyn_obj_get_str(ping, "discovery", ""), "convention") == 0 && boss && strcmp(lyn_obj_get_str(boss, "ability", ""), "admin") == 0 &&
          guarded && strcmp(lyn_obj_get_str(item_of(r.json, "admin_rpc:ADMIN-PERM"), "ability", ""), "reports.see") == 0,
          "programs the browser calls, by name or @Auth(\"admin\"); abilities from @Auth and @Permission");
    CHECK(strstr(lyn_json_stringify(lyn_obj_get(item_of(r.json, "admin_rpc:ADMIN-LIMITED"), "attributes")), "@RateLimit(1, 60)"), "attributes as written");
    done(&r);
}

static void test_admin_invoke(LynApp *app, const char *cookie) {
    printf("[17] Admin: invoke\n");
    R odd = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":5}", cookie, ADMIN);
    CHECK(odd.status == 422 && strcmp(err_of(&odd), "\"id\" has to be text") == 0, "invoke with a number for an id: 422");
    done(&odd);
    static const char *const NOID[] = {"{}", "{\"id\":\"  \"}", "{\"id\":null}", "", NULL};
    for (int i = 0; NOID[i]; i++) {
        R r = go(app, "POST", "/_lyn/admin/api/invoke", NOID[i], cookie, ADMIN);
        CHECK(r.status == 400 && strcmp(err_of(&r), "Specify an admin item id") == 0, "invoke with %s: 400", NOID[i]);
        done(&r);
    }
    static const char *const NOT_OBJECT[] = {"[]", "\"admin_rpc:ADMIN-POKE\"", "nope", "{\"id\":", NULL};
    static const char *const CALLS[] = {"invoke", "rbac/permissions", "rbac/roles", "rbac/groups", "nothing-here", NULL};
    for (int i = 0; NOT_OBJECT[i]; i++)
        for (int k = 0; CALLS[k]; k++) {
            char url[80];
            snprintf(url, sizeof(url), "/_lyn/admin/api/%s", CALLS[k]);
            R r = go(app, "POST", url, NOT_OBJECT[i], cookie, ADMIN);
            CHECK(r.status == 400 && strcmp(err_of(&r), "Send a JSON object") == 0, "%s with %s: 400 Send a JSON object (%d)", CALLS[k], NOT_OBJECT[i], r.status);
            done(&r);
        }
    R ok = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-POKE\"}", cookie, (const char *const[]){"X-Lyn-Admin", "1", "Content-Type", "text/plain", NULL});
    CHECK(ok.status == 200, "a JSON object sent as text/plain: read (%d %s)", ok.status, ok.body);
    done(&ok);
    R r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:NOPE </script>\"}", cookie, ADMIN);
    CHECK(r.status == 404 && strstr(err_of(&r), "Unknown admin action"), "an unknown item: 404");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:START-UP\"}", cookie, ADMIN) == 404, "a program that isn't an admin item: 404");
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"endpoint:GET:/api/admin/stats/{id}\"}", cookie, ADMIN);
    CHECK(r.status == 422 && strstr(err_of(&r), "call it at its own URL, GET /api/admin/stats/{id}"), "an endpoint: called at its URL: %s", r.body);
    done(&r);
    static const char *const BADARGS[] = {"\"x\"", "5", "[1]", "true", NULL};
    for (int i = 0; BADARGS[i]; i++) {
        char body[200];
        snprintf(body, sizeof(body), "{\"id\":\"admin_rpc:ADMIN-POKE\",\"args\":%s}", BADARGS[i]);
        r = go(app, "POST", "/_lyn/admin/api/invoke", body, cookie, ADMIN);
        CHECK(r.status == 422 && strstr(err_of(&r), "\"args\" must be an object"), "args %s: 422", BADARGS[i]);
        done(&r);
    }
    static const char *const NOARGS[] = {"", ",\"args\":null", ",\"args\":{}", ",\"args\":[]", NULL};
    for (int i = 0; NOARGS[i]; i++) {
        char body[200];
        snprintf(body, sizeof(body), "{\"id\":\" admin_rpc:ADMIN-POKE \"%s}", NOARGS[i]);
        r = go(app, "POST", "/_lyn/admin/api/invoke", body, cookie, ADMIN);
        CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "ok", false) && strcmp(lyn_obj_get_str(r.json, "result", ""), "poked") == 0 &&
              lyn_obj_get_int(r.json, "status", 0) == 200 && lyn_obj_has(r.json, "durationMs"), "no values%s: runs: %s", NOARGS[i], r.body);
        done(&r);
    }
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-PEOPLE\"}", cookie, ADMIN);
    const LynVal *rows = lyn_obj_get(r.json, "result");
    CHECK(r.status == 200 && lyn_arr_len(rows) == 3 && strcmp(lyn_obj_get_str(lyn_arr_get(rows, 0), "name", ""), "Ann") == 0, "a table's rows: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-HTML\"}", cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "result", ""), "<b>x</b>") == 0, "html comes as a string (the page shows it as text)");
    done(&r);
    /* the form: values coerced as @Params say; NUL, emoji, </script>, numbers beyond 2^53 */
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GREET\",\"args\":{\"name\":\"Zo\xC3\xAB \xF0\x9F\x98\x80 </script>\",\"age\":\"5\",\"ok\":true,\"price\":1.5,"
                                                    "\"tags\":[],\"due_date\":\"2026-12-22\",\"email\":\"a@b.c\",\"website_url\":\"https://x\",\"notes\":\"a\\nb\",\"password\":\"p\"}}", cookie, ADMIN);
    CHECK(r.status == 200 && strncmp(lyn_obj_get_str(r.json, "result", ""), "Zo\xC3\xAB \xF0\x9F\x98\x80 </script>", 17) == 0, "a form's values (\"5\" for an int): %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GREET\",\"args\":{\"name\":\"x\",\"age\":-1}}", cookie, ADMIN);
    CHECK(r.status == 400 && strcmp(err_of(&r), "age must be 0 or more") == 0 && !lyn_obj_get_bool(r.json, "ok", true) && lyn_obj_get_int(r.json, "status", 0) == 400,
          "LYN-RPC-THROW: 400 with its message: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GREET\",\"args\":{\"name\":\"x\",\"age\":\"abc\"}}", cookie, ADMIN);
    CHECK(r.status == 422 && lyn_arr_len(lyn_obj_get(lyn_obj_get(r.json, "errors"), "age")) == 1, "a value of the wrong type: 422 with errors.age: %s", r.body);
    done(&r);
    /* odd values: what fits the declared type runs (a NUL ends a COBOL string), the rest is 422 for that field */
    struct { const char *args; int status; const char *result_or_field; } ODD[] = {
        {"{\"name\":\"a\\u0000b\",\"age\":1}", 200, "a"},
        {"{\"name\":\"x\",\"age\":2147483647}", 200, "x"},
        {"{\"name\":\"x\",\"age\":2147483648}", 422, NULL}, /* more than a BINARY-LONG holds: refused, not another number */
        {"{\"name\":\"x\",\"age\":\"9007199254740993\"}", 422, NULL},
        {"{\"name\":5,\"age\":1}", 200, "5"},
        {"{\"age\":1}", 200, ""},
        {"{\"name\":\"x\"}", 200, "x"},
        {"{\"name\":\"x\",\"age\":99999999999999999999999}", 422, "age"},
        {"{\"name\":\"x\",\"age\":1e400}", 422, "age"},
        {"{\"name\":\"x\",\"age\":1.5}", 422, "age"},
        {"{\"name\":\"x\",\"age\":true}", 422, "age"},
        {"{\"name\":{\"a\":1},\"age\":1}", 422, "name"},
        {"{\"name\":[\"a\"],\"age\":1}", 422, "name"},
    };
    for (size_t i = 0; i < sizeof(ODD) / sizeof(ODD[0]); i++) {
        char body[300];
        snprintf(body, sizeof(body), "{\"id\":\"admin_rpc:ADMIN-GREET\",\"args\":%s}", ODD[i].args);
        r = go(app, "POST", "/_lyn/admin/api/invoke", body, cookie, ADMIN);
        bool ok = r.status == ODD[i].status &&
                  (!ODD[i].result_or_field ? strstr(err_of(&r), "is too large") != NULL
                   : r.status == 200 ? strcmp(lyn_obj_get_str(r.json, "result", "?"), ODD[i].result_or_field) == 0
                                   : lyn_arr_len(lyn_obj_get(lyn_obj_get(r.json, "errors"), ODD[i].result_or_field)) == 1);
        CHECK(ok, "args %s: %d (%s)", ODD[i].args, ODD[i].status, r.body);
        done(&r);
    }
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-THROWS\"}", cookie, ADMIN);
    CHECK(r.status == 400 && strcmp(err_of(&r), "No access <i>here</i>") == 0, "an error message comes as it is (the page shows it as text)");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-LIMITED\"}", cookie, ADMIN);
    CHECK(r.status == 200, "@RateLimit(1, 60): the first call");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-LIMITED\"}", cookie, ADMIN);
    CHECK(r.status == 429 && atoi(hdr(&r, "Retry-After")) > 0 && lyn_obj_get_int(r.json, "status", 0) == 429, "the second: 429 with Retry-After: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GUARDED\"}", cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "result", ""), "guarded") == 0, "@Auth(\"admin\") for an admin: 200");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"rpc:BOSS-ONLY\"}", cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "result", ""), "boss") == 0, "a program the browser calls, by the console");
    done(&r);
    /* the program's own guard still runs: a session of the console's account only (no app user) */
    setenv("LYN_ADMIN_PASSWORD", "correct horse 1", 1);
    R in = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"admin\",\"password\":\"correct horse 1\"}", NULL, ADMIN_IP("127.0.6.1"));
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GUARDED\"}", in.cookie, ADMIN);
    CHECK(r.status == 401, "@Auth(\"admin\") without an app account: refused by the program's guard (%d)", r.status);
    done(&r);
    done(&in);
    unsetenv("LYN_ADMIN_PASSWORD");
    /* twice at once: two answers, no crash */
    Job j[2] = {{app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-RUN-NOW\"}", cookie, ADMIN, 0, NULL},
                {app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-RUN-NOW\"}", cookie, ADMIN, 0, NULL}};
    at_once(j, 2);
    CHECK(j[0].status == 200 && j[1].status == 200, "the same action twice at once: both run");
    jobs_free(j, 2);
}

/* A table as CSV for scripts (the page makes its own): what main had, kept */
static void test_admin_csv(LynApp *app, const char *cookie) {
    lyn_db_exec_script(app->db, "CREATE TABLE IF NOT EXISTS cells (id INTEGER PRIMARY KEY, body TEXT); DELETE FROM cells;"
                                "INSERT INTO cells (body) VALUES ('=HYPERLINK(1)'),('+cmd'),('-cmd'),('@SUM(1)'),('fine'),('a \"quoted\" one');");
    R r = go(app, "GET", "/_lyn/admin/api/export.csv?table=cells", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && strstr(hdr(&r, "Content-Disposition"), "export.csv") &&
          strstr(r.body, "'=HYPERLINK(1)") && strstr(r.body, "'+cmd") && strstr(r.body, "'-cmd") && strstr(r.body, "'@SUM(1)") && strstr(r.body, "\"a \"\"quoted\"\" one\""),
          "export.csv: formulas made text, quotes doubled: %.300s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/export.csv?table=users", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && strstr(r.body, "Ann") && !strstr(r.body, "pbkdf2") && !strstr(r.body, "TOKEN-ANN") && !strstr(r.body, "password_hash"),
          "export.csv of users: no hashes, no tokens");
    done(&r);
    static const char *const BAD[] = {"lyn_sessions", "users%22--", "", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", NULL};
    for (int i = 0; BAD[i]; i++) {
        char url[200];
        snprintf(url, sizeof(url), "/_lyn/admin/api/export.csv?table=%s", BAD[i]);
        CHECK(status_of(app, "GET", url, NULL, cookie, ADMIN) == 400, "no export of '%.20s': 400", BAD[i]);
    }
    CHECK(status_of(app, "GET", "/_lyn/admin/api/export.csv?table=nope", NULL, cookie, ADMIN) == 404, "export.csv of a table that isn't there: 404");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/export.csv?table=cells", "{}", cookie, ADMIN) == 405, "export.csv: GET only");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/export.csv?table=cells", NULL, NULL, ADMIN) == 401, "export.csv: not without signing in");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/export.csv?table=cells", NULL, cookie, NULL) == 403, "export.csv: not without X-Lyn-Admin");
    lyn_db_exec_script(app->db, "DROP TABLE cells;");
}

static size_t rows_in(LynDb *db, const char *sql) {
    LynVal *rows = lyn_db_query(db, sql, NULL);
    size_t n = lyn_arr_len(rows);
    lyn_free(rows);
    return n;
}

/* A change of Access Control is all of it or nothing, is written down, and leaves nobody with what no role gives */
static void *commit_later(void *other) {
    struct timespec t = {0, 400000000};
    nanosleep(&t, NULL);
    lyn_db_exec_script(other, "COMMIT;");
    return NULL;
}

/* Another process at the same database: it takes a role away while this one is about to give it, or keeps the lock */
static void test_admin_rbac_two(LynApp *app, const char *cookie, int64_t gid) {
    LynDb *db = app->db, *other = lyn_db_open(db->path);
    char body[300], want[80];
    R r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Doomed\"}", cookie, ADMIN);
    int64_t doomed = lyn_obj_get_int(lyn_obj_get(r.json, "role"), "id", 0);
    done(&r);
    CHECK(other && doomed > 0 && lyn_db_exec_script(other, "BEGIN IMMEDIATE; DELETE FROM lyn_roles WHERE name = 'doomed';"), "another process takes a role away");
    pthread_t later;
    pthread_create(&later, NULL, commit_later, other);
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Changed\",\"roleIds\":[%lld],\"memberIds\":[]}", (long long)gid, (long long)doomed);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    pthread_join(later, NULL);
    snprintf(want, sizeof(want), "Role #%lld not found.", (long long)doomed);
    CHECK(r.status == 422 && strcmp(err_of(&r), want) == 0 && rows_in(db, "SELECT 1 FROM lyn_user_groups WHERE name = 'Night shift'") == 1 && rows_in(db, "SELECT 1 FROM lyn_user_group_members") == 3,
          "while this one is about to give it: 422, and the group is as it was: %d %s", r.status, r.body);
    done(&r);
    static const char NEW[] = "{\"name\":\"Too late\",\"permissions\":[\"tasks.delete\"]}";
    lyn_db_exec_script(db, "PRAGMA busy_timeout = 100;");
    lyn_db_exec_script(other, "BEGIN IMMEDIATE;");
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", NEW, cookie, ADMIN);
    CHECK(r.status == 500 && strcmp(err_of(&r), "Nothing was saved: database is locked") == 0, "the other keeps the lock: 500: %d %s", r.status, r.body);
    done(&r);
    lyn_db_exec_script(other, "ROLLBACK;");
    lyn_db_exec_script(db, "PRAGMA busy_timeout = 5000;");
    lyn_db_close(other);
    /* what only fails when all of it is to be kept */
    lyn_db_exec_script(db, "CREATE TABLE nobody (x TEXT PRIMARY KEY); CREATE TABLE late (x TEXT REFERENCES nobody (x) DEFERRABLE INITIALLY DEFERRED);"
                           "CREATE TRIGGER late_in AFTER INSERT ON lyn_roles BEGIN INSERT INTO late VALUES ('gone'); END;");
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", NEW, cookie, ADMIN);
    CHECK(r.status == 500 && strcmp(err_of(&r), "Nothing was saved: FOREIGN KEY constraint failed") == 0 && rows_in(db, "SELECT 1 FROM lyn_roles WHERE name = 'too_late'") == 0 &&
          rows_in(db, "SELECT 1 FROM late") == 0, "a change that can't be kept: 500, and nothing of it is there: %d %s", r.status, r.body);
    done(&r);
    lyn_db_exec_script(db, "DROP TRIGGER late_in; DROP TABLE late; DROP TABLE nobody;");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", NEW, cookie, ADMIN) == 200 && rows_in(db, "SELECT 1 FROM lyn_roles WHERE name = 'too_late'") == 1, "and the next change goes through");
    /* a role's new name goes to its groups, and with it what their members may do */
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Night lead\",\"permissions\":[\"tasks.delete\"]}", cookie, ADMIN);
    int64_t lead = lyn_obj_get_int(lyn_obj_get(r.json, "role"), "id", 0);
    done(&r);
    snprintf(body, sizeof(body), "{\"name\":\"Leads\",\"roleIds\":[%lld],\"memberIds\":[\"4711\"]}", (long long)lead);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    int64_t leads = lyn_obj_get_int(lyn_obj_get(r.json, "group"), "id", 0);
    CHECK(r.status == 200 && leads > 0 && lyn_perms_can(app->perms, "4711", "tasks.delete"), "a member of a group may do what its role may: %s", r.body);
    done(&r);
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Night lead\",\"slug\":\"first_lead\"}", (long long)lead);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN) == 200 && rows_in(db, "SELECT 1 FROM lyn_user_group_roles WHERE role_name = 'first_lead'") == 1 &&
          rows_in(db, "SELECT 1 FROM lyn_user_group_roles WHERE role_name = 'night_lead'") == 0 && lyn_perms_can(app->perms, "4711", "tasks.delete"), "and still may when the role has another name");
    /* a console that is still open has the id of a role that is gone: no other role gets it */
    snprintf(body, sizeof(body), "/_lyn/admin/api/rbac/groups?id=%lld", (long long)leads);
    CHECK(status_of(app, "DELETE", body, NULL, cookie, ADMIN) == 200, "the group is deleted");
    snprintf(body, sizeof(body), "/_lyn/admin/api/rbac/roles?id=%lld", (long long)lead);
    CHECK(status_of(app, "DELETE", body, NULL, cookie, ADMIN) == 200, "the newest role is deleted");
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Next\"}", cookie, ADMIN);
    CHECK(lyn_obj_get_int(lyn_obj_get(r.json, "role"), "id", 0) > lead, "the next one has an id of its own, more than %lld: %s", (long long)lead, r.body);
    done(&r);
    lyn_db_exec_script(db, "DELETE FROM lyn_role_permissions WHERE role_name = 'too_late'; DELETE FROM lyn_roles WHERE name IN ('too_late', 'next');");
}

static void test_admin_rbac_changes(LynApp *app, const char *cookie, int64_t rid, int64_t gid) {
    LynDb *db = app->db;
    char body[300];
    R r;
    static const char *const BADPERMS[][2] = {{"[\"tasks.delete\",\"has space\"]", "Invalid permission key 'has space'."}, {"[\"\"]", "Invalid permission key ''."},
                                              {"[\"a|b\"]", "Invalid permission key 'a|b'."}, {"[true]", "\"permissions\" has to be a list"}, {"\"*\"", "\"permissions\" has to be a list"}};
    for (size_t i = 0; i < sizeof(BADPERMS) / sizeof(BADPERMS[0]); i++) {
        snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Changed\",\"slug\":\"changed\",\"permissions\":%s}", (long long)rid, BADPERMS[i][0]);
        r = go(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
        CHECK(r.status == 422 && strstr(err_of(&r), BADPERMS[i][1]), "a role with permissions %s: 422: %d %s", BADPERMS[i][0], r.status, r.body);
        done(&r);
    }
    CHECK(rows_in(db, "SELECT 1 FROM lyn_roles WHERE name = 'changed'") == 0 && rows_in(db, "SELECT 1 FROM lyn_role_permissions WHERE role_name = 'writers_room'") == 2,
          "and the role is as it was");
    /* a key that code gave the role stays, though this page wouldn't make it; what is denied to the role stays too */
    lyn_db_exec_script(db, "INSERT INTO lyn_role_permissions (role_name, permission_name, effect) VALUES ('writers_room', 'odd key', 'allow'), ('writers_room', 'tasks.wipe', 'deny');");
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Writers\",\"permissions\":[\"reports.see\",\"tasks.delete\",\"odd key\"]}", (long long)rid);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN) == 200 &&
          rows_in(db, "SELECT 1 FROM lyn_role_permissions WHERE role_name = 'writers_room' AND permission_name IN ('odd key', 'tasks.wipe')") == 2, "a key of the code's stays, and so does a deny");
    /* a statement that fails: 500, and nothing of the change stays */
    lyn_db_exec_script(db, "CREATE TRIGGER no_more BEFORE INSERT ON lyn_role_permissions BEGIN SELECT RAISE(ABORT, 'no S3cr/et@1 more'); END;");
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Halfway\",\"slug\":\"halfway\",\"permissions\":[\"tasks.delete\"]}", (long long)rid);
    lyn_obj_set_str(app->env.vars, "MAIL_PASSWORD", "S3cr/et@1");
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 500 && strncmp(err_of(&r), "Nothing was saved: ", 19) == 0 && !strstr(r.body, "S3cr"), "a statement that fails: 500, masked: %d %s", r.status, r.body);
    done(&r);
    CHECK(rows_in(db, "SELECT 1 FROM lyn_roles WHERE name = 'writers_room' AND label = 'Writers'") == 1 && rows_in(db, "SELECT 1 FROM lyn_role_permissions WHERE role_name = 'writers_room'") == 5 - 1,
          "and the role has its name and its permissions");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"New one\",\"permissions\":[\"tasks.delete\"]}", cookie, ADMIN) == 500 &&
          rows_in(db, "SELECT 1 FROM lyn_roles WHERE name = 'new_one'") == 0, "nor is there half a new role");
    lyn_obj_del(app->env.vars, "MAIL_PASSWORD");
    lyn_db_exec_script(db, "DROP TRIGGER no_more; CREATE TRIGGER keep BEFORE DELETE ON lyn_user_groups BEGIN SELECT RAISE(ABORT, 'kept'); END;");
    snprintf(body, sizeof(body), "/_lyn/admin/api/rbac/groups?id=%lld", (long long)gid);
    CHECK(status_of(app, "DELETE", body, NULL, cookie, ADMIN) == 500 && rows_in(db, "SELECT 1 FROM lyn_user_group_members") == 3, "a group that can't be deleted keeps its members");
    lyn_db_exec_script(db, "DROP TRIGGER keep; DELETE FROM lyn_role_permissions WHERE permission_name IN ('odd key', 'tasks.wipe');");
    /* rows of roles and groups that aren't there: not listed, and nobody may do anything through them */
    lyn_db_exec_script(db, "INSERT INTO lyn_user_group_roles VALUES (777, 'writers_room'); INSERT INTO lyn_user_group_members VALUES (777, '3');"
                           "INSERT INTO lyn_user_group_roles VALUES (1, 'ghost'); INSERT INTO lyn_role_permissions (role_name, permission_name) VALUES ('ghost', 'ghost.walk');"
                           "INSERT INTO lyn_user_roles (user_id, role_name) VALUES ('3', 'ghost');");
    r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, cookie, ADMIN);
    const LynVal *role = find_by(lyn_obj_get(r.json, "roles"), "slug", "writers_room");
    CHECK(lyn_obj_get_int(role, "groupCount", 0) == 1 && lyn_arr_len(lyn_obj_get(role, "groupIds")) == 1 && !strstr(r.body, "777") && !strstr(r.body, "ghost"), "a group and a role that aren't there: not listed: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=3&check=ghost.walk", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(lyn_obj_get(r.json, "check"), "allowed", true) && !strstr(r.body, "tasks.delete") && !strstr(r.body, "writers"), "and give nobody a permission: %s", r.body);
    done(&r);
    lyn_db_exec_script(db, "DELETE FROM lyn_user_group_roles WHERE group_id = 777 OR role_name = 'ghost'; DELETE FROM lyn_user_group_members WHERE group_id = 777;"
                           "DELETE FROM lyn_role_permissions WHERE role_name = 'ghost'; DELETE FROM lyn_user_roles WHERE role_name = 'ghost';");
    /* who changed what is written down */
    CHECK(rows_in(db, "SELECT 1 FROM lyn_permission_audit WHERE actor = 'ann@example.com' AND action = 'create_group' AND target = 'night_shift'") == 1 &&
          rows_in(db, "SELECT 1 FROM lyn_permission_audit WHERE action = 'update_role' AND target = 'halfway'") == 0, "who made the group is written down, and nothing that wasn't saved");
    /* a permission that code defines keeps being code's */
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"reports.see\",\"label\":\"See\"}", cookie, ADMIN) == 200, "code's permission given another label");
    r = go(app, "DELETE", "/_lyn/admin/api/rbac/permissions?key=reports.see", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "deleted", true) && rows_in(db, "SELECT 1 FROM lyn_role_permissions WHERE permission_name = 'reports.see' AND role_name = 'staff'") == 1,
          "it can't be deleted here, and its roles keep it: %s", r.body);
    done(&r);
    static const char *const NOKEY[] = {"{}", "{\"key\":\"\"}", "{\"key\":\"  \"}", "{\"key\":null}", NULL};
    for (int i = 0; NOKEY[i]; i++) CHECK(status_of(app, "DELETE", "/_lyn/admin/api/rbac/permissions", NOKEY[i], cookie, ADMIN) == 400, "delete permission %s: 400", NOKEY[i]);
    test_admin_rbac_two(app, cookie, gid);
}

static void test_admin_rbac(LynApp *app, const char *cookie) {
    printf("[18] Admin: Access Control and Docs\n");
    test_admin_csv(app, cookie);
    R r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "dbAvailable", false) && has_keys(r.json, "permissions,roles,groups,users"), "rbac: %.300s", r.body);
    const LynVal *perms = lyn_obj_get(r.json, "permissions"), *see = find_by(perms, "key", "reports.see");
    CHECK(see && find_by(perms, "key", "reports.export") && lyn_arr_len(lyn_obj_get(see, "sources")) >= 1, "permissions found in the code, with where");
    CHECK(find_by(lyn_obj_get(r.json, "roles"), "slug", "staff") && lyn_arr_len(lyn_obj_get(r.json, "users")) == 3 && !strstr(r.body, "pbkdf2"), "roles and users, no hashes");
    done(&r);
    /* permissions */
    static const char *const BADKEY[] = {"{}", "{\"key\":\"\"}", "{\"key\":\"has space\"}", "{\"key\":\"\xF0\x9F\x98\x80\"}", "{\"key\":\"a</script>\"}", "{\"key\":5}", NULL};
    for (int i = 0; BADKEY[i]; i++) {
        r = go(app, "POST", "/_lyn/admin/api/rbac/permissions", BADKEY[i], cookie, ADMIN);
        CHECK(r.status == 422 && strstr(err_of(&r), strstr(BADKEY[i], ":5") ? "\"key\" has to be text" : "Invalid permission key"), "permission %s: 422 (%s)", BADKEY[i], r.body);
        done(&r);
    }
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/permissions", "[\"tasks.delete\"]", cookie, ADMIN) == 400, "a list for a body: 400");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/permissions", "nope", cookie, ADMIN) == 400, "not JSON: 400");
    r = go(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"Tasks.Delete\",\"label\":\"Delete </script> tasks\",\"category\":\"Tasks\",\"description\":\"d\"}", cookie, ADMIN);
    const LynVal *p = lyn_obj_get(r.json, "permission");
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(p, "key", ""), "tasks.delete") == 0 && strcmp(lyn_obj_get_str(p, "label", ""), "Delete </script> tasks") == 0,
          "a permission (key lowercased): %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"tasks.delete\",\"label\":\"Again\"}", cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "permission"), "label", ""), "Again") == 0, "saved again: updated");
    done(&r);
    /* roles */
    static const char *const NONAME[] = {"{}", "{\"name\":\"\"}", "{\"name\":\"  \"}", "{\"name\":5}", NULL};
    for (int i = 0; NONAME[i]; i++) CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", NONAME[i], cookie, ADMIN) == 422, "role %s: 422", NONAME[i]);
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Editors \xF0\x9F\x98\x80\",\"permissions\":[\"tasks.delete\",\"reports.see\"]}", cookie, ADMIN);
    const LynVal *role = lyn_obj_get(r.json, "role");
    int64_t rid = lyn_obj_get_int(role, "id", 0);
    CHECK(r.status == 200 && rid > 0 && strcmp(lyn_obj_get_str(role, "slug", ""), "editors") == 0 && lyn_arr_len(lyn_obj_get(role, "permissions")) == 2,
          "a role with an emoji in its name: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Editors\"}", cookie, ADMIN);
    CHECK(r.status == 422 && strstr(err_of(&r), "already exists"), "the same slug again: 422");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"id\":99999,\"name\":\"X\"}", cookie, ADMIN) == 422, "a role that isn't there: 422");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"id\":\"99999999999999999999\",\"name\":\"X\"}", cookie, ADMIN) == 422, "an id beyond 2^63 as a string: 422");
    char body[300];
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Editors 2\",\"permissions\":[]}", (long long)rid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(lyn_obj_get(r.json, "role"), "permissions")) == 0, "a role updated");
    done(&r);
    snprintf(body, sizeof(body), "{\"id\":\"%lld\",\"name\":\"Editors 3\",\"slug\":\"staff\"}", (long long)rid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 422 && strstr(err_of(&r), "already in use"), "renamed to a slug that is taken: 422: %s", r.body);
    done(&r);
    /* a new slug: the accounts that have the role keep it; a permission taken away from one account wins over its roles */
    lyn_db_exec(app->db, "INSERT INTO lyn_user_roles (user_id, role_name) VALUES ('3', 'editors')", NULL);
    lyn_db_exec(app->db, "INSERT INTO lyn_user_permissions (user_id, permission_name, effect) VALUES ('3', 'reports.see', 'deny')", NULL);
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Writers\",\"slug\":\"Writers Room\",\"permissions\":[\"reports.see\",\"tasks.delete\"]}", (long long)rid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "role"), "slug", ""), "writers_room") == 0, "a role given a new slug: %s", r.body);
    done(&r);
    LynVal *held = lyn_db_query_one(app->db, "SELECT role_name FROM lyn_user_roles WHERE user_id = '3'", NULL);
    CHECK(strcmp(lyn_obj_get_str(held, "role_name", ""), "writers_room") == 0, "Mia still has it, under the new slug");
    lyn_free(held);
    r = go(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=3&check=reports.see", NULL, cookie, ADMIN);
    const LynVal *eff = lyn_obj_get(r.json, "permissions");
    bool has_del = false, has_see = false;
    for (size_t i = 0; i < lyn_arr_len(eff); i++) {
        has_del |= strcmp(lyn_as_str(lyn_arr_get(eff, i), ""), "tasks.delete") == 0;
        has_see |= strcmp(lyn_as_str(lyn_arr_get(eff, i), ""), "reports.see") == 0;
    }
    CHECK(r.status == 200 && has_del && !has_see && strstr(r.body, "direct assignment"), "inspect Mia: tasks.delete from the role, reports.see taken away: %s", r.body);
    done(&r);
    lyn_db_exec(app->db, "DELETE FROM lyn_user_roles WHERE user_id = '3'", NULL);
    lyn_db_exec(app->db, "DELETE FROM lyn_user_permissions WHERE user_id = '3'", NULL);
    /* groups */
    for (int i = 0; NONAME[i]; i++) CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", NONAME[i], cookie, ADMIN) == 422, "group %s: 422", NONAME[i]);
    static const char *const BADGROUP[][2] = {
        {"\"roleIds\":[99999]", "Role #99999 not found."}, {"\"roleIds\":[%lld,\"x\"]", "Role #x not found."}, {"\"roleIds\":[\"%lldx\"]", "not found."},
        {"\"roleIds\":[-1]", "Role #-1 not found."}, {"\"roleIds\":[1.5]", "\"roleIds\" has to be a list"}, {"\"roleIds\":\"1\"", "\"roleIds\" has to be a list"},
        {"\"memberIds\":[1,null]", "\"memberIds\" has to be a list"}, {"\"memberIds\":{\"0\":1}", "\"memberIds\" has to be a list"},
        {"\"slug\":7", "\"slug\" has to be text"}, {"\"id\":\"7x\"", "\"id\" has to be a whole number"}, {"\"id\":true", "\"id\" has to be a whole number"}};
    for (size_t i = 0; i < sizeof(BADGROUP) / sizeof(BADGROUP[0]); i++) {
        char part[120];
        snprintf(part, sizeof(part), BADGROUP[i][0], (long long)rid);
        snprintf(body, sizeof(body), "{\"name\":\"Night shift\",%s}", part);
        r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
        CHECK(r.status == 422 && strstr(err_of(&r), BADGROUP[i][1]), "a group with %s: 422: %d %s", part, r.status, r.body);
        done(&r);
    }
    CHECK(rows_in(app->db, "SELECT id FROM lyn_user_groups") == 0, "and none of them was made");
    snprintf(body, sizeof(body), "{\"name\":\"Night shift\",\"roleIds\":[%lld, \"%lld\"],\"memberIds\":[1, \"2\", 9007199254740993, \" \"]}", (long long)rid, (long long)rid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    const LynVal *grp = lyn_obj_get(r.json, "group");
    int64_t gid = lyn_obj_get_int(grp, "id", 0);
    CHECK(r.status == 200 && gid > 0 && strcmp(lyn_obj_get_str(grp, "slug", ""), "night_shift") == 0, "a group with odd role and member ids: %s", r.body);
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", "{\"name\":\"Night Shift\"}", cookie, ADMIN) == 422, "the same slug: 422");
    /* refused: not even the name in the same request changes, and the group keeps its roles */
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Renamed\",\"slug\":\"renamed\",\"roleIds\":[99999],\"memberIds\":[]}", (long long)gid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    CHECK(r.status == 422 && strcmp(err_of(&r), "Role #99999 not found.") == 0, "an unknown role: 422: %s", r.body);
    done(&r);
    CHECK(rows_in(app->db, "SELECT 1 FROM lyn_user_groups WHERE name = 'Night shift' AND slug = 'night_shift'") == 1 &&
          rows_in(app->db, "SELECT 1 FROM lyn_user_group_roles") == 1 && rows_in(app->db, "SELECT 1 FROM lyn_user_group_members") == 3, "and nothing changed");
    test_admin_rbac_changes(app, cookie, rid, gid);
    /* inspect a member of the group: the group's roles, and where they come from */
    r = go(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=2", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && strstr(r.body, "\"night_shift\"") && strstr(r.body, "group: Night shift"), "inspect Sam, in Night shift: %.400s", r.body);
    const LynVal *iroles = lyn_obj_get(r.json, "roles");
    CHECK(lyn_obj_get(r.json, "permissions") && lyn_obj_get(r.json, "permissions")->type == LYN_ARR && lyn_arr_len(iroles) >= 1 &&
          has_keys(lyn_arr_get(iroles, 0), "id,slug,name,sources,permissions") && lyn_obj_get(lyn_arr_get(iroles, 0), "sources")->type == LYN_ARR,
          "inspect: the names the page reads (permissions; each role's sources)");
    done(&r);
    /* the names the shared page reads: isCustom, permissionCount, groupCount, memberCount, each group's roles */
    r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, cookie, ADMIN);
    const LynVal *ps = lyn_obj_get(r.json, "permissions"), *rs = lyn_obj_get(r.json, "roles"), *gs = lyn_obj_get(r.json, "groups");
    bool shapes = lyn_arr_len(ps) && lyn_arr_len(rs) && lyn_arr_len(gs);
    for (size_t i = 0; i < lyn_arr_len(ps); i++) shapes = shapes && has_keys(lyn_arr_get(ps, i), "key,label,category,description,isCustom,sources") &&
                                                           lyn_obj_get(lyn_arr_get(ps, i), "isCustom")->type == LYN_BOOL;
    for (size_t i = 0; i < lyn_arr_len(rs); i++) shapes = shapes && has_keys(lyn_arr_get(rs, i), "id,slug,name,permissions,permissionCount,groupCount") &&
                                                           lyn_obj_get(lyn_arr_get(rs, i), "permissionCount")->type == LYN_INT;
    for (size_t i = 0; i < lyn_arr_len(gs); i++) shapes = shapes && has_keys(lyn_arr_get(gs, i), "id,slug,name,roles,memberCount,memberIds,effectivePermissions") &&
                                                           lyn_obj_get(lyn_arr_get(gs, i), "roles")->type == LYN_ARR;
    const LynVal *night = find_by(gs, "slug", "night_shift"), *mine = find_by(ps, "key", "tasks.delete"), *coded = find_by(ps, "key", "reports.see");
    CHECK(shapes && night && lyn_obj_get_int(night, "memberCount", 0) == (int64_t)lyn_arr_len(lyn_obj_get(night, "memberIds")) && lyn_obj_get_int(night, "memberCount", 0) >= 2 && lyn_arr_len(lyn_obj_get(night, "roles")) == 1 &&
          mine && lyn_obj_get_bool(mine, "isCustom", false) && coded && !lyn_obj_get_bool(coded, "isCustom", true),
          "rbac: isCustom, permissionCount, groupCount, memberCount and the group's roles: %.300s", r.body);
    done(&r);
    /* another group, then slugs: its own again is fine, the other's isn't, a new one is */
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", "{\"name\":\"Evening\"}", cookie, ADMIN);
    int64_t gid2 = lyn_obj_get_int(lyn_obj_get(r.json, "group"), "id", 0);
    done(&r);
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Evening\",\"slug\":\"Night Shift\"}", (long long)gid2);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    CHECK(r.status == 422 && strstr(err_of(&r), "already in use"), "a group given another group's slug: 422: %s", r.body);
    done(&r);
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Evening\",\"slug\":\"evening\"}", (long long)gid2);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN) == 200, "its own slug again: 200");
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Evening\",\"slug\":\"Late \u00c9quipe\"}", (long long)gid2);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    CHECK(r.status == 200 && strncmp(lyn_obj_get_str(lyn_obj_get(r.json, "group"), "slug", ""), "late", 4) == 0, "a new slug: %s", r.body);
    done(&r);
    snprintf(body, sizeof(body), "/_lyn/admin/api/rbac/groups?id=%lld", (long long)gid2);
    CHECK(status_of(app, "DELETE", body, NULL, cookie, ADMIN) == 200, "and gone");
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", "{\"id\":99999,\"name\":\"Y\"}", cookie, ADMIN) == 422, "a group that isn't there: 422");
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Day shift\",\"roleIds\":[],\"memberIds\":[]}", (long long)gid);
    r = go(app, "POST", "/_lyn/admin/api/rbac/groups", body, cookie, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "group"), "name", ""), "Day shift") == 0, "a group updated");
    done(&r);
    /* inspect */
    r = go(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=2&check=reports.see", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && strstr(r.body, "reports.see"), "inspect Sam: %.300s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=99999", NULL, cookie, ADMIN);
    CHECK(r.status == 404 && !lyn_obj_get_bool(r.json, "ok", true) && strstr(err_of(&r), "No user has the id 99999"), "inspect an account that isn't there: 404: %s", r.body);
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=99999&check=reports.see", NULL, cookie, ADMIN) == 404, "and with a check: 404");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/rbac/inspect", NULL, cookie, ADMIN) == 400, "inspect without userId: 400");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/rbac/inspect?userId=%20", NULL, cookie, ADMIN) == 400, "inspect with a blank userId: 400");
    /* deletes: id in the body or the query; twice */
    static const char *const NODEL[] = {"{}", "{\"id\":0}", "{\"id\":\"x\"}", "{\"id\":-3}", NULL};
    for (int i = 0; NODEL[i]; i++) {
        CHECK(status_of(app, "DELETE", "/_lyn/admin/api/rbac/roles", NODEL[i], cookie, ADMIN) == 400, "delete role %s: 400", NODEL[i]);
        CHECK(status_of(app, "DELETE", "/_lyn/admin/api/rbac/groups", NODEL[i], cookie, ADMIN) == 400, "delete group %s: 400", NODEL[i]);
    }
    char url[200];
    snprintf(url, sizeof(url), "/_lyn/admin/api/rbac/groups?id=%lld", (long long)gid);
    r = go(app, "DELETE", url, NULL, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "deleted", false), "delete a group by the query");
    done(&r);
    r = go(app, "DELETE", url, NULL, cookie, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "deleted", true), "again: deleted false");
    done(&r);
    snprintf(body, sizeof(body), "{\"id\":%lld}", (long long)rid);
    r = go(app, "DELETE", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "deleted", false), "delete a role by the body");
    done(&r);
    r = go(app, "DELETE", "/_lyn/admin/api/rbac/roles", body, cookie, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "deleted", true), "again: deleted false");
    done(&r);
    r = go(app, "DELETE", "/_lyn/admin/api/rbac/permissions?key=tasks.delete", NULL, cookie, ADMIN);
    CHECK(r.status == 200 && lyn_obj_get_bool(r.json, "deleted", false), "delete a permission by the query");
    done(&r);
    r = go(app, "DELETE", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"tasks.delete\"}", cookie, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "deleted", true), "again, by the body: deleted false");
    done(&r);
    /* no database: Access Control says so */
    LynDb *db = app->db;
    app->db = NULL;
    static const char *const NODB[][2] = {{"POST", "rbac/roles"}, {"POST", "rbac/groups"}, {"POST", "rbac/permissions"}, {"DELETE", "rbac/permissions"},
                                          {"DELETE", "rbac/roles?id=1"}, {"DELETE", "rbac/groups?id=1"}};
    for (size_t i = 0; i < sizeof(NODB) / sizeof(NODB[0]); i++) {
        snprintf(url, sizeof(url), "/_lyn/admin/api/%s", NODB[i][1]);
        r = go(app, NODB[i][0], url, "{\"name\":\"X\",\"key\":\"x.y\"}", NULL, ADMIN);
        CHECK(r.status == 422 && strstr(err_of(&r), "needs a database"), "no database: %s %s: 422 (%d %s)", NODB[i][0], NODB[i][1], r.status, r.body);
        done(&r);
    }
    r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, NULL, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "dbAvailable", true), "no database: rbac says dbAvailable false");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "loginAvailable", true), "no database: no users table to sign in with");
    done(&r);
    app->db = db;
    /* Docs */
    r = go(app, "GET", "/_lyn/admin/api/docs", NULL, cookie, ADMIN);
    const LynVal *sections = lyn_obj_get(r.json, "sections");
    bool shaped = lyn_arr_len(sections) == 9;
    for (size_t i = 0; i < lyn_arr_len(sections) && shaped; i++) shaped = has_keys(lyn_arr_get(sections, i), "id,label,icon,keywords,html");
    CHECK(r.status == 200 && shaped && strstr(r.body, "IDENTIFICATION DIVISION"), "Docs: 9 sections, in COBOL");
    done(&r);
}

/* Sam may hand out what Sam holds. What can't be read isn't "nothing": Sam doesn't take away a group whose roles nobody can
 * name now, no list is short of what is missing (it would be saved like that), and no change goes half on */
static void test_admin_rbac_unreadable(LynApp *app, const char *sam) {
    char group[100], role[200];
    lyn_db_exec_script(app->db, "INSERT INTO lyn_user_groups (name, slug) VALUES ('Above', 'above'); INSERT INTO lyn_user_group_roles (group_id, role_name) SELECT id, 'gods' FROM lyn_user_groups WHERE slug = 'above'");
    LynVal *g = lyn_db_query_one(app->db, "SELECT id, (SELECT rid FROM lyn_roles WHERE name = 'viewers') AS rid FROM lyn_user_groups WHERE slug = 'above'", NULL);
    snprintf(group, sizeof(group), "/_lyn/admin/api/rbac/groups?id=%lld", (long long)lyn_obj_get_int(g, "id", 0));
    snprintf(role, sizeof(role), "{\"id\":%lld,\"name\":\"Viewers\",\"permissions\":[\"reports.see\"]}", (long long)lyn_obj_get_int(g, "rid", 0));
    lyn_free(g);
    CHECK(status_of(app, "DELETE", group, NULL, sam, ADMIN) == 403, "a group of a role with more isn't Sam's to delete: 403");
    const char *UNREAD = "The database can't be read. The server's terminal or log has the details.";
    const struct { const char *method, *url, *body, *said; } ASK[] = {
        {"DELETE", group, NULL, "Nothing was saved: integer overflow"}, {"POST", "/_lyn/admin/api/rbac/roles", role, "Nothing was saved: integer overflow"},
        {"GET", "/_lyn/admin/api/rbac", NULL, UNREAD}, {"GET", "/_lyn/admin/api/rbac/inspect?userId=2", NULL, UNREAD},
        {"GET", "/_lyn/admin/api/rbac/inspect?userId=2&check=reports.see", NULL, UNREAD}, {"GET", "/_lyn/admin/api/export.csv?table=lyn_roles", NULL, UNREAD}};
    /* why the database fails is for the developer at this computer */
    static const char *const WHO[] = {"", ", in production", ", from elsewhere", ", through a tunnel"};
    for (int who = 0; who < 4; who++) {
        lyn_db_exec_script(app->db, "ALTER TABLE lyn_roles RENAME TO roles_kept; CREATE VIEW lyn_roles AS SELECT name, label, description, abs(-9223372036854775807 - (rid > 0)) AS rid FROM roles_kept");
        app->db->quiet = true;
        app->env.is_prod = who == 1;
        for (size_t i = 0; i < sizeof(ASK) / sizeof(*ASK); i++) {
            R r = go(app, ASK[i].method, ASK[i].url, ASK[i].body, sam, who == 2 ? HDR("X-Lyn-Admin", "1", "_ip", "192.0.2.7") : who == 3 ? HDR("X-Lyn-Admin", "1", "X-Forwarded-For", "192.0.2.7") : ADMIN);
            char want[80];
            snprintf(want, sizeof(want), "%s", ASK[i].said);
            bool saving = ASK[i].said != UNREAD;
            if (who && saving) *strchr(want, ':') = '\0';
            CHECK(r.status == (saving ? 500 : 503) && strcmp(err_of(&r), want) == 0, "roles that can't be read%s: %s %s: %s: %d %.300s", WHO[who], ASK[i].method, ASK[i].url, want, r.status, r.body);
            done(&r);
        }
        app->env.is_prod = false;
        app->db->quiet = false;
        lyn_db_exec_script(app->db, "DROP VIEW lyn_roles; ALTER TABLE roles_kept RENAME TO lyn_roles");
    }
    CHECK(rows_in(app->db, "SELECT 1 FROM lyn_user_group_roles r JOIN lyn_user_groups g ON g.id = r.group_id WHERE g.slug = 'above' AND r.role_name = 'gods'") == 1, "the group is still there, with its role");
    CHECK(status_of(app, "DELETE", group, NULL, sam, ADMIN) == 403 && status_of(app, "POST", "/_lyn/admin/api/rbac/roles", role, sam, ADMIN) == 200 && status_of(app, "GET", "/_lyn/admin/api/rbac", NULL, sam, ADMIN) == 200,
          "and as before when they can be read again");
    lyn_db_exec_script(app->db, "DELETE FROM lyn_user_group_roles WHERE group_id = (SELECT id FROM lyn_user_groups WHERE slug = 'above'); DELETE FROM lyn_user_groups WHERE slug = 'above'");
}

static void test_admin_ability(LynApp *app) {
    printf("[19] Admin: lyn.json \"admin\": {\"ability\"} and Access Control for others\n");
    LynVal *cfg = lyn_obj_get(app->config, "admin");
    lyn_obj_set_str(cfg, "ability", "admin.access");
    lyn_obj_set_str(cfg, "title", "Back <Office>");
    R r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"mia@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.7.1"));
    CHECK(r.status == 403 && strstr(err_of(&r), "required 'admin.access' permission"), "Mia lacks the ability: 403: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"sam@example.com\",\"password\":\"ann-password-1\"}", NULL, ADMIN_IP("127.0.7.1"));
    CHECK(r.status == 200, "Sam has it: %s", r.body);
    char *sam = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, sam, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "title", ""), "Back <Office>") == 0 && strcmp(lyn_obj_get_str(r.json, "mode", ""), "guarded") == 0,
          "lyn.json's title; mode guarded");
    CHECK(item_of(r.json, "admin_rpc:ADMIN-PERM") && !item_of(r.json, "admin_rpc:ADMIN-GUARDED") && !item_of(r.json, "rpc:BOSS-ONLY") && item_of(r.json, "admin_rpc:ADMIN-POKE"),
          "items Sam may use, and not the admin's");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-GUARDED\"}", sam, ADMIN);
    CHECK(r.status == 403 && strcmp(err_of(&r), "Forbidden") == 0, "and can't run them: 403");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-PERM\"}", sam, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "result", ""), "perm") == 0, "@Permission(\"reports.see\") for Sam: 200");
    done(&r);
    /* Access Control: Sam has admin.rbac, so may hand out what Sam holds, nothing more */
    CHECK(status_of(app, "GET", "/_lyn/admin/api/rbac", NULL, sam, ADMIN) == 200, "Sam may see Access Control");
    r = go(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"reports.see\",\"label\":\"See reports\"}", sam, ADMIN);
    CHECK(r.status == 200, "a permission Sam holds: 200: %s", r.body);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"secret.thing\"}", sam, ADMIN);
    CHECK(r.status == 403 && strstr(err_of(&r), "This needs the 'secret.thing' permission"), "one Sam doesn't: 403: %s", r.body);
    done(&r);
    CHECK(status_of(app, "DELETE", "/_lyn/admin/api/rbac/permissions?key=secret.thing", NULL, sam, ADMIN) == 403, "nor delete it");
    r = go(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Viewers\",\"permissions\":[\"reports.see\"]}", sam, ADMIN);
    int64_t vid = lyn_obj_get_int(lyn_obj_get(r.json, "role"), "id", 0);
    CHECK(r.status == 200 && vid > 0, "a role of what Sam holds: 200");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", "{\"name\":\"Gods\",\"permissions\":[\"*\"]}", sam, ADMIN) == 403, "a role of everything: 403");
    /* what is denied to Sam isn't Sam's to give, also under a wider rule */
    lyn_db_exec_script(app->db, "INSERT INTO lyn_role_permissions (role_name, permission_name, effect) VALUES ('staff', 'tasks.*', 'allow');"
                                "INSERT INTO lyn_user_permissions (user_id, permission_name, effect) VALUES ('2', 'tasks.delete', 'deny');");
    static const struct { const char *perms; int status; } GIVE[] = {{"[\"tasks.edit\"]", 200}, {"[\"tasks.delete\"]", 403}, {"[\"TASKS.Delete\"]", 403}, {"[\"tasks.*\"]", 403}, {"[\"tasks.edit\",\"tasks.delete\"]", 403}};
    for (size_t i = 0; i < sizeof(GIVE) / sizeof(GIVE[0]); i++) {
        char give[200];
        snprintf(give, sizeof(give), "{\"name\":\"Give %zu\",\"permissions\":%s}", i, GIVE[i].perms);
        CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", give, sam, ADMIN) == GIVE[i].status, "Sam has tasks.* without tasks.delete, and gives %s: %d", GIVE[i].perms, GIVE[i].status);
    }
    CHECK(rows_in(app->db, "SELECT 1 FROM lyn_roles WHERE name LIKE 'give%'") == 1, "only the first one was made");
    CHECK(lyn_rbac_holds(app->db, "2", "staff", "tasks.edit") && !lyn_rbac_holds(app->db, "2", "staff", "tasks.delete"), "Sam holds one and not the other");
    lyn_db_exec_script(app->db, "ALTER TABLE lyn_user_permissions RENAME TO kept; CREATE VIEW lyn_user_permissions AS SELECT * FROM kept WHERE abs(-9223372036854775807 - (rowid > 0)) > 0");
    app->db->quiet = true;
    CHECK(!lyn_rbac_holds(app->db, "2", "staff", "tasks.delete") && !lyn_rbac_holds(app->db, "2", "staff", "tasks.edit"), "with a denial that can't be read Sam holds neither");
    app->db->quiet = false;
    lyn_db_exec_script(app->db, "DROP VIEW lyn_user_permissions; ALTER TABLE kept RENAME TO lyn_user_permissions");
    CHECK(lyn_rbac_holds(app->db, "2", "staff", "tasks.edit"), "and as before when it can be read again");
    lyn_db_exec_script(app->db, "DELETE FROM lyn_role_permissions WHERE role_name = 'staff' AND permission_name = 'tasks.*'; DELETE FROM lyn_user_permissions WHERE user_id = '2';");
    char body[200];
    snprintf(body, sizeof(body), "{\"name\":\"Mine\",\"roleIds\":[%lld]}", (long long)vid);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", body, sam, ADMIN) == 200, "a group of a role Sam may hand out");
    LynVal *gods = json_of("{\"name\":\"Gods\",\"slug\":\"gods\",\"permissions\":[\"secret.thing\"]}");
    char err[200];
    LynVal *g = lyn_rbac_save_role(app->db, gods, err, sizeof(err));
    int64_t gid = lyn_obj_get_int(g, "id", 0);
    lyn_free(g); lyn_free(gods);
    snprintf(body, sizeof(body), "{\"name\":\"Theirs\",\"roleIds\":[%lld]}", (long long)gid);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/groups", body, sam, ADMIN) == 403, "a group of a role with more: 403");
    snprintf(body, sizeof(body), "/_lyn/admin/api/rbac/roles?id=%lld", (long long)gid);
    CHECK(status_of(app, "DELETE", body, NULL, sam, ADMIN) == 403, "deleting a role with more: 403");
    snprintf(body, sizeof(body), "{\"id\":%lld,\"name\":\"Gods\",\"permissions\":[]}", (long long)gid);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/roles", body, sam, ADMIN) == 403, "emptying a role with more: 403");
    test_admin_rbac_unreadable(app, sam);
    /* Mia, signed in to the app (not the console), may not even look */
    R mia = go(app, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":3}", NULL, STUDIO);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, mia.cookie, ADMIN);
    CHECK(r.status == 403, "an app account without the ability: 403");
    done(&r);
    r = go(app, "GET", "/_lyn/admin", NULL, mia.cookie, NULL);
    CHECK(r.status == 403 && strstr(r.body, "admin.access"), "and the page says why");
    done(&r);
    done(&mia);
    /* a guest: sign in */
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN) == 401, "a guest: 401");
    /* the console's own account is the administrator */
    setenv("LYN_ADMIN_PASSWORD", "correct horse 1", 1);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"admin\",\"password\":\"correct horse 1\"}", NULL, ADMIN_IP("127.0.7.2"));
    char *boss = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, boss, ADMIN);
    CHECK(r.status == 200 && item_of(r.json, "admin_rpc:ADMIN-POKE"), "LYN_ADMIN_PASSWORD's account gets in");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"secret.thing\"}", boss, ADMIN) == 200, "and may hand out anything");
    unsetenv("LYN_ADMIN_PASSWORD");
    setenv("LYN_ADMIN_TOKEN", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken!", 1);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/rbac/permissions", "{\"key\":\"other.thing\"}", NULL, HDR("X-Lyn-Admin", "1", "X-Lyn-Admin-Token", "t0ken-t0ken-t0ken-t0ken-t0ken-t0ken!")) == 200,
          "the token may hand out anything");
    unsetenv("LYN_ADMIN_TOKEN");
    /* Sam without admin.rbac: no Access Control */
    lyn_perms_revoke_role_perm(app->perms, "staff", "admin.rbac");
    r = go(app, "GET", "/_lyn/admin/api/rbac", NULL, sam, ADMIN);
    CHECK(r.status == 403 && strstr(err_of(&r), "Access Control is for administrators"), "without admin.rbac: 403: %s", r.body);
    done(&r);
    free(sam);
    free(boss);
    lyn_obj_del(cfg, "ability");
    lyn_obj_del(cfg, "title");
}

static void test_admin_production(LynApp *app) {
    printf("[20] Admin and Studio in production\n");
    app->env.is_prod = true;
    R r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "\"studioUrl\":null") && strstr(r.body, "\"devAccounts\":[]"), "the sign-in page: no Studio link, no quick sign-in");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN) == 403, "dev-login: 403");
    CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN) == 401, "a guest: 401");
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "shop.example.com")) == 403, "the users table alone: only local names, unless LYN_ADMIN_HOSTS");
    setenv("LYN_ADMIN_HOSTS", "shop.example.com", 1);
    CHECK(status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "shop.example.com", "_ip", "203.0.113.9")) == 200, "with LYN_ADMIN_HOSTS: from anywhere");
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"ann@example.com\",\"password\":\"ann-password-1\"}", NULL,
           HDR("X-Lyn-Admin", "1", "Host", "shop.example.com", "_ip", "203.0.113.9"));
    CHECK(r.status == 200, "an administrator signs in: %s", r.body);
    char *cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, cookie, HDR("X-Lyn-Admin", "1", "Host", "shop.example.com", "_ip", "203.0.113.9"));
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "mode", ""), "guarded") == 0 && lyn_obj_get(r.json, "studioUrl")->type == LYN_NULL, "mode guarded, no Studio");
    done(&r);
    CHECK(status_of(app, "POST", "/_lyn/admin/api/invoke", "{\"id\":\"admin_rpc:ADMIN-POKE\"}", cookie,
                    HDR("X-Lyn-Admin", "1", "Host", "shop.example.com", "Origin", "https://evil.example")) == 403, "another site's call: 403");
    unsetenv("LYN_ADMIN_HOSTS");
    free(cookie);
    /* production without any setting: the console is off */
    lyn_db_exec_script(app->db, "ALTER TABLE users RENAME TO users_away;");
    r = go(app, "GET", "/_lyn/admin", NULL, NULL, NULL);
    CHECK(r.status == 403 && strcmp(err_of(&r), "Forbidden") == 0, "nothing set: 403");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/login", "{\"email\":\"a\",\"password\":\"b\"}", NULL, ADMIN_IP("127.0.8.1"));
    CHECK(r.status == 400 && strstr(err_of(&r), "No authentication backend"), "login: no backend: 400");
    done(&r);
    app->env.is_prod = false;
    /* development without a users table: this computer, no sign-in */
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "mode", ""), "dev-loopback") == 0 && !lyn_obj_get_bool(r.json, "loggedIn", true) &&
          !lyn_obj_get_bool(r.json, "loginAvailable", true), "development, no users table: open on this computer");
    done(&r);
    CHECK(status_of(app, "GET", "/_lyn/admin", NULL, NULL, NULL) == 200, "the console's page");
    lyn_db_exec_script(app->db, "ALTER TABLE users_away RENAME TO users;");
    /* lyn.json without a name, or an unknown auth table */
    LynVal *name = lyn_clone(lyn_obj_get(app->config, "name"));
    lyn_obj_del(app->config, "name");
    r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
    CHECK(strstr(r.body, "<title>Lyn Admin") || strstr(r.body, "Lyn Admin"), "no name: Lyn Admin");
    done(&r);
    lyn_obj_set(app->config, "name", name);
    LynVal *auth = lyn_obj_get(app->config, "auth");
    lyn_obj_set_str(auth, "table", "bad name;");
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
    CHECK(r.status == 200 && !lyn_obj_get_bool(r.json, "loginAvailable", true), "an auth table that isn't there: as none");
    done(&r);
    lyn_obj_set_str(auth, "table", "users");
    lyn_obj_set_str(auth, "id", "id; DROP");
    r = dev_login(app, "1");
    CHECK(r.status == 403, "an auth id column that isn't there: nobody has that id, and the column id isn't taken instead");
    done(&r);
    lyn_obj_del(auth, "id");
}

/* Apps with little in them: no source folder, no pages, no admin items; no .env */
static void test_small_apps(void) {
    printf("[22] an app with nothing in it, and one without .env\n");
    rm_rf(TMP "/bare");
    put(TMP "/bare/lyn.json", "{\"name\": \"Bare\", \"database\": \":memory:\"}");
    put(TMP "/bare/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\r\n");
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/bare", &errs);
    const LynVal *e = lyn_arr_get(errs, 0);
    CHECK(!a && strcmp(lyn_obj_get_str(e, "code", ""), "FILE") == 0 && strstr(lyn_obj_get_str(e, "message", ""), "no .lyncb or .lcob files in ui") &&
          strstr(lyn_obj_get_str(e, "message", ""), "lyncb new"), "no ui/ folder at all: not an app, and the error says what to do: %s", errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    lyn_free(errs);
    /* one file in ui/, nothing else */
    put(TMP "/bare/ui/pages/Index.lyncb", HELLO_SRC);
    errs = NULL;
    a = lyn_app_load(TMP "/bare", &errs);
    CHECK(a != NULL, "only ui/pages/Index.lyncb: the app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (a) {
        R r = go(a, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
        CHECK(r.status == 200 && lyn_obj_get_int(r.json, "pagesCount", -1) == 1 && lyn_obj_get_int(r.json, "endpointsCount", -1) == 0 &&
              lyn_obj_get_int(r.json, "tablesCount", -1) >= 0, "overview of nothing: %s", r.body);
        done(&r);
        static const char *const READS[] = {"routes", "graph", "services", "middlewares", "impersonation", "db/tables", "migrations", "queue", "cache", "profiler", "diagnostics", "ui/catalog", NULL};
        for (int i = 0; READS[i]; i++) {
            char url[100];
            snprintf(url, sizeof(url), "/_lyn/studio/api/%s", READS[i]);
            r = go(a, "GET", url, NULL, NULL, NULL);
            CHECK(r.status == 200 && r.json, "%s of an empty app: 200", READS[i]);
            done(&r);
        }
        r = go(a, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO);
        CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "applied")) == 0, "no migrations folder: nothing to run");
        done(&r);
        r = go(a, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
        CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "items")) == 0 && lyn_arr_len(lyn_obj_get(r.json, "groups")) == 0 &&
              strcmp(lyn_obj_get_str(r.json, "title", ""), "Bare Admin") == 0, "the console of an app without admin items: %s", r.body);
        done(&r);
        CHECK(lyn_admin_count(a) == 0, "lyncb list counts 0 admin views");
        r = go(a, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
        CHECK(r.status == 200 && strstr(r.body, "\"devAccounts\":[]"), "no users table: nobody for the quick sign-in");
        done(&r);
        CHECK(status_of(a, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN) == 403, "and dev-login finds nobody");
        /* no users table: an id is someone when a group or a role names it */
        r = go(a, "GET", "/_lyn/admin/api/rbac/inspect?userId=7", NULL, NULL, ADMIN);
        CHECK(r.status == 404 && strstr(err_of(&r), "No user has the id 7"), "no users table, an id nothing names: 404: %s", r.body);
        done(&r);
        if (a->db) {
            r = go(a, "POST", "/_lyn/admin/api/rbac/groups", "{\"name\":\"Crew\",\"memberIds\":[7]}", NULL, ADMIN);
            CHECK(r.status == 200, "a group with member 7: %s", r.body);
            done(&r);
            r = go(a, "GET", "/_lyn/admin/api/rbac/inspect?userId=7", NULL, NULL, ADMIN);
            CHECK(r.status == 200 && strcmp(lyn_obj_get_str(lyn_obj_get(r.json, "user"), "id", ""), "7") == 0 && lyn_arr_len(lyn_obj_get(r.json, "groups")) == 1,
                  "no users table, an id a group names: inspected: %s", r.body);
            done(&r);
        }
        r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Note\",\"fields\":\"body:text\"}", NULL, STUDIO);
        CHECK(r.status == 200 && exists(TMP "/bare/ui/pages/Notes.lyncb"), "ui/crud makes ui/pages when there is none: %s", r.body);
        done(&r);
        /* accounts tables of other shapes: the name from full_name, username or email, else #id */
        static const char *const SHAPES[][3] = {{"p_full", "full_name", "Ann Lee"}, {"p_user", "username", "ann"}, {"p_mail", "email", "ann@example.com"},
                                                {"p_none", "nickname", "#1"}};
        LynVal *auth = lyn_obj();
        lyn_obj_set(a->config, "auth", auth);
        for (int i = 0; i < 4; i++) {
            char sql[200];
            snprintf(sql, sizeof(sql), "CREATE TABLE %s (id INTEGER PRIMARY KEY, %s TEXT); INSERT INTO %s VALUES (1, '%s')", SHAPES[i][0], SHAPES[i][1], SHAPES[i][0],
                     i == 3 ? "x" : SHAPES[i][2]);
            lyn_db_exec_script(a->db, sql);
            lyn_obj_set_str(auth, "table", SHAPES[i][0]);
            LynVal *list = lyn_accounts_list(a, 10);
            const char *nm = lyn_obj_get_str(lyn_arr_get(list, 0), "name", "");
            CHECK(i == 3 ? !*nm : strcmp(nm, SHAPES[i][2]) == 0, "accounts of %s: name %s", SHAPES[i][0], nm);
            lyn_free(list);
            LynVal *users = lyn_rbac_users(a);
            const LynVal *u0 = lyn_arr_get(users, 0);
            CHECK(strcmp(lyn_obj_get_str(u0, "name", ""), SHAPES[i][2]) == 0 && strcmp(lyn_obj_get_str(u0, "id", ""), "1") == 0, "Access Control lists %s", SHAPES[i][2]);
            lyn_free(users);
        }
        /* a user name with quotes, a backslash and </script>: the sign-in page keeps it inside its script */
        lyn_db_exec_script(a->db, "CREATE TABLE users (id INTEGER PRIMARY KEY, username TEXT, role TEXT); "
                                  "INSERT INTO users VALUES (1, 'Al \"The\" \\ Pal </script><script>alert(1)</script>', 'admin')");
        lyn_obj_set_str(auth, "table", "users");
        r = go(a, "GET", "/_lyn/admin/login", NULL, NULL, NULL);
        CHECK(r.status == 200 && !strstr(r.body, "</script><script>alert") && strstr(r.body, "Al \\u0022The\\u0022 \\\\ Pal \\u003C/script\\u003E"),
              "a user name with quotes and </script> on the sign-in page: escaped");
        done(&r);
        lyn_app_free(a);
    }
    /* @Admin of older apps: renderer=, groupOrder= on more than one item, a parameter of a type there is no input for
     * (an unknown renderer= doesn't compile: see the annotation tests) */
    rm_rf(TMP "/odd");
    put(TMP "/odd/lyn.json", "{\"name\": \"Odd\", \"database\": \":memory:\"}");
    put(TMP "/odd/ui/pages/Index.lyncb",
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
        "       01 WS-A               PIC X(20)   VALUE \"none\" IS STATE.\n       PROCEDURE DIVISION.\n"
        "           RETURN ( <main><p>{WS-A}</p><button onClick={CALL \"ODD-STAFF\" GIVING WS-A}>s</button></main> ).\n       END PROGRAM Index.\n");
    put(TMP "/odd/ui/Odd.lyncb",
        PROG("ODD-A", "*> @Endpoint(GET, \"/api/odd/a\")\n*> @Admin(title=\"A\", group=\"Misc\", groupOrder=9)\n*> @Params(x: object, n: int)\n", NOFIELDS,
             "           CALL \"LYN-RES-JSON\" USING \"[]\"\n           GOBACK.\n")
        PROG("ODD-B", "*> @Endpoint(POST, \"/api/odd/b\")\n*> @Admin(title=\"B\", group=\"Misc\", groupOrder=3, renderer=\"kv\")\n", NOFIELDS,
             "           CALL \"LYN-RES-JSON\" USING \"{}\"\n           GOBACK.\n")
        PROG("ODD-STAFF", "*> @Auth(\"staff\", \"night\")\n", NOFIELDS, TEXTOUT("s"))
        PROG("ODD-C", "*> @Endpoint(POST, \"/api/odd/c\")\n*> @Admin(title=\"C\", group=\"Misc\", groupOrder=7)\n", NOFIELDS,
             "           CALL \"LYN-RES-JSON\" USING \"{}\"\n           GOBACK.\n"));
    errs = NULL;
    a = lyn_app_load(TMP "/odd", &errs);
    CHECK(a != NULL, "the odd app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (a) {
        R r = go(a, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
        const LynVal *items = lyn_obj_get(r.json, "items"), *ia = find_by(items, "title", "A"), *ib = find_by(items, "title", "B");
        const LynVal *misc = find_by(lyn_obj_get(r.json, "groups"), "name", "Misc");
        const LynVal *px = find_by(lyn_obj_get(ia, "params"), "name", "x"), *pn = find_by(lyn_obj_get(ia, "params"), "name", "n");
        CHECK(r.status == 200 && lyn_arr_len(items) == 3 && !strstr(r.body, "ODD-STAFF") && !strstr(r.body, "Odd Staff"), "three items; a browser function for staff isn't one: %.300s", r.body);
        CHECK(strcmp(lyn_obj_get_str(ia, "type", ""), "table") == 0, "no type: guessed (GET: table): %s", lyn_obj_get_str(ia, "type", ""));
        CHECK(strcmp(lyn_obj_get_str(ib, "type", ""), "detail") == 0, "renderer=\"kv\": detail");
        CHECK(strcmp(lyn_obj_get_str(px, "valueType", ""), "mixed") == 0 && strcmp(lyn_obj_get_str(px, "input", ""), "json") == 0, "x: object: mixed, a JSON input");
        CHECK(strcmp(lyn_obj_get_str(pn, "input", ""), "number") == 0, "n: int: a number input");
        CHECK(misc && lyn_obj_get_int(misc, "order", 0) == 3 && lyn_obj_get_int(misc, "count", 0) == 3, "the group's order is the smallest groupOrder of its items: %s", misc ? lyn_json_stringify(misc) : "");
        done(&r);
        lyn_app_free(a);
    }
    rm_rf(TMP "/odd");
    /* no .env in development: a random key, kept in .lyn-cache/dev-key (only for this account) and used again */
    rm_rf(TMP "/noenv");
    put(TMP "/noenv/lyn.json", "{\"name\": \"No env\"}");
    put(TMP "/noenv/ui/pages/Index.lyncb", HELLO_SRC);
    errs = NULL;
    a = lyn_app_load(TMP "/noenv", &errs);
    CHECK(a != NULL, "no .env in development: the app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    char *key1 = slurp(TMP "/noenv/.lyn-cache/dev-key");
    struct stat st;
    CHECK(key1 && strlen(key1) == 64 && stat(TMP "/noenv/.lyn-cache/dev-key", &st) == 0 && (st.st_mode & 0777) == 0600, "a random dev key, 0600");
    if (a) {
        R r = go(a, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
        CHECK(r.status == 200 && lyn_arr_len(lyn_obj_get(r.json, "env")) == 0, "Studio shows an empty .env: %s", r.status == 200 ? "" : r.body);
        done(&r);
        lyn_app_free(a);
    }
    errs = NULL;
    a = lyn_app_load(TMP "/noenv", &errs);
    char *key2 = slurp(TMP "/noenv/.lyn-cache/dev-key");
    CHECK(a && key1 && key2 && strcmp(key1, key2) == 0, "a restart keeps the same dev key (nobody is signed out)");
    free(key1);
    free(key2);
    if (a) lyn_app_free(a);
    lyn_free(errs);
    /* production without APP_KEY: refused, and nothing runs */
    put(TMP "/noenv/.env", "APP_ENV=production\r\n");
    errs = NULL;
    a = lyn_app_load(TMP "/noenv", &errs);
    const LynVal *e2 = lyn_arr_get(errs, 0);
    CHECK(!a && strcmp(lyn_obj_get_str(e2, "code", ""), "APP_KEY") == 0 && strstr(lyn_obj_get_str(e2, "message", ""), "APP_KEY"), "production without APP_KEY: %s", errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    LynApp *b = lyn_app_broken(TMP "/noenv", errs);
    CHECK(status_of(b, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL) == 404, "and no Studio in production, also when broken");
    lyn_app_free(b);
    lyn_free(errs);
    /* LYN_ENV, else APP_ENV: one that is set to nothing says nothing */
    static const struct { const char *dotenv; bool prod; } ENVS[] = {
        {"LYN_ENV=\nAPP_ENV=production\n", true}, {"APP_ENV=Prod\r\nLYN_ENV=\"\"\r\n", true}, {"LYN_ENV=\"  \"\nAPP_ENV=production\n", true}, {"LYN_ENV=development\nAPP_ENV=production\n", false},
        {"LYN_ENV=production\nAPP_ENV=local\n", true}, {"LYN_ENV=\" production \"\n", true}, {"LYN_ENV=\nAPP_ENV=\n", false}, {"LYN_ENV=productive\n", true}, {"# LYN_ENV=production\n", false},
        /* a comment behind the value, a byte order mark, blanks and quotes in it: none of them makes development of a server */
        {"APP_ENV=\"production\" # live\n", true}, {"APP_ENV=production # live\r\n", true}, {"APP_ENV=production\t# live\n", true}, {"APP_ENV='production'\t# it's live\n", true}, {"\xEF\xBB\xBF" "APP_ENV=production\n", true},
        {"\xEF\xBB\xBFLYN_ENV = prod\n", true}, {"# caf\xE9\nAPP_ENV=production\nNAME=caf\xE9\n", true}, {"export APP_ENV=\"production\"#\n", true}, {"APP_ENV= # not yet\n", false},
        {"APP_ENV=\"development\" # here\n", false}, {"APP_ENV=Dev\n", false}, {"APP_ENV= LOCAL \n", false}, {"APP_ENV=test\n", false}, {"LYN_ENV=Testing\n", false}, {"APP_ENV=staging\n", true}, {"APP_ENV=\"\"\n", false}};
    stderr_to(TMP "/env.err");
    for (size_t i = 0; i < sizeof(ENVS) / sizeof(*ENVS); i++) {
        LynEnv e;
        put(TMP "/noenv/.env", ENVS[i].dotenv);
        lyn_env_init(&e, TMP "/noenv");
        CHECK(lyn_env_is_prod(&e) == ENVS[i].prod && !e.unreadable, "%s: %s", ENVS[i].dotenv, ENVS[i].prod ? "production" : "development");
        lyn_env_free(&e);
    }
    LynEnv twice;
    lyn_env_init(&twice, TMP "/noenv");
    lyn_env_free(&twice);
    put(TMP "/noenv/.env", "APP_ENV=staging\n");
    for (int i = 0; i < 2; i++) { lyn_env_init(&twice, TMP "/noenv"); lyn_env_free(&twice); }
    char *warned = stderr_back(TMP "/env.err");
    const char *staging = strstr(warned, "APP_ENV is \"staging\", which Lyn doesn't know: it counts as production");
    CHECK(staging && !strstr(staging + 30, "is \"staging") && strstr(warned, "LYN_ENV is \"productive\"") && !strstr(warned, "\"local\""), "a name that isn't known is said, once: %s", warned);
    free(warned);
    static const char *const VALUES[][3] = {{"A=\"it # is\" # a comment", "A", "it # is"}, {"A='it''s' #x", "A", "it''s"}, {"A=a#b", "A", "a#b"}, {"A=\"open # one", "A", "\"open"}, {"A=pass\"word\"", "A", "pass\"word\""},
                                            {"A=\"x\" y", "A", "\"x\" y"}, {"A=#b", "A", "#b"}, {"A=\"\"", "A", ""}, {"export B = c d # e", "B", "c d"}};
    for (size_t i = 0; i < sizeof(VALUES) / sizeof(*VALUES); i++) {
        LynEnv e;
        put(TMP "/noenv/.env", VALUES[i][0]);
        lyn_env_init(&e, TMP "/noenv");
        CHECK(strcmp(lyn_env_get(&e, VALUES[i][1], "none"), VALUES[i][2]) == 0, "%s: %s", VALUES[i][0], lyn_env_get(&e, VALUES[i][1], "none"));
        lyn_env_free(&e);
    }
    /* not text: the settings in it would be none */
    lyn_write_file_atomic(TMP "/noenv/.env", "\xFF\xFE" "A\0P\0P\0_\0E\0N\0V\0=\0d\0e\0v\0", 24, 0600);
    LynEnv wide;
    lyn_env_init(&wide, TMP "/noenv");
    CHECK(wide.unreadable && lyn_env_is_prod(&wide), "an .env in UTF-16 can't be read, and nobody takes it for development");
    lyn_env_free(&wide);
    /* A setting that can't be read isn't one that isn't there: without .env a production server would run in development,
     * and without lyn.json the console would forget who may use it. So the app doesn't start (a folder with the name, as
     * Docker makes one for a file that is missing; or a file of another account) */
    static const char *const NAMES[] = {".env", "lyn.json"};
    for (int i = 0; i < 8; i++) {
        const char *name = NAMES[i % 2], *how = i % 4 < 2 ? "a folder" : "a file of somebody else";
        bool folder = i % 4 < 2, only_check = i >= 4;
        char p[300];
        snprintf(p, sizeof(p), TMP "/noenv/%s", name);
        put(TMP "/noenv/.env", "LYN_ENV=development\n");
        rm_rf(p);
        if (folder) lyn_mkdir_p(p);
        else { put(p, i % 2 ? "{}" : "LYN_ENV=development\n"); chmod(p, 0); }
        errs = NULL;
        a = only_check ? NULL : lyn_app_load(TMP "/noenv", &errs);
        bool fine = only_check ? lyn_app_build(TMP "/noenv", &errs) : a != NULL;
        const LynVal *said = lyn_arr_get(errs, 0);
        const char *file = lyn_obj_get_str(said, "file", "");
        if (folder || geteuid() != 0) /* (root reads everything) */
            CHECK(!fine && strstr(lyn_obj_get_str(said, "message", ""), "can't be read") && strlen(file) > strlen(name) && strcmp(file + strlen(file) - strlen(name), name) == 0,
                  "%s is %s%s: %s", name, how, only_check ? ", lyncb check" : "", errs ? lyn_json_stringify(errs) : "");
        if (a) lyn_app_free(a);
        lyn_free(errs);
        rm_rf(p);
    }
    rm_rf(TMP "/bare");
    rm_rf(TMP "/noenv");
}

/* Projects that are odd in other ways: two components at one address, a database that can't be opened,
 * mail and cache drivers, a source folder inside another, contexts, the CSS version */
static void test_project_odds(void) {
    printf("[24] odd projects\n");
    static const char *KEY = "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n";
    /* two components with the same @Route */
    rm_rf(TMP "/dup");
    put(TMP "/dup/.env", KEY);
    put(TMP "/dup/ui/pages/Index.lyncb", HELLO_SRC);
    put(TMP "/dup/ui/pages/Same.lyncb",
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Same.\n       PROCEDURE DIVISION.\n           RETURN ( <p>1</p> ).\n       END PROGRAM Same.\n");
    put(TMP "/dup/ui/Two.lyncb",
        "*> @Route(\"/same\")\n       IDENTIFICATION DIVISION.\n       PROGRAM-ID. P-TWO.\n       PROCEDURE DIVISION.\n           RETURN ( <p>2</p> ).\n       END PROGRAM P-TWO.\n");
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/dup", &errs);
    const LynVal *e = lyn_arr_get(errs, 0);
    CHECK(!a && strcmp(lyn_obj_get_str(e, "code", ""), "ROUTE") == 0 && strstr(lyn_obj_get_str(e, "message", ""), "already has the address /same") &&
          strstr(lyn_obj_get_str(e, "file", ""), "Same.lyncb"), "ui/pages/Same.lyncb and a @Route(\"/same\"): a ROUTE error: %s", errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    lyn_free(errs);
    rm_rf(TMP "/dup");
    /* two files whose names between the brackets differ take the same addresses; a file with a @Route page may keep components beside it */
    static const char PAGE[] = "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. %s.\n       PROCEDURE DIVISION.\n           RETURN ( <p>%s</p> ).\n       END PROGRAM %s.\n";
    char one[600];
    put(TMP "/dup/.env", KEY);
    put(TMP "/dup/ui/pages/Index.lyncb", HELLO_SRC);
    snprintf(one, sizeof(one), PAGE, "ById", "1", "ById");
    put(TMP "/dup/ui/pages/x/[id]/edit.lyncb", one);
    snprintf(one, sizeof(one), PAGE, "BySlug", "2", "BySlug");
    put(TMP "/dup/ui/pages/x/[slug]/Edit.lyncb", one);
    errs = NULL;
    a = lyn_app_load(TMP "/dup", &errs);
    char *told = errs ? lyn_json_stringify(errs) : lyn_strdup("");
    CHECK(!a && strstr(told, "\"ROUTE\"") && strstr(told, "/x/[id]/edit") && strstr(told, "/x/[slug]/edit") && strstr(told, "[id]/edit.lyncb already has"), "x/[id]/edit beside x/[slug]/edit: an error that names both: %s", told);
    free(told);
    if (a) lyn_app_free(a);
    lyn_free(errs);
    static const char *const APART[] = {"/x/new/edit", "/x/{slug}", "/y/:slug/edit", "/x/[slug]/edit/more", "/x/:id/view", NULL};
    for (int i = 0; APART[i]; i++) {
        snprintf(one, sizeof(one), "*> @Route(\"%s\")\n       IDENTIFICATION DIVISION.\n       PROGRAM-ID. BySlug.\n       PROCEDURE DIVISION.\n           RETURN ( <p>2</p> ).\n       END PROGRAM BySlug.\n\n"
                                   "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Beside.\n       PROCEDURE DIVISION.\n           RETURN ( <p>3</p> ).\n       END PROGRAM Beside.\n", APART[i]);
        put(TMP "/dup/ui/pages/x/[slug]/Edit.lyncb", one);
        errs = NULL;
        a = lyn_app_load(TMP "/dup", &errs);
        told = errs ? lyn_json_stringify(errs) : lyn_strdup("");
        CHECK(a && lyn_arr_len(a->routes) == 3, "x/[id]/edit beside @Route(\"%s\"): two pages, and none more for the component beside it: %s %s", APART[i], told, a ? lyn_json_stringify(a->routes) : "");
        free(told);
        if (a) lyn_app_free(a);
        lyn_free(errs);
    }
    rm_rf(TMP "/dup");
    /* the database is a folder: the app starts, and says so */
    rm_rf(TMP "/nodb");
    put(TMP "/nodb/.env", KEY);
    put(TMP "/nodb/lyn.json", "{\"database\": \"ui/pages\"}");
    put(TMP "/nodb/ui/pages/Index.lyncb", HELLO_SRC);
    errs = NULL;
    stderr_to(TMP "/nodb.err");
    a = lyn_app_load(TMP "/nodb", &errs);
    char *said = stderr_back(TMP "/nodb.err");
    CHECK(a && lyn_arr_len(errs) == 0 && !a->db_ready && lyn_db_unreadable(a->db) && strstr(said, "The app starts without it"), "a database that is a folder: the app starts without it: %s", said);
    free(said);
    if (a) lyn_app_free(a);
    lyn_free(errs);
    rm_rf(TMP "/nodb");
    /* mail and cache drivers, a source folder inside another, two contexts, the CSS version */
    rm_rf(TMP "/drv");
    put(TMP "/drv/lyn.json", "{\"sources\": [\"ui\", \"ui/pages\"], \"database\": \":memory:\"}");
    put(TMP "/drv/ui/pages/Index.lyncb",
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
        "       01 WS-THEME           PIC X(16)   VALUE \"light\" IS CONTEXT \"theme\".\n"
        "       01 WS-CART            PIC X(64)   VALUE \"{}\" IS CONTEXT \"cart\".\n"
        "       PROCEDURE DIVISION.\n           RETURN ( <p>{WS-THEME}</p> ).\n       END PROGRAM Index.\n");
    put(TMP "/drv/public/app.css", "body { color: red }\n");
    static const struct { const char *env, *store, *notice; } D[] = {
        {"MAIL_DRIVER=smtp\nSMTP_PORT=1\nCACHE_DRIVER=file\n", "file", NULL},
        {"MAIL_DRIVER=pigeon\nCACHE_DRIVER=redis\nREDIS_PORT=1\n", "redis", "MAIL_DRIVER=pigeon isn't log, smtp or none"},
        {"MAIL_DRIVER=none\nCACHE_DRIVER=disk\n", "memory", "CACHE_DRIVER=disk isn't memory, file or redis"},
    };
    for (size_t i = 0; i < 3; i++) {
        char env[400];
        snprintf(env, sizeof(env), "%s%s", KEY, D[i].env);
        put(TMP "/drv/.env", env);
        errs = NULL;
        stderr_to(TMP "/drv.err");
        a = lyn_app_load(TMP "/drv", &errs);
        char *notes = stderr_back(TMP "/drv.err");
        CHECK(a != NULL, "drivers %zu: the app loads: %s", i, errs ? lyn_json_stringify(errs) : "");
        CHECK(!D[i].notice || strstr(notes, D[i].notice), "and says what it does instead: %s", notes);
        free(notes);
        lyn_free(errs);
        if (!a) continue;
        R r = go(a, "GET", "/_lyn/studio/api/cache", NULL, NULL, NULL);
        CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "store", ""), D[i].store) == 0 && lyn_obj_get_bool(r.json, "listed", true) == (strcmp(D[i].store, "redis") != 0),
              "Studio's cache tab: %s", r.body);
        done(&r);
        if (i == 0) {
            r = go(a, "GET", "/_lyn/studio/api/graph", NULL, NULL, NULL);
            const LynVal *ctx = lyn_obj_get(r.json, "contexts");
            CHECK(r.status == 200 && lyn_arr_len(ctx) == 2 && strcmp(lyn_obj_get_str(lyn_arr_get(ctx, 0), "id", ""), "client:cart") == 0 &&
                  strcmp(lyn_obj_get_str(lyn_arr_get(ctx, 1), "id", ""), "client:theme") == 0, "two contexts, in order: %s", r.body);
            done(&r);
            r = go(a, "GET", "/_lyn/studio/api/ui/catalog", NULL, NULL, NULL);
            CHECK(r.status == 200 && strstr(r.body, "Index") && !strstr(strstr(r.body, "Index") + 5, "\"Index\""), "ui/pages inside ui: each file once: %.300s", r.body);
            done(&r);
            char *cob = slurp(TMP "/drv/.lyn-cache/gen/00_Index.cob"), prog[64] = "";
            const char *pid = cob ? strstr(cob, "PROGRAM-ID. ") : NULL;
            if (pid) sscanf(pid + 12, "%63[A-Za-z0-9-]", prog);
            free(cob);
            void *fn = lyn_app_find_cobol_fn(a, prog);
            CHECK(*prog && fn && lyn_app_find_cobol_fn(a, prog) == fn, "the entry of %s, found once and remembered", prog);
            for (char *c = prog; *c; c++) *c = (char)tolower((unsigned char)*c);
            CHECK(!lyn_app_find_cobol_fn(a, prog) && !lyn_app_find_cobol_fn(a, "NO-SUCH-PROGRAM") && !lyn_app_find_cobol_fn(a, "") && !lyn_app_find_cobol_fn(a, NULL),
                  "a program that isn't there (also %s, in other case): NULL", prog);
            char *v1 = lyn_app_css_version(a);
            sleep(1);
            put(TMP "/drv/public/app.css", "body { color: blue }\n");
            char *v2 = lyn_app_css_version(a);
            CHECK(strlen(v1) == 16 && strlen(v2) == 16 && strcmp(v1, v2) != 0, "the CSS version changes with public/: %s %s", v1, v2);
            free(v1);
            free(v2);
        }
        lyn_app_free(a);
    }
    /* the compiled app in .lyn-cache/bin is junk (a disk that filled up): a COBC error, the file is removed, the next start makes it again */
    rm_rf(TMP "/drv2");
    put(TMP "/drv/.env", KEY);
    if (system("cp -R " TMP "/drv " TMP "/drv2 && for f in " TMP "/drv2/.lyn-cache/bin/app_v3_*; do printf junk > \"$f\"; done") != 0) printf("  (can't copy the app)\n");
    errs = NULL;
    a = lyn_app_load(TMP "/drv2", &errs);
    e = lyn_arr_get(errs, 0);
    CHECK(!a && strcmp(lyn_obj_get_str(e, "code", ""), "COBC") == 0, "a compiled app that is junk: a COBC error: %s", errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    lyn_free(errs);
    CHECK(system("ls " TMP "/drv2/.lyn-cache/bin/app_v3_* > /dev/null 2>&1") != 0, "and it is removed");
    errs = NULL;
    a = lyn_app_load(TMP "/drv2", &errs);
    CHECK(a != NULL, "the next start compiles it again: %s", errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    lyn_free(errs);
    rm_rf(TMP "/drv2");
    /* a "cache" folder whose path is nearly PATH_MAX long: the generated files fit, the compiled app wouldn't */
    char rel[PATH_MAX], cfg[PATH_MAX + 100], abs_dir[PATH_MAX];
    if (!realpath(TMP "/drv", abs_dir)) snprintf(abs_dir, sizeof(abs_dir), "%s", TMP "/drv");
    size_t want = PATH_MAX - 60 - strlen(abs_dir) - 1, n = 0;
    while (n < want) {
        size_t part = want - n > 201 ? 200 : want - n;
        if (n) rel[n++] = '/', part = part > 1 ? part - 1 : 1;
        memset(rel + n, 'c', part);
        n += part;
    }
    rel[n] = '\0';
    snprintf(cfg, sizeof(cfg), "{\"sources\": [\"ui\"], \"database\": \":memory:\", \"cache\": \"%s\"}", rel);
    put(TMP "/drv/lyn.json", cfg);
    errs = NULL;
    a = lyn_app_load(TMP "/drv", &errs);
    e = lyn_arr_get(errs, 0);
    CHECK(!a && errs && strstr(lyn_obj_get_str(e, "message", ""), "too long"), "a cache path of %zu characters: too long: %.300s", strlen(rel), errs ? lyn_json_stringify(errs) : "");
    if (a) lyn_app_free(a);
    lyn_free(errs);
    rm_rf(TMP "/drv");
}

/* The developer at this computer (lyn_local_visitor): a tunnel or proxy here connects from 127.0.0.1 for anyone */
static bool local_with(const char *peer, const char *const *h) {
    LynVal *req = lyn_obj(), *hdrs = lyn_obj();
    lyn_obj_set_str(hdrs, "Host", "127.0.0.1:8080");
    for (size_t i = 0; h && h[i]; i += 2) {
        const LynVal *had = strcmp(h[i], "Host") == 0 ? NULL : lyn_obj_get(hdrs, h[i]);
        if (had) { /* the server joins a header sent twice with ", " */
            char both[600];
            snprintf(both, sizeof(both), "%s, %s", lyn_as_str(had, ""), h[i + 1]);
            lyn_obj_set_str(hdrs, h[i], both);
        } else lyn_obj_set_str(hdrs, h[i], h[i + 1]);
    }
    lyn_obj_set(req, "headers", hdrs);
    if (peer) lyn_obj_set_str(req, "peer", peer);
    lyn_obj_set_str(req, "ip", "127.0.0.1");
    bool local = lyn_local_visitor(req);
    lyn_free(req);
    return local;
}

static void test_local_visitor(LynApp *app) {
    printf("[25] the developer at this computer: tunnels, proxies, odd spellings\n");
    static const struct { const char *peer, *h[7]; bool local; } V[] = {
        {"127.0.0.1", {NULL}, true},
        {"::1", {NULL}, true},
        {"::ffff:127.0.0.1", {NULL}, true},
        {"127.8.9.10", {NULL}, true},
        {"10.0.0.5", {NULL}, false},
        {"", {NULL}, false},
        {NULL, {NULL}, false},                           /* no peer: the "ip" (127.0.0.1 here) doesn't count */
        {"127.1", {NULL}, false},
        {"::ffff:10.0.0.1", {NULL}, false},
        {"10.0.0.5", {"X-Forwarded-For", "127.0.0.1"}, false}, /* headers only make a visitor less local */
        /* a loopback proxy that passes on only loopback addresses is local (lyn-php) */
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1"}, true},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1, ::1, [::1]:4711, 127.0.0.1:80"}, true},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1, 203.0.113.7"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "203.0.113.7, 127.0.0.1"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1", "X-Forwarded-For", "203.0.113.7"}, false}, /* sent twice */
        {"127.0.0.1", {"X-Forwarded-For", ""}, true},
        {"127.0.0.1", {"X-Forwarded-For", " , "}, true},
        {"127.0.0.1", {"X-Forwarded-For", "unknown"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "_hidden"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.1"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "2130706433"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1:abc"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "[::1]:"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "[::1"}, false},
        {"127.0.0.1", {"X-Forwarded-For", ":80"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1 203.0.113.7"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "\"127.0.0.1\""}, true},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1.evil.example"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "\xff\xfe"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1:000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
                                          "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
                                          "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000080"}, false},
        /* every header that names the visitor */
        {"127.0.0.1", {"X-Real-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"CF-Connecting-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"True-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Cluster-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"Fly-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", "for=203.0.113.7"}, false},
        {"127.0.0.1", {"X-Real-IP", "127.0.0.1", "CF-Connecting-IP", "::1", "Fly-Client-IP", "127.0.0.2"}, true},
        /* other spellings: servers that fold names read them as the same header */
        {"127.0.0.1", {"X_Forwarded_For", "203.0.113.7"}, false},
        {"127.0.0.1", {"X.Forwarded.For", "203.0.113.7"}, false},
        {"127.0.0.1", {"x-FORWARDED-for", "203.0.113.7"}, false},
        {"127.0.0.1", {"CF_CONNECTING_IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"True.Client.IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-A-X-Forwarded-For", "203.0.113.7"}, false}, /* glued to a line without a colon */
        {"127.0.0.1", {"X-Forwarded-For ", "127.0.0.1"}, false},    /* a name with a space: a folded line */
        /* Forwarded (RFC 7239) */
        {"127.0.0.1", {"Forwarded", "for=127.0.0.1"}, true},
        {"127.0.0.1", {"Forwarded", "for=\"[::1]:4711\";proto=http"}, true},
        {"127.0.0.1", {"Forwarded", "For = 203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", "by=203.0.113.7;proto=https"}, true},
        {"127.0.0.1", {"Forwarded", "for=127.0.0.1;proto=http, for=203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1:;for=203.0.113.7"}, false}, /* an open quote */
        {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1, for=127.0.0.1\""}, false},
        {"127.0.0.1", {"Forwarded", "for=unknown"}, false},
        {"127.0.0.1", {"Forwarded", "for=_hidden"}, false},
        {"127.0.0.1", {"Forwarded", "proto=http;for=203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", ",for=203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", "xfor=203.0.113.7"}, true},
        {"127.0.0.1", {"Forwarded", "for=;by=1.2.3.4"}, false}, /* nobody knows for whom */
        /* X-Forwarded-Host: the name the visitor used */
        {"127.0.0.1", {"X-Forwarded-Host", "localhost:8080"}, true},
        {"127.0.0.1", {"X-Forwarded-Host", "127.0.0.1:8080"}, true},
        {"127.0.0.1", {"X-Forwarded-Host", "app.localhost"}, true},
        {"127.0.0.1", {"X-Forwarded-Host", "abc.ngrok-free.app"}, false},
        {"127.0.0.1", {"X-Forwarded-Host", "localhost, abc.ngrok-free.app"}, false},
        {"127.0.0.1", {"X_Forwarded_Host", "abc.ngrok-free.app"}, false},
        {"127.0.0.1", {"Host", "dev.test", "X-Forwarded-Host", "DEV.test:443"}, true}, /* a local proxy that keeps Host */
        {"127.0.0.1", {"Host", "dev.test", "X-Forwarded-Host", "other.test"}, false},
        {"127.0.0.1", {"Host", "[::1]:8080", "X-Forwarded-Host", "[::1]"}, true},
        /* what names no address doesn't count */
        {"127.0.0.1", {"X-Forwarded-Proto", "https"}, true},
        {"127.0.0.1", {"Via", "1.1 proxy"}, false}, /* but this one is a proxy that doesn't say for whom */
    };
    for (size_t i = 0; i < sizeof(V) / sizeof(V[0]); i++) {
        char what[300] = "";
        for (int k = 0; V[i].h[k]; k += 2) snprintf(what + strlen(what), sizeof(what) - strlen(what), "%s%s: %s", k ? " + " : "", V[i].h[k], V[i].h[k + 1]);
        CHECK(local_with(V[i].peer, V[i].h) == V[i].local, "peer %s%s%s: %s", V[i].peer ? V[i].peer : "(none)", *what ? ", " : "", what, V[i].local ? "local" : "not local");
    }
    /* the reason names the header that told, in a fixed order */
    LynVal *req = lyn_obj(), *h = lyn_obj();
    lyn_obj_set_str(h, "Forwarded", "for=198.51.100.1");
    lyn_obj_set_str(h, "X-Real-IP", "198.51.100.2");
    lyn_obj_set_str(h, "X_Forwarded_For", "198.51.100.3");
    lyn_obj_set(req, "headers", h);
    lyn_obj_set_str(req, "peer", "127.0.0.1");
    char why[400];
    lyn_local_reason(req, why, sizeof(why));
    CHECK(strstr(why, "(X-Forwarded-For: 198.51.100.3)") && strstr(why, "open it at localhost"), "the reason: X-Forwarded-For first: %s", why);
    lyn_obj_set_str(h, "X_Forwarded_For", "unknown");
    lyn_local_reason(req, why, sizeof(why));
    CHECK(strstr(why, "hid the address"), "unknown: the proxy hid the address: %s", why);
    lyn_obj_set_str(h, "X_Forwarded_For", "\x01\xff evil");
    lyn_local_reason(req, why, sizeof(why));
    CHECK(strstr(why, "X-Forwarded-For: ?? evil"), "printable ASCII only: %s", why);
    lyn_free(req);
    CHECK(lyn_is_local_host("LOCALHOST:8080") && lyn_is_local_host("app.localhost") && lyn_is_local_host("[::1]:8080") && lyn_is_local_host("::1") &&
          lyn_is_local_host("127.0.0.1") && !lyn_is_local_host("dev.test") && !lyn_is_local_host("localhost.evil.example") && !lyn_is_local_host("[]") &&
          !lyn_is_local_host("") && !lyn_is_local_host(NULL) && !lyn_is_local_host("192.168.1.5"), "the names of this computer");
    static const char *const NOT_HERE[] = {"myapp.test", "myapp.test:8080", "box.example.com", "localhost.evil.com", "notlocalhost", "127.0.0.1.nip.io",
                                           "192.168.1.20:8080", "10.0.0.1", "0.0.0.0", "[fe80::1]", "[::]", "local\xffhost", "\xe2\x80\xaelocalhost", ":8080", NULL};
    for (int i = 0; NOT_HERE[i]; i++) CHECK(!lyn_is_local_host(NOT_HERE[i]), "not a name of this computer: %s", NOT_HERE[i]);

    /* Studio: through a tunnel on this computer, refused, with the header that told */
    static const char *const TOOLS[] = {"/_lyn/studio", "/_lyn/studio/api/overview", "/_lyn/studio/api/db/rows?table=users", "/_lyn/admin",
                                        "/_lyn/admin/login", "/_lyn/admin/api/schema", "/_lyn/hmr", NULL};
    static const char *const TUNNEL[][2] = {{"X-Forwarded-For", "203.0.113.7"}, {"CF-Connecting-IP", "203.0.113.7"}, {"True-Client-IP", "203.0.113.7"},
                                            {"Fly-Client-IP", "203.0.113.7"}, {"X_Forwarded_For", "203.0.113.7"}, {"Forwarded", "for=\"127.0.0.1:"},
                                            {"X-Forwarded-Host", "abc.trycloudflare.com"}};
    for (int t = 0; TOOLS[t]; t++)
        for (size_t k = 0; k < sizeof(TUNNEL) / sizeof(TUNNEL[0]); k++) {
            R r = go(app, "GET", TOOLS[t], NULL, NULL, HDR("Host", "localhost:8080", TUNNEL[k][0], TUNNEL[k][1], "X-Lyn-Studio", "1", "X-Lyn-Admin", "1"));
            CHECK(r.status == 403, "%s through a tunnel (%s: %s): 403 (%d)", TOOLS[t], TUNNEL[k][0], TUNNEL[k][1], r.status);
            done(&r);
        }
    R r = go(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, HDR("CF-Connecting-IP", "203.0.113.7"));
    CHECK(strstr(err_of(&r), "Cf-Connecting-Ip: 203.0.113.7") && strstr(err_of(&r), "proxy or tunnel"), "Studio says which header told: %s", r.body);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/api/schema", NULL, NULL, HDR("X-Lyn-Admin", "1", "X-Real-IP", "203.0.113.7"));
    CHECK(r.status == 403 && strstr(err_of(&r), "X-Real-Ip: 203.0.113.7"), "and the console: %s", r.body);
    done(&r);
    /* a loopback proxy that names only this computer: as if there were none */
    CHECK(status_of(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, HDR("X-Forwarded-For", "127.0.0.1", "X-Real-IP", "::1")) == 200, "a local proxy for a local browser: Studio answers");
    /* TRUSTED_PROXIES: a LAN proxy is trusted, so the "client IP" comes from its header; the peer still counts */
    CHECK(status_of(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, HDR("_ip", "127.0.0.1", "_peer", "192.168.1.20", "X-Forwarded-For", "127.0.0.1")) == 403,
          "a trusted LAN proxy saying 127.0.0.1: not this computer");
    /* Host, Origin or Sec-Fetch-Site that isn't UTF-8: refused, not a 500 */
    static const char *const ODD[][2] = {{"Host", "\xff\xfe:8080"}, {"Origin", "http://\xff\xfe"}, {"Sec-Fetch-Site", "\xff"}, {"Host", "local\xc3host"}};
    for (size_t k = 0; k < sizeof(ODD) / sizeof(ODD[0]); k++) {
        int st = status_of(app, "GET", "/_lyn/studio/api/overview", NULL, NULL, HDR(ODD[k][0], ODD[k][1]));
        int sa = status_of(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR(ODD[k][0], ODD[k][1]));
        CHECK(st == 403 && sa == 403, "%s that isn't UTF-8: 403 from Studio (%d) and the console (%d)", ODD[k][0], st, sa);
    }

    /* the quick sign-in: in development, nothing else set, from this computer, at a name of this computer */
    setenv("LYN_ADMIN_HOSTS", "abc.ngrok-free.app", 1);
    r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "abc.ngrok-free.app"));
    CHECK(r.status == 200 && strstr(r.body, "\"devAccounts\":[]") && strstr(r.body, "\"openAtLocalhost\":true"),
          "at an allowed name, from this computer: no quick sign-in, but the page says to open it at localhost");
    done(&r);
    r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "abc.ngrok-free.app", "X-Forwarded-For", "203.0.113.7"));
    CHECK(r.status == 403 || (strstr(r.body, "\"devAccounts\":[]") && !strstr(r.body, "\"openAtLocalhost\":true")), "through the tunnel: not even that (%d)", r.status);
    done(&r);
    r = go(app, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "localhost:8080"));
    CHECK(r.status == 200 && !strstr(r.body, "\"devAccounts\":[]") && !strstr(r.body, "\"openAtLocalhost\":true"), "at localhost: the quick sign-in, and no such hint");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, HDR("X-Lyn-Admin", "1", "Host", "abc.ngrok-free.app"));
    CHECK(r.status == 403 && !r.cookie, "dev-login at that name, from this computer: refused (%d)", r.status);
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL,
           HDR("X-Lyn-Admin", "1", "Host", "abc.ngrok-free.app", "X-Forwarded-For", "203.0.113.7", "Origin", "https://abc.ngrok-free.app", "Sec-Fetch-Site", "same-origin"));
    CHECK(r.status == 403 && !r.cookie, "the attacker behind the tunnel (its Host, X-Forwarded-For, a matching https Origin): 403");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL,
           HDR("X-Lyn-Admin", "1", "Host", "localhost:8080", "X-Forwarded-Host", "abc.ngrok-free.app", "Origin", "http://localhost:8080"));
    CHECK(r.status == 403 && !r.cookie, "a tunnel that rewrites Host to localhost but says X-Forwarded-Host: 403");
    done(&r);
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080"));
    char *quick = r.cookie ? lyn_strdup(r.cookie) : NULL;
    CHECK(r.status == 200 && quick, "at localhost, from here: signed in at once");
    done(&r);
    if (quick) {
        CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080")) == 200, "its session works here");
        CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "abc.ngrok-free.app")) == 401,
              "the same cookie at the tunnel's name: it doesn't (and ends)");
        CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080")) == 401, "ended: not here either now");
        free(quick);
    }
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080"));
    quick = r.cookie ? lyn_strdup(r.cookie) : NULL;
    done(&r);
    if (quick) {
        CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080", "X-Forwarded-For", "203.0.113.7")) == 403,
              "a quick session through a tunnel: 403");
        unsetenv("LYN_ADMIN_HOSTS");
        setenv("LYN_ADMIN_PASSWORD", "a password at last", 1);
        r = go(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080"));
        CHECK(r.status == 401, "a password is set: the quick session ends (%d %s)", r.status, r.body);
        done(&r);
        CHECK(status_of(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080")) == 403,
              "and there is no quick sign-in with a password");
        setenv("LYN_ADMIN_HOSTS", "abc.ngrok-free.app", 1);
        r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, HDR("X-Lyn-Admin", "1", "Host", "abc.ngrok-free.app", "X-Forwarded-For", "203.0.113.7"));
        CHECK(r.status == 403 && !r.cookie, "nor through the tunnel with its name allowed and a password set (%d)", r.status);
        done(&r);
        unsetenv("LYN_ADMIN_HOSTS");
        unsetenv("LYN_ADMIN_PASSWORD");
        r = go(app, "GET", "/_lyn/admin/api/schema", NULL, quick, HDR("X-Lyn-Admin", "1", "Host", "localhost:8080"));
        CHECK(r.status == 401, "the password gone again: still ended (%d %.120s)", r.status, r.body);
        done(&r);
        free(quick);
    }
    unsetenv("LYN_ADMIN_HOSTS");
    /* a quick session ends when its account changes: a new password, or no administrator any more */
    for (int k = 0; k < 2; k++) {
        r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN);
        quick = r.cookie ? lyn_strdup(r.cookie) : NULL;
        done(&r);
        CHECK(quick && status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, ADMIN) == 200, "a quick session (%d)", k);
        LynVal *before = lyn_db_query_one(app->db, "SELECT password_hash, role FROM users WHERE id = 1", NULL);
        lyn_db_exec(app->db, k ? "UPDATE users SET role = 'member' WHERE id = 1" : "UPDATE users SET password_hash = 'another' WHERE id = 1", NULL);
        CHECK(quick && status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, ADMIN) == 401, k ? "its account no administrator's any more: ended" : "its account's password changed: ended");
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_str(lyn_obj_get_str(before, "password_hash", "")));
        lyn_arr_push(p, lyn_str(lyn_obj_get_str(before, "role", "")));
        lyn_db_exec(app->db, "UPDATE users SET password_hash = ?, role = ? WHERE id = 1", p);
        lyn_free(p);
        lyn_free(before);
        free(quick);
    }
    /* a session from before the marks (no mark): ends */
    r = go(app, "POST", "/_lyn/admin/api/dev-login", "{\"id\":1}", NULL, ADMIN);
    quick = r.cookie ? lyn_strdup(r.cookie) : NULL;
    done(&r);
    if (quick) {
        LynVal *rows = lyn_db_query(app->db, "SELECT id, data FROM lyn_sessions", NULL);
        int changed = 0;
        for (size_t i = 0; i < lyn_arr_len(rows); i++) {
            const char *data = lyn_obj_get_str(lyn_arr_get(rows, i), "data", "");
            if (!strstr(data, "\"_lyn_admin_auth_mark\":\"quick:")) continue;
            LynVal *d = lyn_json_parse(data, NULL, 0);
            lyn_obj_del(d, "_lyn_admin_auth_mark");
            char *js = lyn_json_stringify(d);
            LynVal *p = lyn_arr();
            lyn_arr_push(p, lyn_str(js));
            lyn_arr_push(p, lyn_clone(lyn_obj_get(lyn_arr_get(rows, i), "id")));
            lyn_db_exec(app->db, "UPDATE lyn_sessions SET data = ? WHERE id = ?", p);
            changed++;
            lyn_free(p);
            free(js);
            lyn_free(d);
        }
        lyn_free(rows);
        CHECK(changed > 0, "a quick session's mark taken away (%d)", changed);
        CHECK(status_of(app, "GET", "/_lyn/admin/api/schema", NULL, quick, ADMIN) == 401, "an unmarked session (from before the marks): ended");
        free(quick);
    }
}

/* Helpers the guards use, on their own */
static void test_units(void) {
    printf("[23] the guards' helpers\n");
    static const struct { const char *origin, *host; bool mismatch; } O[] = {
        {NULL, "127.0.0.1:8080", false},
        {"", "127.0.0.1:8080", false},
        {"null", "127.0.0.1:8080", false},
        {"http://127.0.0.1:8080", "127.0.0.1:8080", false},
        {"http://127.0.0.1:8080/x?y#z", "127.0.0.1:8080", false},
        {"http://127.0.0.1:8081", "127.0.0.1:8080", true},
        {"HTTP://LOCALHOST:8080", "localhost:8080", false},
        {"https://example.com", "example.com", false},
        {"http://example.com", "example.com:80", false},
        {"https://example.com", "example.com:80", true},
        {"https://example.com:443", "example.com", false},
        {"http://evil.example", "example.com", true},
        {"http://example.com.evil.example", "example.com", true},
        {"ftp://example.com", "example.com", true},
        {"javascript://example.com", "example.com", true},
        {"example.com", "example.com", true},
        {"http://", "example.com", true},
        {"http://[::1]:8080", "[::1]:8080", false},
        {"http://[::1]:8080", "[::1]:9090", true},
        {"http://[::1]", "[::1]", false},
        {"http://127.0.0.1:8080", NULL, true},
        {"http://127.0.0.1:8080", "", true},
    };
    for (size_t i = 0; i < sizeof(O) / sizeof(O[0]); i++) {
        LynVal *req = lyn_obj(), *h = lyn_obj();
        if (O[i].origin) lyn_obj_set_str(h, "Origin", O[i].origin);
        if (O[i].host) lyn_obj_set_str(h, "Host", O[i].host);
        lyn_obj_set(req, "headers", h);
        CHECK(lyn_origin_mismatch(req) == O[i].mismatch, "Origin %s, Host %s: %s", O[i].origin ? O[i].origin : "(none)", O[i].host ? O[i].host : "(none)",
              O[i].mismatch ? "refused" : "fine");
        lyn_free(req);
    }
    char longo[600] = "http://";
    memset(longo + 7, 'a', 400);
    longo[407] = '\0';
    LynVal *req = lyn_obj(), *h = lyn_obj();
    lyn_obj_set_str(h, "Origin", longo);
    lyn_obj_set_str(h, "Host", "aaaa");
    lyn_obj_set(req, "headers", h);
    CHECK(lyn_origin_mismatch(req), "an Origin of 400 letters: refused");
    lyn_free(req);
    /* JSON inside a <script>: no way out of the string or the element */
    LynVal *v = lyn_obj();
    lyn_obj_set_str(v, "n", "a \"q\" \\ </script><!-- \xe2\x80\xa8");
    lyn_obj_set_str(v, "k\"<", "x");
    char *js = lyn_script_json(v);
    CHECK(!strstr(js, "</") && !strstr(js, "<!--") && !strstr(js, "\\\"") && strstr(js, "\\u0022q\\u0022"), "script JSON: %s", js);
    LynVal *back = lyn_json_parse(js, NULL, 0);
    CHECK(back && strcmp(lyn_obj_get_str(back, "n", ""), lyn_obj_get_str(v, "n", "-")) == 0 && strcmp(lyn_obj_get_str(back, "k\"<", ""), "x") == 0, "and it reads back the same");
    lyn_free(back);
    free(js);
    lyn_free(v);
    /* the real fetcher: curl, https only; no answer is 0 */
    lyn_remote_set_fetcher(NULL);
    LynFetcher curl = lyn_remote_fetcher();
    static const char *const NOWHERE[] = {"http://127.0.0.1:1/", "file:///etc/passwd", "https://127.0.0.1:1/", NULL};
    for (int i = 0; NOWHERE[i]; i++) {
        LynBuf b;
        lynbuf_init(&b);
        int code = curl(NOWHERE[i], &b);
        CHECK(code == 0 && (!b.data || !strstr(b.data, "root:")), "curl %s: no answer (%d)", NOWHERE[i], code);
        lynbuf_free(&b);
    }
    lyn_remote_set_fetcher(fake_fetch);
    CHECK(lyn_remote_fetcher() == fake_fetch, "the fetcher can be replaced (tests)");
    /* the Admin Docs: nine sections */
    LynVal *docs = lyn_port_admin_docs();
    CHECK(lyn_arr_len(lyn_obj_get(docs, "sections")) == 9, "Admin Docs: 9 sections");
    lyn_free(docs);
}

/* =========================================================================
 * The profiler: what it keeps of a request, without its secrets (lyn-php's Profiler is the model)
 * ========================================================================= */

#define M "••••••••"

static bool redacts_to(const LynVal *secrets, const char *in, const char *want) {
    char *got = lyn_redact_text(secrets, in);
    bool same = strcmp(got, want) == 0;
    if (!same) fprintf(stderr, "    in:   %s\n    got:  %s\n    want: %s\n", in, got, want);
    free(got);
    return same;
}

/* The bindings of one statement as the profiler shows them, as JSON */
static char *bindings_of(const LynVal *secrets, const char *sql, const char *bindings_json) {
    LynVal *q = lyn_obj();
    lyn_obj_set_str(q, "sql", sql);
    lyn_obj_set(q, "bindings", lyn_json_parse(bindings_json, NULL, 0));
    LynVal *o = lyn_profile_query(secrets, NULL, q);
    char *out = lyn_json_stringify(lyn_obj_get(o, "bindings"));
    lyn_free(o);
    lyn_free(q);
    return out;
}

static LynVal *body_req(const char *path, const char *ctype, const char *raw, const char *fields_json) {
    LynVal *req = lyn_obj(), *h = lyn_obj();
    if (ctype) lyn_obj_set_str(h, "Content-Type", ctype);
    lyn_obj_set(req, "headers", h);
    lyn_obj_set_str(req, "path", path);
    lyn_obj_set_str(req, "raw_body", raw);
    lyn_obj_set(req, "body", fields_json ? lyn_json_parse(fields_json, NULL, 0) : lyn_obj());
    return req;
}

static char *profiled_body(LynVal *secrets, const LynApp *app, const char *path, const char *ctype, const char *raw, const char *fields_json) {
    LynVal *req = body_req(path, ctype, raw, fields_json);
    LynVal *b = lyn_profile_body(secrets, app, req);
    char *out = b->type == LYN_STR ? lyn_strdup(b->u.s.ptr) : lyn_json_stringify(b);
    lyn_free(b);
    lyn_free(req);
    return out;
}

static bool valid_utf8(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (!n) return false;
        for (int i = 1; i < n; i++) if ((p[i] & 0xC0) != 0x80) return false;
        p += n;
    }
    return true;
}

static void test_profiler_units(void) {
    printf("[26] the profiler: names, text, values and SQL without their secrets\n");
    static const char *const SECRET[] = {"password", "Passwd", "user_pwd", "passphrase", "client_secret", "X-Auth-Token", "apiKey", "api-key",
                                         "API_KEY", "privateKey", "credentials", "Authorization", "credit_card", "cardNumber", "cvv", "Cookie",
                                         "sessionId", "csrf_token", "ssn", "user_ssn", "SSN", "ssnLast4", "pin", "userPin", "pin_code", "PIN",
                                         "access.token", "x-api-key", NULL};
    static const char *const PLAIN[] = {"email", "name", "className", "shipping", "pins", "opinion", "spinner", "assn", "id", "", "pinned", NULL};
    for (int i = 0; SECRET[i]; i++) CHECK(lyn_sensitive_key(SECRET[i]), "%s is a sensitive name", SECRET[i]);
    for (int i = 0; PLAIN[i]; i++) CHECK(!lyn_sensitive_key(PLAIN[i]), "%s is not", PLAIN[i]);
    CHECK(!lyn_sensitive_key(NULL), "no name: not sensitive");

    LynVal *none = lyn_arr();
    /* text that isn't parsed */
    static const char *const T[][2] = {
        {"{\"user\":\"ann\",\"password\":\"hunter-cut", "{\"user\":\"ann\",\"password\":" M},
        {"{\"a\":1,\"token\":\"x\\\"y\",\"b\":\"ok\"}", "{\"a\":1,\"token\":" M ",\"b\":\"ok\"}"},
        {"{\"apiKey\": 12345, \"n\": 2}", "{\"apiKey\": " M ", \"n\": 2}"},
        {"{\"password\" :\n \"abc\\", "{\"password\" :\n " M "\\"},
        {"{\"note\": \"say \\\"password\\\": x\", \"pin\": 1234}", "{\"note\": \"say \\\"password\\\": x\", \"pin\": " M "}"},
        {"it's 5\" tall, \"password\": \"abc\"", "it's 5\" tall, \"password\": " M},
        {"{\"fn\":\"signIn\",\"args\":[\"ann\",\"hunter2\"", "{\"fn\":\"signIn\",\"args\":[" M},
        {"{\"tokens\": {\"a\": 1}, \"b\": 2}", "{\"tokens\": {" M},
        {"{\"list\": [1, 2], \"x\": {\"secret\": \"s\"}}", "{\"list\": [1, 2], \"x\": {\"secret\": " M "}}"},
        {"{\"password\": [\"a\"]}", "{\"password\": [" M},
        {"\"unclosed", "\"unclosed"},
        {"\"key\" \"password\"", "\"key\" \"password\""},
        {"\"password\":", "\"password\":"},
        {"a=1&password=xyz&b=2", "a=1&password=" M "&b=2"},
        {"/cb?code=1&access_token=abc;y=1", "/cb?code=1&access_token=" M ";y=1"},
        {"pass%77ord=abc", "pass%77ord=" M},
        {"x token=abc\ttoken2=def", "x token=" M "\ttoken2=" M},
        {"password==x", "password=" M},
        {"=x&password=", "=x&password="},
        {"token=a?b=c", "token=" M},
        {"--B\r\nContent-Disposition: form-data; name=\"password\"\r\n\r\nhunter2\r\n--B--", "--B\r\nContent-Disposition: form-data; name=\"password\"\r\n\r\n" M "\r\n--B--"},
        {"--B\nContent-Disposition: form-data; name=\"api_key\"\nContent-Type: text/plain\n\nk1\nk2\n--B--", "--B\nContent-Disposition: form-data; name=\"api_key\"\nContent-Type: text/plain\n\n" M "\n--B--"},
        {"--B\r\nContent-Disposition: form-data; name=\"email\"\r\n\r\na@b.c\r\n--B--", "--B\r\nContent-Disposition: form-data; name=\"email\"\r\n\r\na@b.c\r\n--B--"},
        {"name=\"password\"\r\n\r\n\r\n--B", "name=\"password\"\r\n\r\n\r\n--B"},
        {"name=\"password\"\r\nx\r\r\n\r\nv", "name=\"password\"\r\nx\r\r\n\r\nv"},
        {"name=\"password", "name=\"password"},
        {"name=\"password\"", "name=\"password\""},
        {"<input type=\"password\" name=\"password\" value=\"abc\">", "<input type=\"password\" name=\"password\" value=\"" M "\">"},
        {"<meta name=\"csrf-token\" content=\"xyz\">", "<meta name=\"csrf-token\" content=\"" M "\">"},
        {"<input name=\"email\" value=\"a@b\">", "<input name=\"email\" value=\"a@b\">"},
        {"<input name=\"token\" value=\"\" data-value=\"x\" value=\"real\">", "<input name=\"token\" value=\"\" data-value=\"x\" value=\"" M "\">"},
        {"<input name=\"token\"><p value=\"x\">", "<input name=\"token\"><p value=\"x\">"},
        {"<input name=\"token\" value=\"\">", "<input name=\"token\" value=\"\">"},
        {"<x data-name=\"token\" value=\"v\">", "<x data-name=\"token\" value=\"" M "\">"},
        {"<x dataname=\"token\" value=\"v\">", "<x dataname=\"token\" value=\"v\">"},
        {"<a><password>abc</password><b>x</b></a>", "<a><password>" M "</password><b>x</b></a>"},
        {"<s:apiKey kind=\"a\">k1", "<s:apiKey kind=\"a\">" M},
        {"<token><![CDATA[a<b]]></token><token/><c>1</c>", "<token>" M "</token><token/><c>1</c>"},
        {"<token><![CDATA[a<b", "<token>" M},
        {"<token></token><tokens><t>1</t></tokens><password", "<token></token><tokens><t>1</t></tokens><password"},
        {"hash $2y$10$abcdefghijk end", "hash " M " end"},
        {"$argon2id$v=19$m=65536$salt$hash", M},
        {"\"$argon2i$v=19\"", "\"" M "\""},
        {"$lyn-pbkdf2-sha256$100000$c2FsdA$aGFzaA x", M " x"},
        {"$2y$ alone, $5$x", "$2y$ alone, $5$x"},
        {"Bearer eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2ln-_x end", "Bearer " M " end"},
        {"eyJa.eyJb.", M},
        {"xeyJa.eyJb.c", "xeyJa.eyJb.c"},
        {"eyJa alone, eyJ.x.y, eyJa.b", "eyJa alone, eyJ.x.y, eyJa.b"},
        {"", ""},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) CHECK(redacts_to(none, T[i][0], T[i][1]), "text %zu: %.60s", i, T[i][0]);

    /* values remembered from the request, wherever they come back, in the forms a URL, JSON and HTML give them */
    LynVal *secrets = lyn_arr();
    LynVal *body = lyn_json_parse("{\"user\":{\"password\":\"my secret/<1>&\",\"pin\":98765,\"code\":12,\"apiKey\":\"\"},\"tokens\":[\"tok-one\",\"tok-two\"],"
                                  "\"flag\":true,\"session\":null,\"deep\":[[[[[[[[{\"password\":\"too-deep-to-see\"}]]]]]]]]}", NULL, 0);
    lyn_secrets_collect(secrets, body, NULL, 0);
    lyn_secrets_collect(secrets, body, NULL, 0); /* twice: kept once */
    char *all = lyn_json_stringify(secrets);
    CHECK(strcmp(all, "[\"my secret/<1>&\",\"98765\",\"tok-one\",\"tok-two\"]") == 0, "remembered: texts, numbers of 4 digits or more, each once: %s", all);
    free(all);
    lyn_free(body);
    char *enc = lyn_url_encode("my secret/<1>&", 14), *html = lyn_html_escape("my secret/<1>&");
    char text[600];
    snprintf(text, sizeof(text), "a my secret/<1>& b %s c my+secret%%2F%%3C1%%3E%%26 d %s e 98765 f tok-one tok-two tok", enc, html);
    char *forgot = lyn_secrets_forget(secrets, text);
    CHECK(strcmp(forgot, "a " M " b " M " c " M " d " M " e " M " f " M " " M " tok") == 0, "forgotten as they are, URL-encoded, form-encoded and HTML-escaped: %s", forgot);
    free(forgot);
    free(enc);
    free(html);
    lyn_secrets_remember(secrets, NULL);
    LynVal *short_one = lyn_str("abc");
    lyn_secrets_remember(secrets, short_one);
    forgot = lyn_secrets_forget(secrets, "abc stays in text");
    CHECK(strcmp(forgot, "abc stays in text") == 0, "a value under 4 bytes isn't taken out of text");
    free(forgot);
    static const char *const URLS[][2] = {
        {"/reset/li%6Ek%2dabc%31234?x=1", "/reset/li%6Ek%2dabc%31234?x=1"}, {"/reset/%61bc%31234?x=1", "/reset/%61bc%31234?x=1"}, {"", ""}, {"/", "/"}, {"/a//b?=&", "/a//b?=&"},
    };
    for (size_t k = 0; k < sizeof(URLS) / sizeof(URLS[0]); k++) {
        forgot = lyn_secrets_forget_url(secrets, URLS[k][0]);
        CHECK(strcmp(forgot, URLS[k][1]) == 0, "%s: nothing secret in it (%s)", URLS[k][0], forgot);
        free(forgot);
    }
    LynVal *link = lyn_arr();
    lyn_arr_push(link, lyn_str("link one/2"));
    static const char *const LINKS[][2] = {
        {"/reset/link%20one%2F2?x=1", "/reset/" M "?x=1"}, {"/reset/li%6Ek+one%2f2/end", "/reset/" M "/end"}, {"http://h/r?t=li%6E%6B%20one%2f2#top", "http://h/r?t=" M "#top"}, {"/reset/link", "/reset/link"},
    };
    for (size_t k = 0; k < sizeof(LINKS) / sizeof(LINKS[0]); k++) {
        forgot = lyn_secrets_forget_url(link, LINKS[k][0]);
        CHECK(strcmp(forgot, LINKS[k][1]) == 0, "%s without its link: %s", LINKS[k][0], forgot);
        free(forgot);
    }
    lyn_free(link);
    LynVal *twice = lyn_profile_preview(NULL, "{\"token\":987654,\"note\":\"987654 it is\",\"n\":[987654,2026],\"id\":987654}", 68, "application/json");
    char *twice_text = lyn_json_stringify(twice);
    CHECK(!strstr(twice_text, "987654") && strstr(twice_text, "2026") && strstr(twice_text, " it is"), "a number that is a secret is hidden wherever the answer says it: %s", twice_text);
    free(twice_text);
    lyn_free(twice);
    forgot = lyn_secrets_forget(secrets, NULL);
    CHECK(strcmp(forgot, "") == 0, "no text");
    free(forgot);
    LynVal *n = lyn_int(42), *d = lyn_double(1234.5), *b = lyn_bool(true);
    lyn_secrets_remember(secrets, n);
    lyn_secrets_remember(secrets, d);
    lyn_secrets_remember(secrets, b);
    all = lyn_json_stringify(secrets);
    CHECK(strstr(all, "\"abc\"") && !strstr(all, "\"42\"") && strstr(all, "\"1234.5\"") && !strstr(all, "true"), "a short text yes, 42 and true no: %s", all);
    free(all);
    lyn_free(n); lyn_free(d); lyn_free(b); lyn_free(short_one);

    /* SQL: no value of a statement about a secret, or of one that never ends; elsewhere a remembered value, a password hash or a token */
    static const char *const Q[][3] = {
        {"SELECT * FROM users WHERE email = ? AND password = ?", "[\"a\",\"b\"]", "[\"" M "\",\"" M "\"]"},
        {"INSERT INTO users (email, \"password_hash\") VALUES (?, ?), (?, ?)", "[\"a\",\"h1\",\"c\",\"h2\"]", "[\"" M "\",\"" M "\",\"" M "\",\"" M "\"]"},
        {"insert into t (name, token) values (?, ?) ON CONFLICT (name) DO UPDATE SET name = ?", "[\"a\",\"t\",\"c\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        {"INSERT INTO t (name, token) VALUES (?, ?) ON DUPLICATE KEY UPDATE token = ?", "[\"a\",\"t\",\"c\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        {"INSERT INTO t (a, pin) VALUES (?, ?) RETURNING id, ?", "[\"a\",\"p\",\"r\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        {"INSERT INTO t(a, `api_key`) VALUES(?, ?)", "[\"a\",\"k\"]", "[\"" M "\",\"" M "\"]"},
        {"INSERT INTO t (a) VALUES (?, ?)", "[\"a\",\"extra\"]", "[\"a\",\"extra\"]"},
        {"INSERT INTO t (a) SELECT ? WHERE token = ?", "[\"a\",\"t\"]", "[\"" M "\",\"" M "\"]"},
        {"INSERT t (a) VALUES (?)", "[\"a\"]", "[\"a\"]"},
        {"INSERT INTO t (password VALUES (?)", "[\"a\"]", "[\"" M "\"]"},
        {"UPDATE users SET password_hash=? WHERE id=?", "[\"h\",1]", "[\"" M "\",\"" M "\"]"},
        {"SELECT * FROM t WHERE api_key IN (?, ?, ?)", "[\"a\",\"b\",\"c\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        {"SELECT * FROM t WHERE id IN (?, ?)", "[1,2]", "[1,2]"},
        {"SELECT * FROM t WHERE secret_note LIKE ? OR x NOT LIKE ?", "[\"a\",\"b\"]", "[\"" M "\",\"" M "\"]"},
        {"SELECT * FROM t WHERE token <> ? AND token != ? AND token >= ? AND token <= ? AND token < ? AND token > ?",
         "[1,2,3,4,5,6]", "[\"" M "\",\"" M "\",\"" M "\",\"" M "\",\"" M "\",\"" M "\"]"},
        {"SELECT 'what? token = ?' AS q FROM t WHERE \"token\" = ?", "[\"x\"]", "[\"" M "\"]"},
        {"SELECT 'it''s?' FROM t WHERE a = ? AND [password] = ?", "[\"a\",\"b\"]", "[\"" M "\",\"" M "\"]"},
        {"SELECT 'open ? token = ?", "[\"a\"]", "[\"" M "\"]"},
        {"SELECT * FROM t WHERE 9token = ? AND x.pwd=?", "[\"a\",\"b\"]", "[\"" M "\",\"" M "\"]"},
        {"SELECT ?, ? FROM t WHERE (? ) AND fn(?) AND tokenLIKE ? AND IN (?)", "[1,2,3,4,5,6]", "[\"" M "\",\"" M "\",\"" M "\",\"" M "\",\"" M "\",\"" M "\"]"},
        {"SELECT * FROM t WHERE token IN (x, ?)", "[1]", "[\"" M "\"]"},
        {"SELECT * FROM t WHERE a = ? AND b = ? AND c = ?", "[\"my secret/<1>&\",\"abc\",\"$2y$10$abcdef\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        {"SELECT * FROM t WHERE a = ? AND b = ? AND c = ?", "[98765,\"eyJa.eyJb.c\",true]", "[\"" M "\",\"" M "\",true]"},
        {"SELECT * FROM t WHERE a = ?", "[{\"password\":\"x\",\"n\":1}]", "[{\"password\":\"" M "\",\"n\":1}]"},
        {"SELECT 1", "[]", "[]"},
        /* the key of a secret in JSON, another name for a column, and a function that says what it takes */
        {"SELECT * FROM t WHERE data->>'token' = ? AND n = ?", "[\"a\",\"b\"]", "[\"" M "\",\"" M "\"]"},
        {"UPDATE t SET data = json_set(data, '$.password', ?)", "[\"a\"]", "[\"" M "\"]"},
        {"WITH u AS (SELECT token AS k FROM t) SELECT * FROM u WHERE k = ?", "[\"a\"]", "[\"" M "\"]"},
        {"SELECT set_password(?)", "[\"a\"]", "[\"" M "\"]"},
        {"INSERT INTO t (a, token, b) VALUES (?3, ?1, ?2)", "[\"a\",\"b\",\"c\"]", "[\"" M "\",\"" M "\",\"" M "\"]"},
        /* a quote of any kind that never ends */
        {"SELECT \"open, a = ?", "[\"a\"]", "[\"" M "\"]"},
        {"SELECT `open, a = ?", "[\"a\"]", "[\"" M "\"]"},
        {"SELECT [open, a = ?", "[\"a\"]", "[\"" M "\"]"},
    };
    for (size_t i = 0; i < sizeof(Q) / sizeof(Q[0]); i++) {
        char *got = bindings_of(secrets, Q[i][0], Q[i][1]);
        CHECK(strcmp(got, Q[i][2]) == 0, "SQL %zu: %s %s gives %s", i, Q[i][0], Q[i][1], got);
        free(got);
    }
    /* a query of all columns names none of them: what the table has decides */
    LynDb *mem = lyn_db_open(":memory:");
    lyn_db_exec(mem, "CREATE TABLE people (id INTEGER, api_token TEXT)", NULL);
    lyn_db_exec(mem, "CREATE TABLE \"my people\" (api_token TEXT)", NULL);
    lyn_db_exec(mem, "CREATE TABLE notes (id INTEGER, text TEXT)", NULL);
    static const char *const VIEWS[] = {"CREATE VIEW codes AS SELECT id, api_token AS code FROM people", "CREATE VIEW both (a, b) AS SELECT * FROM people", "CREATE VIEW \"of codes\" AS SELECT code AS c FROM Codes",
                                        "CREATE VIEW ids AS SELECT id FROM people", "CREATE VIEW texts AS SELECT * FROM notes", NULL};
    for (int i = 0; VIEWS[i]; i++) CHECK(lyn_db_exec(mem, VIEWS[i], NULL) >= 0, "%s", VIEWS[i]);
    static const struct { const char *sql; bool hides; } ALL[] = {
        {"SELECT 1 WHERE (SELECT * FROM people LIMIT 1) = (?, ?)", true},
        {"SELECT 1 WHERE ? IN (SELECT DISTINCT * FROM \"my people\")", true},
        {"SELECT 1 WHERE (?, 1) IN (SELECT p.* FROM people AS p)", true},
        {"SELECT 1 WHERE (?, 1) IN (SELECT ALL /* ) */ * FROM [people])", true},
        {"SELECT 1 WHERE (?, 1, 2) IN (SELECT id, * FROM people)", true},
        {"SELECT 1 WHERE (SELECT * FROM notes LIMIT 1) = (?, ?)", false},
        {"SELECT * FROM people WHERE id = ?", false},
        {"SELECT COUNT(*) FROM people WHERE id = (2 * ?)", false},
        {"SELECT (id * 2) FROM people WHERE note = '(SELECT * FROM x)' AND id = ? -- (SELECT *", false},
        {"SELECT 1 FROM people WHERE id = ? /* (SELECT *", false},
        {"INSERT INTO people VALUES (?, ?)", true},
        {"INSERT INTO notes VALUES (?, ?)", false},
        {"INSERT INTO main.people VALUES (?, ?)", true},
        {"insert into \"main\" . [people] values (?, ?)", true},
        {"REPLACE INTO `people` SELECT ?, ?", true},
        {"INSERT INTO /* here */ notes VALUES (?, ?)", true},
        {"INSERT INTO main.notes VALUES (?, ?)", false},
        {"INSERT INTO people (id) VALUES (?)", false},
        {"INSERT INTO not_there VALUES (?)", false},
        /* a whole table behind IN, and a secret that a view gives another name */
        {"SELECT 1 WHERE ? IN \"my people\"", true},
        {"SELECT 1 WHERE (?, 1) NOT IN main.people", true},
        {"SELECT 1 WHERE (?, 1) IN notes", false},
        {"SELECT 1 FROM people WHERE id IN (?)", false},
        {"SELECT 1 FROM codes WHERE code = ?", true},
        {"SELECT 1 FROM \"CODES\" WHERE code = ?", true},
        {"SELECT 1 FROM both WHERE b = ?", true},
        {"SELECT 1 FROM [of codes] WHERE c = ?", true},
        {"SELECT 1 FROM ids WHERE id = ?", false},
        {"SELECT 1 FROM texts WHERE id = ?", false},
        {"SELECT 1 FROM notes WHERE id = ? AND barcodes = 1", false},
    };
    for (size_t i = 0; i < sizeof(ALL) / sizeof(ALL[0]); i++) CHECK(lyn_db_fills_a_secret(mem, ALL[i].sql) == ALL[i].hides, "%s: its values are %s", ALL[i].sql, ALL[i].hides ? "hidden" : "shown");
    LynBuf many;
    lynbuf_init(&many);
    lynbuf_puts(&many, "SELECT 1 WHERE ? IN (SELECT * FROM notes) AND 1 IN (0");
    for (int i = 0; i < 300; i++) lynbuf_puts(&many, ", id");
    lynbuf_puts(&many, ")");
    CHECK(lyn_db_fills_a_secret(mem, many.data), "a statement of hundreds of names isn't read any further: hidden");
    lynbuf_free(&many);
    /* of a long value the first 2,000 bytes are kept, whole characters */
    char value[2010];
    mem->log_queries = true;
    if (!mem->query_log) mem->query_log = lyn_arr();
    for (int more = 0; more < 2; more++) {
        memset(value, 'a', sizeof(value));
        strcpy(value + 1998 + more, "\xc3\xa9");
        LynVal *two = lyn_arr();
        lyn_arr_push(two, lyn_int(1));
        lyn_arr_push(two, lyn_str(value));
        lyn_db_exec(mem, "INSERT INTO notes VALUES (?, ?)", two);
        lyn_free(two);
        const LynVal *kept = lyn_arr_get(lyn_obj_get(lyn_arr_get(mem->query_log, lyn_arr_len(mem->query_log) - 1), "bindings"), 1);
        CHECK(kept && valid_utf8(kept->u.s.ptr) && (more ? kept->u.s.len == 1999 + 3 && strcmp(kept->u.s.ptr + 1999, "…") == 0 : strcmp(kept->u.s.ptr, value) == 0), "a value of %d bytes", 2000 + more);
    }
    lyn_db_close(mem);
    char longsql[400];
    snprintf(longsql, sizeof(longsql), "SELECT * FROM t WHERE token = %090d?", 0);
    char *got = bindings_of(secrets, longsql, "[\"a\"]");
    CHECK(strcmp(got, "[\"" M "\"]") == 0, "a value far behind the column's name: %s", got);
    free(got);
    snprintf(longsql, sizeof(longsql), "SELECT * FROM t WHERE %s = ?", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaapassword");
    got = bindings_of(secrets, longsql, "[\"a\"]");
    CHECK(strcmp(got, "[\"a\"]") == 0, "a name of more than 95 letters is no column's: %s", got);
    free(got);
    LynVal *q = lyn_obj();
    lyn_obj_set_str(q, "sql", "SELECT * FROM t WHERE note = 'tok-one'");
    LynVal *o = lyn_profile_query(secrets, NULL, q);
    CHECK(strcmp(lyn_obj_get_str(o, "sql", ""), "SELECT * FROM t WHERE note = '" M "'") == 0 && lyn_arr_len(lyn_obj_get(o, "bindings")) == 0,
          "a remembered value written into the SQL itself, and no bindings: %s", lyn_obj_get_str(o, "sql", ""));
    lyn_free(o);
    lyn_free(q);

    /* values: sensitive keys hidden at any depth, big ones cut */
    LynVal *big = lyn_obj(), *list = lyn_arr();
    for (int i = 0; i < 105; i++) {
        char k[16];
        snprintf(k, sizeof(k), "k%d", i);
        lyn_obj_set_int(big, k, i);
        lyn_arr_push(list, lyn_int(i));
    }
    lyn_obj_set(big, "list", list);
    LynVal *clean = lyn_sanitize(big, 0);
    CHECK(clean->u.o.len == 101 && strcmp(lyn_obj_get_str(clean, "…", ""), "(6 more)") == 0, "an object of 106 keys: 100 and \"(6 more)\"");
    lyn_free(clean);
    clean = lyn_sanitize(list, 0);
    CHECK(lyn_arr_len(clean) == 101 && strcmp(lyn_as_str(lyn_arr_get(clean, 100), ""), "… (5 more)") == 0, "a list of 105: 100 and \"… (5 more)\"");
    lyn_free(clean);
    lyn_free(big);
    char longs[1100];
    memset(longs, 'a', 1022);
    strcpy(longs + 1022, "\xc3\xa9\xc3\xa9"); /* é é: the cut at 1024 bytes is after the first */
    LynVal *ls = lyn_str(longs);
    clean = lyn_sanitize(ls, 0);
    CHECK(clean->u.s.len == 1024 + 3 && valid_utf8(clean->u.s.ptr) && strcmp(clean->u.s.ptr + 1022, "\xc3\xa9…") == 0, "a long text: 1024 bytes and …, whole characters");
    lyn_free(clean);
    longs[1022] = 'a';
    strcpy(longs + 1023, "\xe2\x82\xac"); /* € across the cut */
    lyn_free(ls);
    ls = lyn_str(longs);
    clean = lyn_sanitize(ls, 0);
    CHECK(clean->u.s.len == 1023 + 3 && valid_utf8(clean->u.s.ptr), "a character across the cut isn't cut in half");
    lyn_free(clean);
    lyn_free(ls);
    clean = lyn_sanitize(NULL, 0);
    CHECK(clean->type == LYN_NULL, "nothing: null");
    lyn_free(clean);

    /* bodies */
    char *s = profiled_body(none, NULL, "/x", "application/json", "  \n ", NULL);
    CHECK(strcmp(s, "null") == 0, "a body of spaces: none");
    free(s);
    LynVal *sec = lyn_arr();
    s = profiled_body(sec, NULL, "/x", "application/json", "{\"password\":\"pw-12345\",\"confirm\":\"pw-12345\",\"name\":\"ann\"}", NULL);
    CHECK(strcmp(s, "{\"password\":\"" M "\",\"confirm\":\"" M "\",\"name\":\"ann\"}") == 0, "JSON: the key, and the same value under another key: %s", s);
    free(s);
    s = profiled_body(sec, NULL, "/x", "text/plain", "[{\"token\":\"t-1\"},{\"n\":\"pw-12345 again\"}]", NULL);
    CHECK(strcmp(s, "[{\"token\":\"" M "\"},{\"n\":\"" M " again\"}]") == 0, "a list body: %s", s);
    free(s);
    s = profiled_body(sec, NULL, "/x", "application/json", "{\"user\":\"ann\",\"password\":\"cut-off", NULL);
    CHECK(strcmp(s, "{\"user\":\"ann\",\"password\":" M) == 0, "JSON that doesn't parse: as text: %s", s);
    free(s);
    s = profiled_body(sec, NULL, "/x", "application/x-www-form-urlencoded", "email=a%40b&password=form-pw", "{\"email\":\"a@b\",\"password\":\"form-pw\"}");
    CHECK(strcmp(s, "{\"email\":\"a@b\",\"password\":\"" M "\"}") == 0, "a form: its fields: %s", s);
    free(s);
    s = profiled_body(sec, NULL, "/x", "multipart/form-data; boundary=B", "--B...", "{\"api_key\":\"k-1\",\"note\":\"form-pw\"}");
    CHECK(strcmp(s, "{\"api_key\":\"" M "\",\"note\":\"" M "\"}") == 0, "multipart: its fields: %s", s);
    free(s);
    char huge[6000];
    memset(huge, 'x', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    memcpy(huge, "password=early-secret&", 22);
    memcpy(huge + 5000, "&token=late", 11);
    s = profiled_body(sec, NULL, "/x", "text/plain", huge, NULL);
    CHECK(strlen(s) == 4096 - strlen("early-secret") + strlen(M) + strlen("… (truncated)") && strcmp(s + strlen(s) - strlen("x… (truncated)"), "x… (truncated)") == 0 &&
          strncmp(s, "password=" M "&", 9 + strlen(M) + 1) == 0 && !strstr(s, "late"),
          "a long text body: 4096 bytes, \"… (truncated)\", its secrets hidden");
    free(s);
    s = profiled_body(sec, NULL, "/x", "text/plain", "\xff\xfe password=\xff bad bytes", NULL);
    CHECK(strstr(s, "password=" M), "a body that isn't UTF-8: %s", s);
    free(s);
    lyn_free(sec);
    lyn_free(secrets);

    /* response previews */
    secrets = lyn_arr();
    LynVal *pw = lyn_str("hunter2-secret");
    lyn_secrets_remember(secrets, pw);
    lyn_free(pw);
    LynVal *p = lyn_profile_preview(secrets, NULL, 0, "text/plain");
    CHECK(p->type == LYN_NULL, "no body: no preview");
    lyn_free(p);
    const char *answer = "{\"ok\":true,\"result\":{\"saved\":\"hunter2-secret\",\"apiKey\":\"k\"}}";
    p = lyn_profile_preview(secrets, answer, strlen(answer), "application/json");
    char *ps = lyn_json_stringify(p);
    CHECK(p->type == LYN_OBJ && strcmp(ps, "{\"ok\":true,\"result\":{\"saved\":\"" M "\",\"apiKey\":\"" M "\"}}") == 0, "JSON: an object without its secrets: %s", ps);
    free(ps);
    lyn_free(p);
    const char *broken = "{\"password\": \"open";
    p = lyn_profile_preview(secrets, broken, strlen(broken), "application/json");
    CHECK(p->type == LYN_STR && strcmp(p->u.s.ptr, "{\"password\": " M) == 0, "JSON that doesn't parse: text: %s", p->u.s.ptr);
    lyn_free(p);
    char page[1200];
    memset(page, 'y', sizeof(page) - 1);
    page[sizeof(page) - 1] = '\0';
    memcpy(page, "<p>hunter2-secret</p>", 21);
    memcpy(page + 505, "hunter2-secret", 14); /* across the cut at 512 */
    p = lyn_profile_preview(secrets, page, strlen(page), "text/html");
    CHECK(p->type == LYN_STR && !strstr(p->u.s.ptr, "hunter") && strncmp(p->u.s.ptr, "<p>" M "</p>", 3 + strlen(M) + 4) == 0 && strstr(p->u.s.ptr, "…"),
          "a page: 512 bytes and …, remembered values taken out before the cut");
    lyn_free(p);
    p = lyn_profile_preview(secrets, "[1, 2", 5, NULL);
    CHECK(p->type == LYN_STR && strcmp(p->u.s.ptr, "[1, 2") == 0, "no type, a list that doesn't parse: text");
    lyn_free(p);

    /* headers */
    LynVal *hs = lyn_json_parse("{\"X-Api-Key\":\"k\",\"Proxy-Authorization\":\"Basic x\",\"Set-Cookie\":\"a=b\",\"X-CSRF-Token\":\"c\",\"X-Lyn-Admin-Token\":\"t\","
                                "\"Referer\":\"https://x.test/cb?code=1&token=abc\",\"Location\":\"/reset?token=zz\",\"Content-Type\":\"text/html\",\"X-Count\":3,"
                                "\"X-Note\":\"hunter2-secret\"}", NULL, 0);
    LynVal *out = lyn_profile_headers(secrets, hs);
    ps = lyn_json_stringify(out);
    CHECK(strcmp(ps, "{\"X-Api-Key\":\"" M "\",\"Proxy-Authorization\":\"" M "\",\"Set-Cookie\":\"" M "\",\"X-CSRF-Token\":\"" M "\",\"X-Lyn-Admin-Token\":\"" M "\","
                     "\"Referer\":\"https://x.test/cb?code=1&token=" M "\",\"Location\":\"/reset?token=" M "\",\"Content-Type\":\"text/html\",\"X-Count\":\"3\","
                     "\"X-Note\":\"" M "\"}") == 0, "headers: %s", ps);
    free(ps);
    lyn_free(out);
    lyn_free(hs);
    out = lyn_profile_headers(secrets, NULL);
    CHECK(out->u.o.len == 0, "no headers");
    lyn_free(out);
    lyn_free(secrets);
    lyn_free(none);
}

/* Through the app: a server function's arguments by position, a route's /reset/{token}, the SQL, errors and answers */
static void test_profiler(void) {
    printf("[27] the profiler through an app: nothing secret in what Studio shows\n");
    rm_rf(TMP "/prof");
    put(TMP "/prof/lyn.json", "{\"name\": \"Prof\", \"database\": \":memory:\"}");
    put(TMP "/prof/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/prof/ui/pages/Index.lyncb",
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
        "       01 WS-A               PIC X(40)   VALUE \"a\" IS STATE.\n       01 WS-B               PIC X(40)   VALUE \"b\" IS STATE.\n"
        "       01 WS-R               PIC X(200)  VALUE SPACES IS STATE.\n       PROCEDURE DIVISION.\n"
        "           RETURN ( <main><p>{WS-R}</p><button onClick={CALL \"SIGN-UP\" USING WS-A WS-B GIVING WS-R}>s</button>"
        "<button onClick={CALL \"LEAKY\" USING WS-B GIVING WS-R}>l</button></main> ).\n       END PROGRAM Index.\n");
    put(TMP "/prof/ui/Server.lyncb",
        PROG("SIGN-UP", "*> @Public\n*> @Params(email: string, password: string)\n",
             "       01 WS-EMAIL           PIC X(100)  VALUE SPACES.\n       01 WS-PW              PIC X(100)  VALUE SPACES.\n"
             "       01 WS-HASH            PIC X(256)  VALUE SPACES.\n       01 WS-ARGS            PIC X(800)  VALUE \"[]\".\n"
             "       01 WS-OUT             PIC X(600)  VALUE \"{}\".\n       01 WS-ROW             PIC X(600)  VALUE SPACES.\n",
             "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-EMAIL\n           CALL \"LYN-RPC-ARG-STR\" USING 2 WS-PW\n"
             "           CALL \"LYN-DB-EXEC\" USING \"CREATE TABLE IF NOT EXISTS accounts (email TEXT, password TEXT, pw TEXT)\" \"[]\"\n"
             "           CALL \"LYN-AUTH-HASH\" USING WS-PW WS-HASH\n"
             "           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-EMAIL\n           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-PW\n"
             "           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-HASH\n"
             "           CALL \"LYN-DB-EXEC\" USING \"INSERT INTO accounts (email, password, pw) VALUES (?, ?, ?)\" WS-ARGS\n"
             "           MOVE \"[]\" TO WS-ARGS\n           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-PW\n"
             "           CALL \"LYN-DB-ONE\" USING \"SELECT email FROM accounts WHERE password = ?\" WS-ARGS WS-ROW\n"
             "           CALL \"LYN-JSON-SET-TEXT\" USING WS-OUT \"saved\" WS-PW\n           CALL \"LYN-RPC-RETURN-JSON\" USING WS-OUT\n           GOBACK.\n")
        PROG("LEAKY", "*> @Public\n*> @Params(password: string)\n",
             "       01 WS-PW              PIC X(100)  VALUE SPACES.\n       01 WS-MSG             PIC X(200)  VALUE SPACES.\n",
             "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-PW\n"
             "           STRING \"No account has the password \" DELIMITED BY SIZE WS-PW DELIMITED BY SPACE INTO WS-MSG\n"
             "           CALL \"LYN-RPC-THROW\" USING WS-MSG\n           GOBACK.\n")
        PROG("API-RESET", "*> @Endpoint(GET, \"/reset/{token}\")\n",
             "       01 WS-TOK             PIC X(100)  VALUE SPACES.\n       01 WS-ARGS            PIC X(300)  VALUE \"[]\".\n"
             "       01 WS-ROW             PIC X(300)  VALUE SPACES.\n",
             "           CALL \"LYN-PARAM-GET\" USING \"token\" WS-TOK\n           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-TOK\n"
             "           CALL \"LYN-DB-ONE\" USING \"SELECT ? AS t\" WS-ARGS WS-ROW\n"
             "           CALL \"LYN-RES-TEXT\" USING 200 WS-TOK\n           GOBACK.\n")
        PROG("API-ECHO", "*> @Endpoint(POST, \"/api/echo\")\n", NOFIELDS,
             "           CALL \"LYN-RES-TEXT\" USING 200 \"<input name=\"\"password\"\" value=\"\"in-page\"\"> token=in-text eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.c2ln\"\n"
             "           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/prof", &errs);
    CHECK(a != NULL, "the profiler's app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (!a) return;
    const char *const RPC[] = {"X-Lyn-Rpc", "1", NULL};
    R r = go(a, "POST", "/_lyn/rpc", "{\"fn\":\"SIGN-UP\",\"args\":[\"ann@example.com\",\"hunter2-secret\"]}", NULL, RPC);
    CHECK(r.status == 200 && strstr(r.body, "hunter2-secret"), "a server function that answers with what it was given: %s", r.body);
    done(&r);
    r = go(a, "POST", "/_lyn/rpc", "{\"fn\":\"LEAKY\",\"args\":[\"leaky-pass\"]}", NULL, RPC);
    CHECK(r.status >= 400 && strstr(r.body, "leaky-pass"), "one that fails with it in its message: %d %s", r.status, r.body);
    done(&r);
    r = go(a, "POST", "/_lyn/rpc", "{\"fn\":\"NOT-THERE\",\"args\":[\"unknown-fn-arg\",5]}", NULL, RPC);
    done(&r);
    r = go(a, "POST", "/_lyn/rpc", "{\"batch\":[{\"fn\":\"SIGN-UP\",\"args\":[\"b@example.com\",\"batch-pass-1\"]},{\"fn\":\"NOT-THERE\",\"args\":[\"batch-unknown\"]},7]}", NULL, RPC);
    done(&r);
    r = go(a, "GET", "/reset/tok-abc-123?x=1&api_key=K-QUERY-1&q=hello", NULL, NULL,
           (const char *const[]){"Referer", "http://127.0.0.1:8080/from?token=ref-tok-9", "X-Api-Key", "hdr-key-1", "Authorization", "Bearer auth-hdr-1", NULL});
    CHECK(r.status == 200 && strstr(r.body, "tok-abc-123"), "/reset/{token} answers with the token: %s", r.body);
    done(&r);
    r = go(a, "POST", "/api/echo", "{\"user\":\"ann\",\"password\":\"cut-body-pw", NULL, (const char *const[]){"Content-Type", "text/plain", NULL});
    done(&r);

    r = go(a, "GET", "/_lyn/studio/api/profiler", NULL, NULL, NULL);
    const LynVal *entries = lyn_obj_get(r.json, "entries");
    CHECK(r.status == 200 && lyn_arr_len(entries) == 6, "6 requests kept: %zu", lyn_arr_len(entries));
    static const char *const NEVER[] = {"hunter2-secret", "leaky-pass", "unknown-fn-arg", "batch-pass-1", "batch-unknown", "tok-abc-123", "K-QUERY-1",
                                        "ref-tok-9", "hdr-key-1", "auth-hdr-1", "cut-body-pw", "in-page", "in-text", "eyJhbGciOiJIUzI1NiJ9", "$lyn-pbkdf2", NULL};
    for (int i = 0; NEVER[i]; i++) CHECK(r.body && !strstr(r.body, NEVER[i]), "%s is nowhere in the profiler's answer", NEVER[i]);
    CHECK(r.body && strstr(r.body, "ann@example.com") && strstr(r.body, "hello"), "what isn't secret is there");
    const LynVal *e = lyn_arr_get(entries, 5); /* the oldest: SIGN-UP */
    char *js = lyn_json_stringify(lyn_obj_get(lyn_obj_get(e, "params"), "body"));
    CHECK(strcmp(js, "{\"fn\":\"SIGN-UP\",\"args\":[\"ann@example.com\",\"" M "\"]}") == 0, "positional arguments by the parameters' names: %s", js);
    free(js);
    CHECK(lyn_obj_get(lyn_obj_get(e, "params"), "rpc") && lyn_obj_get(lyn_obj_get(e, "params"), "rpc")->type == LYN_OBJ, "params.rpc: the call");
    const LynVal *qs = lyn_obj_get(e, "queries");
    const LynVal *ins = find_by(qs, "sql", "INSERT INTO accounts (email, password, pw) VALUES (?, ?, ?)");
    js = lyn_json_stringify(lyn_obj_get(ins, "bindings"));
    CHECK(ins && strcmp(js, "[\"" M "\",\"" M "\",\"" M "\"]") == 0, "INSERT with a password: none of its values: %s", js);
    free(js);
    const LynVal *sel = find_by(qs, "sql", "SELECT email FROM accounts WHERE password = ?");
    CHECK(sel && strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(sel, "bindings"), 0), ""), M) == 0, "SELECT ... WHERE password = ?");
    const LynVal *resp = lyn_obj_get(e, "response");
    js = lyn_json_stringify(lyn_obj_get(resp, "preview"));
    CHECK(strstr(js, "\"saved\":\"" M "\""), "the answer: an object, the password taken out: %s", js);
    free(js);
    e = lyn_arr_get(entries, 4); /* LEAKY */
    CHECK(strcmp(lyn_obj_get_str(e, "error", ""), "No account has the password " M) == 0, "the error without the argument: %s", lyn_obj_get_str(e, "error", ""));
    e = lyn_arr_get(entries, 3);
    js = lyn_json_stringify(lyn_obj_get(lyn_obj_get(e, "params"), "body"));
    CHECK(strcmp(js, "{\"fn\":\"NOT-THERE\",\"args\":[\"" M "\",5]}") == 0, "a function that isn't there: every text argument hidden: %s", js);
    free(js);
    e = lyn_arr_get(entries, 2);
    js = lyn_json_stringify(lyn_obj_get(lyn_obj_get(e, "params"), "body"));
    CHECK(strcmp(js, "{\"batch\":[{\"fn\":\"SIGN-UP\",\"args\":[\"b@example.com\",\"" M "\"]},{\"fn\":\"NOT-THERE\",\"args\":[\"" M "\"]},7]}") == 0,
          "a batch: each call: %s", js);
    free(js);
    e = lyn_arr_get(entries, 1); /* /reset/{token} */
    CHECK(strcmp(lyn_obj_get_str(e, "path", ""), "/reset/" M) == 0, "the path without the route's token: %s", lyn_obj_get_str(e, "path", ""));
    CHECK(strcmp(lyn_obj_get_str(e, "uri", ""), "/reset/" M "?x=1&api_key=" M "&q=hello") == 0, "the URL: %s", lyn_obj_get_str(e, "uri", ""));
    CHECK(strcmp(lyn_obj_get_str(lyn_obj_get(lyn_obj_get(e, "route"), "params"), "token", ""), M) == 0 &&
          strcmp(lyn_obj_get_str(lyn_obj_get(lyn_obj_get(e, "params"), "route"), "token", ""), M) == 0 &&
          strcmp(lyn_obj_get_str(lyn_obj_get(e, "route"), "pattern", ""), "/reset/{token}") == 0, "the route's params");
    const LynVal *h = lyn_obj_get(e, "headers");
    CHECK(strcmp(lyn_obj_get_str(h, "X-Api-Key", ""), M) == 0 && strcmp(lyn_obj_get_str(h, "Authorization", ""), M) == 0 &&
          strcmp(lyn_obj_get_str(h, "Referer", ""), "http://127.0.0.1:8080/from?token=" M) == 0, "X-Api-Key, Authorization, a token in Referer");
    CHECK(strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_arr_get(lyn_obj_get(e, "queries"), 0), "bindings"), 0), ""), M) == 0, "SELECT ?: the token again");
    CHECK(strcmp(lyn_obj_get_str(lyn_obj_get(e, "response"), "preview", ""), M) == 0, "a text answer: the token taken out");
    e = lyn_arr_get(entries, 0); /* a body cut off, a page with fields */
    CHECK(strcmp(lyn_obj_get_str(lyn_obj_get(e, "params"), "body", ""), "{\"user\":\"ann\",\"password\":" M) == 0, "a body cut off: %s",
          lyn_obj_get_str(lyn_obj_get(e, "params"), "body", ""));
    CHECK(strcmp(lyn_obj_get_str(lyn_obj_get(e, "response"), "preview", ""), "<input name=\"password\" value=\"" M "\"> token=" M " " M) == 0,
          "an answer with a field, a token= and a token: %s", lyn_obj_get_str(lyn_obj_get(e, "response"), "preview", ""));
    done(&r);
    lyn_app_free(a);
}

/* stderr into a file while f runs: what the server would print */
static char *stderr_of(void (*f)(void)) {
    fflush(stderr);
    int saved = dup(2), fd = open(TMP "/stderr.txt", O_CREAT | O_TRUNC | O_WRONLY, 0644);
    dup2(fd, 2);
    close(fd);
    f();
    fflush(stderr);
    dup2(saved, 2);
    close(saved);
    char *out = slurp(TMP "/stderr.txt");
    return out ? out : lyn_strdup("");
}

static size_t count_of(const char *text, const char *what) {
    size_t n = 0;
    for (const char *p = text; (p = strstr(p, what)); p += strlen(what)) n++;
    return n;
}

static void load_wrong_twice(void) {
    for (int i = 0; i < 2; i++) {
        LynVal *errs = NULL;
        LynApp *a = lyn_app_load(TMP "/wrong", &errs);
        if (a) lyn_app_free(a);
        lyn_free(errs);
    }
}

static bool g_built;
static void build_wrong(void) {
    LynVal *errs = NULL;
    g_built = lyn_app_build(TMP "/wrong", &errs);
    lyn_free(errs);
}

static void load_old_twice(void) {
    for (int i = 0; i < 2; i++) {
        LynVal *errs = NULL;
        LynApp *a = lyn_app_load(TMP "/oldkeys", &errs);
        if (a) lyn_app_free(a);
        lyn_free(errs);
    }
}

/* One key of the wrong type: said once, by name; the rest of lyn.json counts */
static void test_wrong_keys(void) {
    printf("[28] lyn.json: a key of the wrong type is named, the rest counts; old keys are told once\n");
    rm_rf(TMP "/wrong");
    put(TMP "/wrong/lyn.json", "{\"name\": 5, \"pages\": 7, \"cache\": \"  \", \"navigation\": \"fast\", \"sessionCookie\": \"a b\", \"auth\": \"users\",\n"
                               " \"port\": \"x\", \"sources\": [\"ui\", 3], \"admin\": [], \"lang\": \"\", \"public\": \"a\\u0000b\",\n"
                               " \"components\": \"ui/parts\", \"database\": \"database/w.sqlite\", \"migrations\": null}");
    put(TMP "/wrong/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/wrong/ui/pages/Index.lyncb", HELLO_SRC);
    put(TMP "/wrong/ui/parts/Card.lyncb", CARD_SRC);
    char *said = stderr_of(load_wrong_twice);
    static const char *const NAMED[] = {"\"name\" is the app's name, a string", "\"pages\" is a folder path, or false for none", "\"cache\" is the path of a folder",
                                        "\"navigation\" is \"spa\" or \"mpa\"", "\"sessionCookie\" is the name of a cookie", "\"auth\" is an object",
                                        "\"port\" is a port number (0-65535)", "\"sources\" is a list of folders", "\"admin\" is an object", "\"lang\" is a language",
                                        "\"public\" is the path of a folder", NULL};
    for (int i = 0; NAMED[i]; i++) CHECK(count_of(said, NAMED[i]) == 1, "said once, by name: %s", NAMED[i]);
    CHECK(count_of(said, "lyn.json: ") == 1 && strstr(said, "(the default is used)") && !strstr(said, "\"components\" is") && !strstr(said, "\"database\" is") &&
          !strstr(said, "\"migrations\" is"), "one line for the file, only the wrong keys: %s", said);
    free(said);
    /* lyncb check: each wrong key is a problem of lyn.json and the check fails, as lyn check in lyn-php; the programs are checked too */
    put(TMP "/wrong/ui/pages/Broken.lyncb", "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Broken.\n       PROCEDURE DIVISION.\n           RETURN ( <p>x</b> ).\n       END PROGRAM Broken.\n");
    LynVal *errs = NULL;
    CHECK(!lyn_app_build(TMP "/wrong", &errs), "lyncb check fails");
    size_t config_errors = 0;
    LynBuf told;
    lynbuf_init(&told);
    for (size_t i = 0; i < lyn_arr_len(errs); i++) {
        const LynVal *e = lyn_arr_get(errs, i);
        if (strcmp(lyn_obj_get_str(e, "code", ""), "CONFIG") == 0 && strstr(lyn_obj_get_str(e, "file", ""), "/wrong/lyn.json")) config_errors++;
        lynbuf_appendf(&told, "%s: %s\n", lyn_obj_get_str(e, "file", ""), lyn_obj_get_str(e, "message", ""));
    }
    CHECK(config_errors == 11, "one problem a wrong key: %s", told.data);
    for (int i = 0; NAMED[i]; i++) CHECK(told.data && strstr(told.data, NAMED[i]), "check names %s", NAMED[i]);
    CHECK(told.data && strstr(told.data, "Broken.lyncb"), "and the broken program: %s", told.data);
    lynbuf_free(&told);
    lyn_free(errs);
    unlink(TMP "/wrong/ui/pages/Broken.lyncb");
    said = stderr_of(build_wrong);
    CHECK(!g_built, "the wrong keys alone stop lyncb check");
    CHECK(!strstr(said, "(the default is used)"), "check doesn't also say it as a notice: %s", said);
    free(said);
    errs = NULL;
    LynApp *a = lyn_app_load(TMP "/wrong", &errs);
    CHECK(a != NULL, "the app loads all the same: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (a) {
        CHECK(strstr(a->paths->components, "/wrong/ui/parts") && strstr(a->paths->database, "/wrong/database/w.sqlite") && strstr(a->paths->pages, "/wrong/ui/pages") &&
              strstr(a->paths->cache, "/wrong/.lyn-cache") && strstr(a->paths->public_dir, "/wrong/public") && strcmp(a->paths->navigation, "mpa") == 0 && a->paths->port == 8080,
              "the right keys count, the wrong ones are their defaults: %s %s %s", a->paths->components, a->paths->database, a->paths->pages);
        CHECK(!lyn_obj_has(a->config, "sessionCookie") && !lyn_obj_has(a->config, "name") && strcmp(lyn_obj_get_str(a->config, "components", ""), "ui/parts") == 0,
              "the app sees no wrong key");
        R r = go(a, "GET", "/_lyn/studio/api/diagnostics", NULL, NULL, NULL);
        const LynVal *pr = find_by(lyn_obj_get(r.json, "problems"), "message", "\"pages\" is a folder path, or false for none");
        CHECK(r.status == 200 && pr && strcmp(lyn_obj_get_str(pr, "file", ""), "lyn.json") == 0 && lyn_obj_get_int(pr, "line", -1) == 0,
              "Studio's Diagnostics name it too: %s", r.body);
        done(&r);
        r = go(a, "GET", "/_lyn/studio/api/overview", NULL, NULL, NULL);
        CHECK(r.status == 200, "and Studio works");
        done(&r);
        lyn_app_free(a);
    }
    /* what is right gives nothing to say */
    static const char *const RIGHT[] = {
        "{\"name\": \"A\", \"sources\": [\"ui\"], \"pages\": \"ui/pages\", \"components\": \"ui/components\", \"public\": \"public\", \"cache\": \".lyn-cache\","
        " \"navigation\": \"mpa\", \"database\": \"database/app.sqlite\", \"migrations\": \"database/migrations\", \"port\": 8080}",
        "{\"pages\": false, \"navigation\": \"ssr\", \"sources\": {\"ui\": \"App.Ui\"}, \"port\": 0, \"database\": \":memory:\", \"sessionCookie\": \"club_session\","
        " \"auth\": {\"table\": \"users\"}, \"admin\": {\"title\": \"T\"}, \"lang\": \"fr\"}",
        "{\"sources\": \"ui\", \"navigation\": \"spa\", \"name\": null, \"port\": 65535}",
        "{}", "[1]", "{\"unknown\": [1, 2]}", "{\"extension\": \"lcob\"}", "{\"extension\": \"lyncb\"}",
    };
    for (size_t i = 0; i < sizeof(RIGHT) / sizeof(RIGHT[0]); i++) {
        LynVal *c = lyn_json_parse(RIGHT[i], NULL, 0), *p = lyn_config_problems(c);
        CHECK(lyn_arr_len(p) == 0, "nothing wrong in %.80s", RIGHT[i]);
        lyn_free(p);
        lyn_free(c);
    }
    LynVal *p = lyn_config_problems(NULL);
    CHECK(lyn_arr_len(p) == 0, "no lyn.json: nothing wrong");
    lyn_free(p);
    static const char *const WRONG[] = {"{\"port\": 70000}", "{\"port\": -1}", "{\"port\": 80.5}", "{\"sources\": []}", "{\"sources\": [\"\"]}",
                                        "{\"pages\": true}", "{\"sessionCookie\": \"a;b\"}", "{\"sessionCookie\": \"\"}", "{\"database\": false}",
                                        "{\"extension\": \"cob\"}", "{\"extension\": \".lcob\"}", "{\"extension\": \"\"}", "{\"extension\": 7}", NULL};
    for (int i = 0; WRONG[i]; i++) {
        LynVal *c = lyn_json_parse(WRONG[i], NULL, 0);
        p = lyn_config_problems(c);
        CHECK(lyn_arr_len(p) == 1, "wrong: %s", WRONG[i]);
        lyn_free(p);
        lyn_free(c);
    }
    static const char *const COOKIES[][2] = {{"lyn_session", "1"}, {"club-session.v2", "1"}, {"a b", ""}, {"a=b", ""}, {"", ""},
                                             {"x123456789x123456789x123456789x123456789x123456789x123456789x1234", ""}};
    for (size_t i = 0; i < sizeof(COOKIES) / sizeof(COOKIES[0]); i++)
        CHECK(lyn_cookie_name_ok(COOKIES[i][0]) == (*COOKIES[i][1] == '1'), "cookie name \"%s\"", COOKIES[i][0]);
    CHECK(!lyn_cookie_name_ok(NULL), "no cookie name");
    rm_rf(TMP "/wrong");

    /* old folders: each told once, however often the app loads */
    rm_rf(TMP "/oldkeys");
    put(TMP "/oldkeys/lyn.json", "{\"name\": \"Old\", \"database\": \"data/app.sqlite\"}");
    put(TMP "/oldkeys/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/oldkeys/src/pages/Index.lyncb", HELLO_SRC);
    said = stderr_of(load_old_twice);
    CHECK(count_of(said, "src/ is now ui/") == 1 && count_of(said, "data/ is now database/") == 1 && !strstr(said, "lyn.json: "),
          "src/ and data/ told once each: %s", said);
    free(said);
    rm_rf(TMP "/oldkeys");
}

/* ui/crud in a project of its own layout (lyn.json's sources, pages, migrations and database), on tables that are
 * there: singular names, ids of text, tables WITHOUT ROWID; and the app builds and works afterwards */
static R call_fn(LynApp *a, const char *fn, const char *args_json) {
    char body[600];
    snprintf(body, sizeof(body), "{\"fn\":\"%s\",\"args\":%s}", fn, args_json);
    return go(a, "POST", "/_lyn/rpc", body, NULL, (const char *const[]){"X-Lyn-Rpc", "1", NULL});
}

static void test_crud_layout(void) {
    printf("[29] ui/crud: lyn.json's folders and database, tables as they are, and the app builds afterwards\n");
    rm_rf(TMP "/crudapp");
    put(TMP "/crudapp/lyn.json", "{\"name\": \"Crud\", \"sources\": [\"app\"], \"pages\": \"app/screens\", \"components\": \"app/parts\","
                                 " \"migrations\": \"db/changes\", \"database\": \"db/crud.sqlite\"}");
    put(TMP "/crudapp/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/crudapp/app/screens/Index.lyncb", HELLO_SRC);
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/crudapp", &errs);
    CHECK(a != NULL, "the app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (!a) return;
    CHECK(exists(TMP "/crudapp/db/crud.sqlite"), "its database is lyn.json's");
    lyn_db_exec_script(a->db,
        "CREATE TABLE person (id INTEGER PRIMARY KEY, name TEXT NOT NULL, email TEXT, created_at TEXT DEFAULT CURRENT_TIMESTAMP);"
        "CREATE TABLE tags (id TEXT PRIMARY KEY, label TEXT) WITHOUT ROWID;"
        "CREATE TABLE codes (id TEXT PRIMARY KEY DEFAULT (lower(hex(randomblob(8)))), label TEXT);"
        "CREATE TABLE counters (id INTEGER PRIMARY KEY, n INTEGER) without   rowid;"
        "CREATE TABLE plain_ints (id INT PRIMARY KEY, n INTEGER);"
        "CREATE TABLE odd (code TEXT PRIMARY KEY, label TEXT);");
    static const struct { const char *body, *table, *component, *path; bool migration; } OK[] = {
        {"{\"model\":\"Person\"}", "person", "Person", "app/screens/Person.lyncb", false},
        {"{\"model\":\"tags\"}", "tags", "Tags", "app/screens/Tags.lyncb", false},
        {"{\"model\":\"codes\"}", "codes", "Codes", "app/screens/Codes.lyncb", false},
        {"{\"model\":\"Counter\"}", "counters", "Counters", "app/screens/Counters.lyncb", false},
        {"{\"model\":\"plain_ints\"}", "plain_ints", "PlainInts", "app/screens/PlainInts.lyncb", false},
        {"{\"model\":\"Category\",\"fields\":\"name\"}", "categories", "Categories", "app/screens/Categories.lyncb", true},
        {"{\"model\":\"Box\",\"fields\":\"label\"}", "boxes", "Boxes", "app/screens/Boxes.lyncb", true},
        {"{\"model\":\"Branch\",\"fields\":\"label\"}", "branches", "Branches", "app/screens/Branches.lyncb", true},
        {"{\"model\":\"Day\",\"fields\":\"label\"}", "days", "Days", "app/screens/Days.lyncb", true},
        {"{\"model\":\"news\",\"fields\":\"title\"}", "news", "News", "app/screens/News.lyncb", true},
    };
    for (size_t i = 0; i < sizeof(OK) / sizeof(OK[0]); i++) {
        R r = go(a, "POST", "/_lyn/studio/api/ui/crud", OK[i].body, NULL, STUDIO);
        CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "table", ""), OK[i].table) == 0 && strcmp(lyn_obj_get_str(r.json, "component", ""), OK[i].component) == 0 &&
              strcmp(lyn_obj_get_str(r.json, "path", ""), OK[i].path) == 0 && lyn_obj_has(r.json, "migration") == OK[i].migration,
              "ui/crud %s: table %s, %s%s: %s", OK[i].body, OK[i].table, OK[i].path, OK[i].migration ? ", a migration" : ", no migration", r.body);
        done(&r);
    }
    R r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"odd\"}", NULL, STUDIO);
    CHECK(r.status == 422 && strstr(err_of(&r), "has no id column"), "a table without an id column: 422: %s", r.body);
    done(&r);
    LynVal *migs = lyn_arr();
    lyn_source_files(TMP "/crudapp/db/changes", migs);
    lyn_free(migs);
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "test $(ls %s/crudapp/db/changes | grep -c '_create_') -eq 5 && ! ls %s/crudapp/db/changes | grep -q 'person\\|tags\\|counters'"
                               " && test ! -e %s/crudapp/database && test ! -e %s/crudapp/ui", TMP, TMP, TMP, TMP);
    CHECK(system(cmd) == 0, "migrations in lyn.json's folder, one for each new table and none for a table that is there; nothing in database/ or ui/");
    lyn_app_free(a);

    /* the app builds with the new pages, and they work */
    errs = NULL;
    a = lyn_app_load(TMP "/crudapp", &errs);
    char *why = errs ? lyn_json_stringify(errs) : NULL;
    CHECK(a != NULL, "the app builds with the generated pages: %.2000s", why ? why : "");
    free(why);
    lyn_free(errs);
    if (!a) return;
    CHECK(status_of(a, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO) == 200, "the new tables' migrations run");
    r = call_fn(a, "PERSON-CREATE", "[\"Ann\",\"ann@example.com\"]");
    CHECK(r.status == 200, "Person: add: %s", r.body);
    done(&r);
    r = go(a, "GET", "/person", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "ann@example.com"), "Person: the page lists it");
    done(&r);
    r = call_fn(a, "TAGS-CREATE", "[\"red\"]");
    CHECK(r.status == 200, "Tags (text ids, WITHOUT ROWID): add: %s", r.body);
    done(&r);
    LynVal *row = lyn_db_query_one(a->db, "SELECT id FROM tags WHERE label = 'red'", NULL);
    const char *tid = lyn_obj_get_str(row, "id", "");
    CHECK(strlen(tid) == 32 && strspn(tid, "0123456789abcdef") == 32, "the new row got an id of text: %s", tid);
    char args[100];
    snprintf(args, sizeof(args), "[\"%s\"]", tid);
    r = call_fn(a, "TAGS-DELETE", args);
    CHECK(r.status == 200, "Tags: delete by the text id: %s", r.body);
    done(&r);
    lyn_free(row);
    row = lyn_db_query_one(a->db, "SELECT COUNT(*) AS n FROM tags", NULL);
    CHECK(lyn_obj_get_int(row, "n", -1) == 0, "and it is gone");
    lyn_free(row);
    r = go(a, "GET", "/tags", NULL, NULL, NULL);
    CHECK(r.status == 200, "Tags: the page");
    done(&r);
    r = call_fn(a, "CODES-CREATE", "[\"x\"]");
    row = lyn_db_query_one(a->db, "SELECT id FROM codes", NULL);
    CHECK(r.status == 200 && strlen(lyn_obj_get_str(row, "id", "")) == 16, "Codes: the database's default makes the id: %s", lyn_obj_get_str(row, "id", ""));
    lyn_free(row);
    done(&r);
    for (int i = 0; i < 2; i++) { r = call_fn(a, "COUNTERS-CREATE", "[\"5\"]"); CHECK(r.status == 200, "Counters (WITHOUT ROWID, whole ids): add: %s", r.body); done(&r); }
    row = lyn_db_query_one(a->db, "SELECT group_concat(id) AS ids FROM (SELECT id FROM counters ORDER BY id)", NULL);
    CHECK(strcmp(lyn_obj_get_str(row, "ids", ""), "1,2") == 0, "ids 1 and 2: %s", lyn_obj_get_str(row, "ids", ""));
    lyn_free(row);
    r = call_fn(a, "COUNTERS-DELETE", "[\"1\"]");
    CHECK(r.status == 200, "Counters: delete 1");
    done(&r);
    r = call_fn(a, "PLAIN-INTS-CREATE", "[\"7\"]");
    row = lyn_db_query_one(a->db, "SELECT id FROM plain_ints", NULL);
    CHECK(r.status == 200 && lyn_obj_get_int(row, "id", 0) == 1, "INT PRIMARY KEY (not the rowid): the id is counted, not left empty");
    lyn_free(row);
    done(&r);
    r = call_fn(a, "CATEGORIES-CREATE", "[\"Tea\"]");
    CHECK(r.status == 200, "Categories (a new table): add: %s", r.body);
    done(&r);
    r = go(a, "GET", "/categories", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "Tea"), "and its page lists it");
    done(&r);
    lyn_app_free(a);
    rm_rf(TMP "/crudapp");
}

/* ui/crud: names that mean something to COBOL, SQL or the page, columns with secrets, and what is there already */
static void test_crud_names(void) {
    printf("[30] ui/crud: odd names, secret columns, and names that are taken\n");
    rm_rf(TMP "/crudapp");
    put(TMP "/crudapp/lyn.json", "{\"name\": \"Crud\", \"database\": \"crud.sqlite\"}");
    put(TMP "/crudapp/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/crudapp/ui/pages/Index.lyncb", HELLO_SRC);
    put(TMP "/crudapp/ui/pages/Shop.lyncb", "*> @Route(\"/teas\")\n"
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Shop.\n       PROCEDURE DIVISION.\n           RETURN ( <main>shop</main> ).\n       END PROGRAM Shop.\n");
    put(TMP "/crudapp/ui/Server.lyncb", PROG("JARS-CREATE", "*> @Public\n", NOFIELDS, TEXTOUT("mine")));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/crudapp", &errs);
    char *said = errs ? lyn_json_stringify(errs) : NULL;
    CHECK(a != NULL, "the app loads: %s", said ? said : "");
    free(said);
    lyn_free(errs);
    if (!a) return;
    lyn_db_exec_script(a->db,
        "CREATE TABLE sums (id INTEGER PRIMARY KEY, total REAL, page INTEGER, last TEXT, [order] TEXT, [group] TEXT, rows TEXT, error TEXT, args TEXT, \"offset\" TEXT, total_field TEXT, tail_ TEXT, value TEXT, id_ TEXT);"
        "CREATE TABLE goods (id INTEGER PRIMARY KEY, name TEXT NOT NULL, code TEXT, qty INTEGER, big BIGINT, price DECIMAL(10,2), sql TEXT, note TEXT NOT NULL DEFAULT '-');"
        "INSERT INTO goods (id, name, big) VALUES (9007199254740992, 'even', 1), (9007199254740993, 'odd', 9007199254740993), (5, 'kept', NULL);"
        "CREATE TRIGGER left_out BEFORE INSERT ON goods WHEN NEW.name = 'skip' BEGIN SELECT RAISE(IGNORE); END;"
        "CREATE TRIGGER stays BEFORE DELETE ON goods WHEN OLD.name = 'kept' BEGIN SELECT RAISE(IGNORE); END;"
        "CREATE TABLE members (id INTEGER PRIMARY KEY, name TEXT, api_token TEXT, password_hash TEXT, pin_hash TEXT);"
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, password_hash TEXT NOT NULL, session_token TEXT NOT NULL DEFAULT 'none', remember_token TEXT, Role TEXT NOT NULL DEFAULT 'r0le-of-all', is_admin INTEGER, admin_note TEXT);"
        "INSERT INTO users (name, password_hash, session_token, remember_token) VALUES ('Eve', '$2y$10$Kept0nTheServer', 's3ssion', 'r3memb3r');"
        "CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT, password_hash TEXT DEFAULT 'Kept0nTheServer', role TEXT DEFAULT 'r0le-of-all', permissions TEXT);"
        "INSERT INTO people (name) VALUES ('Flo');"
        "CREATE TABLE logins (id INTEGER PRIMARY KEY, password_hash TEXT, role TEXT);"
        "CREATE TABLE devices (id INTEGER PRIMARY KEY, name TEXT, api_token TEXT NOT NULL);"
        "INSERT INTO members VALUES (5000000001, 'Ann', 'tok-S3cr/et@1', 'h', 'p'), (705032705, 'Bo', 't2', 'h', 'p');"
        "CREATE TABLE lyn_mine (id INTEGER PRIMARY KEY, a TEXT); CREATE TABLE [select] (id INTEGER PRIMARY KEY, a TEXT); CREATE TABLE _under (id INTEGER PRIMARY KEY, a TEXT);");
    LynBuf wide; /* the most columns that a page takes, with long names and long texts, and more rows than it shows */
    lynbuf_init(&wide);
    lynbuf_puts(&wide, "CREATE TABLE wides (id INTEGER PRIMARY KEY");
    for (int i = 0; i < 32; i++) lynbuf_appendf(&wide, ", a_rather_long_name_of_a_column_number_%d %s", i, i % 2 ? "TEXT" : "INTEGER");
    lynbuf_puts(&wide, "); INSERT INTO wides (id, a_rather_long_name_of_a_column_number_0, a_rather_long_name_of_a_column_number_1, a_rather_long_name_of_a_column_number_31) "
                       "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1200) SELECT i, 9007199254740993, printf('%.5000c', 'x'), 'last ' || i FROM n;");
    lyn_db_exec_script(a->db, wide.data);
    lynbuf_free(&wide);
    static const struct { const char *body; int status; const char *said; } T[] = {
        {"{\"model\":\"sums\"}", 200, "Sums"},
        {"{\"model\":\"goods\"}", 200, "Goods"},
        {"{\"model\":\"wides\"}", 200, "Wides"},
        {"{\"model\":\"MEMBERS\"}", 200, "\"table\":\"members\""},
        {"{\"model\":\"User\",\"public\":true}", 200, "\"table\":\"users\""},
        {"{\"model\":\"people\",\"virtual\":true}", 200, "Scrolling list"},
        {"{\"model\":\"logins\"}", 422, "taken when you name them"},
        {"{\"model\":\"logins\",\"fields\":\"role\"}", 200, "Logins"},
        {"{\"model\":\"devices\",\"fields\":\"name, API_TOKEN\"}", 200, "Devices"}, /* the developer names it */
        {"{\"model\":\"members\",\"fields\":\"nope\",\"force\":true}", 422, "has no column nope to edit"},
        {"{\"model\":\"lyn_mine\"}", 422, "belong to Lyn"},
        {"{\"model\":\"lyn_roles\"}", 422, "belong to Lyn"},
        {"{\"model\":\"select\"}", 422, "word of SQL"},
        {"{\"model\":\"_under\"}", 422, "no COBOL program can have its name"},
        {"{\"model\":\"Cup\",\"fields\":\"a, b, A\"}", 422, "is here twice"},
        {"{\"model\":\"Cup\",\"fields\":\"a1,a2,a3,a4,a5,a6,a7,a8,a9,a10,a11,a12,a13,a14,a15,a16,a17,a18,a19,a20,a21,a22,a23,a24,a25,a26,a27,a28,a29,a30,a31,a32,a33\"}", 422, "At most 32 fields"},
        {"{\"model\":\"Tea\",\"fields\":\"name\"}", 409, "ui/pages/Shop.lyncb already answers at /teas"},
        {"{\"model\":\"Jar\",\"fields\":\"name\"}", 409, "ui/Server.lyncb already has a program JARS-CREATE"},
        {"{\"model\":\"Cup\",\"fields\":\"order, created_at, a_very_long_column_name_that_nobody_would_ever_give_a_column\"}", 200, "pending"},
        {"{\"model\":\"Cup\",\"fields\":\"name\",\"force\":true}", 409, "hasn't run yet"},
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        R r = go(a, "POST", "/_lyn/studio/api/ui/crud", T[i].body, NULL, STUDIO);
        CHECK(r.status == T[i].status && strstr(r.body, T[i].said), "ui/crud %.90s: %d, %s: %d %s", T[i].body, T[i].status, T[i].said, r.status, r.body);
        done(&r);
    }
    char *page = slurp(TMP "/crudapp/ui/pages/Members.lyncb");
    CHECK(page && strstr(page, "AS name FROM members ORDER BY members.id") && !strstr(page, "token") && !strstr(page, "pin_hash"), "the page neither shows nor reads the secret columns: %.900s", page ? page : "");
    free(page);
    page = slurp(TMP "/crudapp/ui/pages/Users.lyncb");
    CHECK(page && strstr(page, "ELSE name END AS name") && strstr(page, "admin_note") && strstr(page, "INSERT INTO users (name, admin_note) VALUES") && !strstr(page, "is_admin") && !strstr(page, "remember_token"), "a table of accounts: neither the list nor the form has a secret: %.1500s", page ? page : "");
    CHECK(page && strstr(page, "*> Not on this page: password_hash, a secret. Every row must have it (NOT NULL): adding one fails until") && strstr(page, "*> Not on this page: session_token, a secret (NOT NULL): a new row gets the default") &&
          strstr(page, "*> Not on this page: Role, which says who may do what (NOT NULL): a new row gets the default"),
          "and a comment names those that can't be empty: %.900s", page ? page : "");
    free(page);
    page = slurp(TMP "/crudapp/ui/pages/Devices.lyncb");
    CHECK(page && strstr(page, "AS api_token") && strstr(page, "FROM devices") && strstr(page, "INSERT INTO devices (name, api_token)") && !strstr(page, "Not on this page"), "a column that the developer names is taken: %.900s", page ? page : "");
    free(page);
    lyn_app_free(a);
    errs = NULL;
    a = lyn_app_load(TMP "/crudapp", &errs);
    char *why = errs ? lyn_json_stringify(errs) : NULL;
    CHECK(a != NULL, "the app builds with these pages: %.2000s", why ? why : "");
    free(why);
    lyn_free(errs);
    if (!a) return;
    CHECK(status_of(a, "POST", "/_lyn/studio/api/migrations/run", "{}", NULL, STUDIO) == 200, "the migration runs");
    R r = call_fn(a, "SUMS-CREATE", "[\"12.5\",\"3\",\"zz\",\"first\",\"g\",\"r\",\"e\",\"a\",\"o\",\"tf\",\"t\",\"v\",\"i\"]");
    CHECK(r.status == 200, "a row with fields called total, page, order ...: %s", r.body);
    done(&r);
    LynVal *row = lyn_db_query_one(a->db, "SELECT total, page, [order], \"offset\", total_field, tail_, id_ FROM sums", NULL);
    CHECK(lyn_obj_get_double(row, "total", 0) == 12.5 && lyn_obj_get_int(row, "page", 0) == 3 && strcmp(lyn_obj_get_str(row, "order", ""), "first") == 0 &&
          strcmp(lyn_obj_get_str(row, "total_field", ""), "tf") == 0 && strcmp(lyn_obj_get_str(row, "id_", ""), "i") == 0, "each value in its own column");
    lyn_free(row);
    r = go(a, "GET", "/sums?page=1", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "12.5"), "and its page counts and shows them: %s", strstr(r.body, "<section") ? strstr(r.body, "<section") : r.body);
    done(&r);
    r = go(a, "GET", "/members", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "Ann") && !strstr(r.body, "S3cr"), "nor does the page's source have them");
    done(&r);
    lyn_db_exec_script(a->db, "CREATE TABLE posts (user_id INTEGER REFERENCES users (id)); INSERT INTO posts VALUES (1);");
    /* the whole answers of the pages and of their functions, not only what is to be seen */
    static const struct { const char *fn, *args; int status; const char *has; } ASKED[] = {
        {NULL, "/users", 200, "Eve"}, {NULL, "/people", 200, "Flo"}, {"PEOPLE-CREATE", "[\"Gus\"]", 200, "Added"}, {NULL, "/people", 200, "Gus"},
        {"USERS-CREATE", "[\"Hal\",\"n\"]", 400, "The row wasn't added"}, {"PEOPLE-CREATE", "[\"\"]", 400, "name is required"}, {"PEOPLE-CREATE", "[\"Ida\",\"admin\",\"*\"]", 0, ""},
        {"PEOPLE-DELETE", "[\"1\"]", 200, "Deleted"}, {"USERS-DELETE", "[\"1\"]", 400, "The row wasn't deleted"},
    };
    for (size_t i = 0; i < sizeof(ASKED) / sizeof(ASKED[0]); i++) {
        r = ASKED[i].fn ? call_fn(a, ASKED[i].fn, ASKED[i].args) : go(a, "GET", ASKED[i].args, NULL, NULL, NULL);
        CHECK((!ASKED[i].status || r.status == ASKED[i].status) && strstr(r.body, ASKED[i].has) && !strstr(r.body, "Kept0n") && !strstr(r.body, "r3memb3r") && !strstr(r.body, "s3ssion") && !strstr(r.body, "r0le") &&
              !strstr(r.body, "password") && !strstr(r.body, "is_admin"), "%s %s: its answer has no secret and no role: %d %s", ASKED[i].fn ? ASKED[i].fn : "GET", ASKED[i].args, r.status, r.body);
        done(&r);
    }
    row = lyn_db_query_one(a->db, "SELECT COUNT(*) AS n FROM people WHERE role <> 'r0le-of-all' OR permissions IS NOT NULL", NULL);
    CHECK(lyn_obj_get_int(row, "n", -1) == 0, "nobody gets a role by asking for one");
    lyn_free(row);
    /* what the database did, not what was asked of it; and what was typed, unchanged */
    static const struct { const char *fn, *args; int status; const char *has; } GOODS[] = {
        {"GOODS-CREATE", "[\"skip\",\"\",\"\",\"\",\"\",\"\",\"\"]", 400, "The row wasn't added: a trigger"}, {"GOODS-CREATE", "[\"tea\",\"007\",\"\",\"9007199254740995\",\"1.50\",\"\",\"\"]", 200, "Added"},
        {"GOODS-DELETE", "[\"404\"]", 400, "No row was deleted"}, {"GOODS-DELETE", "[\"5\"]", 400, "No row was deleted"}, {"GOODS-DELETE", "[\"9007199254740993\"]", 200, "Deleted"},
    };
    for (size_t i = 0; i < sizeof(GOODS) / sizeof(GOODS[0]); i++) {
        r = call_fn(a, GOODS[i].fn, GOODS[i].args);
        CHECK(r.status == GOODS[i].status && strstr(r.body, GOODS[i].has), "%s %s: %d, %s: %d %s", GOODS[i].fn, GOODS[i].args, GOODS[i].status, GOODS[i].has, r.status, r.body);
        done(&r);
    }
    row = lyn_db_query_one(a->db, "SELECT (SELECT group_concat(name) FROM (SELECT name FROM goods ORDER BY id)) AS names, code, typeof(qty) AS qty, big, typeof(sql) AS sql, note FROM goods WHERE name = 'tea'", NULL);
    CHECK(strcmp(lyn_obj_get_str(row, "names", ""), "kept,even,tea") == 0, "9007199254740993 is deleted, not the row beside it: %s", lyn_obj_get_str(row, "names", ""));
    CHECK(strcmp(lyn_obj_get_str(row, "code", ""), "007") == 0 && lyn_obj_get_int(row, "big", 0) == 9007199254740995LL, "values are stored as they were typed");
    CHECK(strcmp(lyn_obj_get_str(row, "qty", ""), "null") == 0 && strcmp(lyn_obj_get_str(row, "sql", ""), "null") == 0 && strcmp(lyn_obj_get_str(row, "note", "x"), "") == 0, "an empty field is NULL, or an empty text where the column can't be NULL");
    lyn_free(row);
    r = go(a, "GET", "/goods", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "\"id\":\"9007199254740992\"") && strstr(r.body, "\"big\":\"9007199254740995\""), "the browser gets large numbers as text: %s", strstr(r.body, "WS_ROWS") ? strstr(r.body, "WS_ROWS") : r.body);
    done(&r);
    r = go(a, "GET", "/wides", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "last 1200") && strstr(r.body, "last 1176") && !strstr(r.body, "last 1175") && strstr(r.body, "xxx...") && !strstr(r.body, "be shown. The server"), "32 columns with long names and long texts: 25 rows, texts cut: %d %.300s", r.status, r.body);
    done(&r);
    r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"wides\",\"virtual\":true,\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 200, "the same table as a scrolling list: %s", r.body);
    done(&r);
    r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"goods\",\"fields\":\"qty, name:string\",\"virtual\":true,\"force\":true}", NULL, STUDIO);
    CHECK(r.status == 200, "and one with fewer columns: %s", r.body);
    done(&r);
    page = slurp(TMP "/crudapp/ui/pages/Goods.lyncb");
    CHECK(page && strstr(page, "CAST(qty AS TEXT) AS qty") && !strstr(page, "AS big"), "a named column has the type that the table says: %.1500s", page ? page : "");
    free(page);
    lyn_db_exec_script(a->db, "INSERT INTO goods (name, qty) WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1200) SELECT 'a name of some length, number ' || i, i FROM n;");
    lyn_app_free(a);
    errs = NULL;
    a = lyn_app_load(TMP "/crudapp", &errs);
    CHECK(a != NULL, "the app builds with the scrolling lists: %.900s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (!a) return;
    r = go(a, "GET", "/goods", NULL, NULL, NULL);
    size_t shown = 0;
    for (const char *p = r.body; (p = strstr(p, "<tr><td>")) != NULL; p++) shown++;
    CHECK(r.status == 200 && shown == 1000, "a scrolling list has 1000 rows: %zu", shown);
    done(&r);
    r = go(a, "GET", "/wides", NULL, NULL, NULL);
    CHECK(r.status == 200 && strstr(r.body, "be shown. The server"), "one whose rows don't fit says so, and isn't an empty table: %s", strstr(r.body, "crud-new") ? strstr(r.body, "crud-new") : r.body);
    done(&r);
    /* an id of more than 32 bits is that row, not the one its lower half names */
    r = call_fn(a, "MEMBERS-DELETE", "[\"5000000001\"]");
    row = lyn_db_query_one(a->db, "SELECT group_concat(name) AS names FROM members", NULL);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(row, "names", ""), "Bo") == 0, "deleting 5000000001 leaves 705032705: %s", lyn_obj_get_str(row, "names", ""));
    lyn_free(row);
    done(&r);
    r = call_fn(a, "CUPS-CREATE", "[\"o\",\"2026-01-02\",\"long\"]");
    CHECK(r.status == 200, "a table with created_at of its own: %s", r.body);
    done(&r);
    /* a database that can't be read: whether there is such a table isn't known, and nothing is written */
    unlink(TMP "/crudapp/crud.sqlite");
    put(TMP "/crudapp/crud.sqlite", "This is no database at all, but a text that somebody has put in its place.\n");
    r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Lamp\",\"fields\":\"name\"}", NULL, STUDIO);
    CHECK(r.status >= 500 && *err_of(&r) && !exists(TMP "/crudapp/ui/pages/Lamps.lyncb") && system("ls " TMP "/crudapp/database/migrations | grep -q lamps") != 0, "no page from a database that can't be read: %d %s", r.status, r.body);
    done(&r);
    lyn_app_free(a);
    rm_rf(TMP "/crudapp");
}

/* COBOL's fields have a length: spaces fill them up, MOVE cuts what is longer (in the middle of a character too), and
 * numbers have signs and decimals. None of that reaches a mail, an event or a job */
static void test_fixed_length(void) {
    printf("[32] Fields of a fixed length in mails, events and jobs\n");
    rm_rf(TMP "/fields");
    put(TMP "/fields/lyn.json", "{\"name\": \"Fields\", \"database\": \"f.sqlite\"}");
    put(TMP "/fields/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\nMAIL_DRIVER=log\nQUEUE_DRIVER=database\n");
    put(TMP "/fields/ui/pages/Index.lyncb", PROG("Index", "", "       01 WS-R               PIC X(80)   VALUE SPACES IS STATE.\n",
        "           RETURN ( <main><p>{WS-R}</p><button onClick={CALL \"SEND-ALL\" GIVING WS-R}>send</button></main> ).\n"));
    put(TMP "/fields/ui/Server.lyncb",
        PROG("SEND-ALL", "*> @Public\n",
             "       01 WS-TO              PIC X(40)   VALUE \"ann@example.com\".\n"
             "       01 WS-LONG            PIC X(40)   VALUE \"Caf\xC3\xA9 menu\".\n"
             "       01 WS-SUBJECT         PIC X(4)    VALUE SPACES.\n" /* "Caf" and half of the e with its accent */
             "       01 WS-EMPTY           PIC X(12)   VALUE LOW-VALUES.\n"
             "       01 WS-AMOUNT          PIC S9(5)V99 COMP-3 VALUE -1234.50.\n"
             "       01 WS-SHOWN           PIC -(5)9.99.\n"
             "       01 WS-BODY            PIC X(200)  VALUE SPACES.\n"
             "       01 WS-JSON            PIC X(200)  VALUE SPACES.\n"
             "       01 WS-SHORT           PIC X(12)   VALUE SPACES.\n"
             "       01 WS-N               BINARY-DOUBLE VALUE -7.\n"
             "       01 WS-ID              BINARY-DOUBLE VALUE 0.\n"
             "       01 WS-OK              BINARY-LONG VALUE 0.\n",
             "           MOVE WS-LONG TO WS-SUBJECT\n"
             "           MOVE WS-AMOUNT TO WS-SHOWN\n"
             "           STRING \"You owe \" WS-SHOWN DELIMITED BY SIZE INTO WS-BODY\n"
             "           CALL \"LYN-MAIL-SEND\" USING WS-TO WS-SUBJECT WS-BODY WS-OK\n"
             "           CALL \"LYN-MAIL-SEND\" USING WS-TO WS-EMPTY WS-LONG WS-OK\n"
             "           CALL \"LYN-JSON-SET-TEXT\" USING WS-JSON \"amount\" WS-SHOWN\n"
             "           CALL \"LYN-JSON-SET-INT\" USING WS-JSON \"n\" WS-N\n"
             "           CALL \"LYN-JSON-SET-TEXT\" USING WS-JSON \"cut\" WS-SUBJECT\n"
             "           CALL \"LYN-LIVE-EMIT\" USING \"prices\" WS-JSON\n"
             "           CALL \"LYN-LIVE-EMIT\" USING \"cut\" WS-SUBJECT\n"
             "           MOVE WS-JSON TO WS-SHORT\n"
             "           CALL \"LYN-LIVE-EMIT\" USING \"half\" WS-SHORT\n"
             "           CALL \"LYN-QUEUE-PUSH\" USING \"whole\" WS-JSON WS-ID\n"
             "           CALL \"LYN-QUEUE-PUSH\" USING \"text\" WS-SUBJECT WS-ID\n"
             "           CALL \"LYN-QUEUE-PUSH\" USING \"none\" WS-EMPTY WS-ID\n"
             "           CALL \"LYN-QUEUE-PUSH\" USING \"half\" WS-SHORT WS-ID\n"
             "           IF WS-ID = -1\n               CALL \"LYN-RPC-RETURN-TEXT\" USING \"half refused\"\n           END-IF\n           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/fields", &errs);
    char *said = errs ? lyn_json_stringify(errs) : NULL;
    CHECK(a != NULL, "the app loads: %.1500s", said ? said : "");
    free(said);
    lyn_free(errs);
    if (!a) return;
    lyn_activity_keep(a); /* as `lyncb serve` does */
    CHECK(status_of(a, "GET", "/_lyn/studio/api/mail", NULL, NULL, STUDIO) == 200, "Studio is open: from now on mails are kept");
    R r = call_fn(a, "SEND-ALL", "[]");
    CHECK(r.status == 200 && strstr(r.body, "half refused"), "a job whose values were cut off isn't queued, and the number says so: %s", r.body);
    done(&r);
    r = go(a, "GET", "/_lyn/studio/api/mail", NULL, NULL, STUDIO);
    const LynVal *ms = lyn_obj_get(r.json, "messages"), *second = lyn_arr_get(ms, 0), *first = lyn_arr_get(ms, 1);
    CHECK(lyn_arr_len(ms) == 2 && strcmp(lyn_as_str(lyn_arr_get(lyn_obj_get(first, "to"), 0), ""), "ann@example.com") == 0 &&
          strcmp(lyn_obj_get_str(first, "subject", "?"), "Caf") == 0 && strcmp(lyn_obj_get_str(second, "subject", "?"), "") == 0, "mail: no spaces, no half character, no NUL: %s", r.body);
    char url[120];
    char *mid = lyn_to_cstr_alloc(lyn_obj_get(first, "id"));
    snprintf(url, sizeof(url), "/_lyn/studio/api/mail/message?id=%s", mid);
    free(mid);
    R m = go(a, "GET", url, NULL, NULL, STUDIO);
    CHECK(m.status == 200 && strcmp(lyn_obj_get_str(m.json, "text", ""), "You owe  -1234.50") == 0, "a number with sign and decimals as COBOL shows it: %s", m.body);
    done(&m);
    g_other = 1; /* the folder is another account's: no mail is read from it, and none is put there */
    m = go(a, "GET", "/_lyn/studio/api/mail", NULL, NULL, STUDIO);
    CHECK(m.status == 200 && lyn_arr_len(lyn_obj_get(m.json, "messages")) == 0, "somebody else's folder of mails isn't used: %s", m.body);
    done(&m);
    m = call_fn(a, "SEND-ALL", "[]");
    done(&m);
    g_other = 0;
    lyn_db_exec_script(a->db, "DELETE FROM lyn_jobs WHERE id IN (SELECT id FROM lyn_jobs ORDER BY id DESC LIMIT 3)"); /* those of the second call */
    m = go(a, "GET", "/_lyn/studio/api/mail", NULL, NULL, STUDIO);
    CHECK(lyn_arr_len(lyn_obj_get(m.json, "messages")) == 2, "nor are mails put there: %s", m.body);
    done(&m);
    done(&r);
    r = go(a, "GET", "/_lyn/studio/api/live", NULL, NULL, STUDIO);
    const LynVal *ev = lyn_obj_get(r.json, "events");
    const char *price = lyn_obj_get_str(find_by(ev, "channel", "prices"), "payload", "");
    LynVal *back = lyn_json_parse(price, NULL, 0);
    CHECK(back && strcmp(lyn_obj_get_str(back, "cut", ""), "Caf") == 0 && lyn_obj_get_int(back, "n", 0) == -7 && strcmp(lyn_obj_get_str(back, "amount", ""), " -1234.50") == 0, "an event's values: %s", r.body);
    lyn_free(back);
    CHECK(strcmp(lyn_obj_get_str(find_by(ev, "channel", "cut"), "payload", ""), "\"Caf\"") == 0 || strcmp(lyn_obj_get_str(find_by(ev, "channel", "cut"), "payload", ""), "Caf") == 0, "an event of text: %s", r.body);
    CHECK(find_by(ev, "channel", "half") != NULL, "JSON that was cut off goes as the text it is");
    done(&r);
    LynVal *jobs = lyn_db_query(a->db, "SELECT type, payload FROM lyn_jobs ORDER BY id", NULL);
    char *js = lyn_json_stringify(jobs);
    CHECK(lyn_arr_len(jobs) == 3 && strstr(js, "-1234.50") && strstr(js, "Caf") && !strstr(js, "\"half\"") && !strstr(js, "\\u0000") && !strstr(js, "\xEF\xBF\xBD"), "jobs: %s", js);
    free(js);
    lyn_free(jobs);
    lyn_app_free(a);
    rm_rf(TMP "/fields");
}

/* What the branch changed below Studio: typed arguments by name, the file cache's keys, the queue in memory, the LSP's app */
static void test_beneath(void) {
    printf("[31] Below Studio and the console: arguments by name, the file cache, the queue in memory, the editor's app\n");
    rm_rf(TMP "/args");
    put(TMP "/args/lyn.json", "{\"name\": \"Args\", \"database\": \":memory:\"}");
    put(TMP "/args/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/args/ui/pages/Index.lyncb",
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. Index.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
        "       01 WS-A               PIC X(40)   VALUE \"1\" IS STATE.\n       01 WS-R               PIC X(200)  VALUE SPACES IS STATE.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN ( <main><p>{WS-R}</p><button onClick={CALL \"TYPED\" USING WS-A WS-A WS-A WS-A GIVING WS-R}>t</button></main> ).\n"
        "       END PROGRAM Index.\n");
    put(TMP "/args/ui/Server.lyncb",
        PROG("TYPED", "*> @Admin(group=\"Args\", type=\"form\", title=\"Typed\")\n*> @Public\n*> @Params(price: float, ok: bool, n: int, s: string)\n",
             "       01 WS-V               PIC X(100)  VALUE SPACES.\n       01 WS-OUT             PIC X(600)  VALUE \"{}\".\n",
             "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-V\n           CALL \"LYN-JSON-SET-TEXT\" USING WS-OUT \"price\" WS-V\n"
             "           CALL \"LYN-RPC-ARG-STR\" USING 2 WS-V\n           CALL \"LYN-JSON-SET-TEXT\" USING WS-OUT \"ok\" WS-V\n"
             "           CALL \"LYN-RPC-ARG-STR\" USING 3 WS-V\n           CALL \"LYN-JSON-SET-TEXT\" USING WS-OUT \"n\" WS-V\n"
             "           CALL \"LYN-RPC-ARG-STR\" USING 4 WS-V\n           CALL \"LYN-JSON-SET-TEXT\" USING WS-OUT \"s\" WS-V\n"
             "           CALL \"LYN-RPC-RETURN-JSON\" USING WS-OUT\n           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/args", &errs);
    CHECK(a != NULL, "the app loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (a) {
        R r = go(a, "GET", "/_lyn/admin/api/schema", NULL, NULL, ADMIN);
        const LynVal *it = find_by(lyn_obj_get(r.json, "items"), "fn", "TYPED");
        char id[120];
        snprintf(id, sizeof(id), "%s", lyn_obj_get_str(it, "id", "rpc:TYPED"));
        CHECK(r.status == 200 && it, "TYPED is in the console: %s", id);
        done(&r);
        /* {name: value}, as text from a form or as JSON: each @Params type takes what it can */
        static const struct { const char *args, *want; } OK[] = {
            {"{\"price\":\"2.5\",\"ok\":\"on\",\"n\":\" 7 \",\"s\":5}", "{\"price\":\"2.5\",\"ok\":\"true\",\"n\":\"7\",\"s\":\"5\"}"},
            {"{\"price\":3,\"ok\":1,\"n\":4.0,\"s\":true}", "{\"price\":\"3\",\"ok\":\"true\",\"n\":\"4\",\"s\":\"true\"}"},
            {"{\"price\":\"\",\"ok\":\"no\",\"n\":\"\",\"s\":1.5}", "{\"price\":\"0\",\"ok\":\"false\",\"n\":\"0\",\"s\":\"1.5\"}"},
            {"{\"ok\":false,\"n\":0}", "{\"price\":\"0\",\"ok\":\"false\",\"n\":\"0\",\"s\":\"\"}"},
            {"{\"price\":-0.25,\"ok\":\"1\",\"n\":\"-3\",\"s\":\"x\"}", "{\"price\":\"-0.25\",\"ok\":\"true\",\"n\":\"-3\",\"s\":\"x\"}"},
        };
        for (size_t i = 0; i < sizeof(OK) / sizeof(OK[0]); i++) {
            char body[400];
            snprintf(body, sizeof(body), "{\"id\":\"%s\",\"args\":%s}", id, OK[i].args);
            r = go(a, "POST", "/_lyn/admin/api/invoke", body, NULL, ADMIN);
            char *got = lyn_json_stringify(lyn_obj_get(r.json, "result"));
            CHECK(r.status == 200 && strcmp(got, OK[i].want) == 0, "invoke %s: %s (%s)", OK[i].args, got, r.body);
            free(got);
            done(&r);
            snprintf(body, sizeof(body), "{\"fn\":\"TYPED\",\"args\":%s}", OK[i].args);
            r = go(a, "POST", "/_lyn/rpc", body, NULL, (const char *const[]){"X-Lyn-Rpc", "1", NULL});
            got = lyn_json_stringify(lyn_obj_get(r.json, "result") ? lyn_obj_get(r.json, "result") : r.json);
            CHECK(r.status == 200 && strstr(r.body, OK[i].want + 1), "/_lyn/rpc with {name: value} %s: %s", OK[i].args, r.body);
            free(got);
            done(&r);
        }
        static const char *const BAD[] = {"{\"price\":\"abc\"}", "{\"price\":\"1e999\"}", "{\"price\":\"nan\"}", "{\"price\":[1]}", "{\"ok\":[true]}",
                                          "{\"ok\":2.5}", "{\"n\":\"7x\"}", "{\"n\":1.5}", "{\"n\":\"99999999999999999999\"}", "{\"s\":{}}", "{\"s\":[\"a\"]}", NULL};
        for (int i = 0; BAD[i]; i++) {
            char body[300];
            snprintf(body, sizeof(body), "{\"id\":\"%s\",\"args\":%s}", id, BAD[i]);
            r = go(a, "POST", "/_lyn/admin/api/invoke", body, NULL, ADMIN);
            CHECK(r.status == 422 && strstr(err_of(&r), "has the wrong type"), "invoke %s: 422 (%d %s)", BAD[i], r.status, r.body);
            done(&r);
            snprintf(body, sizeof(body), "{\"fn\":\"TYPED\",\"args\":%s}", BAD[i]);
            r = go(a, "POST", "/_lyn/rpc", body, NULL, (const char *const[]){"X-Lyn-Rpc", "1", NULL});
            CHECK(r.status == 422 && strstr(r.body, "Type mismatch for parameter"), "/_lyn/rpc %s: 422 (%d %s)", BAD[i], r.status, r.body);
            done(&r);
        }
        r = go(a, "POST", "/_lyn/rpc", "{\"fn\":\"NOT-THERE\",\"args\":{\"x\":1}}", NULL, (const char *const[]){"X-Lyn-Rpc", "1", NULL});
        CHECK(r.status == 404 && strstr(r.body, "Unknown function"), "/_lyn/rpc {name: value} of an unknown function: 404 (%d)", r.status);
        done(&r);
        lyn_app_free(a);
    }

    /* the file cache: its keys and when they end; files of other kinds stay; an entry of before keys were kept shows its file */
    char cdir[PATH_MAX];
    snprintf(cdir, sizeof(cdir), "%s/args/fcache", TMP);
    LynCache c;
    lyn_cache_init_file(&c, cdir);
    LynVal *v = lyn_str("never shown");
    lyn_cache_set(&c, "report:1", v, 600);
    lyn_cache_set(&c, "forever", v, 0);
    lyn_free(v);
    char hex[65], p[PATH_MAX + 80];
    lyn_sha256_hex((const uint8_t *)"old", 3, hex);
    snprintf(p, sizeof(p), "%s/%s.cache", cdir, hex);
    put(p, "{\"v\": 1, \"exp\": 0}");
    lyn_sha256_hex((const uint8_t *)"gone", 4, hex);
    snprintf(p, sizeof(p), "%s/%s.cache", cdir, hex);
    put(p, "{\"k\": \"gone\", \"v\": 1, \"exp\": 1}");
    snprintf(p, sizeof(p), "%s/notes.txt", cdir);
    put(p, "mine");
    LynVal *ls = lyn_cache_list(&c, 10);
    char *lj = lyn_json_stringify(ls);
    const LynVal *rep = find_by(ls, "key", "report:1"), *fe = find_by(ls, "key", "forever");
    CHECK(lyn_arr_len(ls) == 3 && rep && lyn_obj_get_int(rep, "expiresAt", 0) > (int64_t)time(NULL) && fe && lyn_obj_get(fe, "expiresAt")->type == LYN_NULL &&
          strstr(lj, ".cache") && !strstr(lj, "never shown") && !strstr(lj, "gone") && strcmp(lyn_cache_store_name(&c), "file") == 0,
          "the file cache lists keys (an old entry by its file), not values, not what ended: %s", lj);
    free(lj);
    lyn_free(ls);
    ls = lyn_cache_list(&c, 1);
    CHECK(lyn_arr_len(ls) == 1, "no more than asked for");
    lyn_free(ls);
    lyn_cache_flush(&c);
    ls = lyn_cache_list(&c, 10);
    snprintf(p, sizeof(p), "%s/notes.txt", cdir);
    CHECK(lyn_arr_len(ls) == 0 && exists(p), "flushed: no entry left, other files stay");
    lyn_free(ls);
    lyn_cache_free(&c);

    /* the queue in memory (no database): a job that failed for good runs again, or is removed */
    LynQueue q;
    lyn_queue_init(&q, NULL, NULL);
    LynVal *payload = lyn_obj();
    int64_t j1 = lyn_queue_push(&q, "mail", payload, 0, 0, NULL, NULL, 1), j2 = lyn_queue_push(&q, "mail", payload, 0, 0, NULL, NULL, 1);
    lyn_free(payload);
    for (int i = 0; i < 2; i++) {
        LynVal *job = lyn_queue_pop(&q, 60);
        CHECK(job && lyn_queue_fail(&q, lyn_obj_get_int(job, "id", 0), lyn_obj_get_str(job, "lease", ""), "boom", false), "a job fails (%d)", i);
        lyn_free(job);
    }
    LynVal *st = lyn_queue_stats(&q);
    char *sj = lyn_json_stringify(st);
    CHECK(strstr(sj, "\"dead\":2") || strstr(sj, "\"failed\":2"), "both failed for good: %s", sj);
    free(sj);
    lyn_free(st);
    CHECK(lyn_queue_retry(&q, 999) == 0 && lyn_queue_retry(&q, j1) == 1 && lyn_queue_retry(&q, j1) == 0, "retry one: 1, again: 0");
    LynVal *job = lyn_queue_pop(&q, 60);
    CHECK(job && lyn_obj_get_int(job, "id", 0) == j1 && lyn_obj_get_int(job, "attempts", 0) == 1, "it runs again from attempt 1");
    if (job) lyn_queue_complete(&q, j1, lyn_obj_get_str(job, "lease", ""), NULL);
    lyn_free(job);
    CHECK(lyn_queue_forget(&q, j1) == 0 && lyn_queue_forget(&q, 0) == 1, "forget: only what failed for good (%lld)", (long long)j2);
    LynVal *left = lyn_queue_list(&q, 10);
    CHECK(lyn_arr_len(left) == 1 && lyn_obj_get_int(lyn_arr_get(left, 0), "id", 0) == j1, "the done job stays, the failed one is gone");
    lyn_free(left);
    lyn_queue_retry(&q, 0);
    lyn_queue_free(&q);

    /* the editor (LSP): a file of an app is checked with the app's other files (lyn.json's "sources"), a file elsewhere alone */
    rm_rf(TMP "/lspapp");
    put(TMP "/lspapp/lyn.json", "{\"name\": \"Lsp\", \"sources\": [\"app\"], \"pages\": \"app/pages\", \"components\": \"app/parts\"}");
    put(TMP "/lspapp/app/parts/Card.lyncb", CARD_SRC);
    char rp[PATH_MAX];
    if (!realpath(TMP "/lspapp", rp)) snprintf(rp, sizeof(rp), "%s/lspapp", TMP);
    /* in the app, <Card /> is found and <Nope /> isn't; a file elsewhere is compiled alone, which leaves components to the app */
    static const struct { const char *file, *tag; bool told; } LSP[] = {
        {"app/pages/Index.lyncb", "Card", false}, {"app/pages/Index.lyncb", "Nope", true}, {"elsewhere/Index.lyncb", "Nope", false}};
    for (int i = 0; i < 3; i++) {
        char msg[2000];
        snprintf(msg, sizeof(msg), "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file://%s/%s\",\"text\":\""
                 "       IDENTIFICATION DIVISION.\\n       PROGRAM-ID. Index.\\n       PROCEDURE DIVISION.\\n           RETURN ( <main><%s /></main> ).\\n"
                 "       END PROGRAM Index.\\n\"}}}", strncmp(LSP[i].file, "app/", 4) == 0 ? rp : TMP, LSP[i].file, LSP[i].tag);
        LynVal *m = lyn_json_parse(msg, NULL, 0), *notif = NULL;
        lyn_free(lyn_lsp_handle_message(m, &notif));
        const LynVal *diags = lyn_obj_get(lyn_obj_get(notif, "params"), "diagnostics");
        char *dj = lyn_json_stringify(diags);
        CHECK(m && notif && (LSP[i].told ? strstr(dj, "no component Nope") != NULL : lyn_arr_len(diags) == 0), "LSP: %s with <%s />: %s", LSP[i].file, LSP[i].tag, dj);
        free(dj);
        lyn_free(notif);
        lyn_free(m);
    }
    /* a task whose time can't be read stops no app: the editor shows a warning, not an error */
    LynVal *m = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file:///Tasks.lyncb\",\"text\":\""
                               "*> @Scheduled(\\\"61 * * * *\\\")\\n       IDENTIFICATION DIVISION.\\n       PROGRAM-ID. TASK.\\n       PROCEDURE DIVISION.\\n           GOBACK.\\n       END PROGRAM TASK.\\n\"}}}", NULL, 0), *notif = NULL;
    lyn_free(lyn_lsp_handle_message(m, &notif));
    const LynVal *said = lyn_obj_get(lyn_obj_get(notif, "params"), "diagnostics");
    CHECK(lyn_arr_len(said) == 1 && lyn_obj_get_int(lyn_arr_get(said, 0), "severity", 0) == 2 && strstr(lyn_obj_get_str(lyn_arr_get(said, 0), "message", ""), "61"), "LSP: @Scheduled(\"61 * * * *\"): a warning: %s", lyn_json_stringify(said));
    lyn_free(notif);
    lyn_free(m);
    rm_rf(TMP "/lspapp");
    rm_rf(TMP "/args");
}

/* The entry of a folder with exactly this name (also on a disk that ignores case) */
static bool entry_named(const char *dir, const char *name) {
    DIR *d = opendir(dir);
    bool found = false;
    for (struct dirent *e; d && !found && (e = readdir(d));) found = strcmp(e->d_name, name) == 0;
    if (d) closedir(d);
    return found;
}

/* What Studio writes goes into the lowercase folders, made when they aren't there yet: ui/pages, ui/components, database/migrations */
static void test_lowercase_folders(void) {
    printf("[30] Studio's generators write into the lowercase folders, made when they aren't there yet\n");
    rm_rf(TMP "/lower");
    put(TMP "/lower/lyn.json", "{\"name\": \"Lower\", \"database\": \"database/app.sqlite\"}");
    put(TMP "/lower/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/lower/ui/Server.lyncb", "*> @Init\n       IDENTIFICATION DIVISION.\n       PROGRAM-ID. START-UP.\n       PROCEDURE DIVISION.\n           GOBACK.\n       END PROGRAM START-UP.\n");
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/lower", &errs);
    CHECK(a != NULL, "an app without pages or components loads: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    if (!a) return;
    CHECK(!entry_named(TMP "/lower/ui", "pages") && !entry_named(TMP "/lower/ui", "components"), "no folder yet");
    R r = go(a, "POST", "/_lyn/studio/api/ui/crud", "{\"model\":\"Note\",\"fields\":\"title\"}", NULL, STUDIO);
    CHECK(r.status == 200 && strcmp(lyn_obj_get_str(r.json, "path", ""), "ui/pages/Notes.lyncb") == 0, "ui/crud: ui/pages/Notes.lyncb: %s", r.body);
    done(&r);
    r = go(a, "POST", "/_lyn/studio/api/ui/add", "{\"name\":\"Card\"}", NULL, STUDIO);
    CHECK(r.status == 200, "ui/add Card: %s", r.body);
    done(&r);
    CHECK(entry_named(TMP "/lower/ui", "pages") && entry_named(TMP "/lower/ui/pages", "Notes.lyncb") && !entry_named(TMP "/lower/ui", "Pages"), "ui/pages, as it is written");
    CHECK(entry_named(TMP "/lower/ui", "components") && entry_named(TMP "/lower/ui/components", "Card.lyncb") && !entry_named(TMP "/lower/ui", "Components"),
          "ui/components, as it is written");
    CHECK(entry_named(TMP "/lower", "database") && entry_named(TMP "/lower/database", "migrations"), "database/migrations, as it is written");
    char *card = slurp(TMP "/lower/ui/components/Card.lyncb"), *notes = slurp(TMP "/lower/ui/pages/Notes.lyncb");
    CHECK(card && strstr(card, "*> @Namespace(\"App.Components\")") && notes && strstr(notes, "*> @Namespace(\"App.Pages\")"),
          "with the namespaces the folders have: App.Components, App.Pages");
    free(card);
    free(notes);
    lyn_app_free(a);
    errs = NULL;
    CHECK(lyn_app_build(TMP "/lower", &errs), "and the app builds: %s", errs ? lyn_json_stringify(errs) : "");
    lyn_free(errs);
    rm_rf(TMP "/lower");
}

/* A server that should refuse to start, for 60 seconds at most: one that does start would hold the tests up for ever */
static int refuses(const char *args, const char *out) {
    pid_t pid = fork();
    if (pid == 0) {
        char cmd[700];
        snprintf(cmd, sizeof(cmd), "exec bin/lyncb serve %s > %s 2>&1", args, out);
        alarm(60);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) != pid) return 0;
    if (WIFSIGNALED(st)) printf("  (lyncb serve %s runs: stopped)\n", args);
    return WIFEXITED(st) && WEXITSTATUS(st) != 0 && WEXITSTATUS(st) != 127;
}

/* A port that is taken, and a "port" in lyn.json that isn't one: lyncb serve says so and stops */
static void test_ports(void) {
    printf("[21] ports\n");
    char err[300] = "";
    int port = 0;
    int fd = lyn_server_listen("127.0.0.1", 0, &port, err, sizeof(err));
    CHECK(fd >= 0 && port > 0, "a free port: %d", port);
    int fd2 = lyn_server_listen("127.0.0.1", port, NULL, err, sizeof(err));
    CHECK(fd2 < 0 && strstr(err, "cannot listen on 127.0.0.1:") && strstr(err, "in use"), "the same port again: %s", err);
    CHECK(lyn_server_listen("127.0.0.1", 70000, NULL, err, sizeof(err)) < 0 && strstr(err, "is not a port"), "port 70000: %s", err);
    CHECK(lyn_server_listen("example.com", 0, NULL, err, sizeof(err)) < 0 && strstr(err, "IPv4"), "a host name for --host: %s", err);
    if (!exists("bin/lyncb")) { printf("  (bin/lyncb isn't built: lyncb serve not tested)\n"); if (fd >= 0) close(fd); return; }
    lyn_mkdir_p(TMP "/serve");
    put(TMP "/serve/lyn.json", "{}\n");
    put(TMP "/serve/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    char cmd[600];
    snprintf(cmd, sizeof(cmd), TMP "/serve --port %d", port);
    CHECK(refuses(cmd, TMP "/serve.out"), "lyncb serve on a port that is taken fails");
    char *out = slurp(TMP "/serve.out");
    CHECK(out && strstr(out, "in use"), "and says why: %s", out ? out : "");
    free(out);
    if (fd >= 0) close(fd);
    static const char *const BAD[] = {"{\"port\": \"x\"}", "{\"port\": 80.5}", "{\"port\": [8080]}", "{\"port\": 70000}", "{\"port\": -1}", NULL};
    for (int i = 0; BAD[i]; i++) {
        put(TMP "/serve/lyn.json", BAD[i]);
        CHECK(refuses(TMP "/serve", TMP "/serve.out"), "lyn.json %s: lyncb serve stops", BAD[i]);
        out = slurp(TMP "/serve.out");
        CHECK(out && strstr(out, "\"port\" in lyn.json is not a port"), "and says so: %s", out ? out : "");
        free(out);
    }
    CHECK(refuses(TMP "/serve --port abc", TMP "/serve.out"), "--port abc stops");
    rm_rf(TMP "/serve");
}

/* lyncb clear: only the app's own .lyn-cache */
static void test_clear_cache(void) {
    printf("[21] the cache of an app\n");
    char why[2 * PATH_MAX] = "";
    CHECK(!lyn_app_clear(TMP "/nowhere", why, sizeof(why)) && strstr(why, "There is no folder"), "a folder that isn't there: %s", why);
    lyn_mkdir_p(TMP "/clear/.lyn-cache/sub");
    lyn_mkdir_p(TMP "/clear/mine");
    put(TMP "/clear/mine/notes.txt", "mine\n");
    put(TMP "/clear/.lyn-cache/sub/x.txt", "x\n");
    put(TMP "/clear/lyn.json", "{\"cache\": \"mine\"}\n");
    CHECK(!lyn_app_clear(TMP "/clear", why, sizeof(why)) && strstr(why, "may hold files of yours"), "a cache in another folder: %s", why);
    CHECK(exists(TMP "/clear/mine/notes.txt"), "stays as it is");
    put(TMP "/clear/lyn.json", "{}\n");
    if (geteuid() != 0) { /* (root may delete everywhere) */
        chmod(TMP "/clear/.lyn-cache/sub", 0555);
        CHECK(!lyn_app_clear(TMP "/clear", why, sizeof(why)) && strstr(why, "can't be deleted"), "a file that can't be deleted: %s", why);
        chmod(TMP "/clear/.lyn-cache/sub", 0755);
    }
    CHECK(lyn_app_clear(TMP "/clear", why, sizeof(why)) && !exists(TMP "/clear/.lyn-cache") && exists(TMP "/clear/lyn.json"), "its own is deleted, and nothing else");
    CHECK(lyn_app_clear(TMP "/clear", why, sizeof(why)), "and may be missing");
    rm_rf(TMP "/clear");
}

/* =========================================================================
 * main
 * ========================================================================= */

/* A task that failed isn't "running" for ever: it runs again when it is due again, and Run now works */
static void test_failed_task_again(void) {
    printf("[34] Schedules: a task that failed runs again\n");
    rm_rf(TMP "/again");
    put(TMP "/again/lyn.json", "{\"name\": \"Again\"}");
    put(TMP "/again/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/again/ui/pages/Index.lyncb", PROG("Index", "", "       01 WS-N               PIC 9       VALUE 0.\n", "           RETURN ( <p>{WS-N}</p> ).\n"));
    put(TMP "/again/ui/Tasks.lyncb", PROG("FAILS", "*> @Scheduled(\"* * * * *\")\n", "       01 WS-N               PIC 9       VALUE 0.\n", "           CALL \"LYN-RPC-THROW\" USING \"No ink\"\n           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/again", &errs);
    CHECK(a != NULL, "the app loads");
    lyn_free(errs);
    if (!a) return;
    int64_t minute = (int64_t)time(NULL) / 60 * 60;
    CHECK(lyn_work_one_task(a, minute) && !lyn_work_one_task(a, minute + 30), "it runs, once in its minute");
    CHECK(lyn_work_one_task(a, minute + 60) && lyn_work_one_task(a, minute + 120), "and in each minute after it, although it failed");
    CHECK(lyn_schedule_take(&a->schedule, 0), "nobody holds it afterwards");
    CHECK(!lyn_work_one_task(a, minute + 180), "while it runs it isn't started again");
    lyn_schedule_release(&a->schedule, 0);
    lyn_app_free(a);
}

/* The file with the last runs is held by another process: the task isn't held up for it, and only the line about it is missing */
static void *let_go(void *lock) {
    usleep(200000);
    close(*(int *)lock);
    return NULL;
}

static void test_held_runs(void) {
    printf("[33] Schedules: another process holds the file with the last runs\n");
    rm_rf(TMP "/held");
    put(TMP "/held/lyn.json", "{\"name\": \"Held\"}");
    put(TMP "/held/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/held/ui/pages/Index.lyncb", PROG("Index", "", "       01 WS-N               PIC 9       VALUE 0.\n", "           RETURN ( <p>{WS-N}</p> ).\n"));
    put(TMP "/held/ui/Tasks.lyncb", PROG("NIGHTLY", "*> @Scheduled(\"0 3 * * *\")\n", "       01 WS-N               PIC 9       VALUE 0.\n", "           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/held", &errs);
    CHECK(a != NULL, "the app loads");
    lyn_free(errs);
    if (!a) return;
    lyn_activity_keep(a);
    CHECK(status_of(a, "GET", "/_lyn/studio/api/schedules", NULL, NULL, STUDIO) == 200, "Studio is open: from now on runs are written down");
    for (int held = 1; held >= 0; held--) {
        LynRunMark *mark = lyn_activity_run_start(a, 0);
        int lock = open(TMP "/held/.lyn-cache/studio/schedule.lock", O_RDWR | O_CREAT, 0600);
        CHECK(mark && lock >= 0 && (!held || flock(lock, LOCK_EX) == 0), "a run begins%s", held ? " while the file is held" : "");
        R r = go(a, "GET", "/_lyn/studio/api/schedules", NULL, NULL, STUDIO);
        CHECK(lyn_obj_get_bool(lyn_arr_get(lyn_obj_get(r.json, "tasks"), 0), "running", false), "the list says that it runs: %s", r.body);
        done(&r);
        time_t t0 = time(NULL);
        lyn_activity_run_end(a, mark, 5, held ? NULL : "No ink");
        CHECK(time(NULL) - t0 < 3, "and ends at once");
        r = go(a, "GET", "/_lyn/studio/api/schedules", NULL, NULL, STUDIO);
        const LynVal *task = lyn_arr_get(lyn_obj_get(r.json, "tasks"), 0), *last = lyn_obj_get(task, "lastRun");
        CHECK(!lyn_obj_get_bool(task, "running", true) && last && (held ? last->type == LYN_NULL : strcmp(lyn_obj_get_str(last, "error", ""), "No ink") == 0),
              "%s: %s", held ? "it isn't in the list then, not as failed either" : "the next one is", r.body);
        done(&r);
        if (lock >= 0) close(lock);
    }
    /* Somebody has it for a moment, as on a busy computer */
    LynRunMark *mark = lyn_activity_run_start(a, 0);
    int lock = open(TMP "/held/.lyn-cache/studio/schedule.lock", O_RDWR | O_CREAT, 0600);
    pthread_t other;
    bool held = mark && lock >= 0 && flock(lock, LOCK_EX) == 0 && pthread_create(&other, NULL, let_go, &lock) == 0;
    CHECK(held, "a run begins while the file is held for a moment");
    lyn_activity_run_end(a, mark, 5, "It waited");
    if (held) pthread_join(other, NULL);
    R r = go(a, "GET", "/_lyn/studio/api/schedules", NULL, NULL, STUDIO);
    CHECK(strstr(r.body, "It waited"), "its end is in the list all the same: %s", r.body);
    done(&r);
    lyn_app_free(a);
}

/* Very many customers stand in front of the administrators: they are found all the same, by their role, number or address */
static void test_many_accounts(void) {
    printf("[35] An administrator behind very many customers\n");
    rm_rf(TMP "/many");
    put(TMP "/many/lyn.json", "{\"name\": \"Many\", \"database\": \"many.sqlite\"}");
    put(TMP "/many/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/many/ui/pages/Index.lyncb", HELLO_SRC);
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/many", &errs);
    CHECK(a != NULL, "the app loads");
    lyn_free(errs);
    if (!a) return;
    lyn_db_exec_script(a->db, "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT, email TEXT, role TEXT);"
        "INSERT INTO users WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 100100) SELECT i, 'Customer', 'c' || i || '@example.com', 'customer' FROM n;"
        "INSERT INTO users VALUES (200001, 'Zoe', 'zoe@example.com', ' Admin '), (200002, 'Yan', 'yan@example.com', 'administrative');");
    R r = go(a, "GET", "/_lyn/admin/login", NULL, NULL, HDR("Host", "localhost:8080"));
    CHECK(strstr(r.body, "\"Zoe\"") && !strstr(r.body, "Customer") && !strstr(r.body, "\"Yan\""), "the quick sign-in offers the administrator, and nobody else: %s", strstr(r.body, "devAccounts") ? strstr(r.body, "devAccounts") : r.body);
    done(&r);
    static const char *const WHO[] = {"{\"email\":\"ZOE@example.com\"}", "{\"id\":\"200001\"}", "{\"id\":200001}"};
    for (int i = 0; i < 3; i++) {
        r = go(a, "POST", "/_lyn/studio/api/impersonation/start", WHO[i], NULL, STUDIO);
        CHECK(r.status == 200 && strstr(r.body, "\"Zoe\""), "act as %s: %d %s", WHO[i], r.status, r.body);
        done(&r);
    }
    CHECK(status_of(a, "POST", "/_lyn/studio/api/impersonation/start", "{\"id\":\"200001.0\"}", NULL, STUDIO) == 404, "200001.0 is no account's number");
    LynVal *found = lyn_rbac_inspect(a, "200001", "");
    CHECK(found && strcmp(lyn_obj_get_str(lyn_obj_get(found, "user"), "name", ""), "Zoe") == 0, "Access Control inspects them");
    lyn_free(found);
    lyn_app_free(a);
    rm_rf(TMP "/many");
}

/* Values that don't fit in the field for them: neither a row nor a job is made of the last ones, in the wrong places */
static void test_json_past_field(void) {
    printf("[36] A list of values that grows past its field\n");
    rm_rf(TMP "/past");
    put(TMP "/past/lyn.json", "{\"name\": \"Past\", \"database\": \"p.sqlite\"}");
    put(TMP "/past/.env", "APP_KEY=0123456789abcdef0123456789abcdef0123456789abcdef\n");
    put(TMP "/past/ui/pages/Index.lyncb", PROG("Index", "", NOFIELDS, "           RETURN ( <button onClick={CALL \"ADD-ROW\" USING \"x\"}>add</button> ).\n"));
    put(TMP "/past/ui/Server.lyncb",
        PROG("ADD-ROW", "*> @Public\n*> @Params(text: string)\n",
             "       01 WS-TEXT            PIC X(60)   VALUE SPACES.\n"
             "       01 WS-ARGS            PIC X(40)   VALUE \"[]\".\n"
             "       01 WS-DOC             PIC X(40)   VALUE \"{}\".\n"
             "       01 WS-ID              BINARY-DOUBLE VALUE 0.\n"
             "       01 WS-SAID            PIC X(80)   VALUE \"stored\".\n",
             "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-TEXT\n"
             "           CALL \"LYN-JSON-ADD\" USING WS-ARGS WS-TEXT\n"
             "           CALL \"LYN-JSON-ADD\" USING WS-ARGS \"role\"\n"
             "           CALL \"LYN-JSON-SET-TEXT\" USING WS-DOC \"text\" WS-TEXT\n"
             "           CALL \"LYN-JSON-SET-TEXT\" USING WS-DOC \"b\" \"c\"\n"
             "           CALL \"LYN-QUEUE-PUSH\" USING \"later\" WS-DOC WS-ID\n"
             "           CALL \"LYN-DB-EXEC\" USING \"INSERT INTO two (a, b) VALUES (?, ?)\" WS-ARGS\n"
             "           IF RETURN-CODE < 0\n               MOVE \"refused\" TO WS-SAID\n           END-IF\n"
             "           CALL \"LYN-RPC-RETURN-TEXT\" USING WS-SAID\n           GOBACK.\n"));
    LynVal *errs = NULL;
    LynApp *a = lyn_app_load(TMP "/past", &errs);
    char *said = errs ? lyn_json_stringify(errs) : NULL;
    CHECK(a != NULL, "the app loads: %.900s", said ? said : "");
    free(said);
    lyn_free(errs);
    if (!a) return;
    lyn_db_exec_script(a->db, "CREATE TABLE two (id INTEGER PRIMARY KEY, a TEXT, b TEXT)");
    R r = call_fn(a, "ADD-ROW", "[\"a short one\"]");
    CHECK(strstr(r.body, "stored") != NULL, "values that fit: %s", r.body);
    done(&r);
    r = call_fn(a, "ADD-ROW", "[\"a text of more than forty characters, so the list is full\"]");
    CHECK(strstr(r.body, "refused") != NULL, "values that don't: the statement doesn't run, and its result says so: %s", r.body);
    done(&r);
    LynVal *row = lyn_db_query_one(a->db, "SELECT (SELECT group_concat(COALESCE(a, 'NULL') || '/' || COALESCE(b, 'NULL')) FROM two) AS two, (SELECT group_concat(payload) FROM lyn_jobs) AS jobs", NULL);
    CHECK(strcmp(lyn_obj_get_str(row, "two", ""), "a short one/role") == 0, "one row, whole: %s", lyn_obj_get_str(row, "two", ""));
    CHECK(strcmp(lyn_obj_get_str(row, "jobs", ""), "{\"text\":\"a short one\",\"b\":\"c\"}") == 0, "one job, whole: %s", lyn_obj_get_str(row, "jobs", ""));
    lyn_free(row);
    lyn_app_free(a);
    rm_rf(TMP "/past");
}

int main(int argc, char **argv) {
    cob_init(0, NULL);
    if (argc == 3 && strcmp(argv[1], "studio:demo") == 0) return lyn_studio_print_demo(argv[2]); /* Studio runs a demo apart */
    if (argc == 5 && strcmp(argv[1], "schedule:run") == 0) return lyn_schedule_run(argv[3], argv[2], 3); /* and a task */
    setvbuf(stdout, NULL, _IONBF, 0);
    unsetenv("LYN_ADMIN_PASSWORD");
    unsetenv("LYN_ADMIN_PASSWORD_HASH");
    unsetenv("LYN_ADMIN_TOKEN");
    unsetenv("LYN_ADMIN_HOSTS");
    unsetenv("LYN_STUDIO_HOSTS");
    unsetenv("LYN_ENV");
    unsetenv("APP_ENV");
    lyn_mkdir_p(TMP);
    lyn_mkdir_p(TMP "/scripts");
    printf("Studio, Admin and the project (build/lyn_devtools_test)\n");
    test_paths();
    test_scaffold();
    test_broken_config();
    test_ports();
    test_clear_cache();
    test_small_apps();
    test_units();
    test_profiler_units();
    test_profiler();
    test_wrong_keys();
    test_crud_layout();
    test_crud_names();
    test_fixed_length();
    test_lowercase_folders();
    test_beneath();
    test_project_odds();
    test_held_runs();
    test_failed_task_again();
    test_many_accounts();
    test_json_past_field();
    LynApp *app = load_fixture(TMP "/app");
    test_shared_pages(app);
    test_studio_guards(app);
    test_studio_overview(app);
    test_studio_auth(app);
    test_studio_db(app);
    test_studio_migrations(app);
    test_studio_queue(app);
    test_studio_ui(app);
    test_studio_remote(app);
    test_admin_guards(app);
    test_admin_signin(app);
    test_admin_env_and_token(app);
    R r = dev_login(app, "1");
    char *cookie = lyn_strdup(r.cookie ? r.cookie : "");
    done(&r);
    test_admin_schema(app, cookie);
    test_admin_invoke(app, cookie);
    test_admin_rbac(app, cookie);
    free(cookie);
    test_admin_ability(app);
    test_local_visitor(app);
    test_admin_production(app);
    lyn_app_free(app);
    printf("Studio, Admin and the project: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
