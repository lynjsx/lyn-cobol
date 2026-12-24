#define _POSIX_C_SOURCE 200809L
#include "lyn_project.h"
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"
#include "lyn_crypto.h"
#include "lyn_lang.h"
#include "lyn_runtime_files.h"

#include <libcob.h>
#include <pthread.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

size_t lyn_ext_len(const char *path) {
    static const char *const E[] = {LYN_EXT, LYN_EXT_2, NULL};
    const char *base = path && strrchr(path, '/') ? strrchr(path, '/') + 1 : path ? path : "";
    size_t n = strlen(base);
    for (int i = 0; E[i]; i++) {
        size_t e = strlen(E[i]);
        if (n > e && strcmp(base + n - e, E[i]) == 0) return e;
    }
    return 0;
}

const char *lyn_ext_named(const char *name) { return !name ? NULL : !strcmp(name, &LYN_EXT[1]) ? LYN_EXT : !strcmp(name, &LYN_EXT_2[1]) ? LYN_EXT_2 : NULL; }

bool lyn_source_target(const char *dir, const char *name, const char *ext, char *out, size_t cap, bool *fits) {
    const char *const TRY[] = {LYN_EXT, LYN_EXT_2, ext};
    struct stat st;
    bool ok = true, there = false;
    for (int i = 0; i < 3 && ok && !there; i++) {
        ok = (size_t)snprintf(out, cap, "%s/%s%s", dir, name, TRY[i]) < cap;
        there = ok && i < 2 && lstat(out, &st) == 0;
    }
    if (fits) *fits = ok;
    return there;
}

void lyn_source_files(const char *dir, LynVal *out_paths) {
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        if (lstat(full, &st) != 0) continue; /* a link to a folder could lead back here */
        if (S_ISLNK(st.st_mode) && (stat(full, &st) != 0 || S_ISDIR(st.st_mode))) continue;
        if (S_ISDIR(st.st_mode)) {
            if (strcmp(de->d_name, "node_modules") == 0 || strcmp(de->d_name, ".lyn-cache") == 0) continue;
            lyn_source_files(full, out_paths);
        } else if (S_ISREG(st.st_mode)) {
            if (lyn_ext_len(de->d_name)) lyn_arr_push(out_paths, lyn_str(full));
        }
    }
    closedir(dp);
}


/* ================= Where the parts of a project are ================= */

static bool is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

/* lyn.json's path value: relative to the project, or absolute */
static void project_path(const char *root, const char *v, char *out, size_t cap) {
    if (*v == '/') snprintf(out, cap, "%s", v);
    else {
        while (v[0] == '.' && v[1] == '/') v += 2;
        snprintf(out, cap, "%s/%s", root, v);
    }
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = '\0';
}

static bool g_quiet;
void lyn_paths_quiet(void) { g_quiet = true; }

/* Once per process for each project and message */
static void notice_once(const char *root, const char *msg) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static LynVal *seen = NULL;
    if (g_quiet) return;
    char key[4400];
    snprintf(key, sizeof(key), "%s|%s", root, msg);
    pthread_mutex_lock(&mu);
    if (!seen) seen = lyn_obj();
    bool first = !lyn_obj_has(seen, key);
    if (first) lyn_obj_set_bool(seen, key, true);
    pthread_mutex_unlock(&mu);
    if (first) fprintf(stderr, "[lyn] %s\n", msg);
}

/* A cookie's name: letters, digits and - _ . (no ; = or space, which would break the header) */
bool lyn_cookie_name_ok(const char *name) {
    if (!name || !*name || strlen(name) > 64) return false;
    for (const char *c = name; *c; c++) if (!isalnum((unsigned char)*c) && !strchr("-_.", *c)) return false;
    return true;
}

LynVal *lyn_config_problems(const LynVal *config) {
    enum { TEXT, PATH, SOURCES, PAGES, NAV, PORT, COOKIE, OBJECT, EXT };
    static const struct { const char *key, *what; int kind; } K[] = {
        {"name", "the app's name, a string", TEXT},
        {"sources", "a list of folders", SOURCES},
        {"pages", "a folder path, or false for none", PAGES},
        {"components", "the path of a folder", PATH},
        {"extension", "\"lyncb\" or \"lcob\"", EXT},
        {"public", "the path of a folder", PATH},
        {"cache", "the path of a folder", PATH},
        {"database", "the path of a SQLite file, or \":memory:\"", PATH},
        {"migrations", "the path of a folder", PATH},
        {"navigation", "\"spa\" or \"mpa\"", NAV},
        {"port", "a port number (0-65535)", PORT},
        {"lang", "a language, such as \"en\"", TEXT},
        {"sessionCookie", "the name of a cookie (letters, digits, - _ .)", COOKIE},
        {"auth", "an object: {\"table\": \"users\"}", OBJECT},
        {"admin", "an object: {\"title\", \"ability\", \"groups\"}", OBJECT},
    };
    LynVal *out = lyn_arr();
    for (size_t i = 0; config && config->type == LYN_OBJ && i < sizeof(K) / sizeof(K[0]); i++) {
        const LynVal *v = lyn_obj_get(config, K[i].key);
        if (!v || v->type == LYN_NULL) continue; /* null: not there */
        bool text = v->type == LYN_STR && strlen(v->u.s.ptr) == v->u.s.len && v->u.s.ptr[strspn(v->u.s.ptr, " \t\r\n")];
        bool ok = text;
        if (K[i].kind == SOURCES) {
            ok = text || v->type == LYN_OBJ || (v->type == LYN_ARR && v->u.a.len);
            for (size_t k = 0; v->type == LYN_ARR && k < v->u.a.len; k++)
                ok = ok && v->u.a.items[k]->type == LYN_STR && v->u.a.items[k]->u.s.len && strlen(v->u.a.items[k]->u.s.ptr) == v->u.a.items[k]->u.s.len;
        } else if (K[i].kind == PAGES) ok = text || (v->type == LYN_BOOL && !v->u.b);
        else if (K[i].kind == NAV) ok = text && (strcmp(v->u.s.ptr, "spa") == 0 || strcmp(v->u.s.ptr, "mpa") == 0 || strcmp(v->u.s.ptr, "ssr") == 0);
        else if (K[i].kind == PORT) ok = v->type == LYN_INT && v->u.i >= 0 && v->u.i <= 65535;
        else if (K[i].kind == COOKIE) ok = text && lyn_cookie_name_ok(v->u.s.ptr);
        else if (K[i].kind == OBJECT) ok = v->type == LYN_OBJ;
        else if (K[i].kind == EXT) ok = text && lyn_ext_named(v->u.s.ptr);
        if (ok) continue;
        LynVal *pr = lyn_obj();
        char msg[160];
        snprintf(msg, sizeof(msg), "\"%s\" is %s", K[i].key, K[i].what);
        lyn_obj_set_str(pr, "key", K[i].key);
        lyn_obj_set_str(pr, "message", msg);
        lyn_arr_push(out, pr);
    }
    return out;
}

/* Says once what is wrong in lyn.json: "<path>: "pages" is ...; "cache" is ... (the default is used)" */
static void report_config_problems(const char *root, const LynVal *problems) {
    if (!lyn_arr_len(problems)) return;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s/lyn.json: ", root);
    for (size_t i = 0; i < lyn_arr_len(problems); i++)
        lynbuf_appendf(&b, "%s%s", i ? "; " : "", lyn_obj_get_str(lyn_arr_get(problems, i), "message", ""));
    lynbuf_puts(&b, " (the default is used)");
    notice_once(root, b.data);
    lynbuf_free(&b);
}

