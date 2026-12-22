#define _POSIX_C_SOURCE 200809L
#include "lyn_project.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"
#include "lyn_crypto.h"
#include "lyn_runtime_files.h"

#include <libcob.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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
            size_t nl = strlen(de->d_name);
            if (nl > 6 && strcmp(de->d_name + nl - 6, ".lyncb") == 0) {
                lyn_arr_push(out_paths, lyn_str(full));
            }
        }
    }
    closedir(dp);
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
    if (bl > 6 && strcmp(buf + bl - 6, ".lyncb") == 0) buf[bl - 6] = '\0';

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

static void delete_tree(const char *path, int depth) {
    struct stat st;
    if (depth > 8 || lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) { unlink(path); return; }
    DIR *dp = opendir(path);
    struct dirent *de;
    while (dp && (de = readdir(dp)) != NULL) {
        char full[PATH_MAX];
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..") && snprintf(full, sizeof(full), "%s/%s", path, de->d_name) < (int)sizeof(full)) delete_tree(full, depth + 1);
    }
    if (dp) closedir(dp);
    rmdir(path);
}

/* Files of earlier versions of the app; another server may have just written one, so young ones stay */
static void drop_old(const char *dir, const char *prefix, const char *keep) {
    DIR *dp = opendir(dir);
    struct dirent *de;
    while (dp && (de = readdir(dp)) != NULL) {
        char full[PATH_MAX];
        struct stat st;
        if (strncmp(de->d_name, prefix, strlen(prefix)) != 0 || strstr(de->d_name, keep)) continue;
        if (snprintf(full, sizeof(full), "%s/%s", dir, de->d_name) < (int)sizeof(full) && lstat(full, &st) == 0 &&
            time(NULL) - st.st_mtime > 600) delete_tree(full, 0);
    }
    if (dp) closedir(dp);
}

/* ---- for a debugger: serve --debug ---- */

bool lyn_app_debug_build;

static bool run_tool(const char *const *list, LynBuf *out) {
    char *argv[16];
    size_t n = 0;
    while (list[n] && n < 15) { argv[n] = (char *)list[n]; n++; }
    argv[n] = NULL;
    return lyn_run_cobc(argv, out);
}

/* cobc names the .cob file it was given as the source of the machine code. #line changes that, and cobc takes it only in a
 * file that went through its preprocessor (.i): so that runs first, and then each line says which line of the .lyncb it is. */
static bool lines_of_source(const char *cob, const LynVal *map, const char *to) {
    LynBuf in, out;
    lynbuf_init(&in); lynbuf_init(&out);
    lynbuf_puts(&in, ""); lynbuf_puts(&out, "");
    const char *argv[] = {lyn_cobc(), "-E", "-free", cob, NULL};
    bool ok = run_tool(argv, &in);
    size_t at = 0, was = 0;
    const char *file = "";
    for (const char *l = in.data; ok && *l;) {
        size_t len = strcspn(l, "\n");
        if (strncmp(l, "#line ", 6) == 0) at = (size_t)strtoul(l + 6, NULL, 10);
        else {
            if (len && strspn(l, " \t\r") < len) {
                const LynVal *m = lyn_arr_get(map, at ? at - 1 : 0);
                const char *f = m ? lyn_obj_get_str(m, "file", cob) : cob;
                size_t ln = m ? (size_t)lyn_obj_get_int(m, "line", 1) : at;
                if (ln != was + 1 || strcmp(f, file) != 0) lynbuf_appendf(&out, "#line %zu \"%s\"\n", ln, f);
                lynbuf_append(&out, l, len);
                lynbuf_putc(&out, '\n');
                was = ln;
                file = f;
            }
            at++;
        }
        l += len + (l[len] ? 1 : 0);
    }
    ok = ok && lyn_write_file_atomic(to, out.data, out.len, 0644);
    lynbuf_free(&in); lynbuf_free(&out);
    return ok;
}

