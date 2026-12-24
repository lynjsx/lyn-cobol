/* Studio's UI & Generator tab: the kit (catalog, add), the CRUD generator, bundles (export, install) and the Online
 * Explorer of components on GitHub (remote, preview, demo, install). Studio's guards have run before any of this
 * (lyn_studio.c). Files are only written below the project's components and pages folders. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE /* realpath, in glibc */
#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"
#include "lyn_compiler.h"
#include "lyn_crypto.h"
#include "lyn_devtools.h"
#include "lyn_lang.h"
#include "lyn_make.h"
#include "lyn_project.h"
#include "lyn_runtime_files.h"
#include "lyn_sandbox.h"
#include "lyn_serve.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

extern char **environ;

#define REMOTE_MAX_BYTES (5 * 1024 * 1024)
#define REMOTE_CACHE_TTL 300
#define REMOTE_COMMIT_TTL 60
#define LOCK_FILE "lyn-ui.lock.json"

static int cmp_str_vals(const void *a, const void *b) {
    return strcmp(lyn_as_str(*(LynVal *const *)a, ""), lyn_as_str(*(LynVal *const *)b, ""));
}

static void reply(LynHttpResponse *resp, int status, LynVal *v) { lyn_dev_reply(resp, status, v); }

static void fail(const LynApp *app, LynHttpResponse *resp, int status, const char *msg) { lyn_studio_fail(app, resp, status, msg); }

/* The fields of a call that have to be text (bit i of flags: the i-th is a true/false). False: one of them is something
 * else, and the call is answered. */
static bool typed(const LynApp *app, const LynVal *b, LynHttpResponse *resp, const char *const *texts, const char *const *flags) {
    char err[160] = "";
    for (int i = 0; texts[i]; i++) free(lyn_body_text(b, texts[i], err, sizeof(err)));
    for (int i = 0; flags[i]; i++) lyn_body_flag(b, flags[i], err, sizeof(err));
    if (*err) fail(app, resp, 422, err);
    return !*err;
}
#define TYPED(b, resp, texts, flags) typed(app, b, resp, (const char *const[]){texts, NULL}, (const char *const[]){flags, NULL})
#define EACH(...) __VA_ARGS__

static bool flag_of(const LynVal *b, const char *key) { char ignored[160] = ""; return lyn_body_flag(b, key, ignored, sizeof(ignored)); }

/* A trimmed copy of a text field of o */
static char *field(const LynVal *o, const char *k) { char ignored[160] = ""; return lyn_body_text(o, k, ignored, sizeof(ignored)); }

static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static bool is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

static const char *components_dir(LynApp *app) { return app->paths->components; }

/* =========================================================================
 * Component sources
 * ========================================================================= */

/* A component or file name: a letter, then letters, digits, _ and -, at most 64 */
static bool safe_name(const char *n) {
    if (!n || !isalpha((unsigned char)n[0]) || strlen(n) > 64) return false;
    for (const char *p = n; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return false;
    return true;
}

/* The source with its *> @Namespace("...") line set to ns (or one put first when it has none) */
static char *with_namespace(const char *src, const char *ns) {
    LynBuf b;
    lynbuf_init(&b);
    const char *line = src;
    bool done = false;
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        const char *p = line;
        while (p < line + len && (*p == ' ' || *p == '\t')) p++;
        if (!done && strncmp(p, "*> @Namespace(", 14) == 0) {
            lynbuf_appendf(&b, "*> @Namespace(\"%s\")\n", ns);
            done = true;
        } else lynbuf_append(&b, line, len);
        line += len;
    }
    if (!done) {
        LynBuf o;
        lynbuf_init(&o);
        lynbuf_appendf(&o, "*> @Namespace(\"%s\")\n", ns);
        if (b.data) lynbuf_append(&o, b.data, b.len);
        lynbuf_free(&b);
        return lynbuf_steal(&o);
    }
    return b.data ? lynbuf_steal(&b) : lyn_strdup("");
}

/* Compiles a source alone (cobc doesn't run): the short names of its components, or NULL with why */
static LynVal *components_of(const char *src, const char *file, char *err, size_t cap) {
    LynCompileResult *res = lyn_compile_source(src, file);
    if (!res) { snprintf(err, cap, "%s can't be read", file); return NULL; }
    if (res->parse_errors) {
        const LynVal *e = lyn_arr_get(res->errors, 0);
        snprintf(err, cap, "%s doesn't compile: line %lld: %s", file, (long long)lyn_obj_get_int(e, "line", 0), lyn_obj_get_str(e, "message", ""));
        lyn_compile_free(res);
        return NULL;
    }
    LynVal *outline = lyn_component_outline(res), *names = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(outline); i++) lyn_arr_push(names, lyn_str(lyn_obj_get_str(lyn_arr_get(outline, i), "short", "")));
    lyn_free(outline);
    lyn_compile_free(res);
    if (!lyn_arr_len(names)) { lyn_free(names); snprintf(err, cap, "There is no component in %s", file); return NULL; }
    return names;
}

/* Whether the project still compiles with src as path; why not in err. A component that uses one the project doesn't have
 * would stop the whole app. */
static bool fits_project(LynApp *app, const char *path, const char *src, char *err, size_t cap) {
    LynVal *files = lyn_project_files(app->root_dir);
    size_t n = lyn_arr_len(files), at = n;
    const char **paths = (const char **)calloc(n + 2, sizeof(char *)), **sources = (const char **)calloc(n + 2, sizeof(char *));
    for (size_t i = 0; i < n; i++) if (strcmp(paths[i] = lyn_as_str(lyn_arr_get(files, i), ""), path) == 0) at = i;
    paths[at] = path;
    sources[at] = src;
    if (at == n) n++;
    LynCompileResult **res = lyn_compile_files(paths, sources, n);
    const LynVal *e = lyn_arr_get(res[at]->errors, 0);
    if (e) snprintf(err, cap, "It doesn't fit this project: line %lld: %s", (long long)lyn_obj_get_int(e, "line", 0), lyn_obj_get_str(e, "message", ""));
    bool ok = !e;
    for (size_t i = 0; i < n; i++) lyn_compile_free(res[i]);
    free(res);
    free(paths);
    free(sources);
    lyn_free(files);
    return ok;
}

/* The components of the project a file uses, by their whole names, sorted; those of the file itself aren't among them */
static LynVal *required_by(LynApp *app, const char *rel) {
    LynVal *g = lyn_project_graph(app->root_dir), *home = lyn_obj(), *names = lyn_obj(), *out = lyn_arr();
    const LynVal *comps = lyn_obj_get(g, "components");
    for (size_t i = 0; i < lyn_arr_len(comps); i++) lyn_obj_set_str(home, lyn_obj_get_str(lyn_arr_get(comps, i), "id", ""), lyn_obj_get_str(lyn_arr_get(comps, i), "file", ""));
    for (size_t i = 0; i < lyn_arr_len(comps); i++) {
        const LynVal *c = lyn_arr_get(comps, i), *renders = lyn_obj_get(c, "renders");
        if (strcmp(lyn_obj_get_str(c, "file", ""), rel) != 0) continue;
        for (size_t j = 0; j < lyn_arr_len(renders); j++) {
            const char *id = lyn_obj_get_str(lyn_arr_get(renders, j), "component", ""), *at = lyn_obj_get_str(home, id, "");
            if (*at && strcmp(at, rel) != 0) lyn_obj_set_bool(names, id, true);
        }
    }
    for (size_t i = 0; i < names->u.o.len; i++) lyn_arr_push(out, lyn_str(names->u.o.entries[i].key));
    if (lyn_arr_len(out) > 1) qsort(out->u.a.items, lyn_arr_len(out), sizeof(LynVal *), cmp_str_vals);
    lyn_free(names);
    lyn_free(home);
    lyn_free(g);
    return out;
}

/* What a bundle says it needs (its "requires") and the project doesn't have, with commas; "" for nothing. To free */
static char *missing_from(LynApp *app, const LynVal *requires) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    if (!requires || requires->type != LYN_ARR) return lynbuf_steal(&b);
    LynVal *g = lyn_project_graph(app->root_dir);
    const LynVal *comps = lyn_obj_get(g, "components");
    for (size_t i = 0; i < lyn_arr_len(requires); i++) {
        const char *need = lyn_as_str(lyn_arr_get(requires, i), "");
        bool there = !*need;
        for (size_t j = 0; j < lyn_arr_len(comps) && !there; j++) there = strcmp(lyn_obj_get_str(lyn_arr_get(comps, j), "id", ""), need) == 0;
        if (!there) lynbuf_appendf(&b, "%s%s", b.len ? ", " : "", need);
    }
    lyn_free(g);
    return lynbuf_steal(&b);
}

/* Writes dir/<name>.lyncb, or .lcob if the project says so or has it already; status 409 when it is there and force isn't set */
static bool write_new(const LynApp *app, const char *dir, const char *name, const char *src, bool force, char *path, size_t pcap, int *status, char *err, size_t cap) {
    if (!safe_name(name)) { *status = 422; snprintf(err, cap, "\"%s\" isn't a component name: letters, digits, _ and -", name); return false; }
    bool fits, there = lyn_source_target(dir, name, app->paths->ext, path, pcap, &fits);
    if (!fits) { *status = 422; snprintf(err, cap, "The path is too long"); return false; }
    if (!force && there) { *status = 409; snprintf(err, cap, "%s is already there: tick Overwrite to replace it", lyn_paths_rel(app->paths, path)); return false; }
    if (!lyn_mkdir_p(dir) || !lyn_write_file_atomic(path, src, strlen(src), 0644)) { *status = 500; snprintf(err, cap, "%s can't be written", path); return false; }
    return true;
}

/* Validates, puts in the components namespace and writes a component; the path, or NULL. requires: what its bundle says it
 * needs, or NULL */
static char *install_source(LynApp *app, const char *name, const char *src, const LynVal *requires, bool force, int *status, char *err, size_t cap) {
    char file[96], path[PATH_MAX];
    snprintf(file, sizeof(file), "%.64s%s", name, app->paths->ext);
    LynVal *comps = components_of(src, file, err, cap); /* first as it is: then an error has the line of its author */
    char *final = comps ? with_namespace(src, LYN_COMPONENTS_NAMESPACE) : NULL;
    if (!final) { lyn_free(comps); *status = 422; return NULL; }
    lyn_free(comps);
    bool there = lyn_source_target(components_dir(app), name, app->paths->ext, path, sizeof(path), NULL);
    char why[400] = "";
    if (safe_name(name) && (force || !there) && !fits_project(app, path, final, why, sizeof(why))) {
        char *missing = missing_from(app, requires);
        if (*missing) snprintf(err, cap, "%s needs %.300s, which this project doesn't have: install that first (%s)", name, missing, why);
        else snprintf(err, cap, "%s: %s", name, why);
        free(missing);
        free(final);
        *status = 422;
        return NULL;
    }
    bool ok = write_new(app, components_dir(app), name, final, force, path, sizeof(path), status, err, cap);
    free(final);
    return ok ? lyn_strdup(path) : NULL;
}

static void installed_answer(LynApp *app, LynHttpResponse *resp, const char *path) {
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set_str(o, "path", lyn_paths_rel(app->paths, path));
    lyn_obj_set_str(o, "namespace", LYN_COMPONENTS_NAMESPACE);
    reply(resp, 200, o);
}

/* =========================================================================
 * The kit: catalog, add
 * ========================================================================= */

static void api_catalog(LynApp *app, LynHttpResponse *resp) {
    LynVal *kit = lyn_uikit_catalog(), *catalog = lyn_arr(), *fw = lyn_port_framework(app);
    for (size_t i = 0; i < lyn_arr_len(kit); i++) {
        const LynVal *k = lyn_arr_get(kit, i);
        const char *name = lyn_obj_get_str(k, "name", "");
        char path[PATH_MAX];
        lyn_source_target(components_dir(app), name, LYN_EXT, path, sizeof(path), NULL);
        LynVal *o = lyn_obj(), *tags = lyn_arr();
        lyn_arr_push(tags, lyn_str(lyn_obj_get_str(k, "category", "")));
        lyn_obj_set_str(o, "name", name);
        lyn_obj_set_str(o, "version", lyn_obj_get_str(fw, "version", "1.0.0")); /* the kit comes with this version of Lyn COBOL */
        lyn_obj_set_str(o, "category", lyn_obj_get_str(k, "category", ""));
        lyn_obj_set_str(o, "description", lyn_obj_get_str(k, "description", ""));
        lyn_obj_set(o, "tags", tags);
        lyn_obj_set_bool(o, "installed", is_file(path));
        lyn_arr_push(catalog, o);
    }
    lyn_free(kit);
    lyn_free(fw);
    LynVal *tables = lyn_arr(), *files = lyn_arr();
    LynVal *names = app->db ? lyn_db_tables(app->db) : lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(names); i++) {
        const char *t = lyn_as_str(lyn_arr_get(names, i), "");
        if (strncmp(t, "lyn_", 4) != 0 && strncmp(t, "_lyn_", 5) != 0) lyn_arr_push(tables, lyn_str(t));
    }
    lyn_free(names);
    LynVal *all = lyn_project_files(app->root_dir);
    for (size_t i = 0; i < lyn_arr_len(all); i++) lyn_arr_push(files, lyn_str(lyn_paths_rel(app->paths, lyn_as_str(lyn_arr_get(all, i), ""))));
    lyn_free(all);
    LynVal *o = lyn_obj();
    lyn_obj_set(o, "catalog", catalog);
    lyn_obj_set_str(o, "componentsDir", lyn_paths_rel(app->paths, components_dir(app)));
    lyn_obj_set_str(o, "componentsNamespace", LYN_COMPONENTS_NAMESPACE);
    lyn_obj_set(o, "tables", tables);
    lyn_obj_set(o, "files", files);
    reply(resp, 200, o);
}

static void api_add(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!TYPED(lyn_body(rc->req), resp, EACH("name"), EACH("force"))) return;
    char *name = field(lyn_body(rc->req), "name"), err[512] = "";
    if (!*name) { free(name); fail(app, resp, 400, "Component name is required"); return; }
    /* the kit's own spelling, whatever case was asked for */
    LynVal *kit = lyn_uikit_catalog();
    const char *found = NULL;
    for (size_t i = 0; i < lyn_arr_len(kit) && !found; i++)
        if (lyn_strcasecmp(lyn_obj_get_str(lyn_arr_get(kit, i), "name", ""), name) == 0) found = lyn_obj_get_str(lyn_arr_get(kit, i), "name", "");
    char *src = found ? lyn_uikit_scaffold(found) : NULL;
    if (!src) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "Unknown UI component '%s'. Available:", name);
        for (size_t i = 0; i < lyn_arr_len(kit); i++) lynbuf_appendf(&b, "%s %s", i ? "," : "", lyn_obj_get_str(lyn_arr_get(kit, i), "name", ""));
        fail(app, resp, 404, b.data);
        lynbuf_free(&b);
    } else {
        int status = 500;
        char *path = install_source(app, found, src, NULL, flag_of(lyn_body(rc->req), "force"), &status, err, sizeof(err));
        if (path) installed_answer(app, resp, path);
        else fail(app, resp, status, err);
        free(path);
    }
    free(src);
    lyn_free(kit);
    free(name);
}