void lyn_paths_resolve(const char *root, const LynVal *config, LynPaths *p, bool notices) {
    memset(p, 0, sizeof(*p));
    snprintf(p->root, sizeof(p->root), "%s", root);
    LynVal *own = NULL;
    if (!config) {
        char jp[PATH_MAX];
        snprintf(jp, sizeof(jp), "%s/lyn.json", root);
        char *raw = lyn_read_file_alloc(jp, NULL);
        own = raw ? lyn_json_parse(raw, NULL, 0) : NULL;
        free(raw);
        config = own && own->type == LYN_OBJ ? own : NULL;
    }
    char tmp[PATH_MAX];

    /* sources: a list of folders, or {"folder": "namespace"} (COBOL files name their namespace with @Namespace) */
    const LynVal *src = lyn_obj_get(config, "sources");
    if (src && src->type == LYN_ARR) {
        for (size_t i = 0; i < lyn_arr_len(src) && p->nsources < LYN_MAX_SOURCES; i++)
            if (*lyn_as_str(lyn_arr_get(src, i), "")) project_path(root, lyn_as_str(lyn_arr_get(src, i), ""), p->sources[p->nsources++], sizeof(p->sources[0]));
    } else if (src && src->type == LYN_OBJ) {
        for (size_t i = 0; i < src->u.o.len && p->nsources < LYN_MAX_SOURCES; i++)
            project_path(root, src->u.o.entries[i].key, p->sources[p->nsources++], sizeof(p->sources[0]));
    } else if (src && src->type == LYN_STR && *src->u.s.ptr) {
        project_path(root, src->u.s.ptr, p->sources[p->nsources++], sizeof(p->sources[0]));
    }
    if (!p->nsources) {
        char ui[PATH_MAX], old[PATH_MAX];
        snprintf(ui, sizeof(ui), "%s/ui", root);
        snprintf(old, sizeof(old), "%s/src", root);
        if (!is_dir(ui) && is_dir(old)) {
            snprintf(p->sources[0], sizeof(p->sources[0]), "%s", old);
            if (notices) notice_once(root, "src/ is now ui/: rename the folder (git mv src ui), or keep it with \"sources\": [\"src\"] in lyn.json");
        } else snprintf(p->sources[0], sizeof(p->sources[0]), "%s", ui);
        p->nsources = 1;
    }

    const LynVal *pages = lyn_obj_get(config, "pages");
    if (pages && pages->type == LYN_BOOL && !pages->u.b) p->pages[0] = '\0';
    else if (pages && pages->type == LYN_STR && *pages->u.s.ptr) project_path(root, pages->u.s.ptr, p->pages, sizeof(p->pages));
    else {
        snprintf(p->pages, sizeof(p->pages), "%s/pages", p->sources[0]);
        snprintf(tmp, sizeof(tmp), "%s/Pages", p->sources[0]);
        if (!is_dir(p->pages) && is_dir(tmp)) snprintf(p->pages, sizeof(p->pages), "%s", tmp);
    }
    const char *v = lyn_obj_get_str(config, "components", "");
    if (*v) project_path(root, v, p->components, sizeof(p->components));
    else {
        snprintf(p->components, sizeof(p->components), "%s/components", p->sources[0]);
        snprintf(tmp, sizeof(tmp), "%s/Components", p->sources[0]);
        if (!is_dir(p->components) && is_dir(tmp)) snprintf(p->components, sizeof(p->components), "%s", tmp);
    }
    project_path(root, *(v = lyn_obj_get_str(config, "public", "")) ? v : "public", p->public_dir, sizeof(p->public_dir));
    project_path(root, *(v = lyn_obj_get_str(config, "cache", "")) ? v : ".lyn-cache", p->cache, sizeof(p->cache));
    project_path(root, *(v = lyn_obj_get_str(config, "migrations", "")) ? v : "database/migrations", p->migrations, sizeof(p->migrations));
    v = lyn_obj_get_str(config, "database", "");
    if (*v && strcmp(v, ":memory:") != 0) project_path(root, v, p->database, sizeof(p->database));
    const char *ext = lyn_ext_named(lyn_obj_get_str(config, "extension", ""));
    snprintf(p->ext, sizeof(p->ext), "%s", ext ? ext : LYN_EXT);
    v = lyn_obj_get_str(config, "navigation", "mpa");
    if (strcmp(v, "ssr") == 0) v = "mpa";
    snprintf(p->navigation, sizeof(p->navigation), "%s", strcmp(v, "spa") == 0 ? "spa" : "mpa");
    /* a number from 0 to 65535; anything else (a string, a list, 70000) is as if there were none */
    const LynVal *pv = lyn_obj_get(config, "port");
    int64_t port = pv && pv->type == LYN_INT ? pv->u.i : 8080;
    p->port = port >= 0 && port <= 65535 ? (int)port : 8080;

    /* What the app writes as it runs: storage/ and the cache folder. A project of the old layout (a data/ folder, or
     * its database in data/) keeps data/storage, data/cache and data/mail.log, so that it works as it did */
    snprintf(tmp, sizeof(tmp), "%s/data", root);
    size_t tl = strlen(tmp);
    bool old = is_dir(tmp) || (strncmp(p->database, tmp, tl) == 0 && p->database[tl] == '/');
    if (old) {
        snprintf(p->storage, sizeof(p->storage), "%s/data/storage", root);
        snprintf(p->file_cache, sizeof(p->file_cache), "%s/data/cache", root);
        snprintf(p->mail_log, sizeof(p->mail_log), "%s/data/mail.log", root);
        if (notices) notice_once(root, "data/ is now database/ (the database), storage/ (files the app writes) and .lyn-cache/ (file cache, mail.log): move them; data/ is used while it is there");
    } else {
        snprintf(p->storage, sizeof(p->storage), "%s/storage", root);
        snprintf(p->file_cache, sizeof(p->file_cache), "%s/data", p->cache);
        snprintf(p->mail_log, sizeof(p->mail_log), "%s/mail.log", p->cache);
    }
    lyn_free(own);
}

const char *lyn_paths_rel(const LynPaths *p, const char *abs_path) {
    if (!p || !abs_path) return abs_path ? abs_path : "";
    size_t rl = strlen(p->root);
    while (rl > 1 && p->root[rl - 1] == '/') rl--;
    return strncmp(abs_path, p->root, rl) == 0 && abs_path[rl] == '/' ? abs_path + rl + 1 : abs_path;
}

static int cmp_str_ptr(const void *a, const void *b) {
    const LynVal *va = *(const LynVal *const *)a;
    const LynVal *vb = *(const LynVal *const *)b;
    return strcmp(lyn_as_str(va, ""), lyn_as_str(vb, ""));
}

static void file_to_route(const char *pages_dir, const char *filepath, char *out, size_t cap) {
    size_t plen = strlen(pages_dir);
    const char *rel = filepath + plen;
    while (*rel == '/') rel++;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", rel);
    size_t bl = strlen(buf);
    buf[bl - lyn_ext_len(buf)] = '\0';

    LynBuf rb; lynbuf_init(&rb);
    char *p = buf;
    while (p && *p) {
        char *sl = strchr(p, '/');
        if (sl) *sl = '\0';
        if (lyn_strcasecmp(p, "index") != 0) {
            lynbuf_putc(&rb, '/');
            if (p[0] == '[') lynbuf_puts(&rb, p);
            else for (char *q = p; *q; q++) lynbuf_putc(&rb, (char)tolower((unsigned char)*q));
        }
        p = sl ? sl + 1 : NULL;
    }
    if (rb.len == 0) lynbuf_putc(&rb, '/');
    snprintf(out, cap, "%s", rb.data);
    lynbuf_free(&rb);
}

static bool route_is_dynamic(const char *path) {
    return strchr(path, ':') != NULL || strchr(path, '[') != NULL || strchr(path, '{') != NULL;
}

static int route_priority_cmp(const void *a, const void *b) {
    const LynVal *ra = *(const LynVal *const *)a;
    const LynVal *rb = *(const LynVal *const *)b;
    const char *pa = lyn_obj_get_str(ra, "path", "");
    const char *pb = lyn_obj_get_str(rb, "path", "");
    bool da = route_is_dynamic(pa), db = route_is_dynamic(pb);
    if (da != db) return da ? 1 : -1;
    return strcmp(pa, pb);
}

static char *mask_message(const void *env, const char *text) { return lyn_mask_message((const LynEnv *)env, text); }

static void db_table_live_hook(const char *table, bool is_write, void *ud) {
    LynApp *app = (LynApp *)ud;
    if (is_write && app) {
        char ch[96];
        snprintf(ch, sizeof(ch), "table:%s", table);
        LynVal *ev = lyn_obj();
        lyn_obj_set_str(ev, "table", table);
        lyn_live_emit(&app->live, ch, ev);
        lyn_free(ev);
    }
}

/* The entry of a compiled program, by the name in the generated source; found once, then remembered */
void *lyn_app_find_cobol_fn(const LynApp *app, const char *prog_id) {
    if (!app || !app->cobol_dl || !prog_id || !*prog_id) return NULL;
    for (size_t i = 0; i < app->cobol_sym_count; i++)
        if (strcmp(app->cobol_syms[i].name, prog_id) == 0) return app->cobol_syms[i].fn;
    char mangled[256];
    lyn_mangle_program_id(prog_id, mangled, sizeof(mangled));
    void *sym = dlsym(app->cobol_dl, mangled);
    if (!sym) { /* cobc keeps the case of the source */
        for (char *p = mangled; *p; p++) *p = (char)toupper((unsigned char)*p);
        sym = dlsym(app->cobol_dl, mangled);
    }
    if (!sym) return NULL;
    LynApp *w = (LynApp *)app; /* a memory of what was found, under the COBOL lock */
    w->cobol_syms = (LynCobSym *)realloc(w->cobol_syms, (w->cobol_sym_count + 1) * sizeof(LynCobSym));
    w->cobol_syms[w->cobol_sym_count].name = lyn_strdup(prog_id);
    w->cobol_syms[w->cobol_sym_count++].fn = sym;
    return sym;
}

/* The generated files are .lyn-cache/gen/<index>_<name>.cob: that index is the file's place in app->files */
const LynVal *lyn_app_source_line(const LynApp *app, const char *cob, int64_t line) {
    const char *name = app && cob ? strrchr(cob, '/') : NULL;
    if (!name || name - cob < 4 || strncmp(name - 4, "/gen", 4) != 0) return NULL;
    char *end;
    long i = strtol(name + 1, &end, 10);
    return end > name + 1 && *end == '_' && i >= 0 && (size_t)i < app->file_count && line > 0 ? lyn_arr_get(app->files[i]->line_map, (size_t)line - 1) : NULL;
}

static void add_error(LynVal *errors, const char *code, const char *file, int64_t line, const char *msg) {
    if (!errors) return;
    LynVal *e = lyn_obj();
    lyn_obj_set_str(e, "code", code);
    if (file && *file) { lyn_obj_set_str(e, "file", file); lyn_obj_set_int(e, "line", line); }
    lyn_obj_set_str(e, "message", msg);
    lyn_arr_push(errors, e);
}

#if defined(__APPLE__)
#define LIB_EXT "dylib"
static const char *const LIB_FLAGS[] = {"-Q", "-undefined dynamic_lookup", NULL};
#else
#define LIB_EXT "so"
static const char *const LIB_FLAGS[] = {"-Q", "-Wl,-Bsymbolic", NULL};
#endif
/* An index outside a table stops a program otherwise: here it is an error the app reports */
static const char *const COBC_FLAGS[] = {"-b", "-free", "-fstatic-call", "-fec=EC-BOUND",
#if !defined(__LIBCOB_RELEASE) || __LIBCOB_RELEASE < 30200
    /* before 3.2, cobc forgets this header when only a later program of a file calculates */
    "-A", "-include gmp.h",
#endif
    NULL};

/* app_v3_<16 hex digits>.so: the folder may be one of the app's own, or others may use it too */
static bool a_library(const char *name) {
    if (strncmp(name, "app_", 4) != 0) return false;
    name += 4;
    if (*name == 'v') { name += 1 + strspn(name + 1, "0123456789"); if (*name++ != '_') return false; }
    return strspn(name, "0123456789abcdef") == 16 && strcmp(name + 16, "." LIB_EXT) == 0;
}

/* Files of earlier versions of the app; another server may have just written one, so young ones stay */
static void drop_old(const char *dir, const char *keep) {
    DIR *dp = opendir(dir);
    struct dirent *de;
    while (dp && (de = readdir(dp)) != NULL) {
        char full[PATH_MAX];
        struct stat st;
        if (!a_library(de->d_name) || strstr(de->d_name, keep)) continue;
        if (snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) < (int)sizeof(full) && lstat(full, &st) == 0 &&
            time(NULL) - st.st_mtime > 600) (void)(S_ISDIR(st.st_mode) ? 0 : unlink(full));
    }
    if (dp) closedir(dp);
}

