/* What the commands new and make:* need: how this program is called, where the app is, and new files with names that
 * keep their order. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_make.h"
#include "lyn_db.h"
#include "lyn_lang.h"
#include "lyn_runtime_files.h"

#include <ctype.h>
#include <dirent.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---------------- The command ---------------- */

static bool self_path(char out[PATH_MAX]) {
    char raw[PATH_MAX];
#if defined(__APPLE__)
    uint32_t room = sizeof(raw);
    if (_NSGetExecutablePath(raw, &room) != 0) return false;
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (n <= 0) return false;
    raw[n] = '\0';
#endif
    return realpath(raw, out) != NULL;
}

char *lyn_shell_quote(const char *s) {
    LynBuf b;
    lynbuf_init(&b);
    if (*s && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./:@%+=,") == strlen(s)) lynbuf_puts(&b, s);
    else {
        lynbuf_putc(&b, '\'');
        for (; *s; s++) if (*s == '\'') lynbuf_puts(&b, "'\\''"); else lynbuf_putc(&b, *s);
        lynbuf_putc(&b, '\'');
    }
    return lynbuf_steal(&b);
}

char *lyn_command_name(void) {
    char self[PATH_MAX], try[PATH_MAX], real[PATH_MAX];
    if (!self_path(self)) return lyn_strdup(LYN_TOOL);
    /* the first one that the shell would find: another program of this name isn't this one */
    for (const char *p = getenv("PATH"); p && *p;) {
        size_t n = strcspn(p, ":");
        bool fits = n && snprintf(try, sizeof(try), "%.*s/" LYN_TOOL, (int)n, p) < (int)sizeof(try);
        /* (a relative folder on the PATH is another one after the cd) */
        if (fits && *p == '/' && access(try, X_OK) == 0) { if (realpath(try, real) && strcmp(real, self) == 0) return lyn_strdup(LYN_TOOL); break; }
        p += n + (p[n] == ':');
    }
    return lyn_shell_quote(self);
}

/* ---------------- The app ---------------- */

static bool has_source(const char *dir, int depth) {
    DIR *d = opendir(dir);
    bool found = false;
    for (struct dirent *e; d && !found && (e = readdir(d)) != NULL;) {
        char p[PATH_MAX];
        if (e->d_name[0] == '.' || snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p)) continue;
        found = lyn_ext_len(e->d_name) || (depth < 8 && has_source(p, depth + 1));
    }
    if (d) closedir(d);
    return found;
}

/* An app of the first versions may have no lyn.json: source files in ui/ or src/ make one, too */
static bool old_app(const char *dir) {
    char ui[PATH_MAX + 8], src[PATH_MAX + 8];
    snprintf(ui, sizeof(ui), "%s/ui", dir);
    snprintf(src, sizeof(src), "%s/src", dir);
    return has_source(ui, 0) || has_source(src, 0);
}

bool lyn_find_app(const char *dir, char *out, size_t cap, char *why, size_t why_cap) {
    char at[PATH_MAX], json[PATH_MAX + 16];
    struct stat st;
    if (!realpath(dir, at) || stat(at, &st) != 0 || !S_ISDIR(st.st_mode)) { snprintf(why, why_cap, "There is no folder %s", dir); return false; }
    char start[PATH_MAX];
    snprintf(start, sizeof(start), "%s", at);
    for (;;) {
        snprintf(json, sizeof(json), "%s/lyn.json", strcmp(at, "/") == 0 ? "" : at);
        if (access(json, F_OK) == 0 || (strcmp(at, start) == 0 && old_app(at))) return (size_t)snprintf(out, cap, "%s", at) < cap;
        char *slash = strrchr(at, '/');
        if (!slash || strcmp(at, "/") == 0) break;
        slash[slash == at ? 1 : 0] = '\0';
    }
    char *tool = lyn_command_name();
    snprintf(why, why_cap, "There is no lyn.json in %s or above: %s new my-app makes an app", start, tool);
    free(tool);
    return false;
}

/* ---------------- New files ---------------- */

/* The time that a migration's name begins with, or 0 */
static time_t stamp_of(const char *name) {
    static const char PATTERN[] = "dddd_dd_dd_dddddd";
    for (size_t i = 0; PATTERN[i]; i++) if (PATTERN[i] == 'd' ? !isdigit((unsigned char)name[i]) : name[i] != '_') return 0; /* (also at its end) */
    struct tm t;
    memset(&t, 0, sizeof(t));
    if (sscanf(name, "%4d_%2d_%2d_%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    t.tm_year -= 1900;
    t.tm_mon -= 1;
    return timegm(&t);
}

bool lyn_migration_path(const char *dir, const char *what, char *out, size_t cap) {
    time_t now = time(NULL);
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        time_t at = stamp_of(e->d_name);
        if (at >= now) now = at + 1;
    }
    if (d) closedir(d);
    struct tm t;
    char stamp[32];
    gmtime_r(&now, &t);
    strftime(stamp, sizeof(stamp), "%Y_%m_%d_%H%M%S", &t);
    return (size_t)snprintf(out, cap, "%s/%s_%s.sql", dir, stamp, what) < cap;
}

/* "price-list" -> "PriceList", "teas/[id]" -> "TeasId"; as a title "Price list" */
static void names_of(const char *name, char comp[100], char title[100]) {
    size_t c = 0, t = 0;
    bool up = true;
    for (const char *p = name; *p && c < 98; p++) {
        if (!isalnum((unsigned char)*p)) { up = true; continue; }
        comp[c++] = up ? (char)toupper((unsigned char)*p) : *p;
        up = false;
    }
    comp[c] = '\0';
    const char *last = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
    for (const char *p = last; *p && t < 98; p++) {
        if (isalnum((unsigned char)*p)) title[t++] = *p;
        else if (t && title[t - 1] != ' ' && p[1]) title[t++] = ' ';
    }
    title[t] = '\0';
    title[0] = (char)toupper((unsigned char)title[0]);
}

/* The file, and the folders above it that aren't there */
static bool write_below(const char *path, const char *text, size_t len) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) { *slash = '\0'; if (!lyn_mkdir_p(dir)) return false; }
    return lyn_write_file_atomic(path, text, len, 0644);
}