/* =========================================================================
 * Bundles: export, install (schema lyn-ui/v1, the same as every Lyn port's)
 * ========================================================================= */

/* The project's own source file at rel, as an absolute real path; NULL when it isn't one */
static char *project_file(LynApp *app, const char *rel) {
    if (!*rel || strstr(rel, "..") || rel[0] == '/' || !lyn_ext_len(rel)) return NULL;
    char abs[PATH_MAX], real[PATH_MAX], root[PATH_MAX];
    snprintf(abs, sizeof(abs), "%s/%s", app->root_dir, rel);
    if (!realpath(abs, real) || !realpath(app->root_dir, root)) return NULL;
    /* a link in the project to a file elsewhere isn't the project's file */
    size_t rl = strlen(root);
    if (strncmp(real, root, rl) != 0 || real[rl] != '/') return NULL;
    LynVal *files = lyn_project_files(app->root_dir);
    bool known = false;
    for (size_t i = 0; i < lyn_arr_len(files) && !known; i++) {
        char r2[PATH_MAX];
        known = realpath(lyn_as_str(lyn_arr_get(files, i), ""), r2) && strcmp(r2, real) == 0;
    }
    lyn_free(files);
    return known ? lyn_strdup(real) : NULL;
}

static void api_export(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *b = lyn_body(rc->req);
    if (!TYPED(b, resp, EACH("file", "name", "version", "author", "description"), NULL)) return;
    char *rel = field(b, "file"), err[512] = "";
    while (*rel == '/') memmove(rel, rel + 1, strlen(rel));
    if (!*rel || strstr(rel, "..")) { fail(app, resp, 400, !*rel ? "Component path is required" : "A path inside the project is needed, without .."); free(rel); return; }
    char *real = project_file(app, rel);
    LynVal *requires = real ? required_by(app, lyn_paths_rel(app->paths, real)) : lyn_arr();
    free(rel);
    if (!real) { lyn_free(requires); fail(app, resp, 404, "Only " LYN_EXTS " files inside the project's source folders can be exported"); return; }
    char *src = lyn_read_file_alloc(real, NULL);
    const char *base = strrchr(real, '/') ? strrchr(real, '/') + 1 : real;
    LynVal *comps = src ? components_of(src, base, err, sizeof(err)) : NULL;
    if (!comps) { lyn_free(requires); free(real); free(src); fail(app, resp, 422, *err ? err : "The file can't be read"); return; }
    char stem[96];
    snprintf(stem, sizeof(stem), "%.*s", (int)(strlen(base) - lyn_ext_len(base)), base);
    char *name = field(b, "name"), *version = field(b, "version"), *author = field(b, "author"), *desc = field(b, "description");
    LynVal *bundle = lyn_obj(), *tags = lyn_arr();
    lyn_obj_set_str(bundle, "schema", "lyn-ui/v1");
    lyn_obj_set_str(bundle, "name", *name ? name : stem);
    lyn_obj_set_str(bundle, "version", *version ? version : "1.0.0");
    if (*desc) lyn_obj_set_str(bundle, "description", desc);
    else {
        char d[160];
        snprintf(d, sizeof(d), "Shareable Lyn UI component (%s)", *name ? name : stem);
        lyn_obj_set_str(bundle, "description", d);
    }
    lyn_obj_set_str(bundle, "author", author);
    lyn_obj_set_str(bundle, "license", "MIT");
    lyn_arr_push(tags, lyn_str("lyn-ui"));
    lyn_obj_set(bundle, "tags", tags);
    lyn_obj_set(bundle, "components", comps);
    if (lyn_arr_len(requires)) lyn_obj_set(bundle, "requires", requires);
    else lyn_free(requires);
    lyn_obj_set_str(bundle, "source", src);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set(o, "bundle", bundle);
    reply(resp, 200, o);
    free(name); free(version); free(author); free(desc); free(real); free(src);
}

/* Installs a bundle (JSON text); the path, or NULL with status and err */
static char *install_bundle(LynApp *app, const char *json, size_t len, bool force, int *status, char *err, size_t cap) {
    LynVal *bundle = lyn_json_parse_ex(json, len, REMOTE_MAX_BYTES, 32, NULL, 0);
    char *path = NULL;
    if (!bundle || bundle->type != LYN_OBJ) { *status = 422; snprintf(err, cap, "Invalid .lyn-ui.json bundle: it isn't a JSON object"); }
    else if (strcmp(lyn_obj_get_str(bundle, "schema", ""), "lyn-ui/v1") != 0) { *status = 422; snprintf(err, cap, "Unsupported UI bundle schema (expected lyn-ui/v1)"); }
    else if (!*lyn_obj_get_str(bundle, "source", "")) { *status = 422; snprintf(err, cap, "UI bundle is missing component source"); }
    else path = install_source(app, lyn_obj_get_str(bundle, "name", ""), lyn_obj_get_str(bundle, "source", ""), lyn_obj_get(bundle, "requires"), force, status, err, cap);
    lyn_free(bundle);
    return path;
}

static void api_install(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    if (!TYPED(lyn_body(rc->req), resp, EACH("bundle"), EACH("force"))) return;
    char *json = field(lyn_body(rc->req), "bundle"), err[512] = "";
    if (!*json) { free(json); fail(app, resp, 400, "Paste a .lyn-ui.json bundle to install"); return; }
    int status = 500;
    char *path = install_bundle(app, json, strlen(json), flag_of(lyn_body(rc->req), "force"), &status, err, sizeof(err));
    if (path) installed_answer(app, resp, path);
    else fail(app, resp, status, err);
    free(path);
    free(json);
}

/* =========================================================================
 * The CRUD generator: a page with a table's rows, a form that adds one and Delete on each, and its two server
 * programs. Without the table, a migration that makes it.
 * ========================================================================= */

typedef struct { char name[64]; char type[16]; bool keep_empty; /* a text that can't be NULL */ } CrudField;

static bool ident(const char *s) {
    if (!s || !(isalpha((unsigned char)*s) || *s == '_') || strlen(s) > 60) return false;
    for (const char *p = s; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_') return false;
    return true;
}

/* "name:string, price:float" (or "name, price") */
static int parse_fields(const char *spec, CrudField *out, int max, char *err, size_t cap) {
    int n = 0;
    char *copy = lyn_strdup(spec), *save = NULL;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *t = lyn_trim_alloc(tok), *colon = strchr(t, ':');
        if (colon) *colon = '\0';
        char *name = lyn_trim_alloc(t), *type = lyn_trim_alloc(colon ? colon + 1 : "string");
        for (char *p = type; *p; p++) *p = (char)tolower((unsigned char)*p);
        bool ok = false, again = false;
        for (int i = 0; i < n; i++) again = again || lyn_strcasecmp(out[i].name, name) == 0;
        if (*name && lyn_strcasecmp(name, "id") != 0) {
            if (!ident(name)) snprintf(err, cap, "\"%.80s\" isn't a column name: letters, digits and _", name);
            else if (again) snprintf(err, cap, "The field \"%s\" is here twice", name);
            else if (n >= max) snprintf(err, cap, "At most %d fields", max);
            else ok = true;
        }
        if (ok) {
            static const char *const TYPES[][2] = {{"string", "string"}, {"text", "string"}, {"date", "string"}, {"datetime", "string"}, {"email", "string"}, {"url", "string"},
                {"int", "int"}, {"integer", "int"}, {"float", "float"}, {"real", "float"}, {"decimal", "float"}, {"number", "float"}, {"bool", "bool"}, {"boolean", "bool"}, {NULL, NULL}};
            int k = 0;
            while (TYPES[k][0] && strcmp(TYPES[k][0], type) != 0) k++;
            if (!TYPES[k][0]) snprintf(err, cap, "The field %s has the type \"%.40s\", which isn't one of string, text, int, float, bool, date, datetime", name, type);
            else {
                snprintf(out[n].name, sizeof(out[n].name), "%s", name);
                snprintf(out[n].type, sizeof(out[n].type), "%s", TYPES[k][1]);
                out[n++].keep_empty = false;
            }
        }
        free(t); free(name); free(type);
        if (*err) break;
    }
    free(copy);
    return *err ? -1 : n;
}

/* "OrderItem" -> "order_item" */
static void snake_of(const char *model, char *out, size_t cap) {
    size_t w = 0;
    for (const char *p = model; *p && w + 3 < cap; p++) {
        if (isupper((unsigned char)*p) && p != model && w && out[w - 1] != '_') out[w++] = '_';
        out[w++] = (char)tolower((unsigned char)*p);
    }
    out[w] = '\0';
}

/* "Product" -> "products", "Category" -> "categories", "Box" -> "boxes", "order_items" and "news" stay */
static void table_of(const char *model, char *out, size_t cap) {
    snake_of(model, out, cap - 3);
    size_t w = strlen(out);
    if (!w) return;
    char last = out[w - 1], before = w > 1 ? out[w - 2] : '\0';
    if (last == 's') return;
    if (last == 'y' && !strchr("aeiou", before)) strcpy(out + w - 1, "ies");
    else if (last == 'x' || last == 'z' || ((last == 'h') && (before == 'c' || before == 's'))) strcpy(out + w, "es");
    else strcpy(out + w, "s");
}

/* Is part in s, in any case? */
static bool has_text(const char *s, const char *part) {
    size_t n = strlen(part);
    for (; *s; s++) if (lyn_strncasecmp(s, part, n) == 0) return true;
    return false;
}

/* How a row of an existing table is found and how a new one gets its id: the column "id", a whole number or text
 * (a UUID, a code). new_id: the SQL that makes one when neither SQLite (INTEGER PRIMARY KEY, a default) nor the form does */
typedef struct { bool text; char new_id[96]; } CrudId;

static bool crud_id_of(LynDb *db, const char *table, CrudId *id, char *err, size_t cap) {
    memset(id, 0, sizeof(*id));
    LynVal *cols = lyn_db_table_info(db, table);
    const LynVal *col = NULL;
    int pks = 0;
    for (size_t i = 0; i < lyn_arr_len(cols); i++) {
        if (strcmp(lyn_obj_get_str(lyn_arr_get(cols, i), "name", ""), "id") == 0) col = lyn_arr_get(cols, i);
        pks += lyn_obj_get_int(lyn_arr_get(cols, i), "pk", 0) > 0;
    }
    if (!col) {
        snprintf(err, cap, "The table '%s' has no id column, which a CRUD page finds its rows by", table);
        lyn_free(cols);
        return false;
    }
    const char *type = lyn_obj_get_str(col, "type", "");
    bool whole = has_text(type, "INT");
    id->text = !whole;
    const LynVal *dflt = lyn_obj_get(col, "dflt_value");
    bool made_by_db = dflt && dflt->type != LYN_NULL;
    if (!made_by_db && whole && lyn_strcasecmp(type, "INTEGER") == 0 && lyn_obj_get_int(col, "pk", 0) == 1 && pks == 1) {
        /* INTEGER PRIMARY KEY is the rowid, which SQLite counts up: not in a table WITHOUT ROWID */
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_str(table));
        LynVal *row = lyn_db_query_one(db, "SELECT sql FROM sqlite_master WHERE type = 'table' AND name = ?", p);
        lyn_free(p);
        const char *sql = lyn_obj_get_str(row, "sql", "");
        bool rowid = true;
        for (const char *q = sql; *q && rowid; q++)
            if (lyn_strncasecmp(q, "WITHOUT", 7) == 0) {
                const char *r = q + 7;
                while (isspace((unsigned char)*r)) r++;
                rowid = lyn_strncasecmp(r, "ROWID", 5) != 0;
            }
        made_by_db = rowid;
        lyn_free(row);
    }
    if (!made_by_db)
        snprintf(id->new_id, sizeof(id->new_id), "%s", whole ? "(SELECT COALESCE(MAX(id), 0) + 1 FROM %s)" : "lower(hex(randomblob(16)))");
    lyn_free(cols);
    return true;
}

/* "order_items" -> "OrderItems" */
static void studly(const char *s, char *out, size_t cap) {
    size_t w = 0;
    bool up = true;
    for (const char *p = s; *p && w + 1 < cap; p++) {
        if (*p == '_' || *p == '-' || *p == ' ') { up = true; continue; }
        out[w++] = up ? (char)toupper((unsigned char)*p) : *p;
        up = false;
    }
    out[w] = '\0';
}

static void upper_dash(const char *s, char *out, size_t cap) {
    size_t w = 0;
    for (const char *p = s; *p && w + 1 < cap; p++) out[w++] = *p == '_' ? '-' : (char)toupper((unsigned char)*p);
    out[w] = '\0';
}

/* A column as SQL has it: name, or [order] for a word of SQL */
static const char *sql_name(const char *name, char *out, size_t cap) {
    snprintf(out, cap, lyn_db_is_keyword(name) ? "[%s]" : "%s", name);
    return out;
}

/* The data names of the fields: WS-<NAME>, and with -FIELD after it when the page has a field of its own by that name
 * (WS-TOTAL), another column does, or it would end in a hyphen */
static void data_names(const CrudField *f, int nf, char var[][90]) {
    static const char *const OWN[] = {"WS-ROWS", "WS-TOTAL", "WS-PAGE", "WS-LAST", "WS-OFFSET", "WS-ARGS", "WS-NOTE", "WS-SQL", "WS-ERROR", NULL};
    for (int i = 0; i < nf; i++) {
        char up[70];
        upper_dash(f[i].name, up, sizeof(up));
        snprintf(var[i], 90, "WS-%s", up);
        size_t len = strlen(var[i]);
        bool taken = var[i][len - 1] == '-';
        for (int k = 0; OWN[k]; k++) taken = taken || strcmp(var[i], OWN[k]) == 0;
        if (taken) snprintf(var[i] + len, 90 - len, "%s", var[i][len - 1] == '-' ? "FIELD" : "-FIELD");
        if (strlen(var[i]) > 60) snprintf(var[i], 90, "WS-%.40s-%d", up, i + 1); /* COBOL's names have 63 characters at most */
        for (int k = 0, nr = i + 1; k < i; k++)
            if (strcmp(var[k], var[i]) == 0) { snprintf(var[i], 90, "WS-%.40s-%d", up, nr); nr += nf; k = -1; }
    }
}