/* All generated .cob files in one shared library, made by cobc and kept in .lyn-cache/bin for the next start */
static bool build_library(LynApp *app, const char *const *cob, size_t n, const char *hash, char *out_path, size_t cap, LynVal *errors) {
    char dir[PATH_MAX], tmp[PATH_MAX], name[40];
    if (snprintf(dir, sizeof(dir), "%s/bin", app->paths->cache) >= (int)sizeof(dir) - 80) {
        add_error(errors, "PATH", NULL, 0, "The path of this folder is too long");
        return false;
    }
    lyn_mkdir_p(dir);
    snprintf(name, sizeof(name), "app_v3_%.16s", hash);
    snprintf(out_path, cap, "%.*s/%s." LIB_EXT, PATH_MAX - 80, dir, name);
    if (access(out_path, R_OK) == 0) return true;
    /* under another name first: a server that starts at the same moment never loads half a file */
    snprintf(tmp, sizeof(tmp), "%.*s/new_%d_%.16s." LIB_EXT, PATH_MAX - 80, dir, (int)getpid(), hash);
    char **argv = calloc(n + 16, sizeof(char *));
    size_t a = 0;
    argv[a++] = (char *)lyn_cobc();
    for (int i = 0; COBC_FLAGS[i]; i++) argv[a++] = (char *)COBC_FLAGS[i];
    for (int i = 0; LIB_FLAGS[i]; i++) argv[a++] = (char *)LIB_FLAGS[i];
    argv[a++] = "-o";
    argv[a++] = tmp;
    for (size_t i = 0; i < n; i++) argv[a++] = (char *)cob[i];
    LynBuf out;
    lynbuf_init(&out);
    lynbuf_puts(&out, "");
    bool ok = lyn_run_cobc(argv, &out);
    free(argv);
    if (ok && rename(tmp, out_path) != 0) { ok = false; lynbuf_appendf(&out, "cannot write %s", out_path); }
    if (!ok) { lyn_cobc_errors(out.data, app->files, cob, n, errors); unlink(tmp); }
    else drop_old(dir, name);
    lynbuf_free(&out);
    return ok;
}

static const char *first_arg(const LynVal *anns, const char *name, const char *fallback) {
    return lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_obj_get(anns, name), "_args"), 0), fallback);
}

/* The file that a component comes from, as the project shows it */
static const char *file_of(const LynApp *app, const char *component) {
    const LynCompileResult *r = app->files[lyn_obj_get_int(lyn_obj_get(app->components, component), "file_index", 0)];
    return lyn_paths_rel(app->paths, lyn_obj_get_str(lyn_arr_get(r->line_map, 0), "file", ""));
}

/* Do both take the same addresses: is one the other with other names between the brackets? /x/[id], /x/{slug} and /x/:nr do */
static bool same_addresses(const char *a, const char *b) {
    for (;;) {
        size_t n = strcspn(a, "/"), m = strcspn(b, "/");
        #define ANY(p, len) (((len) > 1 && (p)[0] == ':') || ((len) > 2 && (((p)[0] == '[' && (p)[(len) - 1] == ']') || ((p)[0] == '{' && (p)[(len) - 1] == '}'))))
        if (!(ANY(a, n) && ANY(b, m)) && (n != m || strncmp(a, b, n) != 0)) return false;
        #undef ANY
        a += n;
        b += m;
        if (!*a || !*b) return *a == *b;
        a++;
        b++;
    }
}

static void add_route(LynApp *app, LynVal *errors, const char *path, const LynVal *comp, const char *file) {
    const char *name = lyn_obj_get_str(comp, "name", "");
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        LynVal *r = lyn_arr_get(app->routes, i);
        const char *had = lyn_obj_get_str(r, "path", "");
        if (!same_addresses(had, path)) continue;
        char msg[PATH_MAX + 1600];
        snprintf(msg, sizeof(msg), "%s in %s already has the address %.500s", lyn_obj_get_str(r, "component", ""), file_of(app, lyn_obj_get_str(r, "component", "")), had);
        if (strcmp(had, path) != 0) snprintf(msg + strlen(msg), sizeof(msg) - strlen(msg), ", which takes everything that %.500s takes: only one of the two would ever answer", path);
        add_error(errors, "ROUTE", file, 1, msg);
        return;
    }
    LynVal *rt = lyn_obj();
    lyn_obj_set_str(rt, "path", path);
    lyn_obj_set_str(rt, "component", name);
    lyn_obj_set_str(rt, "file", file);
    lyn_arr_push(app->routes, rt);
}

static void register_functions(LynApp *app, const LynVal *ast, const char *file) {
    LynVal *fns = lyn_obj_get(ast, "functions");
    for (size_t j = 0; j < lyn_arr_len(fns); j++) {
        LynVal *fn = lyn_arr_get(fns, j), *anns = lyn_obj_get(fn, "annotations");
        const char *name = lyn_obj_get_str(fn, "name", "");
        LynVal *mine = lyn_clone(fn);
        lyn_obj_set_str(mine, "file", file);
        lyn_obj_set(app->functions, name, mine);
        if (lyn_obj_has(anns, "Admin")) {
            LynVal *ad = lyn_obj_get(anns, "Admin"), *item = lyn_obj();
            lyn_obj_set_str(item, "name", name);
            lyn_obj_set_str(item, "label", lyn_obj_get_str(ad, "title", lyn_obj_get_str(ad, "label", lyn_obj_get_str(fn, "short", name))));
            lyn_obj_set_str(item, "renderer", lyn_obj_get_str(ad, "renderer", "table"));
            lyn_obj_set_str(item, "group", lyn_obj_get_str(ad, "group", "General"));
            lyn_obj_set_str(item, "file", file);
            lyn_arr_push(app->admin_items, item);
        }
        if (lyn_obj_has(anns, "Scheduled")) lyn_schedule_add(&app->schedule, name, first_arg(anns, "Scheduled", ""));
        if (lyn_obj_has(anns, "Job")) lyn_obj_set_str(app->jobs, first_arg(anns, "Job", ""), name);
        if (lyn_obj_has(anns, "Service")) {
            LynVal *sv = lyn_obj();
            lyn_obj_set_str(sv, "name", name);
            lyn_obj_set_str(sv, "file", file);
            lyn_arr_push(app->services, sv);
        }
    }
}

/* src/pages/About.lyncb -> About */
static void file_stem(const char *file, char *stem, size_t cap) {
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    size_t bl = strlen(base);
    snprintf(stem, cap, "%.*s", (int)(bl - lyn_ext_len(base)), base);
}

/* The page of a file in src/pages: the program named like the file, else the last one without @Route.
 * *named: it is named like the file. comps: the components of the file, with short and annotations. */
static const LynVal *file_page(const LynVal *comps, const char *stem, bool *named) {
    const LynVal *page = NULL;
    for (size_t j = 0; j < lyn_arr_len(comps); j++) {
        const LynVal *c = lyn_arr_get(comps, j);
        if (lyn_obj_has(lyn_obj_get(c, "annotations"), "Route")) continue;
        if (!page || lyn_strcasecmp(lyn_obj_get_str(page, "short", ""), stem) != 0) page = c;
    }
    *named = page && lyn_strcasecmp(lyn_obj_get_str(page, "short", ""), stem) == 0;
    return page;
}

static bool any_route(const LynVal *comps) {
    for (size_t j = 0; j < lyn_arr_len(comps); j++) if (lyn_obj_has(lyn_obj_get(lyn_arr_get(comps, j), "annotations"), "Route")) return true;
    return false;
}

/* The layout and the page for unknown addresses: Layout.lyncb and Layout.lcob side by side would be two */
static void only_one(const LynApp *app, LynVal *errors, char **is, const char *name, const char *file) {
    if (*is) {
        char msg[PATH_MAX + 160];
        snprintf(msg, sizeof(msg), "%s has the same name and place: keep one of the two files", file_of(app, *is));
        add_error(errors, "NAME", file, 1, msg);
    }
    free(*is);
    *is = lyn_strdup(name);
}

static void register_components(LynApp *app, const LynVal *ast, const char *file, size_t index, const char *pages_dir, LynVal *errors) {
    char stem[256];
    file_stem(file, stem, sizeof(stem));
    size_t pl = strlen(pages_dir);
    bool in_pages = strncmp(file, pages_dir, pl) == 0 && file[pl] == '/';

    LynVal *comps = lyn_obj_get(ast, "components");
    for (size_t j = 0; j < lyn_arr_len(comps); j++) {
        LynVal *c = lyn_arr_get(comps, j), *mine = lyn_clone(c), *anns = lyn_obj_get(c, "annotations"), *calls = lyn_obj_get(c, "calls");
        const char *name = lyn_obj_get_str(c, "name", "");
        lyn_obj_set_int(mine, "file_index", (int64_t)index);
        lyn_obj_set_str(mine, "file", file);
        lyn_obj_set(app->components, name, mine);
        /* What browser code calls answers at /_lyn/rpc, and nothing else does */
        for (size_t i = 0; calls && i < calls->u.o.len; i++) lyn_obj_set(app->rpc, calls->u.o.entries[i].key, lyn_clone(calls->u.o.entries[i].val));
        if (lyn_obj_get_bool(c, "is_reactive", false)) {
            LynVal *code = lyn_browser_code(app->files[index], lyn_obj_get_str(c, "short", ""), NULL, -1, name);
            const char *js = lyn_obj_get_str(code, "js", "");
            if (*js) lyn_obj_set_str(app->comp_js, name, js);
            lyn_free(code);
        }
        if (lyn_obj_has(anns, "Route")) add_route(app, errors, first_arg(anns, "Route", "/"), c, file);
    }
    bool named;
    const LynVal *page = file_page(comps, stem, &named);
    if (!in_pages || !page) return;
    const char *name = lyn_obj_get_str(page, "name", "");
    if (lyn_strcasecmp(stem, "Layout") == 0 && strrchr(file, '/') == file + pl) { only_one(app, errors, &app->layout_comp, name, file); return; }
    if (lyn_strcasecmp(stem, "NotFound") == 0 && strrchr(file, '/') == file + pl) { only_one(app, errors, &app->notfound_comp, name, file); return; }
    if (!named && any_route(comps)) return; /* a file with @Route pages may keep other components beside them */
    char path[512];
    file_to_route(pages_dir, file, path, sizeof(path));
    add_route(app, errors, path, page, file);
}