/* The library with what a debugger reads. When this doesn't work, the ordinary build says what is wrong with the app. */
static bool build_for_debugger(LynApp *app, const char *const *cob, size_t n, const char *lib) {
    char work[PATH_MAX], tmp[PATH_MAX + 20], syms[PATH_MAX + 20];
    if (strpbrk(app->root_dir, "\"\\\n") || snprintf(work, sizeof(work), "%s/.lyn-cache/debug_%d", app->root_dir, (int)getpid()) >= (int)sizeof(work) - 60) return false;
    lyn_mkdir_p(work);
    snprintf(tmp, sizeof(tmp), "%s/app." LIB_EXT, work);
    snprintf(syms, sizeof(syms), "%s.dSYM", lib);
    const char **argv = calloc(n + 24, sizeof(char *));
    char **made = calloc(n, sizeof(char *));
    size_t a = 0;
    argv[a++] = lyn_cobc();
    for (int i = 0; COBC_FLAGS[i]; i++) argv[a++] = COBC_FLAGS[i];
    for (int i = 0; LIB_FLAGS[i]; i++) argv[a++] = LIB_FLAGS[i];
    argv[a++] = "-g";
    argv[a++] = "-fgen-c-line-directives";
    argv[a++] = "--save-temps"; /* in the folder where cobc runs */
    argv[a++] = "-o";
    argv[a++] = tmp;
    bool ok = true;
    for (size_t i = 0; i < n && ok; i++) {
        const char *base = strrchr(cob[i], '/') + 1;
        made[i] = malloc(strlen(work) + strlen(base) + 4);
        sprintf(made[i], "%s/%.*si", work, (int)strlen(base) - 3, base); /* .cob -> .i */
        argv[a++] = made[i];
        ok = lines_of_source(cob[i], app->files[i]->line_map, made[i]);
    }
    LynBuf out;
    lynbuf_init(&out);
    ok = ok && lyn_run_in(work, (char *const *)argv, &out);
#if defined(__APPLE__)
    if (ok) { /* the lines are in the .o files, which don't stay: here they come into a folder beside the library */
        const char *sym[] = {"dsymutil", tmp, "-o", syms, NULL};
        delete_tree(syms, 0);
        ok = run_tool(sym, &out);
    }
#endif
    ok = ok && rename(tmp, lib) == 0;
    lynbuf_free(&out);
    for (size_t i = 0; i < n; i++) free(made[i]);
    free(made);
    free(argv);
    delete_tree(work, 0);
    return ok;
}

/* All generated .cob files in one shared library, made by cobc and kept in .lyn-cache/bin for the next start */
static bool build_library(LynApp *app, const char *const *cob, size_t n, const char *hash, char *out_path, size_t cap, LynVal *errors) {
    char dir[PATH_MAX], tmp[PATH_MAX], name[40];
    if (snprintf(dir, sizeof(dir), "%s/.lyn-cache/bin", app->root_dir) >= (int)sizeof(dir) - 80) {
        add_error(errors, "PATH", NULL, 0, "The path of this folder is too long");
        return false;
    }
    lyn_mkdir_p(dir);
    snprintf(name, sizeof(name), "app_v3_%.16s", hash);
    snprintf(out_path, cap, "%.*s/%s." LIB_EXT, PATH_MAX - 80, dir, name);
    if (access(out_path, R_OK) == 0) return true;
    if (lyn_app_debug_build) {
        if (build_for_debugger(app, cob, n, out_path)) { drop_old(dir, "app_", name); return true; }
        fprintf(stderr, "[lyn] no breakpoints in .lyncb files: the build for the debugger didn't work\n");
    }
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
    else drop_old(dir, "app_", name);
    lynbuf_free(&out);
    return ok;
}

static const char *first_arg(const LynVal *anns, const char *name, const char *fallback) {
    return lyn_as_str(lyn_arr_get(lyn_obj_get(lyn_obj_get(anns, name), "_args"), 0), fallback);
}