enum { FORM_CHARS = 250, FORM_BYTES = 1000, LIST_CHARS = 200 }; /* what a field of the form takes, and what the list shows of a text */

/* A column as the list asks for it. A text is cut, so that the rows fit in their field. A whole number goes out as text: the
 * browser knows none past 2^53 exactly, and would show, or delete, the row beside it */
static void shown_column(LynBuf *b, const char *name, const char *type) {
    if (strcmp(type, "int") == 0) lynbuf_appendf(b, "CAST(%s AS TEXT) AS %s", name, name);
    else if (strcmp(type, "float") == 0) lynbuf_appendf(b, "CASE typeof(%s) WHEN 'integer' THEN CAST(%s AS TEXT) ELSE %s END AS %s", name, name, name, name);
    else lynbuf_appendf(b, "CASE WHEN length(%s) > %d THEN substr(%s, 1, %d) || '...' ELSE %s END AS %s", name, LIST_CHARS, name, LIST_CHARS, name, name);
}

/* The field with the page's statement: in pieces, since cobc cuts a line after 512 characters */
static void sql_field(LynBuf *b, const char *sql) {
    lynbuf_appendf(b, "       01 WS-SQL             PIC X(%zu) VALUE\n           \"", strlen(sql));
    for (size_t n = 0; *sql; sql++, n++) {
        lynbuf_putc(b, *sql);
        if (*sql != ' ' || n < 90) continue;
        lynbuf_puts(b, "\" &\n           \"");
        n = 0;
    }
    lynbuf_puts(b, "\".\n");
}

/* left_out: the columns that every row must have and this page doesn't, in words ("" for none)
 * auth: the line that says who may use the page and its programs, NULL for everybody */
static char *crud_source(const char *comp, const char *table, const CrudField *f, int nf, bool virt, const char *auth, const CrudId *id, const char *left_out) {
    char up[80], title[96], var[32][90], col[72];
    upper_dash(table, up, sizeof(up));
    studly(table, title, sizeof(title));
    data_names(f, nf, var);
    LynBuf b, cols, sql; /* only what the page shows is read: a password or a token of the table stays where it is */
    lynbuf_init(&b);
    lynbuf_init(&cols);
    lynbuf_init(&sql);
    if (id->text) lynbuf_puts(&cols, "id");
    else shown_column(&cols, "id", "int");
    for (int i = 0; i < nf; i++) { lynbuf_puts(&cols, ", "); shown_column(&cols, sql_name(f[i].name, col, sizeof(col)), f[i].type); }
    lynbuf_appendf(&sql, "SELECT %s FROM %s ORDER BY %s.id DESC LIMIT %s", cols.data, table, table, virt ? "1000" : "25 OFFSET ?");
    long room = (virt ? 1000L : 25L) * (40 + nf * (LIST_CHARS + 80)); /* (JSON is read up to 1 MB) */
    if (room < 65000) room = 65000;
    if (room > 1000000) room = 1000000;
    lynbuf_appendf(&b,
        "*> @Namespace(\"App.Pages\")\n"
        "*> /%s: the rows of the table %s, a form that adds one and Delete on each row.\n"
        "*> Made by Lyn Studio's CRUD generator: it is the app's own file now, change it as you like.\n", table, table);
    lynbuf_puts(&b, left_out);
    if (auth) lynbuf_puts(&b, auth);
    lynbuf_appendf(&b,
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. %s.\n\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-ROWS            PIC X(%ld) VALUE \"[]\" IS JSON.\n"
        "       01 WS-TOTAL           BINARY-DOUBLE VALUE 0.\n"
        "       01 WS-PAGE            BINARY-LONG VALUE 1.\n"
        "       01 WS-LAST            BINARY-LONG VALUE 1.\n"
        "       01 WS-OFFSET          BINARY-DOUBLE VALUE 0.\n"
        "       01 WS-ARGS            PIC X(128)   VALUE \"[]\".\n"
        "       01 WS-NOTE            PIC X(128)   VALUE SPACES.\n", comp, room);
    sql_field(&b, sql.data);
    for (int i = 0; i < nf; i++) lynbuf_appendf(&b, "       01 %-19s PIC X(%d)  VALUE SPACES IS STATE.\n", var[i], FORM_BYTES);
    lynbuf_puts(&b, "       01 WS-ERROR           PIC X(256)   VALUE SPACES IS STATE.\n\n"
                    "       PROCEDURE DIVISION.\n"
                    "       RENDER-COMPONENT.\n");
    lynbuf_appendf(&b, "           CALL \"LYN-PAGE-TITLE\" USING \"%s\"\n", title);
    lynbuf_appendf(&b, "           CALL \"LYN-DB-SCALAR-INT\" USING \"SELECT COUNT(*) FROM %s\" \"[]\" WS-TOTAL\n", table);
    if (!virt)
        lynbuf_puts(&b,
            "           CALL \"LYN-QUERY-INT\" USING \"page\" WS-PAGE\n"
            "           COMPUTE WS-LAST = (WS-TOTAL + 24) / 25\n"
            "           IF WS-LAST < 1\n"
            "               MOVE 1 TO WS-LAST\n"
            "           END-IF\n"
            "           IF WS-PAGE < 1 OR WS-PAGE > WS-LAST\n"
            "               MOVE 1 TO WS-PAGE\n"
            "           END-IF\n"
            "           COMPUTE WS-OFFSET = (WS-PAGE - 1) * 25\n"
            "           CALL \"LYN-JSON-ADD-INT\" USING WS-ARGS WS-OFFSET\n");
    lynbuf_puts(&b, "           CALL \"LYN-DB-QUERY\" USING WS-SQL WS-ARGS WS-ROWS\n"
                    "           IF WS-TOTAL > 0 AND WS-ROWS = \"[]\"\n"
                    "               MOVE \"The rows can't be shown. The server's terminal says why.\" TO WS-NOTE\n"
                    "           END-IF\n");
    lynbuf_appendf(&b,
        "           RETURN (\n"
        "               <section class=\"crud\">\n"
        "                   <h1>%s <small>({WS-TOTAL})</small></h1>\n"
        "                   <form class=\"crud-form\" onSubmit={PREVENT-DEFAULT; CALL \"%s-CREATE\" USING", title, up);
    for (int i = 0; i < nf; i++) lynbuf_appendf(&b, " %s", var[i]);
    lynbuf_puts(&b, " ON EXCEPTION MOVE EVENT-ERROR TO WS-ERROR NOT ON EXCEPTION RELOAD END-CALL}>\n");
    for (int i = 0; i < nf; i++) {
        char label[96];
        studly(f[i].name, label, sizeof(label));
        const char *type = strcmp(f[i].type, "int") == 0 || strcmp(f[i].type, "float") == 0 ? "number" : "text";
        lynbuf_appendf(&b, "                       <label>%s <input type=\"%s\"", label, type);
        if (*type == 't') lynbuf_appendf(&b, " maxlength=\"%d\"", FORM_CHARS);
        lynbuf_appendf(&b, "%s name=\"%s\" value={%s} onInput={MOVE EVENT-VALUE TO %s} /></label>\n", strcmp(f[i].type, "float") == 0 ? " step=\"any\"" : "", f[i].name, var[i], var[i]);
    }
    lynbuf_puts(&b, "                       <button type=\"submit\">Add</button>\n"
                    "                   </form>\n"
                    "                   {WS-ERROR != \"\" ? <p class=\"error\">{WS-ERROR}</p> : null}\n"
                    "                   {WS-NOTE != \"\" ? <p class=\"error\">{WS-NOTE}</p> : null}\n");
    lynbuf_appendf(&b, "                   <div class=\"crud-rows\"%s>\n", virt ? " style=\"max-height:70vh;overflow:auto\"" : "");
    lynbuf_puts(&b, "                   <table>\n                       <thead><tr><th>Id</th>");
    for (int i = 0; i < nf; i++) {
        char label[96];
        studly(f[i].name, label, sizeof(label));
        lynbuf_appendf(&b, "<th>%s</th>", label);
    }
    lynbuf_puts(&b, "<th></th></tr></thead>\n                       <tbody>\n"
                    "                           {WS-ROWS.map((r) => (\n"
                    "                               <tr><td>{r.id}</td>");
    for (int i = 0; i < nf; i++) lynbuf_appendf(&b, "<td>{r.%s}</td>", f[i].name);
    lynbuf_appendf(&b, "<td><button type=\"button\" onClick={CALL \"%s-DELETE\" USING r.id ON EXCEPTION MOVE EVENT-ERROR TO WS-ERROR NOT ON EXCEPTION RELOAD END-CALL}>Delete</button></td></tr>\n", up);
    lynbuf_puts(&b, "                           ))}\n"
                    "                       </tbody>\n"
                    "                   </table>\n"
                    "                   </div>\n");
    if (!virt)
        lynbuf_puts(&b, "                   <nav class=\"pager\">\n"
                        "                       {WS-PAGE > 1 ? <a href={\"?page=\" + (WS-PAGE - 1)}>Previous</a> : null}\n"
                        "                       <span> Page {WS-PAGE} of {WS-LAST} </span>\n"
                        "                       {WS-PAGE < WS-LAST ? <a href={\"?page=\" + (WS-PAGE + 1)}>Next</a> : null}\n"
                        "                   </nav>\n");
    lynbuf_appendf(&b, "               </section>\n           ).\n       END PROGRAM %s.\n\n", comp);

    /* create */
    sql.len = 0;
    lynbuf_appendf(&sql, "INSERT INTO %s (%s", table, id->new_id[0] ? "id, " : "");
    for (int i = 0; i < nf; i++) lynbuf_appendf(&sql, "%s%s", i ? ", " : "", sql_name(f[i].name, col, sizeof(col)));
    lynbuf_puts(&sql, ") VALUES (");
    if (id->new_id[0]) { lynbuf_appendf(&sql, id->new_id, table); lynbuf_puts(&sql, ", "); } /* the id: a new one */
    for (int i = 0; i < nf; i++) lynbuf_appendf(&sql, "%s%s", i ? ", " : "", f[i].keep_empty ? "?" : "NULLIF(?, '')");
    lynbuf_putc(&sql, ')');
    lynbuf_appendf(&b, "*> Adds a row to %s: the values come as text and SQLite keeps each column's type. An empty one is NULL.\n", table);
    lynbuf_puts(&b, auth ? auth : "*> @Public\n");
    lynbuf_puts(&b, "*> @Params(");
    for (int i = 0; i < nf; i++) lynbuf_appendf(&b, "%s%s: string", i ? ", " : "", f[i].name);
    lynbuf_appendf(&b, ")\n       IDENTIFICATION DIVISION.\n       PROGRAM-ID. %s-CREATE.\n\n"
                       "       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
                       "       01 WS-VALUE           PIC X(%d)  VALUE SPACES.\n"
                       "       01 WS-VALUES          PIC X(%d) VALUE \"[]\".\n", up, FORM_BYTES, 100 + nf * (2 * FORM_BYTES + 3)); /* (a quote is two characters in JSON) */
    sql_field(&b, sql.data);
    lynbuf_puts(&b, "\n       PROCEDURE DIVISION.\n");
    for (int i = 0; i < nf; i++) {
        lynbuf_appendf(&b, "           CALL \"LYN-RPC-ARG-STR\" USING %d WS-VALUE\n", i + 1);
        if (i == 0) lynbuf_appendf(&b, "           IF WS-VALUE = SPACES\n               CALL \"LYN-RPC-THROW\" USING \"%s is required\"\n               GOBACK\n           END-IF\n", f[i].name);
        lynbuf_puts(&b, "           CALL \"LYN-JSON-ADD\" USING WS-VALUES WS-VALUE\n");
    }
    lynbuf_free(&sql);
    lynbuf_free(&cols);
    lynbuf_appendf(&b, "           CALL \"LYN-DB-EXEC\" USING WS-SQL WS-VALUES\n"
                       "           IF RETURN-CODE < 0\n"
                       "               CALL \"LYN-RPC-THROW\" USING \"The row wasn't added. The server's terminal says why.\"\n"
                       "               GOBACK\n"
                       "           END-IF\n"
                       "           IF RETURN-CODE = 0\n"
                       "               CALL \"LYN-RPC-THROW\" USING \"The row wasn't added: a trigger of the table leaves it out.\"\n"
                       "               GOBACK\n"
                       "           END-IF\n"
                       "           CALL \"LYN-RPC-RETURN-TEXT\" USING \"Added\"\n           GOBACK.\n       END PROGRAM %s-CREATE.\n\n", up);

    /* delete */
    lynbuf_appendf(&b, "*> Deletes a row of %s by its id.\n", table);
    lynbuf_puts(&b, auth ? auth : "*> @Public\n");
    lynbuf_appendf(&b, "*> @Params(id: string)\n       IDENTIFICATION DIVISION.\n       PROGRAM-ID. %s-DELETE.\n\n"
                       "       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
                       "       01 WS-ID              PIC X(256)   VALUE SPACES.\n"
                       "       01 WS-VALUES          PIC X(600)   VALUE \"[]\".\n\n"
                       "       PROCEDURE DIVISION.\n"
                       "           CALL \"LYN-RPC-ARG-STR\" USING 1 WS-ID\n"
                       "           CALL \"LYN-JSON-ADD\" USING WS-VALUES WS-ID\n"
                       "           CALL \"LYN-DB-EXEC\" USING \"DELETE FROM %s WHERE id = ?\" WS-VALUES\n"
                       "           IF RETURN-CODE < 0\n"
                       "               CALL \"LYN-RPC-THROW\" USING \"The row wasn't deleted. The server's terminal says why.\"\n"
                       "               GOBACK\n"
                       "           END-IF\n"
                       "           IF RETURN-CODE = 0\n"
                       "               CALL \"LYN-RPC-THROW\" USING \"No row was deleted: it is gone already, or a trigger of the table keeps it.\"\n"
                       "               GOBACK\n"
                       "           END-IF\n"
                       "           CALL \"LYN-RPC-RETURN-TEXT\" USING \"Deleted\"\n"
                       "           GOBACK.\n       END PROGRAM %s-DELETE.\n", up, table, up);
    return lynbuf_steal(&b);
}