bool (*lyn_app_before_load)(const char *root_dir, char *why, size_t cap);

/* May what is in the cache folder's gen/ be deleted by its name? The names are like those of others (01_init.js), so only in a
 * .lyn-cache. In another folder that "cache" in lyn.json names, an old file stays; it is in no build. */
static bool own_cache(const LynApp *app) {
    const char *base = strrchr(app->paths->cache, '/');
    return base && strcmp(base, "/.lyn-cache") == 0;
}

/* What was generated for a file that has another name now, or is gone */
static void drop_generated(const char *dir, char *const *cob, LynCompileResult *const *files, size_t n) {
    DIR *dp = opendir(dir);
    for (struct dirent *de; dp && (de = readdir(dp)) != NULL;) {
        const char *dot = strrchr(de->d_name, '.');
        bool js = dot && strcmp(dot, ".js") == 0, mine = false;
        char *end, full[PATH_MAX + 300];
        long i = strtol(de->d_name, &end, 10);
        if (!isdigit((unsigned char)de->d_name[0]) || *end != '_' || !dot || (!js && strcmp(dot, ".cob") != 0)) continue;
        if (i >= 0 && (size_t)i < n) {
            const char *base = strrchr(cob[i], '/') + 1;
            size_t stem = strlen(base) - 4;
            mine = (size_t)(dot - de->d_name) == stem && strncmp(base, de->d_name, stem) == 0 && (!js || *files[i]->js_src);
        }
        if (!mine && (size_t)snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) < sizeof(full)) unlink(full);
    }
    if (dp) closedir(dp);
}

/* Reads and compiles every source file of the app and registers what is in them */
static bool compile_app(LynApp *app, LynVal *errors) {
    const char *dir = app->root_dir;
    char gen_dir[PATH_MAX], lib[PATH_MAX];
    const char *pages_dir = app->paths->pages[0] ? app->paths->pages : "\x01"; /* "pages": false */
    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);
    if (strlen(dir) > PATH_MAX - 400) { add_error(errors, "PATH", NULL, 0, "The path of this folder is too long"); return false; }
    snprintf(gen_dir, sizeof(gen_dir), "%s/gen", app->paths->cache);
    LynVal *files = lyn_arr();
    for (size_t s = 0; s < app->paths->nsources; s++) lyn_source_files(app->paths->sources[s], files);
    size_t n = lyn_arr_len(files);
    if (n > 1) qsort(files->u.a.items, n, sizeof(LynVal *), cmp_str_ptr);
    for (size_t i = 1; i < n; i++) /* one folder inside another in "sources" */
        if (strcmp(lyn_as_str(lyn_arr_get(files, i - 1), ""), lyn_as_str(lyn_arr_get(files, i), "")) == 0) {
            lyn_free(files->u.a.items[i]);
            memmove(&files->u.a.items[i], &files->u.a.items[i + 1], (n - i - 1) * sizeof(LynVal *));
            files->u.a.len = --n;
            i--;
        }
    if (!n) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof(msg), "There are no " LYN_EXTS " files in %s. Is this the folder of an app? A new one: lyncb new my-app", lyn_paths_rel(app->paths, app->paths->sources[0]));
        add_error(errors, "FILE", NULL, 0, msg);
        lyn_free(files);
        return false;
    }
    const char **paths = calloc(n, sizeof(char *));
    char **cob = calloc(n, sizeof(char *));
    for (size_t i = 0; i < n; i++) paths[i] = lyn_as_str(lyn_arr_get(files, i), "");
    app->files = lyn_compile_files(paths, NULL, n);
    app->file_count = n;
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        ok = ok && app->files[i]->ok;
        for (size_t e = 0; errors && e < lyn_arr_len(app->files[i]->errors); e++) lyn_arr_push(errors, lyn_clone(lyn_arr_get(app->files[i]->errors, e)));
    }
    size_t before = lyn_arr_len(errors);
    if (ok) {
        LynBuf all;
        lynbuf_init(&all);
        for (int i = 0; COBC_FLAGS[i]; i++) lynbuf_appendf(&all, "%s ", COBC_FLAGS[i]);
        for (int i = 0; LIB_FLAGS[i]; i++) lynbuf_appendf(&all, "%s ", LIB_FLAGS[i]);
        lyn_mkdir_p(gen_dir);
        for (size_t i = 0; i < n; i++) {
            /* the name says where it comes from: src/pages/Index.lyncb -> 07_Index.cob */
            char out[PATH_MAX + 64], flat[24]; /* cobc takes file names of up to 31 characters */
            const char *base = strrchr(paths[i], '/');
            snprintf(flat, sizeof(flat), "%s", base ? base + 1 : paths[i]);
            char *ext = strchr(flat, '.');
            if (ext) *ext = '\0';
            for (char *p = flat; *p; p++) if (!isalnum((unsigned char)*p)) *p = '_';
            snprintf(out, sizeof(out), "%s/%02zu_%s.cob", gen_dir, i, flat);
            cob[i] = lyn_strdup(out);
            const char *code = app->files[i]->cobol_src;
            char *old = lyn_read_file_alloc(out, NULL);
            if (!old || strcmp(old, code) != 0) ok = lyn_write_file_atomic(out, code, strlen(code), 0644) && ok;
            free(old);
            snprintf(out, sizeof(out), "%s/%02zu_%s.js", gen_dir, i, flat);
            if (*app->files[i]->js_src) lyn_write_file_atomic(out, app->files[i]->js_src, strlen(app->files[i]->js_src), 0644);
            else if (own_cache(app)) unlink(out);
            lynbuf_puts(&all, code);
            lynbuf_putc(&all, '\n');
            register_functions(app, app->files[i]->ast, paths[i]);
            register_components(app, app->files[i]->ast, paths[i], i, pages_dir, errors);
            LynVal *eps = lyn_obj_get(app->files[i]->ast, "endpoints");
            for (size_t j = 0; j < lyn_arr_len(eps); j++) {
                LynVal *ep = lyn_arr_get(eps, j), *rec = lyn_obj();
                lyn_obj_set_str(rec, "method", lyn_obj_get_str(ep, "method", "GET"));
                lyn_obj_set_str(rec, "path", lyn_obj_get_str(ep, "path", "/"));
                lyn_obj_set(rec, "ast", lyn_clone(ep));
                lyn_obj_set_str(rec, "file", paths[i]);
                lyn_arr_push(app->endpoints, rec);
            }
        }
        if (own_cache(app)) drop_generated(gen_dir, cob, app->files, n);
        if (!ok) add_error(errors, "FILE", NULL, 0, "The folder .lyn-cache in the app can't be written");
        ok = ok && lyn_arr_len(errors) == before;
        char hash[65], version[65];
        lyn_sha256_hex((const uint8_t *)all.data, all.len, hash); /* the compiled library's: only of what cobc gets */
        /* What an open page compares is of all that a page is made of: markup isn't in the COBOL, and lyn.json and .env
         * can be on a page too. (With the app's key in it nobody can try what stands in .env.) */
        char *config = lyn_json_stringify(app->config), *vars = lyn_json_stringify(app->env.vars);
        lynbuf_appendf(&all, "%s\n%s\n%s\n", app->env.app_key ? app->env.app_key : "", config, vars);
        for (size_t i = 0; i < n; i++) lynbuf_appendf(&all, "%s\n%s\n", paths[i], app->files[i]->source ? app->files[i]->source : "");
        lyn_sha256_hex((const uint8_t *)all.data, all.len, version);
        memcpy(app->code_version, version, 16);
        free(config); free(vars);
        lynbuf_free(&all);
        if (ok) ok = build_library(app, (const char *const *)cob, n, hash, lib, sizeof(lib), errors);
        char not_now[300] = "";
        if (ok && lyn_app_before_load && !lyn_app_before_load(app->root_dir, not_now, sizeof(not_now))) {
            add_error(errors, "LOAD", NULL, 0, not_now);
            ok = false;
        }
        if (ok) {
            /* global: cobc's code finds a FUNCTION-ID of the app among the global names */
            app->cobol_dl = dlopen(lib, RTLD_NOW | RTLD_GLOBAL);
            if (!app->cobol_dl) {
                const char *why = dlerror();
                add_error(errors, "COBC", NULL, 0, why ? why : "The compiled app can't be loaded");
                unlink(lib); /* made again at the next start */
                ok = false;
            }
        }
        if (app->routes->u.a.len > 1) qsort(app->routes->u.a.items, app->routes->u.a.len, sizeof(LynVal *), route_priority_cmp);
    }
    for (size_t i = 0; i < n; i++) free(cob[i]);
    free(cob);
    free(paths);
    lyn_free(files);
    clock_gettime(CLOCK_MONOTONIC, &t_end);
    lyn_free(app->last_compile);
    app->last_compile = lyn_obj();
    double ms = (t_end.tv_sec - t_start.tv_sec) * 1000.0 + (t_end.tv_nsec - t_start.tv_nsec) / 1e6;
    lyn_obj_set_double(app->last_compile, "durationMs", (double)(int64_t)(ms * 100 + 0.5) / 100);
    lyn_obj_set_int(app->last_compile, "compiledFiles", (int64_t)n);
    lyn_obj_set_int(app->last_compile, "totalFiles", (int64_t)n);
    time_t now = time(NULL);
    struct tm tmv;
    char hms[16];
    localtime_r(&now, &tmv);
    strftime(hms, sizeof(hms), "%H:%M:%S", &tmv);
    lyn_obj_set_str(app->last_compile, "time", hms);
    lyn_obj_set_int(app->last_compile, "timestamp", (int64_t)now);
    return ok;
}

/* ================= Studio's component graph ================= */

static const char *shown_path(const char *root_dir, const char *path) {
    size_t rl = strlen(root_dir);
    while (rl > 1 && root_dir[rl - 1] == '/') rl--;
    return strncmp(path, root_dir, rl) == 0 && path[rl] == '/' ? path + rl + 1 : path;
}