static void add_route(LynApp *app, LynVal *errors, const char *path, const LynVal *comp, const char *file) {
    const char *name = lyn_obj_get_str(comp, "name", "");
    for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
        LynVal *r = lyn_arr_get(app->routes, i);
        if (strcmp(lyn_obj_get_str(r, "path", ""), path) != 0) continue;
        char msg[512];
        snprintf(msg, sizeof(msg), "%s already has the address %s", lyn_obj_get_str(r, "component", ""), path);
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
        lyn_obj_set(app->functions, name, lyn_clone(fn));
        if (lyn_obj_has(anns, "Admin")) {
            LynVal *ad = lyn_obj_get(anns, "Admin"), *item = lyn_obj();
            lyn_obj_set_str(item, "name", name);
            lyn_obj_set_str(item, "label", lyn_obj_get_str(ad, "label", lyn_obj_get_str(fn, "short", name)));
            lyn_obj_set_str(item, "renderer", lyn_obj_get_str(ad, "renderer", "table"));
            lyn_obj_set_str(item, "group", lyn_obj_get_str(ad, "group", "General"));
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
    snprintf(stem, cap, "%.*s", (int)(bl > 6 ? bl - 6 : bl), base); /* without .lyncb */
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
        lyn_obj_set(app->components, name, mine);
        /* What browser code calls answers at /_lyn/rpc, and nothing else does */
        for (size_t i = 0; calls && i < calls->u.o.len; i++) lyn_obj_set(app->rpc, calls->u.o.entries[i].key, lyn_clone(calls->u.o.entries[i].val));
        if (lyn_obj_get_bool(c, "is_reactive", false)) {
            LynVal *code = lyn_browser_code(app->files[index], lyn_obj_get_str(c, "short", ""), NULL, -1, name, false);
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
    if (lyn_strcasecmp(stem, "Layout") == 0 && strrchr(file, '/') == file + pl) { free(app->layout_comp); app->layout_comp = lyn_strdup(name); return; }
    if (lyn_strcasecmp(stem, "NotFound") == 0 && strrchr(file, '/') == file + pl) { free(app->notfound_comp); app->notfound_comp = lyn_strdup(name); return; }
    if (!named && any_route(comps)) return; /* a file with @Route pages may keep other components beside them */
    char path[512];
    file_to_route(pages_dir, file, path, sizeof(path));
    add_route(app, errors, path, page, file);
}

/* Reads and compiles every .lyncb file of the app and registers what is in them */
static bool compile_app(LynApp *app, LynVal *errors) {
    const char *dir = app->root_dir;
    char src_dir[PATH_MAX], pages_dir[PATH_MAX], gen_dir[PATH_MAX], lib[PATH_MAX];
    if (strlen(dir) > PATH_MAX - 400) { add_error(errors, "PATH", NULL, 0, "The path of this folder is too long"); return false; }
    snprintf(src_dir, sizeof(src_dir), "%s/src", dir);
    snprintf(pages_dir, sizeof(pages_dir), "%s/src/pages", dir);
    snprintf(gen_dir, sizeof(gen_dir), "%s/.lyn-cache/gen", dir);
    LynVal *files = lyn_arr();
    lyn_source_files(src_dir, files);
    size_t n = lyn_arr_len(files);
    if (n > 1) qsort(files->u.a.items, n, sizeof(LynVal *), cmp_str_ptr);
    if (!n) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof(msg), "There are no .lyncb files in %s. Is this the folder of an app? A new one: lyncb new my-app", src_dir);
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
        if (lyn_app_debug_build) lynbuf_puts(&all, "-g ");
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
            else unlink(out);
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
        if (!ok) add_error(errors, "FILE", NULL, 0, "The folder .lyn-cache in the app can't be written");
        ok = ok && lyn_arr_len(errors) == before;
        char hash[65];
        lyn_sha256_hex((const uint8_t *)all.data, all.len, hash);
        memcpy(app->code_version, hash, 16);
        lynbuf_free(&all);
        if (ok) ok = build_library(app, (const char *const *)cob, n, hash, lib, sizeof(lib), errors);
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

LynVal *lyn_project_graph(const char *root_dir) {
    char src_dir[PATH_MAX], pages_dir[PATH_MAX];
    snprintf(src_dir, sizeof(src_dir), "%s/src", root_dir);
    snprintf(pages_dir, sizeof(pages_dir), "%s/src/pages", root_dir);
    LynVal *files = lyn_arr();
    lyn_source_files(src_dir, files);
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
        snprintf(path, sizeof(path), "%s/data/mail.log", app->root_dir);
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
        snprintf(path, sizeof(path), "%s/data/cache", app->root_dir);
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
            if (ectx.has_error) fprintf(stderr, "[lyn] @Init %s: %s\n", lyn_as_str(lyn_arr_get(inits, i), ""), ectx.error_msg);
            lyn_free(ectx.bindings);
            lyn_free(ectx.rpc_result);
            free(ectx.rendered_html);
            lyn_req_free(&rc);
            lyn_cobol_unlock();
            lyn_free(req);
        }
    }
}