/* A column that says who may do what: whoever adds a row could make an administrator of it */
static bool gives_rights(const char *name) {
    static const char *const THESE[] = {"role", "roles", "is_admin", "is_staff", "is_superuser", "admin", "permissions", NULL};
    for (int i = 0; THESE[i]; i++) if (lyn_strcasecmp(name, THESE[i]) == 0) return true;
    return false;
}

/* The columns a page of the table edits: not its id, nor when a row was made; secrets (passwords, tokens) and what gives
 * rights only when the developer names the fields (all). The page's queries ask for these columns and no others */
static int table_fields(LynDb *db, const char *table, CrudField *out, int max, bool all) {
    LynVal *cols = lyn_db_table_info(db, table);
    int n = 0;
    for (size_t i = 0; i < lyn_arr_len(cols) && n < max; i++) {
        const LynVal *c = lyn_arr_get(cols, i);
        const char *name = lyn_obj_get_str(c, "name", ""), *t = lyn_obj_get_str(c, "type", "");
        if (strcmp(name, "id") == 0 || !ident(name) || lyn_obj_get_int(c, "pk", 0) || (!all && (lyn_db_is_secret_column(name) || gives_rights(name))) ||
            strcmp(name, "created_at") == 0 || strcmp(name, "updated_at") == 0) continue;
        memset(&out[n], 0, sizeof(out[n]));
        snprintf(out[n].name, sizeof(out[n].name), "%s", name);
        snprintf(out[n].type, sizeof(out[n].type), "%s", has_text(t, "REAL") || has_text(t, "FLOA") || has_text(t, "DOUB") || has_text(t, "NUM") || has_text(t, "DEC") ? "float"
                 : has_text(t, "INT") ? "int" : "string"); /* BIGINT too, as SQLite reads it */
        out[n].keep_empty = strcmp(out[n].type, "string") == 0 && lyn_obj_get_int(c, "notnull", 0); /* an empty text is one; an empty number isn't */
        n++;
    }
    lyn_free(cols);
    return n;
}

/* A comment that names the columns with secrets or rights which can't be NULL and aren't among the page's fields */
static void columns_left_out(LynDb *db, const char *table, const CrudField *f, int nf, LynBuf *out) {
    LynVal *cols = lyn_db_table_info(db, table);
    for (size_t i = 0; i < lyn_arr_len(cols); i++) {
        const LynVal *c = lyn_arr_get(cols, i), *preset = lyn_obj_get(c, "dflt_value");
        const char *name = lyn_obj_get_str(c, "name", "");
        bool secret = lyn_db_is_secret_column(name), here = (!secret && !gives_rights(name)) || !lyn_obj_get_int(c, "notnull", 0);
        for (int k = 0; k < nf && !here; k++) here = lyn_strcasecmp(f[k].name, name) == 0;
        if (here) continue;
        lynbuf_puts(out, "*> Not on this page: ");
        for (const char *p = name; *p; p++) lynbuf_putc(out, (unsigned char)*p < ' ' || *p == 127 ? '?' : *p); /* (a name may have a line break) */
        lynbuf_puts(out, secret ? ", a secret" : ", which says who may do what");
        lynbuf_puts(out, !preset || preset->type == LYN_NULL ? ". Every row must have it (NOT NULL): adding one fails until the program below makes its value.\n"
                                                             : " (NOT NULL): a new row gets the default of its column.\n");
    }
    lyn_free(cols);
}

/* The table that a model or table name means: the name itself, else what the model's table would be called, else the singular
 * ("Person" with a table person). Its own spelling in out (SQLite's names have no case); false and the name of a new one */
static bool find_table(LynApp *app, const char *model, char *out, size_t cap) {
    char plural[80], single[80];
    table_of(model, plural, sizeof(plural));
    snake_of(model, single, sizeof(single));
    const char *const NAMES[] = {model, plural, single, NULL};
    LynVal *tables = app->db ? lyn_db_tables(app->db) : lyn_arr();
    bool found = false;
    for (int k = 0; NAMES[k] && !found; k++)
        for (size_t i = 0; i < lyn_arr_len(tables) && !found; i++) {
            const char *t = lyn_as_str(lyn_arr_get(tables, i), "");
            found = lyn_strcasecmp(t, NAMES[k]) == 0;
            if (found) snprintf(out, cap, "%s", t);
        }
    lyn_free(tables);
    if (!found) snprintf(out, cap, "%s", plural);
    return found;
}

/* The migration that makes the table and hasn't run yet; its name in out */
static bool waiting_migration(LynApp *app, const char *table, char *out, size_t cap) {
    if (!app->db) return false;
    char tail[120];
    snprintf(tail, sizeof(tail), "_create_%s", table);
    LynVal *all = lyn_migrate_dir_status(app->db, app->paths->migrations);
    bool found = false;
    for (size_t i = 0; i < lyn_arr_len(all) && !found; i++) {
        char name[256];
        snprintf(name, sizeof(name), "%s", lyn_obj_get_str(lyn_arr_get(all, i), "migration", ""));
        if (ends_with(name, ".sql")) name[strlen(name) - 4] = '\0';
        found = ends_with(name, tail) && strcmp(lyn_obj_get_str(lyn_arr_get(all, i), "status", ""), "ran") != 0;
        if (found) snprintf(out, cap, "%s", name);
    }
    lyn_free(all);
    return found;
}

/* A migration that makes the table (Studio's Migrations tab and `lyncb migrate` run it); its path */
static bool crud_migration(LynApp *app, const char *table, const CrudField *f, int nf, char *path, size_t cap) {
    char what[120], col[72];
    const char *dir = app->paths->migrations;
    snprintf(what, sizeof(what), "create_%s", table);
    if (!lyn_migration_path(dir, what, path, cap)) return false;
    LynBuf m;
    lynbuf_init(&m);
    bool dated = false;
    lynbuf_appendf(&m, "CREATE TABLE %s (\n    id INTEGER PRIMARY KEY AUTOINCREMENT", table);
    for (int i = 0; i < nf; i++) {
        lynbuf_appendf(&m, ",\n    %s %s", sql_name(f[i].name, col, sizeof(col)), strcmp(f[i].type, "int") == 0 || strcmp(f[i].type, "bool") == 0 ? "INTEGER"
                                                                                  : strcmp(f[i].type, "float") == 0 ? "REAL" : "TEXT");
        dated = dated || lyn_strcasecmp(f[i].name, "created_at") == 0;
    }
    if (!dated) lynbuf_puts(&m, ",\n    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP");
    lynbuf_appendf(&m, "\n);\n\n-- down\nDROP TABLE %s;\n", table);
    bool ok = lyn_mkdir_p(dir) && lyn_write_file_atomic(path, m.data, m.len, 0644);
    lynbuf_free(&m);
    return ok;
}

/* Another file's program or component by this name: two of one name would stop the app from being compiled */
static const char *other_file(const LynVal *all, const char *name, const char *path) {
    for (size_t i = 0; all && all->type == LYN_OBJ && i < all->u.o.len; i++) {
        const char *key = all->u.o.entries[i].key, *dot = strrchr(key, '.'), *file = lyn_obj_get_str(all->u.o.entries[i].val, "file", "");
        if (lyn_strcasecmp(dot ? dot + 1 : key, name) == 0 && strcmp(file, path) != 0) return file;
    }
    return NULL;
}

static void crud(LynApp *app, const LynVal *b, const char *model, const char *spec, LynHttpResponse *resp) {
    char err[600] = "";
    bool virt = flag_of(b, "virtual"), open = flag_of(b, "public"), auth = flag_of(b, "auth") && !open, force = flag_of(b, "force"), cli = flag_of(b, "cli");
    if (!*model) { fail(app, resp, 400, "Model or table name is required"); return; }
    if (!ident(model)) { fail(app, resp, 422, "The model or table name takes letters, digits and _"); return; }
    if (!app->paths->pages[0]) { fail(app, resp, 422, "This project has no pages folder (lyn.json \"pages\": false)"); return; }
    /* The table: the name as it is when there is one, else made from the model's name */
    char table[80];
    if (app->db && lyn_db_unreadable(app->db)) { fail(app, resp, 500, app->db->last_err); return; } /* it isn't known which tables there are */
    bool exists = find_table(app, model, table, sizeof(table));
    if (lyn_strncasecmp(table, "lyn_", 4) == 0 || lyn_strncasecmp(table, "_lyn_", 5) == 0) { fail(app, resp, 422, "The tables whose names start with lyn_ belong to Lyn"); return; }
    if (table[0] == '_' || table[strlen(table) - 1] == '_' || lyn_db_is_keyword(table)) { /* its name is part of a program's and of the SQL */
        snprintf(err, sizeof(err), "A page can't be made for a table called %s: no COBOL program can have its name, or it is a word of SQL", table);
        fail(app, resp, 422, err);
        return;
    }
    CrudId id = {0};
    if (exists && !crud_id_of(app->db, table, &id, err, sizeof(err))) { fail(app, resp, 422, err); return; }
    CrudField fields[32], given[32];
    int nf = exists ? table_fields(app->db, table, fields, 32, *spec != '\0') : 0;
    if (*spec) {
        int ng = parse_fields(spec, given, 32, err, sizeof(err));
        if (ng < 0) { fail(app, resp, 422, err); return; }
        for (int i = 0; exists && i < ng; i++) {
            bool there = false;
            for (int k = 0; k < nf; k++) if (lyn_strcasecmp(fields[k].name, given[i].name) == 0) { there = true; given[i] = fields[k]; } /* the table knows its types */
            if (!there) { snprintf(err, sizeof(err), "The table %s has no column %s to edit", table, given[i].name); fail(app, resp, 422, err); return; }
        }
        memcpy(fields, given, sizeof(fields));
        nf = ng;
    }
    if (nf == 0) { fail(app, resp, 422, exists ? "The table has no columns to edit. Those with secrets, and those that say who may do what, are taken when you name them in the fields" : "There is no such table: give its fields, e.g. name:string, price:float"); return; }
    char mig[PATH_MAX] = "", comp[96], path[PATH_MAX], up[80], route[100], prog[100];
    if (!exists && waiting_migration(app, table, mig, sizeof(mig))) {
        snprintf(err, sizeof(err), "The migration %.300s makes the table %s and hasn't run yet: run it %s first, or delete the file", mig, table, cli ? "with " LYN_TOOL " migrate" : "in Database & Migrations");
        fail(app, resp, 409, err);
        return;
    }

    studly(table, comp, sizeof(comp));
    upper_dash(table, up, sizeof(up));
    lyn_source_target(app->paths->pages, comp, app->paths->ext, path, sizeof(path), NULL);
    snprintf(route, sizeof(route), "/");
    for (size_t i = 0, w = 1; comp[i] && w + 1 < sizeof(route); i++, w++) { route[w] = (char)tolower((unsigned char)comp[i]); route[w + 1] = '\0'; }
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        const LynVal *at = lyn_arr_get(app->routes, i);
        if (strcmp(lyn_obj_get_str(at, "path", ""), route) != 0 || strcmp(lyn_obj_get_str(at, "file", ""), path) == 0) continue;
        snprintf(err, sizeof(err), "%.300s already answers at %s, the address of this page", lyn_paths_rel(app->paths, lyn_obj_get_str(at, "file", "")), route);
        fail(app, resp, 409, err);
        return;
    }
    static const char *const MADE[] = {"", "-CREATE", "-DELETE", NULL};
    for (int i = 0; MADE[i]; i++) {
        snprintf(prog, sizeof(prog), "%s%s", i ? up : comp, MADE[i]);
        const char *file = other_file(app->functions, prog, path);
        if (!file) file = other_file(app->components, prog, path);
        if (!file) continue;
        snprintf(err, sizeof(err), "%.300s already has a program %s, which this page would have too", lyn_paths_rel(app->paths, file), prog);
        fail(app, resp, 409, err);
        return;
    }
    /* The accounts themselves are for administrators, unless somebody says "public" */
    char accounts[97];
    bool admin = !open && ((lyn_accounts_table(app, accounts) && lyn_strcasecmp(accounts, table) == 0) || lyn_strcasecmp(table, "users") == 0);
    const char *guard = admin ? "*> @Auth(\"admin\")\n" : auth ? "*> @Auth\n" : NULL;
    LynBuf left;
    lynbuf_init(&left);
    if (exists) columns_left_out(app->db, table, fields, nf, &left);
    char *src = crud_source(comp, table, fields, nf, virt, guard, &id, left.data ? left.data : "");
    lynbuf_free(&left);
    LynVal *names = components_of(src, "crud" LYN_EXT, err, sizeof(err));
    int status = 500;
    bool ok = names != NULL && write_new(app, app->paths->pages, comp, src, force, path, sizeof(path), &status, err, sizeof(err));
    if (!ok && status == 409 && cli) snprintf(err, sizeof(err), "%.400s is already there: --force replaces it", lyn_paths_rel(app->paths, path));
    lyn_free(names);
    free(src);
    if (!ok) { fail(app, resp, status, err); return; }
    if (!exists && !crud_migration(app, table, fields, nf, mig, sizeof(mig))) { fail(app, resp, 500, "The page is written, but its migration can't be"); return; }
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set_str(o, "path", lyn_paths_rel(app->paths, path));
    lyn_obj_set_str(o, "component", comp);
    lyn_obj_set_str(o, "table", table);
    lyn_obj_set_str(o, "route", route);
    lyn_obj_set_str(o, "mode", virt ? "Scrolling list (up to 1000 rows)" : "Paginated table (25 rows a page)");
    if (cli) lyn_obj_set_str(o, "access", admin ? "admin" : auth ? "auth" : "public");
    if (!exists) lyn_obj_set_str(o, "migration", cli ? lyn_paths_rel(app->paths, mig) : "pending: run it in Database > Migrations");
    reply(resp, 200, o);
}

static void api_crud(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *b = lyn_body(rc->req);
    if (!TYPED(b, resp, EACH("model", "fields"), EACH("virtual", "auth", "public", "force"))) return;
    char *model = field(b, "model"), *spec = field(b, "fields");
    crud(app, b, model, spec, resp);
    free(model);
    free(spec);
}

LynVal *lyn_make_crud(LynApp *app, const LynVal *b) {
    LynHttpResponse resp;
    lyn_http_resp_init(&resp);
    char *model = field(b, "model"), *spec = field(b, "fields");
    crud(app, b, model, spec, &resp);
    free(model);
    free(spec);
    LynVal *out = lyn_json_parse(resp.body, NULL, 0);
    lyn_http_resp_free(&resp);
    return out;
}

/* =========================================================================
 * The Online Explorer: components in a GitHub repository (registry.json, or the folders of its tree)
 * ========================================================================= */