static void add_unique(LynVal *arr, const char *s) {
    for (size_t i = 0; i < lyn_arr_len(arr); i++) if (strcmp(lyn_as_str(lyn_arr_get(arr, i), ""), s) == 0) return;
    lyn_arr_push(arr, lyn_str(s));
}

static int cmp_component(const void *a, const void *b) {
    const LynVal *x = *(const LynVal *const *)a, *y = *(const LynVal *const *)b;
    int c = strcmp(lyn_obj_get_str(x, "file", ""), lyn_obj_get_str(y, "file", ""));
    if (c) return c;
    int64_t lx = lyn_obj_get_int(x, "line", 0), ly = lyn_obj_get_int(y, "line", 0);
    return lx < ly ? -1 : lx > ly;
}

static int cmp_context(const void *a, const void *b) {
    return strcmp(lyn_obj_get_str(*(const LynVal *const *)a, "id", ""), lyn_obj_get_str(*(const LynVal *const *)b, "id", ""));
}

/* Every source file of the project, sorted (also those of more than one source folder, once) */
static LynVal *project_files(const char *root_dir) {
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(root_dir, NULL, pp, false);
    LynVal *files = lyn_arr();
    for (size_t s = 0; s < pp->nsources; s++) lyn_source_files(pp->sources[s], files);
    free(pp);
    size_t n = lyn_arr_len(files);
    if (n > 1) qsort(files->u.a.items, n, sizeof(LynVal *), cmp_str_ptr);
    for (size_t i = 1; i < n; i++)
        if (strcmp(lyn_as_str(lyn_arr_get(files, i - 1), ""), lyn_as_str(lyn_arr_get(files, i), "")) == 0) {
            lyn_free(files->u.a.items[i]);
            memmove(&files->u.a.items[i], &files->u.a.items[i + 1], (n - i - 1) * sizeof(LynVal *));
            files->u.a.len = --n;
            i--;
        }
    return files;
}

LynVal *lyn_project_files(const char *root_dir) { return project_files(root_dir); }

static int most_errors_first(const void *a, const void *b) {
    const LynVal *x = *(LynVal *const *)a, *y = *(LynVal *const *)b;
    int64_t n = lyn_obj_get_int(y, "errors", 0) - lyn_obj_get_int(x, "errors", 0);
    return n ? (n > 0 ? 1 : -1) : strcmp(lyn_obj_get_str(x, "file", ""), lyn_obj_get_str(y, "file", ""));
}

static void add_problem(LynVal *problems, const LynVal *err, const char *root_dir, const char *path) {
    const char *file = shown_path(root_dir, lyn_obj_get_str(err, "file", path)), *message = lyn_obj_get_str(err, "message", "");
    for (size_t i = 0; i < lyn_arr_len(problems); i++) {
        const LynVal *o = lyn_arr_get(problems, i);
        if (!strcmp(lyn_obj_get_str(o, "file", ""), file) && !strcmp(lyn_obj_get_str(o, "message", ""), message) && lyn_obj_get_int(o, "line", 0) == lyn_obj_get_int(err, "line", 0)) return;
    }
    LynVal *pr = lyn_obj();
    lyn_obj_set_str(pr, "message", message);
    lyn_obj_set_str(pr, "file", file);
    lyn_obj_set_int(pr, "line", lyn_obj_get_int(err, "line", 0));
    lyn_obj_set_int(pr, "column", lyn_obj_get_int(err, "col", 0));
    lyn_arr_push(problems, pr);
}

LynVal *lyn_project_check(const char *root_dir, const LynVal *build_errors) {
    LynVal *files = project_files(root_dir), *problems = lyn_arr();
    char jp[PATH_MAX];
    snprintf(jp, sizeof(jp), "%s/lyn.json", root_dir);
    char *raw = lyn_read_file_alloc(jp, NULL);
    LynVal *config = raw ? lyn_json_parse(raw, NULL, 0) : NULL, *wrong = lyn_config_problems(config);
    for (size_t i = 0; i < lyn_arr_len(wrong); i++) {
        LynVal *pr = lyn_obj();
        lyn_obj_set_str(pr, "message", lyn_obj_get_str(lyn_arr_get(wrong, i), "message", ""));
        lyn_obj_set_str(pr, "file", "lyn.json");
        lyn_obj_set_int(pr, "line", 0);
        lyn_obj_set_int(pr, "column", 0);
        lyn_arr_push(problems, pr);
    }
    lyn_free(wrong);
    lyn_free(config);
    free(raw);
    size_t n = lyn_arr_len(files);
    const char **paths = calloc(n + 1, sizeof(char *));
    for (size_t i = 0; i < n; i++) paths[i] = lyn_as_str(lyn_arr_get(files, i), "");
    LynCompileResult **res = n ? lyn_compile_files(paths, NULL, n) : NULL;
    for (size_t i = 0; i < n; i++) {
        for (size_t e = 0; res[i] && e < lyn_arr_len(res[i]->errors); e++) add_problem(problems, lyn_arr_get(res[i]->errors, e), root_dir, paths[i]);
        for (size_t e = 0; res[i] && e < lyn_arr_len(res[i]->warnings); e++) add_problem(problems, lyn_arr_get(res[i]->warnings, e), root_dir, paths[i]);
        if (res[i]) lyn_compile_free(res[i]);
    }
    free(res);
    for (size_t i = 0; i < lyn_arr_len(build_errors); i++) { /* what only cobc finds */
        const LynVal *err = lyn_arr_get(build_errors, i);
        if (strcmp(lyn_obj_get_str(err, "code", ""), "COBC") == 0) add_problem(problems, err, root_dir, "");
    }
    LynVal *out = lyn_obj(), *checked = lyn_arr();
    for (size_t i = 0; i < n + lyn_arr_len(problems); i++) { /* and the others that a problem names (lyn.json, a copybook) */
        const char *file = i < n ? shown_path(root_dir, paths[i]) : lyn_obj_get_str(lyn_arr_get(problems, i - n), "file", "");
        int64_t errs = 0;
        bool seen = !*file;
        for (size_t k = 0; k < lyn_arr_len(checked); k++) seen = seen || strcmp(lyn_obj_get_str(lyn_arr_get(checked, k), "file", ""), file) == 0;
        if (seen) continue;
        for (size_t k = 0; k < lyn_arr_len(problems); k++) errs += strcmp(lyn_obj_get_str(lyn_arr_get(problems, k), "file", ""), file) == 0;
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "file", file);
        lyn_obj_set_int(o, "errors", errs);
        lyn_obj_set_int(o, "warnings", 0); /* it has none */
        lyn_arr_push(checked, o);
    }
    if (lyn_arr_len(checked) > 1) qsort(checked->u.a.items, checked->u.a.len, sizeof(LynVal *), most_errors_first);
    lyn_obj_set_int(out, "files", (int64_t)n);
    lyn_obj_set(out, "problems", problems);
    lyn_obj_set(out, "checked", checked);
    free(paths);
    lyn_free(files);
    return out;
}