/* check: only compile; no database is opened and no @Init runs */
static LynApp *load(const char *root_dir, bool check, LynVal **errors_out) {
    LynVal *errors = lyn_arr();
    char rp[PATH_MAX];
    const char *dir = realpath(root_dir ? root_dir : ".", rp) ? rp : (root_dir ? root_dir : ".");
    LynApp *app = (LynApp *)calloc(1, sizeof(LynApp));
    app->root_dir = lyn_strdup(dir);
    pthread_mutex_init(&app->mu, NULL);
    lyn_env_init(&app->env, dir);
    bool ok = true;

    char key_err[256] = "", path[PATH_MAX];
    if (!check && !lyn_env_validate_app_key(&app->env, key_err, sizeof(key_err))) {
        add_error(errors, "H-05", NULL, 0, key_err);
        ok = false;
    }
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
    }
    if (!app->config || app->config->type != LYN_OBJ) {
        lyn_free(app->config);
        app->config = lyn_obj();
        lyn_obj_set_str(app->config, "name", "Lyn COBOL App");
    }

    const char *db = check ? "" : lyn_obj_get_str(app->config, "database", "");
    if (!*db || strcmp(db, ":memory:") == 0) app->db = lyn_db_open(":memory:");
    else {
        snprintf(path, sizeof(path), "%s%s%s", *db == '/' ? "" : dir, *db == '/' ? "" : "/", db);
        app->db = lyn_db_open(path);
        if (!app->db) {
            char msg[PATH_MAX + 64];
            snprintf(msg, sizeof(msg), "The database %s can't be opened", path);
            add_error(errors, "DB", NULL, 0, msg);
            ok = false;
        }
    }
    if (app->db) lyn_session_ensure_schema(app->db);
    if (app->db) lyn_db_set_hook(app->db, db_table_live_hook, app);

    app->perms = lyn_perms_create(app->db);
    lyn_rl_init(&app->rl);
    open_cache(app);
    if (!check) {
        snprintf(path, sizeof(path), "%s/data/storage", dir);
        lyn_disk_init(&app->disk, path, lyn_env_app_key(&app->env));
    }
    open_mailer(app);
    lyn_live_init(&app->live);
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

    ok = ok && compile_app(app, errors);
    if (ok && !check) run_inits(app);
    if (!ok) { lyn_app_free(app); app = NULL; }
    if (errors_out) *errors_out = errors; else lyn_free(errors);
    return app;
}

/* Development: an app that doesn't compile. Every page shows the errors, and reloads when a file changes. */
LynApp *lyn_app_broken(const char *root_dir, const LynVal *errors) {
    LynApp *app = (LynApp *)calloc(1, sizeof(LynApp));
    app->root_dir = lyn_strdup(root_dir);
    pthread_mutex_init(&app->mu, NULL);
    lyn_env_init(&app->env, root_dir);
    app->config = lyn_obj();
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\" /><title>This app doesn't compile</title>"
                    "<meta name=\"lyn-hmr\" content=\"/_lyn/hmr\" /></head><body style=\"font-family:system-ui;margin:40px\">"
                    "<h1>This app doesn't compile</h1><pre style=\"white-space:pre-wrap\">");
    for (size_t i = 0; i < lyn_arr_len(errors); i++) {
        const LynVal *e = lyn_arr_get(errors, i);
        const char *file = lyn_obj_get_str(e, "file", "");
        LynBuf line;
        lynbuf_init(&line);
        if (*file) lynbuf_appendf(&line, "%s:%lld: ", file, (long long)lyn_obj_get_int(e, "line", 1));
        lynbuf_appendf(&line, "%s\n", lyn_obj_get_str(e, "message", ""));
        lyn_html_escape_into(line.data, line.len, &b);
        lynbuf_free(&line);
    }
    lynbuf_puts(&b, "</pre>");
    static const char *const JS[] = {"lyn.js", "nav.js", "hmr.js", NULL};
    for (int i = 0; JS[i]; i++) lynbuf_appendf(&b, "<script src=\"/_lyn/assets/%s?v=%s\" data-lyn-runtime></script>", JS[i], lyn_runtime_version());
    lynbuf_puts(&b, "</body></html>\n");
    char hash[65];
    lyn_sha256_hex((const uint8_t *)b.data, b.len, hash);
    memcpy(app->code_version, hash, 16);
    app->error_page = lynbuf_steal(&b);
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
    snprintf(dir, sizeof(dir), "%s/public", app->root_dir);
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

bool lyn_app_build(const char *root_dir, LynVal **errors_out) {
    LynApp *app = load(root_dir, true, errors_out);
    lyn_app_free(app);
    return app != NULL;
}

/* The files of runtime/new/, with one example of a layout, a page, a component and a server function */
bool lyn_app_scaffold_new(const char *target_dir, char *err, size_t cap) {
    char p[PATH_MAX];
    if (!target_dir || !*target_dir) { snprintf(err, cap, "Where to? lyncb new <dir>"); return false; }
    for (int writing = 0; writing < 2; writing++) { /* first look, so nothing half-made stays behind */
        for (const LynRuntimeFile *f = lyn_runtime_files; f->name; f++) {
            if (strncmp(f->name, "new/", 4) != 0) continue;
            const char *name = f->name + 4, *dot = strcmp(name, "gitignore") == 0 || strncmp(name, "vscode/", 7) == 0 ? "." : "";
            if (snprintf(p, sizeof(p), "%s/%s%s", target_dir, dot, name) >= (int)sizeof(p)) { snprintf(err, cap, "The path is too long"); return false; }
            if (!writing && access(p, F_OK) == 0) { snprintf(err, cap, "%s is already there", p); return false; }
            if (writing && !lyn_write_file_atomic(p, f->data, f->len, 0644)) { snprintf(err, cap, "%s can't be written", p); return false; }
        }
    }
    return true;
}