/* One demo is made at a time (a compiler takes a processor of its own), and the app answers others meanwhile. When the server
 * stops, so does the demo. */
static pthread_mutex_t g_demo_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_demo_free = PTHREAD_COND_INITIALIZER;
static bool g_demo_busy, g_stopping;
static pid_t g_demo_pid;

static bool stopping(void) {
    pthread_mutex_lock(&g_demo_mu);
    bool yes = g_stopping;
    pthread_mutex_unlock(&g_demo_mu);
    return yes;
}

/* The demo that runs, or 0 before it is waited for: after that its number may be another program's. false: it has to end */
static bool demo_runs(pid_t pid) {
    pthread_mutex_lock(&g_demo_mu);
    g_demo_pid = pid;
    bool ok = !g_stopping;
    pthread_mutex_unlock(&g_demo_mu);
    return ok;
}

void lyn_studio_stop(void) {
    pthread_mutex_lock(&g_demo_mu);
    g_stopping = true;
    if (g_demo_pid > 0) kill(-g_demo_pid, SIGKILL);
    pthread_mutex_unlock(&g_demo_mu);
}

static int curl_fetch(const char *url, LynBuf *out);
static LynFetcher g_fetch = curl_fetch;

void lyn_remote_set_fetcher(LynFetcher f) { g_fetch = f ? f : curl_fetch; }
LynFetcher lyn_remote_fetcher(void) { return g_fetch; }

/* GET url with curl (without the user's own settings, https only, no redirects: a file and its commit come from GitHub itself or not at all); the
 * HTTP status, 0 when there was no answer */
static int curl_fetch(const char *url, LynBuf *out) {
    int fd[2];
    if (pipe(fd) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return 0; }
    if (pid == 0) {
        dup2(fd[1], 1);
        lyn_close_rest(3);
        int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        char maxsize[32];
        snprintf(maxsize, sizeof(maxsize), "%d", REMOTE_MAX_BYTES);
        char *const argv[] = {"curl", "-q", "-sS", "--proto", "=https", "--max-time", "8", "--max-filesize", maxsize,
                              "-H", "User-Agent: lyn-studio", "-H", "Accept: application/vnd.github+json",
                              "-w", "\n%{http_code}", (char *)url, NULL};
        execvp("curl", argv);
        _exit(127);
    }
    close(fd[1]);
    char buf[16384];
    bool too_big = false;
    for (;;) {
        ssize_t n = read(fd[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (out->len + (size_t)n > REMOTE_MAX_BYTES + 16) { too_big = true; break; }
        lynbuf_append(out, buf, (size_t)n);
    }
    close(fd[0]);
    if (too_big) kill(pid, SIGKILL);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (too_big || !out->data) return 0;
    char *nl = NULL;
    for (size_t i = out->len; i > 0; i--) if (out->data[i - 1] == '\n') { nl = out->data + i - 1; break; }
    if (!nl) return 0;
    int code = atoi(nl + 1);
    out->len = (size_t)(nl - out->data);
    out->data[out->len] = '\0';
    return code;
}

/* GitHub may take its time (3 times 8 seconds): the app answers others until it is there */
static int fetch(const char *url, LynBuf *out) {
    int code = 0;
    bool let_go = lyn_cobol_let_go();
    for (int attempt = 1; attempt <= 3; attempt++) {
        lynbuf_clear(out);
        code = g_fetch(url, out);
        if ((code != 0 && code != 502 && code != 503 && code != 504) || stopping()) break;
        if (attempt < 3) { struct timespec t = {0, 150000000L * attempt}; nanosleep(&t, NULL); }
    }
    if (let_go) lyn_cobol_lock();
    return code;
}

static bool valid_repo(const char *r) {
    const char *slash = strchr(r, '/');
    if (!slash || slash == r || !slash[1] || strchr(slash + 1, '/') || strlen(r) > 200) return false;
    if (strncmp(r, "./", 2) == 0 || strncmp(r, "../", 3) == 0 || strcmp(slash, "/.") == 0 || strcmp(slash, "/..") == 0) return false;
    for (const char *p = r; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("_.-/", *p)) return false;
    return true;
}

static bool valid_branch(const char *b) {
    if (!*b || strstr(b, "..") || strlen(b) > 200) return false;
    for (const char *p = b; *p; p++) if (!isalnum((unsigned char)*p) && !strchr("_./-", *p)) return false;
    return true;
}

static bool is_sha(const char *s) {
    size_t n = strlen(s);
    if (n != 40 && n != 64) return false;
    for (const char *p = s; *p; p++) if (!isxdigit((unsigned char)*p)) return false;
    return true;
}

static bool plain_path(const char *f) { return *f && f[0] != '/' && !strstr(f, "..") && !strchr(f, '\\') && strlen(f) < 400; }
static bool component_file(const char *f) { return plain_path(f) && (lyn_ext_len(f) || ends_with(f, ".lyn-ui.json")); }
static bool asset_file(const char *f) { return component_file(f) || (plain_path(f) && ends_with(f, ".md")); }
static bool image_file(const char *f) {
    if (!plain_path(f)) return false;
    static const char *const E[] = {".svg", ".png", ".jpg", ".jpeg", ".webp", NULL};
    for (int i = 0; E[i]; i++) {
        size_t n = strlen(f), m = strlen(E[i]);
        if (n >= m && lyn_strcasecmp(f + n - m, E[i]) == 0) return true;
    }
    return false;
}

/* https://raw.githubusercontent.com/<repo>/<ref>/<file>, every part of the file's path encoded */
static char *raw_url(const char *repo, const char *ref, const char *file) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "https://raw.githubusercontent.com/%s/%s/", repo, ref);
    for (const unsigned char *p = (const unsigned char *)file; *p; p++) {
        if (isalnum(*p) || strchr("-_.~/", *p)) lynbuf_putc(&b, (char)*p);
        else lynbuf_appendf(&b, "%%%02X", *p);
    }
    return lynbuf_steal(&b);
}

/* The commit a branch points at (a SHA as it is); NULL with err empty when there is none, or with err. again: ask GitHub,
 * also when it is known since a moment ago */
static char *resolve_commit(const char *repo, const char *branch, bool again, char *err, size_t cap) {
    static LynVal *known = NULL;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (is_sha(branch)) {
        char *s = lyn_strdup(branch);
        for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
        return s;
    }
    char key[420];
    snprintf(key, sizeof(key), "%s@%s", repo, branch);
    int64_t now = (int64_t)time(NULL);
    pthread_mutex_lock(&mu);
    if (!known) known = lyn_obj();
    const LynVal *k = lyn_obj_get(known, key);
    char *hit = k && !again && now - lyn_obj_get_int(k, "at", 0) < REMOTE_COMMIT_TTL ? lyn_strdup(lyn_obj_get_str(k, "sha", "")) : NULL;
    pthread_mutex_unlock(&mu);
    if (hit) return hit;
    char url[600];
    snprintf(url, sizeof(url), "https://api.github.com/repos/%s/commits/%s", repo, branch);
    LynBuf b;
    lynbuf_init(&b);
    int code = fetch(url, &b);
    char *sha = NULL;
    if (code == 404 || code == 409 || code == 422) { /* no such repository or branch, or no commits yet */ }
    else if (code == 301 || code == 302 || code == 307 || code == 308) snprintf(err, cap, "%s has moved on GitHub: use its current owner/name", repo);
    else {
        LynVal *j = code == 200 ? lyn_json_parse_ex(b.data ? b.data : "", b.len, REMOTE_MAX_BYTES, 64, NULL, 0) : NULL;
        const char *s = lyn_obj_get_str(j, "sha", "");
        if (is_sha(s)) {
            sha = lyn_strdup(s);
            for (char *p = sha; *p; p++) *p = (char)tolower((unsigned char)*p);
            pthread_mutex_lock(&mu);
            LynVal *e = lyn_obj();
            lyn_obj_set_str(e, "sha", sha);
            lyn_obj_set_int(e, "at", now);
            lyn_obj_set(known, key, e);
            pthread_mutex_unlock(&mu);
        } else snprintf(err, cap, "Could not resolve %s@%s to a commit (HTTP %d)", repo, branch, code);
        lyn_free(j);
    }
    lynbuf_free(&b);
    return sha;
}

static LynVal *item(const char *name, const char *version, const char *desc, const char *category, const char *author,
                    const char *website, const char *date, LynVal *tags, const char *file, const char *demo, const char *docs,
                    const char *faq, const char *image, const char *repo, const char *commit) {
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "name", name);
    lyn_obj_set_str(o, "version", version);
    lyn_obj_set_str(o, "description", desc);
    lyn_obj_set_str(o, "category", category);
    lyn_obj_set_str(o, "author", author);
    lyn_obj_set(o, "website", website && *website ? lyn_str(website) : lyn_null());
    lyn_obj_set_str(o, "contributedAt", date ? date : "");
    lyn_obj_set(o, "tags", tags);
    lyn_obj_set_str(o, "file", file);
    lyn_obj_set(o, "demo", demo ? lyn_str(demo) : lyn_null());
    lyn_obj_set(o, "docs", docs ? lyn_str(docs) : lyn_null());
    lyn_obj_set(o, "faq", faq ? lyn_str(faq) : lyn_null());
    lyn_obj_set(o, "image", image ? lyn_str(image) : lyn_null());
    if (image) { char *u = raw_url(repo, commit, image); lyn_obj_set_str(o, "imageUrl", u); free(u); }
    else lyn_obj_set(o, "imageUrl", lyn_null());
    lyn_obj_set_str(o, "kind", ends_with(file, ".lyn-ui.json") ? "bundle" : "lyn");
    return o;
}

/* An entry of a library's list with the values this reads: anyone may have written it, so a number is text and anything
 * else than text is as if it weren't there. To free */
static LynVal *texts_in(const LynVal *e) {
    LynVal *o = lyn_obj();
    for (size_t i = 0; e && e->type == LYN_OBJ && i < e->u.o.len; i++) {
        const LynVal *v = e->u.o.entries[i].val;
        if (v->type != LYN_STR && v->type != LYN_INT && v->type != LYN_DOUBLE) continue;
        char *s = lyn_to_cstr_alloc(v);
        if (*s) lyn_obj_set_str(o, e->u.o.entries[i].key, s);
        free(s);
    }
    return o;
}

static const char *str_or_null(const LynVal *o, const char *k, bool (*ok)(const char *)) {
    const char *v = lyn_obj_get_str(o, k, "");
    while (*v == '/') v++;
    return *v && ok(v) ? v : NULL;
}

static bool http_url(const char *u) { return u && (strncmp(u, "https://", 8) == 0 || strncmp(u, "http://", 7) == 0) && !strpbrk(u, " \"'<>"); }

static void stem_of(const char *file, char *out, size_t cap) {
    const char *base = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
    size_t n = strlen(base);
    if (ends_with(base, ".lyn-ui.json")) n -= 12;
    else n -= lyn_ext_len(base);
    snprintf(out, cap, "%.*s", (int)n, base);
}

/* A path segment of [A-Za-z0-9_-] */
static bool segment(const char *s, size_t n) {
    if (!n) return false;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-') return false;
    return true;
}

static void title_case(const char *s, size_t n, char *out, size_t cap) {
    size_t w = 0;
    bool up = true;
    for (size_t i = 0; i < n && w + 1 < cap; i++) {
        char c = s[i] == '-' || s[i] == '_' ? ' ' : s[i];
        out[w++] = up ? (char)toupper((unsigned char)c) : c;
        up = c == ' ';
    }
    out[w] = '\0';
}

static LynVal *finalize(const char *repo, const char *branch, const char *source, LynVal *items, const char *commit) {
    LynVal *cats = lyn_obj(), *tags = lyn_obj();
    for (size_t i = 0; i < lyn_arr_len(items); i++) {
        const LynVal *it = lyn_arr_get(items, i), *ts = lyn_obj_get(it, "tags");
        const char *c = lyn_obj_get_str(it, "category", "General");
        if (*c) lyn_obj_set_bool(cats, c, true);
        for (size_t j = 0; j < lyn_arr_len(ts); j++) {
            char *t = lyn_trim_alloc(lyn_as_str(lyn_arr_get(ts, j), ""));
            for (char *p = t; *p; p++) *p = (char)tolower((unsigned char)*p);
            if (*t) lyn_obj_set_bool(tags, t, true);
            free(t);
        }
    }
    LynVal *catl = lyn_arr(), *tagl = lyn_arr();
    for (size_t i = 0; i < cats->u.o.len; i++) lyn_arr_push(catl, lyn_str(cats->u.o.entries[i].key));
    for (size_t i = 0; i < tags->u.o.len; i++) lyn_arr_push(tagl, lyn_str(tags->u.o.entries[i].key));
    if (lyn_arr_len(catl) > 1) qsort(catl->u.a.items, lyn_arr_len(catl), sizeof(LynVal *), cmp_str_vals);
    if (lyn_arr_len(tagl) > 1) qsort(tagl->u.a.items, lyn_arr_len(tagl), sizeof(LynVal *), cmp_str_vals);
    lyn_free(cats);
    lyn_free(tags);
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "repo", repo);
    lyn_obj_set_str(o, "branch", branch);
    lyn_obj_set(o, "commit", commit ? lyn_str(commit) : lyn_null());
    lyn_obj_set_str(o, "source", source);
    lyn_obj_set_bool(o, "empty", lyn_arr_len(items) == 0);
    lyn_obj_set_bool(o, "cached", false);
    lyn_obj_set(o, "categories", catl);
    lyn_obj_set(o, "tags", tagl);
    lyn_obj_set(o, "items", items);
    return o;
}