static bool make_file(const char *path, const char *starter, const char *name, char *why, size_t cap) {
    char comp[100], title[100], file[60];
    snprintf(file, sizeof(file), "make/%s" LYN_EXT, starter);
    names_of(name, comp, title);
    const LynRuntimeFile *f = lyn_runtime_file(file);
    LynBuf b;
    lynbuf_init(&b);
    for (const char *p = f ? (const char *)f->data : ""; *p;) {
        if (strncmp(p, "__NAME__", 8) == 0) { lynbuf_puts(&b, comp); p += 8; }
        else if (strncmp(p, "__TITLE__", 9) == 0) { lynbuf_puts(&b, title); p += 9; }
        else lynbuf_putc(&b, *p++);
    }
    bool ok = b.data && write_below(path, b.data, b.len);
    lynbuf_free(&b);
    if (!ok) snprintf(why, cap, "%s can't be written", path);
    return ok;
}

/* The parts between the slashes: letters, digits, - and _, or [name] in a page's address */
static bool page_name(const char *s) {
    for (const char *p = s;; p++) {
        size_t n = strcspn(p, "/");
        bool in = n > 2 && p[0] == '[' && p[n - 1] == ']';
        const char *a = p + in, *z = p + n - in;
        if (a >= z || !isalpha((unsigned char)*a) || n > 64) return false;
        for (; a < z; a++) if (!isalnum((unsigned char)*a) && *a != '_' && (*a != '-' || in)) return false;
        p += n;
        if (!*p) return strlen(s) < 200;
    }
}

bool lyn_make_page(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap) {
    if (!p->pages[0]) { snprintf(why, why_cap, "This app has no pages folder (lyn.json \"pages\": false)"); return false; }
    if (!page_name(name)) { snprintf(why, why_cap, "\"%.200s\" isn't a page's name: letters, digits, - and _, as in about, shop/price-list or teas/[id]", name); return false; }
    char file[220];
    snprintf(file, sizeof(file), "%s", name);
    char *base = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
    if (LYN_FILES_UPPER) *base = (char)toupper((unsigned char)*base);
    bool fits, there = lyn_source_target(p->pages, file, p->ext, out, cap, &fits);
    if (!fits) { snprintf(why, why_cap, "The path is too long"); return false; }
    if (there) { snprintf(why, why_cap, "%s is already there", lyn_paths_rel(p, out)); return false; }
    return make_file(out, "page", name, why, why_cap);
}

bool lyn_make_component(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap) {
    size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
    if (!isalpha((unsigned char)*name) || name[n] || n > 60) { snprintf(why, why_cap, "\"%.200s\" isn't a component's name: letters and digits, as in PriceTag", name); return false; }
    char comp[100], title[100];
    names_of(name, comp, title);
    bool fits, there = lyn_source_target(p->components, comp, p->ext, out, cap, &fits);
    if (!fits) { snprintf(why, why_cap, "The path is too long"); return false; }
    if (there) { snprintf(why, why_cap, "%s is already there", lyn_paths_rel(p, out)); return false; }
    return make_file(out, "component", comp, why, why_cap);
}

bool lyn_make_migration(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap) {
    size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
    if (!n || name[n] || n > 100) { snprintf(why, why_cap, "\"%.200s\" isn't a migration's name: letters, digits and _, as in create_notes", name); return false; }
    if (!lyn_migration_path(p->migrations, name, out, cap)) { snprintf(why, why_cap, "The path is too long"); return false; }
    char table[110] = "";
    if (strncmp(name, "create_", 7) == 0) snprintf(table, sizeof(table), "%s", name + 7);
    n = strlen(table);
    if (n > 6 && strcmp(table + n - 6, "_table") == 0) table[n - 6] = '\0';
    LynBuf b;
    lynbuf_init(&b);
    char *q = lyn_db_name(table);
    if (*table) lynbuf_appendf(&b, "CREATE TABLE %s (\n    id INTEGER PRIMARY KEY AUTOINCREMENT,\n    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP\n);\n-- down\nDROP TABLE %s;\n", q, q);
    else lynbuf_puts(&b, "-- ALTER TABLE notes ADD COLUMN color TEXT NOT NULL DEFAULT '';\n-- down\n-- ALTER TABLE notes DROP COLUMN color;\n");
    free(q);
    bool ok = write_below(out, b.data, b.len);
    lynbuf_free(&b);
    if (!ok) snprintf(why, why_cap, "%s can't be written", out);
    return ok;
}