LynVal *lyn_project_graph(const char *root_dir) {
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(root_dir, NULL, pp, false);
    char pages_dir[PATH_MAX];
    snprintf(pages_dir, sizeof(pages_dir), "%s", pp->pages[0] ? pp->pages : "\x01");
    LynVal *files = lyn_arr();
    for (size_t s = 0; s < pp->nsources; s++) lyn_source_files(pp->sources[s], files);
    free(pp);
    size_t n = lyn_arr_len(files);
    if (n > 1) qsort(files->u.a.items, n, sizeof(LynVal *), cmp_str_ptr);
    const char **paths = calloc(n + 1, sizeof(char *));
    for (size_t i = 0; i < n; i++) paths[i] = lyn_as_str(lyn_arr_get(files, i), "");
    /* The same compile as the server's, without cobc: parse, then link the names of every file */
    LynCompileResult **res = n ? lyn_compile_files(paths, NULL, n) : NULL;

    LynVal *outlines = lyn_arr(), *routes = lyn_obj(), *ids = lyn_obj(), *problems = lyn_arr();
    char *layout = NULL, *notfound = NULL;
    size_t pl = strlen(pages_dir);
    for (size_t i = 0; i < n; i++) {
        const char *file = paths[i];
        for (size_t e = 0; e < res[i]->parse_errors; e++) {
            const LynVal *err = lyn_arr_get(res[i]->errors, e);
            LynVal *pr = lyn_obj();
            lyn_obj_set_str(pr, "file", shown_path(root_dir, lyn_obj_get_str(err, "file", file)));
            lyn_obj_set_int(pr, "line", lyn_obj_get_int(err, "line", 0));
            lyn_obj_set_str(pr, "message", lyn_obj_get_str(err, "message", ""));
            lyn_arr_push(problems, pr);
        }
        LynVal *comps = lyn_component_outline(res[i]);
        /* Which of them are pages, and at what address: the rules of register_components */
        for (size_t j = 0; j < lyn_arr_len(comps); j++) {
            const LynVal *c = lyn_arr_get(comps, j), *anns = lyn_obj_get(c, "annotations");
            lyn_obj_set_bool(ids, lyn_obj_get_str(c, "name", ""), true);
            if (lyn_obj_has(anns, "Route")) lyn_obj_set_str(routes, lyn_obj_get_str(c, "name", ""), first_arg(anns, "Route", "/"));
        }
        char stem[256];
        file_stem(file, stem, sizeof(stem));
        bool named, in_pages = strncmp(file, pages_dir, pl) == 0 && file[pl] == '/', top = strrchr(file, '/') == file + pl;
        const LynVal *page = file_page(comps, stem, &named);
        if (in_pages && page) {
            const char *name = lyn_obj_get_str(page, "name", "");
            if (lyn_strcasecmp(stem, "Layout") == 0 && top) { free(layout); layout = lyn_strdup(name); }
            else if (lyn_strcasecmp(stem, "NotFound") == 0 && top) { free(notfound); notfound = lyn_strdup(name); }
            else if (named || !any_route(comps)) {
                char path[512];
                file_to_route(pages_dir, file, path, sizeof(path));
                if (!lyn_obj_has(routes, name)) lyn_obj_set_str(routes, name, path);
            }
        }
        for (size_t j = 0; j < lyn_arr_len(comps); j++) {
            LynVal *c = lyn_arr_get(comps, j);
            lyn_obj_set_str(c, "file", shown_path(root_dir, file));
            lyn_arr_push(outlines, lyn_clone(c));
        }
        lyn_free(comps);
    }

    LynVal *components = lyn_arr(), *contexts = lyn_obj();
    for (size_t i = 0; i < lyn_arr_len(outlines); i++) {
        const LynVal *o = lyn_arr_get(outlines, i), *anns = lyn_obj_get(o, "annotations");
        const char *id = lyn_obj_get_str(o, "name", "");
        const char *route = lyn_obj_get_str(routes, id, NULL);
        bool is_layout = layout && strcmp(layout, id) == 0, is_notfound = notfound && strcmp(notfound, id) == 0;
        LynVal *c = lyn_obj(), *layouts = lyn_arr(), *renders = lyn_arr(), *uses = lyn_arr();
        lyn_obj_set_str(c, "id", id);
        lyn_obj_set_str(c, "name", lyn_obj_get_str(o, "short", ""));
        lyn_obj_set_str(c, "file", lyn_obj_get_str(o, "file", ""));
        lyn_obj_set_int(c, "line", lyn_obj_get_int(o, "line", 1));
        /* NotFound is the page of every address that has none */
        lyn_obj_set_str(c, "kind", route || is_notfound ? "page" : is_layout ? "layout" : "component");
        lyn_obj_set(c, "route", route ? lyn_str(route) : lyn_null());
        if ((route || is_notfound) && layout && !lyn_obj_has(anns, "NoLayout")) lyn_arr_push(layouts, lyn_str(layout));
        lyn_obj_set(c, "layouts", layouts);
        lyn_obj_set(c, "props", lyn_clone(lyn_obj_get(o, "props")));
        const LynVal *rs = lyn_obj_get(o, "renders");
        for (size_t j = 0; j < lyn_arr_len(rs); j++) {
            const LynVal *r = lyn_arr_get(rs, j);
            const char *to = lyn_obj_get_str(r, "comp", "");
            LynVal *x = lyn_obj();
            lyn_obj_set(x, "component", *to && lyn_obj_has(ids, to) ? lyn_str(to) : lyn_null());
            lyn_obj_set_str(x, "tag", lyn_obj_get_str(r, "tag", ""));
            lyn_obj_set(x, "props", lyn_clone(lyn_obj_get(r, "props")));
            lyn_obj_set_int(x, "line", lyn_obj_get_int(r, "line", 0));
            lyn_arr_push(renders, x);
        }
        lyn_obj_set(c, "renders", renders);
        const LynVal *cs = lyn_obj_get(o, "contexts");
        for (size_t j = 0; j < lyn_arr_len(cs); j++) {
            const LynVal *u = lyn_arr_get(cs, j), *def = lyn_obj_get(u, "default");
            const char *key = lyn_obj_get_str(u, "key", ""), *access = lyn_obj_get_str(u, "access", "read");
            char cid[600];
            snprintf(cid, sizeof(cid), "client:%s", key);
            LynVal *x = lyn_obj();
            lyn_obj_set_str(x, "id", cid);
            lyn_obj_set_str(x, "key", key);
            lyn_obj_set_str(x, "kind", "client");
            lyn_obj_set_str(x, "access", access);
            lyn_obj_set_str(x, "variable", lyn_obj_get_str(u, "variable", ""));
            lyn_arr_push(uses, x);
            LynVal *ctx = lyn_obj_get(contexts, cid);
            if (!ctx) {
                ctx = lyn_obj();
                lyn_obj_set_str(ctx, "id", cid);
                lyn_obj_set_str(ctx, "key", key);
                lyn_obj_set_str(ctx, "kind", "client");
                lyn_obj_set(ctx, "default", lyn_null());
                lyn_obj_set(ctx, "readers", lyn_arr());
                lyn_obj_set(ctx, "writers", lyn_arr());
                lyn_obj_set(contexts, cid, ctx);
            }
            if (def && def->type == LYN_STR && lyn_obj_get(ctx, "default")->type == LYN_NULL) lyn_obj_set(ctx, "default", lyn_clone(def));
            add_unique(lyn_obj_get(ctx, "readers"), id);
            if (strcmp(access, "write") == 0) add_unique(lyn_obj_get(ctx, "writers"), id);
        }
        lyn_obj_set(c, "contexts", uses);
        lyn_arr_push(components, c);
    }
    if (lyn_arr_len(components) > 1) qsort(components->u.a.items, lyn_arr_len(components), sizeof(LynVal *), cmp_component);
    LynVal *ctx_list = lyn_arr();
    for (size_t i = 0; i < contexts->u.o.len; i++) lyn_arr_push(ctx_list, lyn_clone(contexts->u.o.entries[i].val));
    if (lyn_arr_len(ctx_list) > 1) qsort(ctx_list->u.a.items, lyn_arr_len(ctx_list), sizeof(LynVal *), cmp_context);

    LynVal *g = lyn_obj();
    lyn_obj_set(g, "components", components);
    lyn_obj_set(g, "contexts", ctx_list);
    lyn_obj_set(g, "problems", problems);
    lyn_free(contexts);
    lyn_free(outlines);
    lyn_free(routes);
    lyn_free(ids);
    free(layout);
    free(notfound);
    for (size_t i = 0; i < n; i++) lyn_compile_free(res[i]);
    free(res);
    free(paths);
    lyn_free(files);
    return g;
}

static void open_mailer(LynApp *app) {
    const char *driver = lyn_env_get(&app->env, "MAIL_DRIVER", lyn_env_is_prod(&app->env) ? "none" : "log");
    char path[PATH_MAX];
    if (strcmp(driver, "smtp") == 0)
        lyn_mailer_init_smtp(&app->mailer, lyn_env_get(&app->env, "SMTP_HOST", "127.0.0.1"), atoi(lyn_env_get(&app->env, "SMTP_PORT", "25")));
    else if (strcmp(driver, "log") == 0) {
        snprintf(path, sizeof(path), "%s", app->paths->mail_log);
        lyn_mailer_init_log(&app->mailer, path);
    } else {
        if (strcmp(driver, "none") != 0) fprintf(stderr, "[lyn] MAIL_DRIVER=%s isn't log, smtp or none: no mail is sent\n", driver);
        lyn_mailer_init_none(&app->mailer);
    }
}

static void open_cache(LynApp *app) {
    const char *driver = lyn_env_get(&app->env, "CACHE_DRIVER", "memory");
    char path[PATH_MAX];
    if (strcmp(driver, "file") == 0) {
        snprintf(path, sizeof(path), "%s", app->paths->file_cache);
        lyn_cache_init_file(&app->cache, path);
    } else if (strcmp(driver, "redis") == 0)
        lyn_cache_init_redis(&app->cache, lyn_env_get(&app->env, "REDIS_HOST", "127.0.0.1"), atoi(lyn_env_get(&app->env, "REDIS_PORT", "6379")));
    else {
        if (strcmp(driver, "memory") != 0) fprintf(stderr, "[lyn] CACHE_DRIVER=%s isn't memory, file or redis: memory is used\n", driver);
        lyn_cache_init_mem(&app->cache);
    }
}

static void run_inits(LynApp *app) {
    for (size_t f = 0; f < app->file_count; f++) {
        LynVal *inits = lyn_obj_get(app->files[f]->ast, "inits");
        for (size_t i = 0; i < lyn_arr_len(inits); i++) {
            void *sym = lyn_app_find_cobol_fn(app, lyn_as_str(lyn_arr_get(inits, i), ""));
            if (!sym) continue;
            LynReqCtx rc;
            LynVal *req = lyn_obj();
            lyn_cobol_lock();
            lyn_req_init(&rc, app, req);
            LynCobolExecCtx *prev = lyn_cobrt_current(), ectx;
            memset(&ectx, 0, sizeof(ectx));
            ectx.rc = &rc;
            ectx.bindings = lyn_obj();
            lyn_cobrt_enter(&ectx);
            lyn_cobrt_invoke(sym);
            lyn_cobrt_leave(prev);
            if (ectx.has_error) lyn_log(&app->env, rc.threw_at, "@Init %s: %s", lyn_as_str(lyn_arr_get(inits, i), ""), ectx.error_msg);
            lyn_free(ectx.bindings);
            lyn_free(ectx.rpc_result);
            free(ectx.rendered_html);
            lyn_req_free(&rc);
            lyn_cobol_unlock();
            lyn_free(req);
        }
    }
}

/* Before every request, job and task: the database may have come back, or be another file (lyn_db_refresh). Then it gets Lyn's
 * tables, and @Init runs as it does at a start, since the app may make its own tables there. */
void lyn_app_database(LynApp *app) {
    if (!app || !app->db || app->setting_up) return;
    if (lyn_db_refresh(app->db) == app->db_seen) return;
    app->db_seen = app->db->opened;
    if (lyn_db_unreadable(app->db)) { app->db_ready = false; return; }
    bool other = !app->db_ready || app->db->ino != app->db_ino;
    app->setting_up = true;
    app->db_ready = true;
    app->db_ino = app->db->ino;
    if (other) fprintf(stderr, "[lyn] The database is there again\n");
    lyn_session_ensure_schema(app->db);
    lyn_perms_ensure_schema(app->perms);
    lyn_queue_ensure_schema(app->db);
    if (other) run_inits(app);
    app->setting_up = false;
}

/* What an app has beside its database and its programs. An app that doesn't compile has it too, for Studio */
static void open_parts(LynApp *app, bool check) {
    lyn_live_init(&app->live); /* first: what the others write into their tables is told as live events */
    app->perms = lyn_perms_create(app->db_ready ? app->db : NULL);
    app->perms->db = app->db;
    lyn_rl_init(&app->rl);
    open_cache(app);
    if (!check) lyn_disk_init(&app->disk, app->paths->storage, lyn_env_app_key(&app->env));
    open_mailer(app);
    lyn_queue_init(&app->queue, app->db, &app->live);
    lyn_schedule_init(&app->schedule);
    lyn_replay_init(&app->replay);
    app->components    = lyn_obj();
    app->comp_js       = lyn_obj();
    app->code_cache    = lyn_obj();
    app->functions     = lyn_obj();
    app->jobs          = lyn_obj();
    app->rpc           = lyn_obj();
    app->routes        = lyn_arr();
    app->endpoints     = lyn_arr();
    app->admin_items   = lyn_arr();
    app->services      = lyn_arr();
    app->profiler_reqs = lyn_arr();
}