static LynVal *from_registry(const LynVal *data, const char *repo, const char *commit) {
    const LynVal *raw = lyn_obj_get(data, "components");
    if (!raw && data->type == LYN_ARR) raw = data;
    LynVal *items = lyn_arr();
    char owner[200];
    snprintf(owner, sizeof(owner), "%.*s", (int)(strchr(repo, '/') - repo), repo);
    for (size_t i = 0; raw && i < lyn_arr_len(raw); i++) {
        LynVal *e = texts_in(lyn_arr_get(raw, i)), *contrib = texts_in(lyn_obj_get(lyn_arr_get(raw, i), "contributor"));
        const char *file = lyn_obj_get_str(e, "file", "");
        while (*file == '/') file++;
        if (!component_file(file)) { lyn_free(e); lyn_free(contrib); continue; }
        char stem[128];
        stem_of(file, stem, sizeof(stem));
        const char *website = lyn_obj_get_str(contrib, "website", lyn_obj_get_str(e, "website", ""));
        LynVal *tags = lyn_arr();
        const LynVal *ts = lyn_obj_get(lyn_arr_get(raw, i), "tags");
        for (size_t j = 0; ts && ts->type == LYN_ARR && j < lyn_arr_len(ts); j++) {
            const LynVal *t = lyn_arr_get(ts, j);
            if (t->type != LYN_STR && t->type != LYN_INT && t->type != LYN_DOUBLE) continue;
            char *s = lyn_to_cstr_alloc(t);
            if (*s) lyn_arr_push(tags, lyn_str(s));
            free(s);
        }
        lyn_arr_push(items, item(lyn_obj_get_str(e, "name", stem), lyn_obj_get_str(e, "version", "1.0.0"), lyn_obj_get_str(e, "description", ""),
                                 lyn_obj_get_str(e, "category", "General"), lyn_obj_get_str(contrib, "name", lyn_obj_get_str(e, "author", owner)),
                                 http_url(website) ? website : NULL,
                                 lyn_obj_get_str(contrib, "date", lyn_obj_get_str(e, "contributedAt", lyn_obj_get_str(e, "date", ""))), tags, file,
                                 str_or_null(e, "demo", asset_file), str_or_null(e, "docs", asset_file), str_or_null(e, "faq", asset_file),
                                 str_or_null(e, "image", image_file), repo, commit));
        lyn_free(e);
        lyn_free(contrib);
    }
    return items;
}

/* components/<Category>/<Name>/<part>/..., or [components/]<Name>/<part>/...; part: component demo docs faq preview */
static LynVal *from_tree(const LynVal *tree, const char *repo, const char *commit) {
    LynVal *groups = lyn_obj(), *standalone = lyn_arr();
    static const char *const PARTS[] = {"component", "demo", "docs", "faq", "preview", NULL};
    for (size_t i = 0; i < lyn_arr_len(tree); i++) {
        const LynVal *node = lyn_arr_get(tree, i);
        if (strcmp(lyn_obj_get_str(node, "type", ""), "blob") != 0) continue;
        const char *path = lyn_obj_get_str(node, "path", "");
        const char *segs[5];
        size_t lens[5], n = 0;
        for (const char *p = path; n < 5;) {
            const char *s = strchr(p, '/');
            segs[n] = p;
            lens[n] = s ? (size_t)(s - p) : strlen(p);
            n++;
            if (!s) break;
            p = s + 1;
        }
        int part = -1;
        char key[300] = "", name[128] = "", cat[128] = "Components";
        for (int form = 0; form < 2 && part < 0; form++) {
            /* form 0: components/<Category>/<Name>/<part>/...; form 1: [components/]<Name>/<part>/... */
            size_t base = form == 0 ? 1 : (n >= 3 && lens[0] == 10 && strncmp(segs[0], "components", 10) == 0 ? 1 : 0);
            if (form == 0 && !(n >= 5 && lens[0] == 10 && strncmp(segs[0], "components", 10) == 0)) continue;
            size_t name_at = form == 0 ? 2 : base, part_at = name_at + 1;
            if (part_at + 1 >= n + 0 && !(part_at < n - 1)) continue;
            if (form == 0 && !segment(segs[1], lens[1])) continue;
            if (!segment(segs[name_at], lens[name_at])) continue;
            for (int k = 0; PARTS[k]; k++)
                if (lens[part_at] == strlen(PARTS[k]) && strncmp(segs[part_at], PARTS[k], lens[part_at]) == 0) part = k;
            if (part < 0) continue;
            snprintf(name, sizeof(name), "%.*s", (int)lens[name_at], segs[name_at]);
            if (form == 0) title_case(segs[1], lens[1], cat, sizeof(cat));
            snprintf(key, sizeof(key), "%s/%s", cat, name);
            if (form == 1) snprintf(key, sizeof(key), "%s", name);
        }
        if (part < 0) {
            if (component_file(path)) lyn_arr_push(standalone, lyn_str(path));
            continue;
        }
        LynVal *g = lyn_obj_get(groups, key);
        if (!g) {
            g = lyn_obj();
            lyn_obj_set_str(g, "name", name);
            lyn_obj_set_str(g, "category", cat);
            lyn_obj_set(groups, key, g);
        }
        static const char *const SLOT[] = {"file", "demo", "docs", "faq", "image"};
        bool ok = part == 0 ? component_file(path) : part == 4 ? image_file(path) : asset_file(path);
        if (ok && !lyn_obj_has(g, SLOT[part])) lyn_obj_set_str(g, SLOT[part], path);
    }
    LynVal *items = lyn_arr();
    char owner[200], site[260];
    snprintf(owner, sizeof(owner), "%.*s", (int)(strchr(repo, '/') - repo), repo);
    snprintf(site, sizeof(site), "https://github.com/%s", owner);
    for (size_t i = 0; i < groups->u.o.len; i++) {
        const LynVal *g = groups->u.o.entries[i].val;
        const char *file = lyn_obj_get_str(g, "file", NULL);
        if (!file) continue;
        char cat_low[128], desc[300];
        snprintf(cat_low, sizeof(cat_low), "%s", lyn_obj_get_str(g, "category", ""));
        for (char *p = cat_low; *p; p++) *p = (char)tolower((unsigned char)*p);
        LynVal *tags = lyn_arr();
        lyn_arr_push(tags, lyn_str(cat_low));
        lyn_arr_push(tags, lyn_str(ends_with(file, ".lyn-ui.json") ? "bundle" : "lyn"));
        if (lyn_obj_has(g, "demo")) lyn_arr_push(tags, lyn_str("demo"));
        if (lyn_obj_has(g, "docs")) lyn_arr_push(tags, lyn_str("docs"));
        if (lyn_obj_has(g, "faq")) lyn_arr_push(tags, lyn_str("faq"));
        snprintf(desc, sizeof(desc), "Component package from %s", repo);
        lyn_arr_push(items, item(lyn_obj_get_str(g, "name", ""), "1.0.0", desc, lyn_obj_get_str(g, "category", ""), owner, site, "", tags, file,
                                 lyn_obj_get_str(g, "demo", NULL), lyn_obj_get_str(g, "docs", NULL), lyn_obj_get_str(g, "faq", NULL),
                                 lyn_obj_get_str(g, "image", NULL), repo, commit));
    }
    for (size_t i = 0; i < lyn_arr_len(standalone); i++) {
        const char *file = lyn_as_str(lyn_arr_get(standalone, i), "");
        char stem[128], cat[128] = "General", desc[600], cat_low[128];
        stem_of(file, stem, sizeof(stem));
        const char *slash = strrchr(file, '/');
        if (slash) {
            const char *dir = slash;
            while (dir > file && dir[-1] != '/') dir--;
            snprintf(cat, sizeof(cat), "%.*s", (int)(slash - dir), dir);
            cat[0] = (char)toupper((unsigned char)cat[0]);
        }
        snprintf(cat_low, sizeof(cat_low), "%s", cat);
        for (char *p = cat_low; *p; p++) *p = (char)tolower((unsigned char)*p);
        snprintf(desc, sizeof(desc), "Component from %s (%s)", repo, file);
        LynVal *tags = lyn_arr();
        lyn_arr_push(tags, lyn_str(cat_low));
        lyn_arr_push(tags, lyn_str(ends_with(file, ".lyn-ui.json") ? "bundle" : "lyn"));
        lyn_arr_push(items, item(stem, "1.0.0", desc, cat, owner, NULL, "", tags, file, NULL, NULL, NULL, NULL, repo, commit));
    }
    lyn_free(groups);
    lyn_free(standalone);
    return items;
}

static LynVal *remote_list(LynApp *app, const char *repo, const char *branch, bool refresh, char *err, size_t cap) {
    char hex[65], key[420], cache_file[PATH_MAX];
    snprintf(key, sizeof(key), "%s@%s", repo, branch);
    lyn_sha256_hex((const uint8_t *)key, strlen(key), hex);
    snprintf(cache_file, sizeof(cache_file), "%s/remote-ui-%s.json", app->paths->cache, hex);
    struct stat st;
    if (!refresh && stat(cache_file, &st) == 0 && time(NULL) - st.st_mtime >= 0 && time(NULL) - st.st_mtime < REMOTE_CACHE_TTL) {
        size_t n = 0;
        char *raw = lyn_read_file_alloc(cache_file, &n);
        LynVal *v = raw ? lyn_json_parse_ex(raw, n, 16 * REMOTE_MAX_BYTES, 64, NULL, 0) : NULL;
        free(raw);
        if (v && lyn_obj_get(v, "items")) { lyn_obj_set_bool(v, "cached", true); return v; }
        lyn_free(v);
    }
    char *commit = resolve_commit(repo, branch, refresh, err, cap);
    LynVal *result = NULL;
    if (!commit) {
        if (*err) return NULL;
        result = finalize(repo, branch, "github", lyn_arr(), NULL);
    } else {
        char *url = raw_url(repo, commit, "registry.json");
        LynBuf b;
        lynbuf_init(&b);
        int code = fetch(url, &b);
        free(url);
        LynVal *reg = code == 200 ? lyn_json_parse_ex(b.data ? b.data : "", b.len, REMOTE_MAX_BYTES, 64, NULL, 0) : NULL;
        if (reg && (reg->type == LYN_OBJ || reg->type == LYN_ARR)) result = finalize(repo, branch, "registry.json", from_registry(reg, repo, commit), commit);
        lyn_free(reg);
        if (!result) {
            char tree_url[600];
            snprintf(tree_url, sizeof(tree_url), "https://api.github.com/repos/%s/git/trees/%s?recursive=1", repo, commit);
            lynbuf_clear(&b);
            code = fetch(tree_url, &b);
            if (code == 404 || code == 409) result = finalize(repo, branch, "github", lyn_arr(), commit);
            else if (code != 200) snprintf(err, cap, "Could not query GitHub repository %s (HTTP %d)", repo, code);
            else {
                LynVal *tree = lyn_json_parse_ex(b.data ? b.data : "", b.len, REMOTE_MAX_BYTES, 64, NULL, 0);
                result = finalize(repo, branch, "github-tree", from_tree(lyn_obj_get(tree, "tree"), repo, commit), commit);
                lyn_free(tree);
            }
        }
        lynbuf_free(&b);
        free(commit);
    }
    if (result) {
        char *js = lyn_json_stringify(result);
        lyn_mkdir_p(app->paths->cache);
        lyn_write_file_atomic(cache_file, js, strlen(js), 0644);
        free(js);
    }
    return result;
}

/* {file, kind, source, bundle, repo, branch, commit, url, sha256}, or NULL with err */
static LynVal *remote_preview(const char *file, const char *repo, const char *branch, char *err, size_t cap) {
    while (*file == '/') file++;
    if (!asset_file(file)) { snprintf(err, cap, "Invalid remote component file path: '%s'", file); return NULL; }
    char *commit = resolve_commit(repo, branch, false, err, cap);
    if (!commit) { if (!*err) snprintf(err, cap, "%s has no branch or commit '%s'", repo, branch); return NULL; }
    char *url = raw_url(repo, commit, file);
    LynBuf b;
    lynbuf_init(&b);
    int code = fetch(url, &b);
    if (code >= 500) { /* the CDN had a bad moment: the contents API has the same file */
        LynBuf api;
        lynbuf_init(&api);
        char *enc = raw_url("x/x", "x", file); /* the file's path, encoded */
        LynBuf u;
        lynbuf_init(&u);
        lynbuf_appendf(&u, "https://api.github.com/repos/%s/contents/%s?ref=%s", repo, enc + strlen("https://raw.githubusercontent.com/x/x/x/"), commit);
        free(enc);
        if (fetch(u.data, &api) == 200) {
            LynVal *j = lyn_json_parse_ex(api.data ? api.data : "", api.len, 2 * REMOTE_MAX_BYTES, 16, NULL, 0);
            const char *c = lyn_obj_get_str(j, "content", NULL);
            if (c) {
                LynBuf clean;
                lynbuf_init(&clean);
                for (const char *p = c; *p; p++) if (*p != '\n' && *p != '\r') lynbuf_putc(&clean, *p);
                size_t n = 0;
                uint8_t *raw = lyn_b64_decode(clean.data ? clean.data : "", &n);
                if (raw) { lynbuf_clear(&b); lynbuf_append(&b, (const char *)raw, n); code = 200; free(raw); }
                lynbuf_free(&clean);
            }
            lyn_free(j);
        }
        lynbuf_free(&u);
        lynbuf_free(&api);
    }
    if (code != 200) {
        snprintf(err, cap, "Could not fetch %s from %s (HTTP %d)", file, repo, code);
        free(url); free(commit); lynbuf_free(&b);
        return NULL;
    }
    char hex[65];
    lyn_sha256_hex((const uint8_t *)(b.data ? b.data : ""), b.len, hex);
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "file", file);
    if (ends_with(file, ".lyn-ui.json")) {
        LynVal *bundle = lyn_json_parse_ex(b.data ? b.data : "", b.len, REMOTE_MAX_BYTES, 32, NULL, 0);
        const char *src = bundle && bundle->type == LYN_OBJ ? lyn_obj_get_str(bundle, "source", NULL) : NULL;
        lyn_obj_set_str(o, "kind", "bundle");
        lyn_obj_set(o, "source", src ? lyn_str(src) : lyn_strn(b.data ? b.data : "", b.len));
        lyn_obj_set(o, "bundle", bundle && bundle->type == LYN_OBJ ? bundle : (lyn_free(bundle), lyn_null()));
    } else {
        lyn_obj_set_str(o, "kind", ends_with(file, ".md") ? "markdown" : "lyn");
        lyn_obj_set(o, "source", lyn_strn(b.data ? b.data : "", b.len));
        lyn_obj_set(o, "bundle", lyn_null());
    }
    lyn_obj_set_str(o, "repo", repo);
    lyn_obj_set_str(o, "branch", branch);
    lyn_obj_set_str(o, "commit", commit);
    lyn_obj_set_str(o, "url", url);
    lyn_obj_set_str(o, "sha256", hex);
    free(url);
    free(commit);
    lynbuf_free(&b);
    return o;
}

static void repo_branch(const LynVal *from, char *repo, size_t rcap, char *branch, size_t bcap) {
    char *r = field(from, "repo"), *b = field(from, "branch");
    snprintf(repo, rcap, "%s", *r ? r : LYN_COMPONENTS_REPO);
    snprintf(branch, bcap, "%s", *b ? b : "main");
    free(r);
    free(b);
}