/* check: only compile; no database is opened and no @Init runs */
static LynApp *load(const char *root_dir, bool check, LynVal **errors_out) {
    LynVal *errors = lyn_arr();
    char rp[PATH_MAX];
    const char *dir = realpath(root_dir ? root_dir : ".", rp) ? rp : (root_dir ? root_dir : ".");
    LynApp *app = (LynApp *)calloc(1, sizeof(LynApp));
    app->root_dir = lyn_strdup(dir);
    pthread_mutex_init(&app->mu, NULL);
    bool ok = true;

    char key_err[256] = "", path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/lyn.json", dir);
    char *raw = lyn_read_file_alloc(path, NULL);
    if (raw) {
        char why[160] = "";
        app->config = lyn_json_parse(raw, why, sizeof(why));
        if (!app->config || app->config->type != LYN_OBJ) {
            add_error(errors, "CONFIG", path, 1, *why ? why : "lyn.json must hold an object {...}");
            ok = false;
        }
        free(raw);
    } else if (access(path, F_OK) == 0) { /* not as if it weren't there: who may use the console stands in it */
        add_error(errors, "CONFIG", path, 1, "This file can't be read");
        ok = false;
    }
    if (!app->config || app->config->type != LYN_OBJ) {
        lyn_free(app->config);
        app->config = lyn_obj();
        lyn_obj_set_str(app->config, "name", "Lyn COBOL App");
    }

    /* A key of the wrong type is as if it weren't there: said once, by name; the rest of the file counts.
     * lyncb check fails on it (a problem of lyn.json, as lyn check in lyn-php) */
    LynVal *problems = lyn_config_problems(app->config);
    bool wrong_keys = check && lyn_arr_len(problems) > 0;
    if (check) {
        for (size_t i = 0; i < lyn_arr_len(problems); i++) add_error(errors, "CONFIG", path, 1, lyn_obj_get_str(lyn_arr_get(problems, i), "message", ""));
    } else report_config_problems(dir, problems);
    for (size_t i = 0; i < lyn_arr_len(problems); i++) lyn_obj_del(app->config, lyn_obj_get_str(lyn_arr_get(problems, i), "key", ""));
    lyn_free(problems);

    app->paths = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, app->config, app->paths, !check);
    lyn_env_init_in(&app->env, dir, app->paths->cache);
    if (app->env.unreadable) {
        snprintf(path, sizeof(path), "%s/.env", dir);
        add_error(errors, "ENV", path, 1, "This file can't be read, so nobody knows whether this is production. Is it text, and may the account that runs this read it?");
        ok = false;
    }
    if (!check && !app->env.unreadable && !lyn_env_validate_app_key(&app->env, key_err, sizeof(key_err))) {
        add_error(errors, "APP_KEY", NULL, 0, key_err);
        ok = false;
    }
    const char *db = check ? "" : app->paths->database;
    if (!*db) app->db = lyn_db_open(":memory:");
    else {
        snprintf(path, sizeof(path), "%s", db);
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", db);
        char *slash = strrchr(parent, '/');
        if (slash && slash != parent) { *slash = '\0'; lyn_mkdir_p(parent); } /* database/ of a new app */
        app->db = lyn_db_open_or_later(path);
    }
    app->db->mask = mask_message;
    app->db->mask_with = &app->env;
    app->db->log_queries = !lyn_env_is_prod(&app->env); /* Studio's profiler, in development */
    lyn_db_set_hook(app->db, db_table_live_hook, app);
    app->db_ready = !lyn_db_unreadable(app->db);
    if (app->db_ready) lyn_session_ensure_schema(app->db);
    else { /* pages that need none are served, and Studio says why there is none */
        char *why = lyn_mask_message(&app->env, app->db->last_err);
        fprintf(stderr, "[lyn] The database %s can't be read: %s. The app starts without it and looks again at each request\n", path, why);
        free(why);
    }
    app->db_seen = app->db->opened;
    app->db_ino = app->db->ino;
    open_parts(app, check);

    ok = ok && compile_app(app, errors) && !wrong_keys; /* the programs are checked too */
    for (size_t i = 0; i < app->file_count; i++) for (size_t w = 0; w < lyn_arr_len(app->files[i]->warnings); w++) {
        const LynVal *e = lyn_arr_get(app->files[i]->warnings, w);
        if (check) { lyn_arr_push(errors, lyn_clone(e)); ok = false; }
        else fprintf(stderr, "[lyn] %s:%lld: %s\n", lyn_paths_rel(app->paths, lyn_obj_get_str(e, "file", "")), (long long)lyn_obj_get_int(e, "line", 1), lyn_obj_get_str(e, "message", ""));
    }
    if (ok && !check) run_inits(app);
    if (!ok) { lyn_app_free(app); app = NULL; }
    if (errors_out) *errors_out = errors; else lyn_free(errors);
    return app;
}

/* A page that is open shows what stands in <pre>, because of the title "Lyn error" (hmr.js); of a page with another title
 * it shows the title. */
char *lyn_error_page(const char *title, const char *text) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\" /><title>Lyn error</title>"
                    "<meta name=\"lyn-hmr\" content=\"/_lyn/hmr\" /></head><body style=\"font-family:system-ui;margin:40px\"><h1>");
    lynbuf_puts(&b, title);
    lynbuf_puts(&b, "</h1><pre style=\"white-space:pre-wrap\">");
    lyn_html_escape_into(text, strlen(text), &b);
    lynbuf_puts(&b, "</pre>");
    lyn_render_scripts(&(LynReqCtx){.dev = true}, &b);
    lynbuf_puts(&b, "</body></html>\n");
    return lynbuf_steal(&b);
}

/* Development: an app that doesn't compile. Every page shows the errors to the developer at this computer (lyn_http_handle),
 * and reloads when a file changes. */
LynApp *lyn_app_broken(const char *root_dir, const LynVal *errors) {
    LynApp *app = (LynApp *)calloc(1, sizeof(LynApp));
    app->root_dir = lyn_strdup(root_dir);
    pthread_mutex_init(&app->mu, NULL);
    app->config = lyn_obj();
    app->paths = malloc(sizeof(LynPaths));
    lyn_paths_resolve(root_dir, NULL, app->paths, false);
    lyn_env_init_in(&app->env, root_dir, app->paths->cache);
    open_parts(app, true);
    LynBuf said;
    lynbuf_init(&said);
    for (size_t i = 0; i < lyn_arr_len(errors); i++) {
        const LynVal *e = lyn_arr_get(errors, i);
        const char *file = lyn_obj_get_str(e, "file", "");
        if (*file) lynbuf_appendf(&said, "%s:%lld: ", file, (long long)lyn_obj_get_int(e, "line", 1));
        lynbuf_puts(&said, lyn_obj_get_str(e, "message", ""));
        lynbuf_putc(&said, '\n');
    }
    app->error_text = lyn_mask_secrets(&app->env, said.data);
    lynbuf_free(&said);
    app->error_page = lyn_error_page("This app doesn't compile", app->error_text);
    char hash[65];
    lyn_sha256_hex((const uint8_t *)app->error_page, strlen(app->error_page), hash);
    memcpy(app->code_version, hash, 16);
    app->build_errors = lyn_clone(errors);
    return app;
}

LynApp *lyn_app_load(const char *root_dir, LynVal **errors_out) { return load(root_dir, false, errors_out); }

static void hash_files(const char *dir, LynBuf *b, int depth) {
    DIR *dp = depth < 8 ? opendir(dir) : NULL;
    struct dirent *de;
    while (dp && (de = readdir(dp)) != NULL) {
        char full[PATH_MAX];
        struct stat st;
        if (de->d_name[0] == '.' || snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) >= (int)sizeof(full)) continue;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) hash_files(full, b, depth + 1);
        else lynbuf_appendf(b, "%s %lld %lld\n", full, (long long)st.st_mtime, (long long)st.st_size);
    }
    if (dp) closedir(dp);
}

char *lyn_app_css_version(const LynApp *app) {
    LynBuf b; lynbuf_init(&b);
    char dir[PATH_MAX], hex[65];
    snprintf(dir, sizeof(dir), "%s", app->paths ? app->paths->public_dir : "public");
    hash_files(dir, &b, 0);
    lyn_sha256_hex((const uint8_t *)(b.data ? b.data : ""), b.len, hex);
    lynbuf_free(&b);
    hex[16] = '\0';
    return lyn_strdup(hex);
}

void lyn_app_free(LynApp *app) {
    if (!app) return;
    for (size_t i = 0; i < app->cobol_sym_count; i++) free(app->cobol_syms[i].name);
    free(app->cobol_syms);
    /* Do NOT dlclose GnuCOBOL bundles — libcob retains module metadata until cob_tidy() at process exit */
    app->cobol_dl = NULL;
    free(app->root_dir);
    free(app->paths);
    lyn_free(app->last_compile);
    lyn_free(app->config);
    lyn_env_free(&app->env);
    lyn_db_close(app->db);
    lyn_perms_free(app->perms);
    lyn_rl_free(&app->rl);
    lyn_cache_free(&app->cache);
    lyn_disk_free(&app->disk);
    lyn_mailer_free(&app->mailer);
    lyn_live_free(&app->live);
    lyn_queue_free(&app->queue);
    lyn_schedule_free(&app->schedule);
    lyn_replay_free(&app->replay);
    for (size_t i = 0; i < app->file_count; i++) lyn_compile_free(app->files[i]);
    free(app->files);
    lyn_free(app->components);
    lyn_free(app->comp_js);
    lyn_free(app->code_cache);
    lyn_free(app->jobs);
    lyn_free(app->functions);
    lyn_free(app->rpc);
    free(app->error_page);
    free(app->error_text);
    lyn_free(app->build_errors);
    lyn_free(app->routes);
    lyn_free(app->endpoints);
    lyn_free(app->admin_items);
    lyn_free(app->services);
    free(app->layout_comp);
    free(app->notfound_comp);
    lyn_free(app->profiler_reqs);
    pthread_mutex_destroy(&app->mu);
    free(app);
}

static bool delete_tree(const char *path, int depth) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlink(path) == 0;
    DIR *dp = depth < 20 ? opendir(path) : NULL;
    if (!dp) return false;
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(dp))) {
        char p[PATH_MAX];
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        ok = snprintf(p, sizeof(p), "%s/%s", path, de->d_name) < (int)sizeof(p) && delete_tree(p, depth + 1) && ok;
    }
    closedir(dp);
    return rmdir(path) == 0 && ok;
}

bool lyn_delete_tree(const char *path) { return delete_tree(path, 0); }

bool lyn_app_build(const char *root_dir, LynVal **errors_out) {
    LynApp *app = load(root_dir, true, errors_out);
    lyn_app_free(app);
    return app != NULL;
}

/* "my-shop" -> "My Shop" */
static void app_name_of(const char *dir, char *out, size_t cap) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = '\0';
    const char *base = strrchr(tmp, '/');
    base = base ? base + 1 : tmp;
    size_t w = 0;
    bool up = true;
    for (const char *c = base; *c && w + 1 < cap; c++) {
        if (*c == '-' || *c == '_' || *c == ' ' || *c == '.') { if (w && out[w - 1] != ' ') out[w++] = ' '; up = true; continue; }
        out[w++] = up ? (char)toupper((unsigned char)*c) : *c;
        up = false;
    }
    while (w && out[w - 1] == ' ') w--;
    out[w] = '\0';
    if (!w) snprintf(out, cap, "My App");
}

static char *with_ext(const LynRuntimeFile *f, const char *ext) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    char *all = lyn_strndup((const char *)f->data, f->len);
    const char *at = all;
    for (const char *hit; (hit = strstr(at, LYN_EXT)); at = hit + strlen(LYN_EXT)) { lynbuf_append(&b, at, (size_t)(hit - at)); lynbuf_puts(&b, ext); }
    lynbuf_puts(&b, at);
    free(all);
    return lynbuf_steal(&b);
}

static const struct { const char *name, *parts[5]; } PRESETS[] = { /* folders of runtime/new/ */
    {"default", {"common", "pages", "account", "default", NULL}}, {"minimal", {"common", "pages", "minimal", NULL}},
    {"api", {"common", "api", NULL}}, {"saas", {"common", "pages", "account", "saas", NULL}}, {NULL, {NULL}}};

/* The file of runtime/new/ that a new project of this preset has, as the project calls it, or NULL */
static const char *starter_file(const LynRuntimeFile *f, const char *const *parts) {
    for (int i = 0; parts[i] && strncmp(f->name, "new/", 4) == 0; i++) {
        size_t n = strlen(parts[i]);
        if (strncmp(f->name + 4, parts[i], n) != 0 || f->name[4 + n] != '/') continue;
        const char *file = f->name + 5 + n;
        return strcmp(file, "gitignore") == 0 ? ".gitignore" : file;
    }
    return NULL;
}

bool lyn_app_clear(const char *root_dir, char *why, size_t cap) {
    char root[PATH_MAX];
    if (!realpath(root_dir, root)) { snprintf(why, cap, "There is no folder %s", root_dir); return false; }
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(root, NULL, pp, false);
    size_t n = strlen(root);
    bool own = strncmp(pp->cache, root, n) == 0 && strcmp(pp->cache + n, "/.lyn-cache") == 0, ok = own && lyn_delete_tree(pp->cache);
    if (!own) snprintf(why, cap, "\"cache\" in lyn.json names %s, which may hold files of yours: delete there by hand what you don't need", pp->cache);
    else if (!ok) snprintf(why, cap, "%s can't be deleted", pp->cache);
    free(pp);
    return ok;
}

/* The standard layout (docs/project-structure.md): lyn.json with every key, .env with a random APP_KEY that only its owner
 * reads, and the files of the preset's folders in runtime/new/ */
/* A repository's own .gitignore stays, with what Lyn needs below it when it doesn't have that yet */
static bool add_ignored(const char *path, const LynRuntimeFile *f) {
    char *old = lyn_read_file_alloc(path, NULL);
    bool env = false, cache = false;
    for (const char *p = old ? old : ""; *p; p += strcspn(p, "\n"), p += *p == '\n') {
        size_t n = strcspn(p, "\r\n");
        env = env || (n == 4 && strncmp(p, ".env", 4) == 0);
        cache = cache || strncmp(p, ".lyn-cache", 10) == 0;
    }
    bool ok = old != NULL;
    if (ok && !(env && cache)) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "%s%s%.*s", old, *old && old[strlen(old) - 1] != '\n' ? "\n" : "", (int)f->len, (const char *)f->data);
        ok = lyn_write_file_atomic(path, b.data, b.len, 0644);
        lynbuf_free(&b);
    }
    free(old);
    return ok;
}

bool lyn_app_scaffold_new(const char *target_dir, const char *preset, const char *ext, char *err, size_t cap) {
    char p[PATH_MAX], name[256];
    if (!target_dir || !*target_dir) { snprintf(err, cap, "Where to? lyncb new <dir>"); return false; }
    const char *dot_ext = lyn_ext_named(ext ? ext : &LYN_EXT[1]);
    if (!dot_ext) { snprintf(err, cap, "Unknown extension '%.80s': Lyn's source files end in " LYN_EXTS, ext); return false; }
    int which = 0;
    while (preset && PRESETS[which].name && strcmp(PRESETS[which].name, preset) != 0) which++;
    if (!PRESETS[which].name) { snprintf(err, cap, "There is no preset '%.100s': default, minimal, api and saas", preset); return false; }
    const char *const *parts = PRESETS[which].parts;
    bool accounts = false;
    for (int i = 0; parts[i]; i++) accounts = accounts || strcmp(parts[i], "account") == 0;
    app_name_of(target_dir, name, sizeof(name));
    LynVal *nm = lyn_str(name);
    char *name_json = lyn_json_stringify(nm);
    lyn_free(nm);
    LynBuf cfg, env;
    lynbuf_init(&cfg);
    lynbuf_init(&env);
    lynbuf_appendf(&cfg,
        "{\n"
        "    \"name\": %s,\n"
        "    \"sources\": [\"ui\"],\n"
        "    \"pages\": \"ui/pages\",\n"
        "    \"components\": \"ui/components\",\n"
        "    \"extension\": \"%s\",\n"
        "    \"public\": \"public\",\n"
        "    \"cache\": \".lyn-cache\",\n"
        "    \"navigation\": \"mpa\",\n"
        "    \"database\": \"database/app.sqlite\",\n"
        "    \"migrations\": \"database/migrations\",\n"
        "%s"
        "    \"port\": 8080\n"
        "}\n", name_json, dot_ext + 1, accounts ? "    \"auth\": { \"table\": \"users\" },\n" : "");
    free(name_json);
    char *key = lyn_random_hex(32);
    char *env_name = lyn_strdup(name);
    for (char *c = env_name; *c; c++) if (*c == '"' || *c == '\\' || *c == '\n') *c = ' ';
    lynbuf_appendf(&env, "APP_ENV=development\nAPP_KEY=%s\nAPP_NAME=\"%s\"\n", key, env_name);
    free(key);
    free(env_name);
    bool ok = true;
    /* A folder that is there must be empty, but for what a repository starts with (as lyn-php's lyn new) */
    struct stat st;
    if (stat(target_dir, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) { snprintf(err, cap, "%s is a file", target_dir); ok = false; }
        DIR *d = ok ? opendir(target_dir) : NULL;
        if (ok && !d) { snprintf(err, cap, "%s can't be read", target_dir); ok = false; }
        for (struct dirent *e; d && ok && (e = readdir(d));) {
            static const char *const KEPT[] = {".", "..", ".git", ".gitignore", "README.md", "LICENSE", ".DS_Store", NULL};
            bool kept = false;
            for (int i = 0; KEPT[i] && !kept; i++) kept = strcmp(e->d_name, KEPT[i]) == 0;
            if (!kept) { snprintf(err, cap, "%s is there and not empty (%s): make the app in a new folder", target_dir, e->d_name); ok = false; }
        }
        if (d) closedir(d);
    }
    for (int writing = 0; writing < 2 && ok; writing++) { /* first look, so nothing half-made stays behind */
        static const char *const OWN[] = {"lyn.json", ".env", NULL};
        for (int i = 0; OWN[i] && ok; i++) {
            if (snprintf(p, sizeof(p), "%s/%s", target_dir, OWN[i]) >= (int)sizeof(p)) { snprintf(err, cap, "The path is too long"); ok = false; break; }
            if (!writing && access(p, F_OK) == 0) { snprintf(err, cap, "%s is already there", p); ok = false; break; }
            const LynBuf *b = i == 0 ? &cfg : &env;
            if (writing) {
                lyn_mkdir_p(target_dir);
                if (!lyn_write_file_atomic(p, b->data, b->len, i == 0 ? 0644 : 0600)) { snprintf(err, cap, "%s can't be written", p); ok = false; }
            }
        }
        for (const LynRuntimeFile *f = lyn_runtime_files; ok && f->name; f++) {
            const char *fname = starter_file(f, parts);
            if (!fname) continue;
            bool gitignore = strcmp(fname, ".gitignore") == 0;
            size_t el = lyn_ext_len(fname);
            if (snprintf(p, sizeof(p), "%s/%.*s%s", target_dir, (int)(strlen(fname) - el), fname, el ? dot_ext : "") >= (int)sizeof(p)) { snprintf(err, cap, "The path is too long"); ok = false; break; }
            if (gitignore && access(p, F_OK) == 0) { if (writing && !add_ignored(p, f)) { snprintf(err, cap, "%s can't be written", p); ok = false; } continue; }
            if (!writing && access(p, F_OK) == 0) { snprintf(err, cap, "%s is already there", p); ok = false; break; }
            char *text = with_ext(f, dot_ext); /* (the first page says its own name) */
            if (writing && !lyn_write_file_atomic(p, text, strlen(text), 0644)) { snprintf(err, cap, "%s can't be written", p); ok = false; }
            free(text);
        }
    }
    lynbuf_free(&cfg);
    lynbuf_free(&env);
    return ok;
}