static bool check_repo_branch(const LynApp *app, const char *repo, const char *branch, LynHttpResponse *resp) {
    char msg[600];
    if (!valid_repo(repo)) { snprintf(msg, sizeof(msg), "Invalid GitHub repository format '%.300s' (expected owner/repo)", repo); fail(app, resp, 422, msg); return false; }
    if (!valid_branch(branch)) { snprintf(msg, sizeof(msg), "Invalid branch name: '%.300s'", branch); fail(app, resp, 422, msg); return false; }
    return true;
}

static void api_remote(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *q = lyn_obj_get(rc->req, "query");
    char repo[256], branch[256], err[600] = "";
    repo_branch(q, repo, sizeof(repo), branch, sizeof(branch));
    if (!check_repo_branch(app, repo, branch, resp)) return;
    LynVal *data = remote_list(app, repo, branch, strcmp(lyn_obj_get_str(q, "refresh", "0"), "1") == 0, err, sizeof(err));
    if (!data) { fail(app, resp, 502, err); return; }
    LynVal *items = lyn_obj_get(data, "items");
    for (size_t i = 0; i < lyn_arr_len(items); i++) {
        LynVal *it = lyn_arr_get(items, i);
        char path[PATH_MAX];
        lyn_source_target(components_dir(app), lyn_obj_get_str(it, "name", ""), LYN_EXT, path, sizeof(path), NULL);
        lyn_obj_set_bool(it, "installed", safe_name(lyn_obj_get_str(it, "name", "")) && is_file(path));
    }
    lyn_obj_set_str(data, "componentsDir", lyn_paths_rel(app->paths, components_dir(app)));
    lyn_obj_set_str(data, "componentsNamespace", LYN_COMPONENTS_NAMESPACE);
    reply(resp, 200, data);
}

static void api_preview(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *q = lyn_obj_get(rc->req, "query");
    char repo[256], branch[256], err[600] = "";
    repo_branch(q, repo, sizeof(repo), branch, sizeof(branch));
    char *file = field(q, "file");
    if (!*file) { free(file); fail(app, resp, 400, "File parameter is required"); return; }
    if (!check_repo_branch(app, repo, branch, resp)) { free(file); return; }
    LynVal *p = remote_preview(file, repo, branch, err, sizeof(err));
    free(file);
    if (!p) fail(app, resp, 502, err);
    else reply(resp, 200, p);
}

/* The lock file in the project's folder: {"components": {"<path>": {repo, branch, commit, file, url, sourceSha256, sha256, installedAt}}} */
static void api_remote_install(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *b = lyn_body(rc->req);
    if (!TYPED(b, resp, EACH("file", "repo", "branch", "commit"), EACH("force"))) return;
    char repo[256], branch[256], err[600] = "";
    repo_branch(b, repo, sizeof(repo), branch, sizeof(branch));
    char *file = field(b, "file"), *commit = field(b, "commit");
    bool force = flag_of(b, "force");
    if (!*file) { free(file); free(commit); fail(app, resp, 400, "Component file is required"); return; }
    if (*commit && !is_sha(commit)) { /* not: then install what the branch points at, which nobody has looked at */
        free(file); free(commit); fail(app, resp, 422, "\"commit\" has to be a whole commit SHA (40 or 64 hex digits)"); return;
    }
    if (!check_repo_branch(app, repo, branch, resp)) { free(file); free(commit); return; }
    while (*file == '/') memmove(file, file + 1, strlen(file));
    if (!component_file(file)) {
        snprintf(err, sizeof(err), "Only " LYN_EXT ", " LYN_EXT_2 " or .lyn-ui.json component files can be installed: '%.300s'", file);
        free(file); free(commit); fail(app, resp, 422, err); return;
    }
    /* the commit the user looked at, not whatever the branch points at by now */
    LynVal *p = remote_preview(file, repo, *commit ? commit : branch, err, sizeof(err));
    free(commit);
    if (!p) { free(file); fail(app, resp, 502, err); return; }
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/%s", app->root_dir, LOCK_FILE);
    size_t ln = 0;
    char *raw = lyn_read_file_alloc(lock_path, &ln);
    LynVal *lock = raw ? lyn_json_parse_ex(raw, ln, 16 * REMOTE_MAX_BYTES, 32, NULL, 0) : NULL;
    free(raw);
    if (!lock || lock->type != LYN_OBJ) { lyn_free(lock); lock = lyn_obj(); }
    if (!lyn_obj_get(lock, "components") || lyn_obj_get(lock, "components")->type != LYN_OBJ) lyn_obj_set(lock, "components", lyn_obj());
    LynVal *entries = lyn_obj_get(lock, "components");
    for (size_t i = 0; i < entries->u.o.len; i++) {
        const LynVal *e = entries->u.o.entries[i].val;
        if (strcmp(lyn_obj_get_str(e, "repo", ""), repo) == 0 && strcmp(lyn_obj_get_str(e, "file", ""), file) == 0 &&
            strcmp(lyn_obj_get_str(e, "commit", ""), lyn_obj_get_str(p, "commit", "")) == 0 &&
            strcmp(lyn_obj_get_str(e, "sourceSha256", ""), lyn_obj_get_str(p, "sha256", "")) != 0) {
            snprintf(err, sizeof(err), "%s from %s@%s doesn't match the sha256 in %s: the download was changed on the way, nothing was installed",
                     file, repo, lyn_obj_get_str(p, "commit", ""), LOCK_FILE);
            lyn_free(lock); lyn_free(p); free(file);
            fail(app, resp, 409, err);
            return;
        }
    }
    int status = 500;
    char *path;
    if (strcmp(lyn_obj_get_str(p, "kind", ""), "bundle") == 0) {
        char *json = lyn_obj_get(p, "bundle") && lyn_obj_get(p, "bundle")->type == LYN_OBJ ? lyn_json_stringify(lyn_obj_get(p, "bundle")) : lyn_strdup(lyn_obj_get_str(p, "source", ""));
        path = install_bundle(app, json, strlen(json), force, &status, err, sizeof(err));
        free(json);
    } else {
        char stem[128];
        stem_of(file, stem, sizeof(stem));
        path = install_source(app, stem, lyn_obj_get_str(p, "source", ""), NULL, force, &status, err, sizeof(err));
    }
    if (!path) { lyn_free(lock); lyn_free(p); free(file); fail(app, resp, status, err); return; }
    size_t fl = 0;
    char *written = lyn_read_file_alloc(path, &fl), hex[65], when[32];
    lyn_sha256_hex((const uint8_t *)(written ? written : ""), fl, hex);
    free(written);
    time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    LynVal *e = lyn_obj();
    lyn_obj_set_str(e, "repo", repo);
    lyn_obj_set_str(e, "branch", branch);
    lyn_obj_set_str(e, "commit", lyn_obj_get_str(p, "commit", ""));
    lyn_obj_set_str(e, "file", file);
    lyn_obj_set_str(e, "url", lyn_obj_get_str(p, "url", ""));
    lyn_obj_set_str(e, "sourceSha256", lyn_obj_get_str(p, "sha256", ""));
    lyn_obj_set_str(e, "sha256", hex);
    lyn_obj_set_str(e, "installedAt", when);
    lyn_obj_set(entries, lyn_paths_rel(app->paths, path), e);
    char *js = lyn_json_stringify(lock);
    LynBuf out;
    lynbuf_init(&out);
    lynbuf_puts(&out, js);
    lynbuf_putc(&out, '\n');
    bool locked = lyn_write_file_atomic(lock_path, out.data, out.len, 0644);
    lynbuf_free(&out);
    free(js);
    if (!locked) {
        snprintf(err, sizeof(err), "Installed %s, but could not write %s", lyn_paths_rel(app->paths, path), LOCK_FILE);
        fail(app, resp, 500, err);
    } else {
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set_str(o, "path", lyn_paths_rel(app->paths, path));
        lyn_obj_set_str(o, "namespace", LYN_COMPONENTS_NAMESPACE);
        lyn_obj_set_str(o, "commit", lyn_obj_get_str(p, "commit", ""));
        lyn_obj_set_str(o, "sha256", hex);
        reply(resp, 200, o);
    }
    lyn_free(lock);
    lyn_free(p);
    free(path);
    free(file);
}

/* ---- A demo runs in a process of its own: when it crashes or never ends, the app goes on, and it gets neither the
 * app's memory nor what is set in its environment. When it is compiled, it can only draw its page (lyn_sandbox). ---- */

enum { DEMO_BROKEN = 3, DEMO_OPEN = 4, DEMO_THREW = 5, DEMO_SLOW = 200, DEMO_ENDED = 201, DEMO_LARGE = 202, DEMO_HEAVY = 203, DEMO_STOPPED = 204 };
/* cobc and the C compiler may take a while; the demo itself has DEMO_RUNS seconds once it is compiled */
enum { DEMO_SECONDS = 90, DEMO_RUNS = 10, DEMO_WAITS = 30, DEMO_MAX = 4 * 1024 * 1024, DEMO_MAX_FILE = 64 * 1024 * 1024, DEMO_KEPT = 24 * 3600 };
#define DEMO_MEMORY (512LL * 1024 * 1024)

static bool g_open; /* it is compiled and can't be confined */
static bool demo_is_compiled(const char *dir, char *why, size_t cap) {
    alarm(DEMO_RUNS); /* cobc may have been slow, the demo itself has no reason to be */
    g_open = !lyn_sandbox(dir, why, cap);
    return !g_open;
}

/* lyncb studio:demo <dir>: prints the page /. Only Studio starts it. */
int lyn_studio_print_demo(const char *dir) {
    LynVal *errors = NULL;
    struct rlimit none = {0, 0}, file = {DEMO_MAX_FILE, DEMO_MAX_FILE};
    setrlimit(RLIMIT_CORE, &none);
    setrlimit(RLIMIT_FSIZE, &file); /* it doesn't fill the disk with one file */
    signal(SIGXFSZ, SIG_IGN); /* what it may not write is an error for it, not its end */
    fflush(stdout);
    int page = dup(STDOUT_FILENO); /* what the demo prints doesn't get into its page */
    dup2(STDERR_FILENO, STDOUT_FILENO);
    char why[300] = "";
    if (!lyn_sandbox_works(why, sizeof(why))) { fprintf(stderr, "%s\n", why); return DEMO_OPEN; }
    char whole[PATH_MAX], tmp[PATH_MAX + 8]; /* where cobc may write, also when nobody set TMPDIR to it before */
    if (realpath(dir, whole)) {
        snprintf(tmp, sizeof(tmp), "%s/tmp", whole);
        if (lyn_mkdir_p(tmp)) setenv("TMPDIR", tmp, 1);
    }
    lyn_cobc_reads_only(dir);
    lyn_app_before_load = demo_is_compiled;
    LynApp *d = lyn_app_load(dir, &errors);
    if (!d) {
        lyn_print_errors(errors);
        lyn_free(errors);
        return g_open ? DEMO_OPEN : DEMO_BROKEN;
    }
    lyn_free(errors);
    const char *index = NULL;
    for (size_t i = 0; i < lyn_arr_len(d->routes) && !index; i++)
        if (strcmp(lyn_obj_get_str(lyn_arr_get(d->routes, i), "path", ""), "/") == 0) index = lyn_obj_get_str(lyn_arr_get(d->routes, i), "component", NULL);
    LynVal *req = lyn_obj();
    lyn_obj_set_str(req, "method", "GET");
    lyn_obj_set_str(req, "path", "/");
    lyn_obj_set(req, "query", lyn_obj());
    lyn_obj_set(req, "headers", lyn_obj());
    LynReqCtx rc;
    lyn_req_init(&rc, d, req);
    rc.dev = false;      /* no reloading: Studio draws it again */
    rc.inline_js = true; /* its frame has an origin of its own, which gets no files from this server */
    char *body = index ? lyn_render_page(&rc, index, NULL, "") : lyn_strdup("<p>The demo has no page.</p>");
    bool threw = rc.threw; /* (what it said is on stderr) */
    char *doc = threw ? lyn_strdup("") : lyn_render_document(&rc, body);
    bool ok = true;
    for (size_t at = 0, n = strlen(doc); ok && at < n;) {
        ssize_t w = write(page, doc + at, n - at);
        if (w > 0) at += (size_t)w; else ok = w < 0 && errno == EINTR;
    }
    free(body);
    free(doc);
    lyn_req_free(&rc);
    lyn_free(req);
    lyn_app_free(d);
    return threw ? DEMO_THREW : ok ? 0 : 1;
}

/* The memory a process uses, in bytes; 0: not known */
static int64_t memory_of(pid_t pid) {
#if defined(__APPLE__)
    struct rusage_info_v0 u;
    return proc_pid_rusage(pid, RUSAGE_INFO_V0, (rusage_info_t *)&u) == 0 ? (int64_t)u.ri_phys_footprint : 0;
#else
    char p[64];
    snprintf(p, sizeof(p), "/proc/%ld/statm", (long)pid);
    FILE *f = fopen(p, "r");
    long all = 0, resident = 0;
    int got = f ? fscanf(f, "%ld %ld", &all, &resident) : 0;
    if (f) fclose(f);
    return got == 2 ? (int64_t)resident * sysconf(_SC_PAGESIZE) : 0;
#endif
}

static bool has_ended(pid_t pid) {
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    return waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) != 0 || info.si_pid == pid;
}

/* What the process gets of this one's environment: what cobc and the C compiler need, nothing of the app's */
static bool demo_may_have(const char *entry) {
    static const char *const GIVE[] = {"PATH", "LANG", "LC_ALL", "LC_CTYPE", "TZ", "COBC", "CC", "SDKROOT", "DEVELOPER_DIR", "LD_LIBRARY_PATH",
                                       "DYLD_LIBRARY_PATH", "LIBRARY_PATH", "CPATH", "C_INCLUDE_PATH", NULL};
    const char *eq = strchr(entry, '=');
    if (!eq) return false;
    size_t n = (size_t)(eq - entry);
    if (n > 4 && strncmp(entry, "COB_", 4) == 0) return true; /* GnuCOBOL's own: COB_CONFIG_DIR, COB_COPY_DIR, COB_CFLAGS... */
    for (int i = 0; GIVE[i]; i++)
        if (strlen(GIVE[i]) == n && strncmp(entry, GIVE[i], n) == 0) return true;
    return false;
}

/* 0 and the page in out, or why not: DEMO_*, or how the program ended; what it said is in says */
static int run_apart(const char *dir, LynBuf *out, LynBuf *says) {
    char self[PATH_MAX], tmp[PATH_MAX];
    int o[2], e[2];
    if (!lyn_own_path(self, sizeof(self))) { lynbuf_puts(says, LYN_TOOL " doesn't find itself\n"); return DEMO_ENDED; }
    /* a home and a temporary folder of its own: ~/.ssh, ~/.netrc and what others keep there aren't where it looks */
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s/tmp", dir) >= sizeof(tmp) || !lyn_delete_tree(tmp) || !lyn_mkdir_p(tmp)) return DEMO_ENDED;
    if (pipe(o) != 0) return DEMO_ENDED;
    if (pipe(e) != 0) { close(o[0]); close(o[1]); return DEMO_ENDED; }
    size_t n = 0, cap = 8;
    for (char **v = environ; v && *v; v++) cap++;
    char **envp = (char **)calloc(cap, sizeof(char *));
    for (char **v = environ; v && *v; v++) if (demo_may_have(*v)) envp[n++] = lyn_strdup(*v);
    for (int i = 0; i < 2; i++) {
        size_t room = strlen(tmp) + 8;
        envp[n] = (char *)malloc(room);
        snprintf(envp[n++], room, "%s=%s", i ? "TMPDIR" : "HOME", tmp);
    }
    envp[n] = NULL;
    char *const argv[] = {LYN_TOOL, "studio:demo", (char *)dir, NULL};
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0); /* it and what it starts are stopped together */
        dup2(o[1], STDOUT_FILENO);
        dup2(e[1], STDERR_FILENO);
        int null = open("/dev/null", O_RDONLY); /* (ACCEPT reads nothing) */
        if (null >= 0) dup2(null, STDIN_FILENO);
        lyn_close_rest(3);
        if (chdir(tmp) == 0) execve(self, argv, envp);
        _exit(127);
    }
    if (pid > 0) setpgid(pid, pid); /* (whoever of the two is first) */
    close(o[1]);
    close(e[1]);
    while (n) free(envp[--n]);
    free(envp);
    struct pollfd fds[2] = {{.fd = o[0], .events = POLLIN}, {.fd = e[0], .events = POLLIN}};
    LynBuf *into[2] = {out, says};
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    time_t until = now.tv_sec + DEMO_SECONDS;
    bool large = false, heavy = false, stop = pid < 0 || !demo_runs(pid);
    while (!stop && (fds[0].fd >= 0 || fds[1].fd >= 0)) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (now.tv_sec >= until) { stop = true; break; }
        if (memory_of(pid) > DEMO_MEMORY) { stop = heavy = true; break; }
        bool ended = has_ended(pid);
        int more = poll(fds, 2, ended ? 0 : 100);
        if ((more < 0 && errno != EINTR) || (ended && more == 0)) break; /* (a program it left behind may still have the pipes) */
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0 || !fds[i].revents) continue;
            char buf[8192];
            ssize_t got = read(fds[i].fd, buf, sizeof(buf));
            if (got > 0) { if (into[i]->len + (size_t)got <= DEMO_MAX) lynbuf_append(into[i], buf, (size_t)got); else stop = large = true; }
            else if (got == 0 || errno != EINTR) fds[i].fd = -1;
        }
    }
    close(o[0]);
    close(e[0]);
    if (pid < 0) return DEMO_ENDED;
    int st = 0;
    for (int i = 0; !stop && i < 20 && !has_ended(pid); i++) { /* its page is out: it ends in a moment */
        struct timespec t = {0, 50000000L};
        nanosleep(&t, NULL);
    }
    kill(-pid, SIGKILL); /* also what it left behind */
    bool over = !demo_runs(0);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    lyn_delete_tree(tmp);
    if (over) return DEMO_STOPPED;
    if (stop) return heavy ? DEMO_HEAVY : large ? DEMO_LARGE : DEMO_SLOW;
    return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM ? DEMO_SLOW : DEMO_ENDED;
}

/* Deletes the demos nobody has looked at for a day: one is made again when it is opened */
static void clean_demos(const char *all, const char *but) {
    DIR *d = opendir(all);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        char p[PATH_MAX];
        struct stat st;
        if (strncmp(de->d_name, "StudioDemo", 10) != 0 || strcmp(de->d_name, but) == 0) continue;
        if ((size_t)snprintf(p, sizeof(p), "%s/%s", all, de->d_name) < sizeof(p) && lstat(p, &st) == 0 && time(NULL) - st.st_mtime > DEMO_KEPT) lyn_delete_tree(p);
    }
    closedir(d);
}

/* What the browser is told about everything ui/remote/demo answers: another's code runs in an origin of its own, where it
 * reaches neither Studio nor the app, also when its address is opened outside of Studio's frame. And the frame may show it. */
static void demo_headers(LynHttpResponse *resp) {
    lyn_obj_set_str(resp->headers, "Content-Security-Policy", "sandbox allow-scripts; frame-ancestors 'self'; form-action 'none'; base-uri 'none'");
    lyn_obj_set_str(resp->headers, "X-Frame-Options", "SAMEORIGIN");
    lyn_obj_set_str(resp->headers, "Referrer-Policy", "no-referrer");
    lyn_obj_set_str(resp->headers, "X-Content-Type-Options", "nosniff");
    lyn_obj_set_str(resp->headers, "Cache-Control", "no-store");
}

/* Whoever waits for a turn or has it doesn't hold the app's lock. false: no turn within half a minute. */
static bool demo_turn(bool *let_go) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += DEMO_WAITS;
    *let_go = lyn_cobol_let_go();
    pthread_mutex_lock(&g_demo_mu);
    while (g_demo_busy && pthread_cond_timedwait(&g_demo_free, &g_demo_mu, &until) == 0) { }
    bool mine = !g_demo_busy;
    if (mine) g_demo_busy = true;
    pthread_mutex_unlock(&g_demo_mu);
    if (!mine && *let_go) lyn_cobol_lock();
    return mine;
}

static void demo_done(bool let_go) {
    pthread_mutex_lock(&g_demo_mu);
    g_demo_busy = false;
    pthread_cond_signal(&g_demo_free);
    pthread_mutex_unlock(&g_demo_mu);
    if (let_go) lyn_cobol_lock();
}

/* The component and its demo page, compiled as an app of their own (in .lyn-cache/studio-demos/) and drawn; the
 * page runs in Studio's frame. */
static void run_demo(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const LynVal *q = lyn_obj_get(rc->req, "query");
    char repo[256], branch[256], err[600] = "";
    repo_branch(q, repo, sizeof(repo), branch, sizeof(branch));
    char *file = field(q, "file"), *demo = field(q, "demo");
    const char *text_err = NULL;
    if (!*file || !*demo) text_err = "Both file and demo parameters are required";
    else if (!valid_repo(repo) || !valid_branch(branch)) text_err = "Invalid repository or branch";
    if (text_err) {
        lyn_http_resp_set_body(resp, 400, "text/plain; charset=utf-8", text_err, strlen(text_err));
        free(file); free(demo);
        return;
    }
    LynVal *cp = remote_preview(file, repo, branch, err, sizeof(err));
    /* the demo from the commit the component is from */
    const char *commit = cp ? lyn_obj_get_str(cp, "commit", "") : "";
    LynVal *dp = cp ? remote_preview(demo, repo, is_sha(commit) ? commit : branch, err, sizeof(err)) : NULL;
    if (!cp || !dp) {
        lyn_http_resp_set_body(resp, 500, "text/plain; charset=utf-8", err, strlen(err));
        lyn_free(cp); lyn_free(dp); free(file); free(demo);
        return;
    }
    char key[1200], hex[65], ns[64], dir[PATH_MAX], p[PATH_MAX];
    snprintf(key, sizeof(key), "%s@%s:%s:%s:%s:%s", repo, branch, file, demo, lyn_obj_get_str(cp, "sha256", ""), lyn_obj_get_str(dp, "sha256", ""));
    lyn_sha256_hex((const uint8_t *)key, strlen(key), hex);
    snprintf(ns, sizeof(ns), "StudioDemo%.12s", hex);
    bool let_go = false;
    if (!demo_turn(&let_go)) {
        const char *m = "Other demos are still being made: open this one again in a moment.";
        lyn_http_resp_set_body(resp, 503, "text/plain; charset=utf-8", m, strlen(m));
        lyn_free(cp); lyn_free(dp); free(file); free(demo);
        return;
    }
    char *cache = realpath(app->paths->cache, NULL); /* the process works in a folder of its own */
    snprintf(dir, sizeof(dir), "%s/studio-demos", cache ? cache : app->paths->cache);
    clean_demos(dir, ns);
    snprintf(dir, sizeof(dir), "%s/studio-demos/%s", cache ? cache : app->paths->cache, ns);
    free(cache);
    char comp_ns[96], page_ns[96];
    snprintf(comp_ns, sizeof(comp_ns), "%s.Components", ns);
    snprintf(page_ns, sizeof(page_ns), "%s.Pages", ns);
    char *comp_src = with_namespace(lyn_obj_get_str(cp, "source", ""), comp_ns), *page_raw = with_namespace(lyn_obj_get_str(dp, "source", ""), page_ns);
    /* the demo uses the component's namespace instead of the one it was written for */
    LynBuf page_src;
    lynbuf_init(&page_src);
    lynbuf_puts(&page_src, "");
    for (const char *line = page_raw; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line + 1) : strlen(line);
        const char *at = line;
        while (at < line + len && (*at == ' ' || *at == '\t')) at++;
        if (strncmp(at, "*> @Use(", 8) == 0) lynbuf_appendf(&page_src, "*> @Use(\"%s\")\n", comp_ns);
        else lynbuf_append(&page_src, line, len);
        line += len;
    }
    free(page_raw);
    char stem[128];
    stem_of(file, stem, sizeof(stem));
    bool ok = safe_name(stem);
    snprintf(p, sizeof(p), "%s/ui/components", dir);
    ok = ok && lyn_mkdir_p(p);
    size_t el = lyn_ext_len(file);
    snprintf(p, sizeof(p), "%s/ui/components/%s%s", dir, stem, el ? file + strlen(file) - el : LYN_EXT); /* its errors say the file's own name */
    ok = ok && lyn_write_file_atomic(p, comp_src, strlen(comp_src), 0644);
    snprintf(p, sizeof(p), "%s/ui/pages", dir);
    ok = ok && lyn_mkdir_p(p);
    snprintf(p, sizeof(p), "%s/ui/pages/Index" LYN_EXT, dir);
    ok = ok && lyn_write_file_atomic(p, page_src.data, page_src.len, 0644);
    snprintf(p, sizeof(p), "%s/lyn.json", dir);
    ok = ok && lyn_write_file_atomic(p, "{\"name\": \"Demo\", \"sources\": [\"ui\"]}\n", 37, 0644);
    snprintf(p, sizeof(p), "%s/.env", dir);
    if (ok && access(p, F_OK) != 0) {
        char *k = lyn_random_hex(32), env[128];
        snprintf(env, sizeof(env), "APP_ENV=development\nAPP_KEY=%s\n", k);
        ok = lyn_write_file_atomic(p, env, strlen(env), 0600);
        free(k);
    }
    free(comp_src);
    lynbuf_free(&page_src);
    lyn_free(cp);
    lyn_free(dp);
    free(file);
    free(demo);
    LynBuf doc, says;
    lynbuf_init(&doc);
    lynbuf_init(&says);
    int code = ok ? run_apart(dir, &doc, &says) : 0;
    if (ok && code == 0 && !doc.len) code = DEMO_ENDED; /* STOP RUN, or an end of its own before the page */
    demo_done(let_go);
    if (!ok) { const char *m = "The demo can't be written to the cache folder"; lyn_http_resp_set_body(resp, 500, "text/plain; charset=utf-8", m, strlen(m)); return; }
    if (code != 0) {
        const char *why = code == DEMO_BROKEN ? "The demo doesn't compile:\n" : code == DEMO_THREW ? "The demo stopped with an error:\n" : code == DEMO_OPEN ? "The demo wasn't run: it can't be kept from the network, files and other programs here.\n" : code == DEMO_SLOW ? "The demo took too long: it was stopped.\n" : code == DEMO_LARGE ? "The demo printed more than 4 MB: it was stopped.\n"
                        : code == DEMO_HEAVY ? "The demo used more than 512 MB of memory: it was stopped.\n"
                        : code == DEMO_STOPPED ? "The server stopped or started again meanwhile: open the demo again.\n" : "The demo ended before its page was done.\n";
        LynBuf m;
        lynbuf_init(&m);
        lynbuf_puts(&m, why);
        lynbuf_append(&m, says.data ? says.data : "", says.len < 8000 ? says.len : 8000);
        lyn_http_resp_set_body(resp, 500, "text/plain; charset=utf-8", m.data, m.len);
        lynbuf_free(&m); lynbuf_free(&doc); lynbuf_free(&says);
        return;
    }
    /* some room inside the frame */
    const char *page = doc.data ? doc.data : "", *at = strstr(page, "<body>");
    LynBuf out;
    lynbuf_init(&out);
    if (at) {
        lynbuf_append(&out, page, (size_t)(at - page));
        lynbuf_puts(&out, "<body style=\"margin:0;padding:16px;background:#f8fafc;font-family:ui-sans-serif,system-ui,sans-serif\">");
        lynbuf_puts(&out, at + 6);
    } else lynbuf_puts(&out, page);
    lynbuf_free(&doc);
    lynbuf_free(&says);
    lyn_http_resp_set_body(resp, 200, "text/html; charset=utf-8", out.data, out.len);
    lynbuf_free(&out);
}

static void api_demo(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    demo_headers(resp);
    run_demo(app, rc, resp);
}

void lyn_studio_ui(LynApp *app, LynReqCtx *rc, const char *a, LynHttpResponse *resp) {
    if (!app->paths) { fail(app, resp, 500, "The project's folders aren't known"); return; }
    if (strcmp(a, "ui/catalog") == 0) api_catalog(app, resp);
    else if (strcmp(a, "ui/add") == 0) api_add(app, rc, resp);
    else if (strcmp(a, "ui/export") == 0) api_export(app, rc, resp);
    else if (strcmp(a, "ui/install") == 0) api_install(app, rc, resp);
    else if (strcmp(a, "ui/crud") == 0) api_crud(app, rc, resp);
    else if (strcmp(a, "ui/remote") == 0) api_remote(app, rc, resp);
    else if (strcmp(a, "ui/remote/preview") == 0) api_preview(app, rc, resp);
    else if (strcmp(a, "ui/remote/install") == 0) api_remote_install(app, rc, resp);
    else if (strcmp(a, "ui/remote/demo") == 0) api_demo(app, rc, resp);
    else fail(app, resp, 404, "Unknown studio endpoint");
}
