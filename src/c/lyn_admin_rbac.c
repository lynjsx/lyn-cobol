/* The Admin Console's Access Control: the permission keys the project's source uses, roles (lyn_roles: name is the
 * slug the code and the users table use, label the name people read, rid the id the console uses), user groups and
 * what a user ends up allowed to do. The checks themselves are lyn_perms_* (lyn_auth.c). */
#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_devtools.h"
#include "lyn_project.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Keys, labels, categories (the same words as lyn-php's)
 * ========================================================================= */

static char *norm_key(const char *k) {
    char *t = lyn_trim_alloc(k ? k : "");
    for (char *p = t; *p; p++) *p = (char)tolower((unsigned char)*p);
    return t;
}

static bool valid_key(const char *k) {
    size_t n = strlen(k);
    if (n == 0 || n > 189) return false;
    if (strcmp(k, "*") == 0) return true;
    if (!islower((unsigned char)k[0]) && !isdigit((unsigned char)k[0])) return false;
    for (const char *p = k; *p; p++)
        if (!islower((unsigned char)*p) && !isdigit((unsigned char)*p) && !strchr("._:*-", *p)) return false;
    return true;
}

static void humanize_word(const char *w, size_t n, LynBuf *out) {
    bool up = true;
    for (size_t i = 0; i < n; i++) {
        char c = w[i];
        if (i > 0 && islower((unsigned char)w[i - 1]) && isupper((unsigned char)c)) { lynbuf_putc(out, ' '); up = true; }
        if (c == '_' || c == '-') { lynbuf_putc(out, ' '); up = true; continue; }
        lynbuf_putc(out, up ? (char)toupper((unsigned char)c) : c);
        up = c == ' ';
    }
}

static char *humanize_key(const char *key) {
    if (strcmp(key, "*") == 0) return lyn_strdup("Full Access (All Permissions)");
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    const char *p = key;
    bool first = true;
    while (*p) {
        size_t n = strcspn(p, ".:");
        if (n) {
            if (!first) lynbuf_puts(&b, " \xe2\x80\x94 ");
            humanize_word(p, n, &b);
            first = false;
        }
        p += n;
        while (*p == '.' || *p == ':') p++;
    }
    return lynbuf_steal(&b);
}

static char *category_of(const char *key) {
    if (strcmp(key, "*") == 0) return lyn_strdup("System");
    size_t n = strcspn(key, ".:");
    if (!key[n] || n == 0) return lyn_strdup("General");
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    humanize_word(key, n, &b);
    return lynbuf_steal(&b);
}

/* "Sales Team" -> "sales_team" */
static char *slugify(const char *text) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    bool gap = false;
    for (const char *p = text; *p; p++) {
        if (isalnum((unsigned char)*p)) {
            if (gap && b.len) lynbuf_putc(&b, '_');
            lynbuf_putc(&b, (char)tolower((unsigned char)*p));
            gap = false;
        } else gap = true;
    }
    if (!b.len) lynbuf_puts(&b, "custom");
    return lynbuf_steal(&b);
}

bool lyn_rbac_matches(const char *grant, const char *needed) {
    char *g = norm_key(grant), *n = norm_key(needed);
    bool ok = *g && *n && lyn_perm_match_pattern(g, n);
    free(g);
    free(n);
    return ok;
}

static void push_unique(LynVal *arr, const char *s) {
    for (size_t i = 0; i < lyn_arr_len(arr); i++) if (strcmp(lyn_as_str(lyn_arr_get(arr, i), ""), s) == 0) return;
    lyn_arr_push(arr, lyn_str(s));
}

static int cmp_strs(const void *a, const void *b) {
    return strcmp(lyn_as_str(*(LynVal *const *)a, ""), lyn_as_str(*(LynVal *const *)b, ""));
}

static void sort_strs(LynVal *arr) {
    if (lyn_arr_len(arr) > 1) qsort(arr->u.a.items, lyn_arr_len(arr), sizeof(LynVal *), cmp_strs);
}

static LynVal *params1(LynVal *v) { LynVal *a = lyn_arr(); lyn_arr_push(a, v); return a; }

/* =========================================================================
 * A change: all of its statements, or none
 * ========================================================================= */

static __thread bool change_failed;
static __thread char change_error[512];
static __thread unsigned failures_before;

/* A statement of the change; the first one that fails is remembered, and nothing of the change stays */
static int64_t run(LynDb *db, const char *sql, const LynVal *args) {
    int64_t n = lyn_db_exec(db, sql, args);
    if (n < 0 && !change_failed) {
        change_failed = true;
        snprintf(change_error, sizeof(change_error), "%s", db->last_err);
    }
    return n;
}

bool lyn_rbac_begin(LynDb *db) {
    change_failed = false;
    change_error[0] = '\0';
    failures_before = lyn_db_read_failures(NULL);
    if (lyn_db_begin(db)) return true;
    change_failed = true;
    snprintf(change_error, sizeof(change_error), "%s", db->last_err);
    return false;
}

/* Also a read that failed: what the change was checked with isn't all there is */
const char *lyn_rbac_error(void) {
    const char *why;
    if (!change_failed && lyn_db_read_failures(&why) != failures_before) {
        change_failed = true;
        snprintf(change_error, sizeof(change_error), "%s", why);
    }
    return change_failed ? change_error : NULL;
}

bool lyn_rbac_end(LynDb *db, bool keep) {
    if (keep && !lyn_rbac_error()) {
        if (lyn_db_commit(db)) return true;
        change_failed = true;
        snprintf(change_error, sizeof(change_error), "%s", db->last_err);
        return false;
    }
    lyn_db_end_request(db); /* rolls back */
    return false;
}

void lyn_rbac_audit(LynDb *db, const char *actor, const char *action, const char *target, const char *detail) {
    LynVal *a = lyn_arr();
    lyn_arr_push(a, lyn_str(actor));
    lyn_arr_push(a, lyn_str(action));
    lyn_arr_push(a, lyn_str(target));
    lyn_arr_push(a, lyn_str(detail));
    run(db, "INSERT INTO lyn_permission_audit (actor, action, target, detail) VALUES (?, ?, ?, ?)", a);
    lyn_free(a);
}

/* =========================================================================
 * Permission objects: from the source, and the database's
 * ========================================================================= */

static void add_perm(LynVal *catalog, const char *raw, LynVal *source, const char *label, const char *category,
                     const char *description, bool custom) {
    char *copy = lyn_strdup(raw), *save = NULL;
    for (char *tok = strtok_r(copy, "|,", &save); tok; tok = strtok_r(NULL, "|,", &save)) {
        char *key = norm_key(tok);
        if (!*key) { free(key); continue; }
        LynVal *e = lyn_obj_get(catalog, key);
        if (!e) {
            e = lyn_obj();
            char *h = humanize_key(key), *c = category_of(key);
            lyn_obj_set_str(e, "key", key);
            lyn_obj_set_str(e, "label", label && *label ? label : h);
            lyn_obj_set_str(e, "category", category && *category ? category : c);
            lyn_obj_set_str(e, "description", description ? description : "");
            lyn_obj_set_bool(e, "isCustom", custom);
            lyn_obj_set(e, "sources", lyn_arr());
            lyn_obj_set(catalog, key, e);
            free(h);
            free(c);
        } else {
            char *h = humanize_key(key), *c = category_of(key);
            if (label && *label && strcmp(lyn_obj_get_str(e, "label", ""), h) == 0) lyn_obj_set_str(e, "label", label);
            if (category && *category && strcmp(lyn_obj_get_str(e, "category", ""), c) == 0) lyn_obj_set_str(e, "category", category);
            if (description && *description && !*lyn_obj_get_str(e, "description", "")) lyn_obj_set_str(e, "description", description);
            if (custom) lyn_obj_set_bool(e, "isCustom", true);
            free(h);
            free(c);
        }
        LynVal *sources = lyn_obj_get(e, "sources");
        char *sig = lyn_json_stringify(source);
        bool dup = false;
        for (size_t i = 0; i < lyn_arr_len(sources) && !dup; i++) {
            char *other = lyn_json_stringify(lyn_arr_get(sources, i));
            dup = strcmp(other, sig) == 0;
            free(other);
        }
        free(sig);
        if (!dup) lyn_arr_push(sources, lyn_clone(source));
        free(key);
    }
    free(copy);
    lyn_free(source);
}

static LynVal *source(const char *kind, const char *tag, const char *component, const char *file, int line) {
    LynVal *s = lyn_obj();
    lyn_obj_set_str(s, "kind", kind);
    lyn_obj_set_str(s, "tag", tag);
    if (component) lyn_obj_set(s, "component", *component ? lyn_str(component) : lyn_null());
    if (file) lyn_obj_set_str(s, "file", file);
    if (line > 0) lyn_obj_set_int(s, "line", line);
    return s;
}

/* The PROGRAM-ID a position is in (the last one before it), or the next one for an annotation above it */
static void program_at(const char *code, size_t off, bool next, char *out, size_t cap) {
    out[0] = '\0';
    const char *p = code, *hit = NULL;
    while ((p = strstr(p, "PROGRAM-ID.")) != NULL) {
        if ((size_t)(p - code) < off) hit = p;
        else { if (next) hit = p; break; }
        p += 11;
    }
    if (next && hit && (size_t)(hit - code) < off) hit = NULL;
    if (!hit) return;
    hit += 11;
    while (*hit == ' ' || *hit == '\t') hit++;
    size_t n = 0;
    while (hit[n] && (isalnum((unsigned char)hit[n]) || hit[n] == '-' || hit[n] == '_')) n++;
    snprintf(out, cap, "%.*s", (int)n, hit);
}

static int line_of(const char *code, size_t off) {
    int line = 1;
    for (size_t i = 0; i < off && code[i]; i++) if (code[i] == '\n') line++;
    return line;
}

/* The text in quotes at p ("..." or '...'), or NULL */
static char *quoted(const char *p, const char **end) {
    while (*p == ' ' || *p == '\t') p++;
    char q = *p;
    if (q != '"' && q != '\'') return NULL;
    const char *close = strchr(p + 1, q);
    if (!close || close - p > 400) return NULL;
    if (end) *end = close + 1;
    return lyn_strndup(p + 1, (size_t)(close - p - 1));
}

static bool is_function(const LynApp *app, const char *prog) {
    return app && app->functions && lyn_obj_has(app->functions, prog);
}

static void scan_file(const LynApp *app, LynVal *catalog, const char *code, const char *rel) {
    char prog[128];
    /* permission="key" on a tag */
    for (const char *p = code; (p = strstr(p, "permission")) != NULL; p += 10) {
        if (p > code && (isalnum((unsigned char)p[-1]) || p[-1] == '-' || p[-1] == '_')) continue;
        const char *q = p + 10;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') continue;
        char *key = quoted(q + 1, NULL);
        if (!key) continue;
        const char *lt = p;
        while (lt > code && *lt != '<' && *lt != '>') lt--;
        if (*lt != '<') { free(key); continue; }
        size_t n = 0;
        while (lt[1 + n] && (isalnum((unsigned char)lt[1 + n]) || strchr("_.:-", lt[1 + n]))) n++;
        char tag[96];
        snprintf(tag, sizeof(tag), "<%.*s permission>", (int)(n < 80 ? n : 80), lt + 1);
        program_at(code, (size_t)(p - code), false, prog, sizeof(prog));
        add_perm(catalog, key, source(isupper((unsigned char)lt[1]) ? "jsx_component" : "jsx_tag", tag, prog, rel, line_of(code, (size_t)(p - code))),
                 NULL, NULL, NULL, false);
        free(key);
    }
    /* *> @Permission("key") above a program */
    for (const char *p = code; (p = strstr(p, "@Permission(")) != NULL; p += 12) {
        char *key = quoted(p + 12, NULL);
        if (!key) continue;
        program_at(code, (size_t)(p - code), true, prog, sizeof(prog));
        add_perm(catalog, key, source(is_function(app, prog) ? "function_attr" : "component_attr", "*> @Permission", prog, rel,
                                      line_of(code, (size_t)(p - code))), NULL, NULL, NULL, false);
        free(key);
    }
    /* CALL "LYN-AUTH-CAN" USING "key" ..., and CALL "LYN-PERM-GRANT-ROLE" USING "role" "key" */
    static const char *const CALLS[] = {"\"LYN-AUTH-CAN\"", "\"LYN-PERM-GRANT-ROLE\"", NULL};
    for (int c = 0; CALLS[c]; c++) {
        size_t cl = strlen(CALLS[c]);
        for (const char *p = code; (p = strstr(p, CALLS[c])) != NULL; p += cl) {
            const char *q = p + cl;
            while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
            if (strncmp(q, "USING", 5) != 0) continue;
            q += 5;
            while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
            const char *end = NULL;
            char *first = quoted(q, &end);
            if (!first) continue;
            char *key = first;
            if (c == 1) {
                const char *r = end;
                while (*r == ' ' || *r == '\t' || *r == '\n' || *r == '\r') r++;
                key = quoted(r, NULL);
                free(first);
                if (!key) continue;
            }
            program_at(code, (size_t)(p - code), false, prog, sizeof(prog));
            add_perm(catalog, key, c == 0 ? source("component_body", "LYN-AUTH-CAN", prog, rel, line_of(code, (size_t)(p - code)))
                                          : source("defined", "LYN-PERM-GRANT-ROLE", prog, rel, line_of(code, (size_t)(p - code))),
                     NULL, NULL, NULL, false);
            free(key);
        }
    }
}

static int cmp_perm(const void *a, const void *b) {
    const LynVal *x = *(LynVal *const *)a, *y = *(LynVal *const *)b;
    int c = lyn_strcasecmp(lyn_obj_get_str(x, "category", ""), lyn_obj_get_str(y, "category", ""));
    return c ? c : lyn_strcasecmp(lyn_obj_get_str(x, "key", ""), lyn_obj_get_str(y, "key", ""));
}

LynVal *lyn_rbac_permissions(LynApp *app) {
    LynVal *catalog = lyn_obj();
    LynVal *files = app && app->root_dir ? lyn_project_files(app->root_dir) : lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(files); i++) {
        const char *abs = lyn_as_str(lyn_arr_get(files, i), "");
        char *code = lyn_read_file_alloc(abs, NULL);
        if (code) scan_file(app, catalog, code, app->paths ? lyn_paths_rel(app->paths, abs) : abs);
        free(code);
    }
    lyn_free(files);
    if (app && app->db) {
        LynVal *rows = lyn_db_query(app->db, "SELECT name, label, group_name, description, is_custom FROM lyn_permissions ORDER BY name", NULL);
        for (size_t i = 0; i < lyn_arr_len(rows); i++) {
            const LynVal *r = lyn_arr_get(rows, i);
            bool custom = lyn_obj_get_int(r, "is_custom", 0) != 0;
            const char *group = lyn_obj_get_str(r, "group_name", "");
            add_perm(catalog, lyn_obj_get_str(r, "name", ""),
                     custom ? source("custom", "Admin Custom", NULL, NULL, 0) : source("defined", "lyn_permissions", NULL, NULL, 0),
                     lyn_obj_get_str(r, "label", ""), strcmp(group, "general") == 0 ? "" : group, lyn_obj_get_str(r, "description", ""), custom);
        }
        lyn_free(rows);
    }
    LynVal *list = lyn_arr();
    for (size_t i = 0; i < catalog->u.o.len; i++) {
        lyn_arr_push(list, lyn_clone(catalog->u.o.entries[i].val));
    }
    lyn_free(catalog);
    if (lyn_arr_len(list) > 1) qsort(list->u.a.items, lyn_arr_len(list), sizeof(LynVal *), cmp_perm);
    return list;
}

LynVal *lyn_rbac_save_permission(LynDb *db, const LynVal *body, char *err, size_t cap) {
    char *key = norm_key(lyn_obj_get_str(body, "key", ""));
    if (!valid_key(key)) {
        snprintf(err, cap, "Invalid permission key '%.200s'. Use lowercase letters, numbers, dots, colons, underscores, or hyphens (e.g. 'tasks.delete').",
                 lyn_obj_get_str(body, "key", ""));
        free(key);
        return NULL;
    }
    char *label = lyn_trim_alloc(lyn_obj_get_str(body, "label", "")), *cat = lyn_trim_alloc(lyn_obj_get_str(body, "category", ""));
    char *desc = lyn_trim_alloc(lyn_obj_get_str(body, "description", ""));
    if (!*label) { free(label); label = humanize_key(key); }
    if (!*cat) { free(cat); cat = category_of(key); }
    LynVal *a = lyn_arr();
    lyn_arr_push(a, lyn_str(key));
    lyn_arr_push(a, lyn_str(label));
    lyn_arr_push(a, lyn_str(cat));
    lyn_arr_push(a, lyn_str(desc));
    run(db, "INSERT INTO lyn_permissions (name, label, group_name, description, is_custom) VALUES (?, ?, ?, ?, 1) "
                    "ON CONFLICT(name) DO UPDATE SET label = excluded.label, group_name = excluded.group_name, "
                    "description = excluded.description", a); /* (one that code defines stays code's: it can't be deleted here) */
    lyn_free(a);
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "key", key);
    lyn_obj_set_str(o, "label", label);
    lyn_obj_set_str(o, "category", cat);
    lyn_obj_set_str(o, "description", desc);
    lyn_obj_set_bool(o, "isCustom", true);
    free(key); free(label); free(cat); free(desc);
    return o;
}

bool lyn_rbac_delete_permission(LynDb *db, const char *raw) {
    char *key = norm_key(raw);
    bool deleted = false;
    if (*key) {
        LynVal *a = params1(lyn_str(key));
        deleted = run(db, "DELETE FROM lyn_permissions WHERE name = ? AND is_custom = 1", a) > 0;
        if (deleted) run(db, "DELETE FROM lyn_role_permissions WHERE permission_name = ?", a);
        lyn_free(a);
    }
    free(key);
    return deleted;
}

/* =========================================================================
 * Roles
 * ========================================================================= */

static LynVal *role_perms(LynDb *db, const char *slug) {
    LynVal *a = params1(lyn_str(slug)), *out = lyn_arr();
    LynVal *rows = lyn_db_query(db, "SELECT permission_name FROM lyn_role_permissions WHERE role_name = ? AND effect = 'allow' ORDER BY permission_name", a);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        char *k = norm_key(lyn_obj_get_str(lyn_arr_get(rows, i), "permission_name", ""));
        if (*k) push_unique(out, k);
        free(k);
    }
    lyn_free(rows);
    lyn_free(a);
    sort_strs(out);
    return out;
}

static LynVal *role_object(LynDb *db, const LynVal *r) {
    const char *slug = lyn_obj_get_str(r, "name", ""), *label = lyn_obj_get_str(r, "label", "");
    LynVal *o = lyn_obj(), *perms = role_perms(db, slug), *gids = lyn_arr();
    LynVal *a = params1(lyn_str(slug));
    LynVal *rows = lyn_db_query(db, "SELECT DISTINCT group_id FROM lyn_user_group_roles WHERE role_name = ? AND group_id IN (SELECT id FROM lyn_user_groups) ORDER BY group_id", a);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) lyn_arr_push(gids, lyn_int(lyn_obj_get_int(lyn_arr_get(rows, i), "group_id", 0)));
    lyn_free(rows);
    lyn_free(a);
    lyn_obj_set_int(o, "id", lyn_obj_get_int(r, "rid", 0));
    lyn_obj_set_str(o, "slug", slug);
    lyn_obj_set_str(o, "name", *label ? label : slug);
    lyn_obj_set_str(o, "description", lyn_obj_get_str(r, "description", ""));
    lyn_obj_set_bool(o, "isSystem", false);
    lyn_obj_set_int(o, "permissionCount", (int64_t)lyn_arr_len(perms));
    lyn_obj_set(o, "permissions", perms);
    lyn_obj_set_int(o, "groupCount", (int64_t)lyn_arr_len(gids));
    lyn_obj_set(o, "groupIds", gids);
    return o;
}

LynVal *lyn_rbac_roles(LynDb *db) {
    LynVal *out = lyn_arr();
    if (!db) return out;
    lyn_perms_number_roles(db);
    LynVal *rows = lyn_db_query(db, "SELECT rid, name, label, description FROM lyn_roles ORDER BY lower(coalesce(nullif(label, ''), name))", NULL);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) lyn_arr_push(out, role_object(db, lyn_arr_get(rows, i)));
    lyn_free(rows);
    return out;
}

LynVal *lyn_rbac_role(LynDb *db, int64_t id) {
    if (!db || id <= 0) return NULL;
    LynVal *a = params1(lyn_int(id));
    LynVal *row = lyn_db_query_one(db, "SELECT rid, name, label, description FROM lyn_roles WHERE rid = ?", a);
    lyn_free(a);
    LynVal *o = row ? role_object(db, row) : NULL;
    lyn_free(row);
    return o;
}

/* The keys a role is to have, as they are stored; NULL and err for one that is none. What the role already has (code may
 * have given it a key this page wouldn't make) can stay. */
static LynVal *wanted_perms(LynDb *db, const char *slug, const LynVal *perms, char *err, size_t cap) {
    LynVal *want = lyn_arr(), *has = slug ? role_perms(db, slug) : lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(perms); i++) {
        char *raw = lyn_to_cstr_alloc(lyn_arr_get(perms, i)), *k = norm_key(raw);
        bool ok = valid_key(k);
        for (size_t j = 0; j < lyn_arr_len(has) && !ok; j++) ok = strcmp(lyn_as_str(lyn_arr_get(has, j), ""), k) == 0;
        if (ok) push_unique(want, k);
        else snprintf(err, cap, "Invalid permission key '%.200s'.", raw);
        free(raw);
        free(k);
        if (!ok) { lyn_free(want); want = NULL; break; }
    }
    lyn_free(has);
    return want;
}

/* The role's allow rules become exactly want (its deny rules stay) */
static void set_role_perms(LynDb *db, const char *slug, const LynVal *want) {
    LynVal *a = params1(lyn_str(slug));
    run(db, "DELETE FROM lyn_role_permissions WHERE role_name = ? AND effect = 'allow'", a);
    lyn_free(a);
    for (size_t i = 0; i < lyn_arr_len(want); i++) {
        LynVal *b = lyn_arr();
        lyn_arr_push(b, lyn_str(slug));
        lyn_arr_push(b, lyn_clone(lyn_arr_get(want, i)));
        run(db, "INSERT OR IGNORE INTO lyn_role_permissions (role_name, permission_name, effect) VALUES (?, ?, 'allow')", b);
        lyn_free(b);
    }
}

LynVal *lyn_rbac_save_role(LynDb *db, const LynVal *body, char *err, size_t cap) {
    int64_t id = lyn_as_int(lyn_obj_get(body, "id"), 0);
    char *name = lyn_trim_alloc(lyn_obj_get_str(body, "name", "")), *desc = lyn_trim_alloc(lyn_obj_get_str(body, "description", ""));
    const char *slug_in = lyn_obj_get_str(body, "slug", "");
    const LynVal *perms = lyn_obj_get(body, "permissions");
    LynVal *out = NULL, *want = NULL;
    bool set = perms && perms->type == LYN_ARR;
    if (id > 0) {
        LynVal *a = params1(lyn_int(id));
        LynVal *row = lyn_db_query_one(db, "SELECT name FROM lyn_roles WHERE rid = ?", a);
        lyn_free(a);
        if (!row) { snprintf(err, cap, "Role #%lld not found.", (long long)id); goto done; }
        char *old = lyn_strdup(lyn_obj_get_str(row, "name", ""));
        lyn_free(row);
        if (!*name) { snprintf(err, cap, "Role name is required."); free(old); goto done; }
        if (set && !(want = wanted_perms(db, old, perms, err, cap))) { free(old); goto done; }
        char *sl = lyn_trim_alloc(slug_in), *slug = *sl ? slugify(sl) : lyn_strdup(old);
        free(sl);
        if (strcmp(slug, old) != 0) {
            LynVal *c = params1(lyn_str(slug));
            LynVal *clash = lyn_db_query_one(db, "SELECT rid FROM lyn_roles WHERE name = ?", c);
            lyn_free(c);
            if (clash) { lyn_free(clash); snprintf(err, cap, "Role slug '%s' is already in use.", slug); free(slug); free(old); goto done; }
            static const char *const RENAME[] = {"UPDATE lyn_roles SET name = ? WHERE name = ?", "UPDATE lyn_role_permissions SET role_name = ? WHERE role_name = ?",
                                                 "UPDATE lyn_user_roles SET role_name = ? WHERE role_name = ?", "UPDATE lyn_user_group_roles SET role_name = ? WHERE role_name = ?", NULL};
            for (int i = 0; RENAME[i]; i++) {
                LynVal *b = lyn_arr();
                lyn_arr_push(b, lyn_str(slug));
                lyn_arr_push(b, lyn_str(old));
                run(db, RENAME[i], b);
                lyn_free(b);
            }
        }
        LynVal *u = lyn_arr();
        lyn_arr_push(u, lyn_str(name));
        lyn_arr_push(u, lyn_str(desc));
        lyn_arr_push(u, lyn_int(id));
        run(db, "UPDATE lyn_roles SET label = ?, description = ? WHERE rid = ?", u);
        lyn_free(u);
        if (set) set_role_perms(db, slug, want);
        free(slug);
        free(old);
        out = lyn_rbac_role(db, id);
    } else {
        if (!*name) { snprintf(err, cap, "Role name is required."); goto done; }
        if (set && !(want = wanted_perms(db, NULL, perms, err, cap))) goto done;
        char *slug = slugify(*slug_in ? slug_in : name);
        LynVal *c = params1(lyn_str(slug));
        LynVal *clash = lyn_db_query_one(db, "SELECT rid FROM lyn_roles WHERE name = ?", c);
        lyn_free(c);
        if (clash) { lyn_free(clash); snprintf(err, cap, "Role slug '%s' already exists.", slug); free(slug); goto done; }
        LynVal *b = lyn_arr();
        lyn_arr_push(b, lyn_str(slug));
        lyn_arr_push(b, lyn_str(name));
        lyn_arr_push(b, lyn_str(desc));
        run(db, "INSERT INTO lyn_roles (name, label, description) VALUES (?, ?, ?)", b);
        lyn_free(b);
        lyn_perms_number_roles(db);
        if (set) set_role_perms(db, slug, want);
        LynVal *s = params1(lyn_str(slug));
        LynVal *row = lyn_db_query_one(db, "SELECT rid, name, label, description FROM lyn_roles WHERE name = ?", s);
        lyn_free(s);
        out = row ? role_object(db, row) : NULL;
        lyn_free(row);
        free(slug);
        if (!out) snprintf(err, cap, "The role can't be saved");
    }
done:
    lyn_free(want);
    free(name);
    free(desc);
    return out;
}

bool lyn_rbac_delete_role(LynDb *db, int64_t id) {
    LynVal *a = params1(lyn_int(id));
    LynVal *row = lyn_db_query_one(db, "SELECT name FROM lyn_roles WHERE rid = ?", a);
    lyn_free(a);
    if (!row) return false;
    LynVal *s = params1(lyn_str(lyn_obj_get_str(row, "name", "")));
    run(db, "DELETE FROM lyn_role_permissions WHERE role_name = ?", s);
    run(db, "DELETE FROM lyn_user_roles WHERE role_name = ?", s);
    run(db, "DELETE FROM lyn_user_group_roles WHERE role_name = ?", s);
    bool deleted = run(db, "DELETE FROM lyn_roles WHERE name = ?", s) > 0;
    lyn_free(s);
    lyn_free(row);
    return deleted;
}

/* =========================================================================
 * User groups
 * ========================================================================= */

static LynVal *group_object(LynDb *db, const LynVal *g, const LynVal *roles) {
    int64_t gid = lyn_obj_get_int(g, "id", 0);
    LynVal *o = lyn_obj(), *rids = lyn_arr(), *robjs = lyn_arr(), *mids = lyn_arr(), *eff = lyn_arr();
    LynVal *a = params1(lyn_int(gid));
    LynVal *rows = lyn_db_query(db, "SELECT role_name FROM lyn_user_group_roles WHERE group_id = ? ORDER BY role_name", a);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const char *slug = lyn_obj_get_str(lyn_arr_get(rows, i), "role_name", "");
        for (size_t j = 0; j < lyn_arr_len(roles); j++) {
            const LynVal *r = lyn_arr_get(roles, j);
            if (strcmp(lyn_obj_get_str(r, "slug", ""), slug) != 0) continue;
            lyn_arr_push(rids, lyn_int(lyn_obj_get_int(r, "id", 0)));
            LynVal *ro = lyn_obj();
            lyn_obj_set_int(ro, "id", lyn_obj_get_int(r, "id", 0));
            lyn_obj_set_str(ro, "slug", slug);
            lyn_obj_set_str(ro, "name", lyn_obj_get_str(r, "name", ""));
            lyn_obj_set_int(ro, "permissionCount", lyn_obj_get_int(r, "permissionCount", 0));
            lyn_arr_push(robjs, ro);
            const LynVal *ps = lyn_obj_get(r, "permissions");
            for (size_t k = 0; k < lyn_arr_len(ps); k++) push_unique(eff, lyn_as_str(lyn_arr_get(ps, k), ""));
        }
    }
    lyn_free(rows);
    rows = lyn_db_query(db, "SELECT user_id FROM lyn_user_group_members WHERE group_id = ? ORDER BY rowid", a);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) push_unique(mids, lyn_obj_get_str(lyn_arr_get(rows, i), "user_id", ""));
    lyn_free(rows);
    lyn_free(a);
    sort_strs(eff);
    lyn_obj_set_int(o, "id", gid);
    lyn_obj_set_str(o, "slug", lyn_obj_get_str(g, "slug", ""));
    lyn_obj_set_str(o, "name", lyn_obj_get_str(g, "name", ""));
    lyn_obj_set_str(o, "description", lyn_obj_get_str(g, "description", ""));
    lyn_obj_set(o, "roleIds", rids);
    lyn_obj_set(o, "roles", robjs);
    lyn_obj_set_int(o, "memberCount", (int64_t)lyn_arr_len(mids));
    lyn_obj_set(o, "memberIds", mids);
    lyn_obj_set(o, "effectivePermissions", eff);
    return o;
}

LynVal *lyn_rbac_groups(LynDb *db) {
    LynVal *out = lyn_arr();
    if (!db) return out;
    LynVal *roles = lyn_rbac_roles(db);
    LynVal *rows = lyn_db_query(db, "SELECT id, slug, name, description FROM lyn_user_groups ORDER BY lower(name)", NULL);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) lyn_arr_push(out, group_object(db, lyn_arr_get(rows, i), roles));
    lyn_free(rows);
    lyn_free(roles);
    return out;
}

LynVal *lyn_rbac_group(LynDb *db, int64_t id) {
    LynVal *all = lyn_rbac_groups(db), *found = NULL;
    for (size_t i = 0; i < lyn_arr_len(all) && !found; i++)
        if (lyn_obj_get_int(lyn_arr_get(all, i), "id", 0) == id) found = lyn_clone(lyn_arr_get(all, i));
    lyn_free(all);
    return found;
}

/* 7 or "7"; 0 for what is no id: "7x", -1 */
static int64_t id_of(const LynVal *v) {
    if (v && v->type == LYN_INT) return v->u.i > 0 ? v->u.i : 0;
    const char *t = lyn_as_str(v, "");
    return *t && strlen(t) < 19 && strspn(t, "0123456789") == strlen(t) ? (int64_t)strtoll(t, NULL, 10) : 0;
}

/* false and err when one of the ids is no role's: a role that gets the id later would go to the group unchecked */
static bool roles_exist(LynDb *db, const LynVal *ids, char *err, size_t cap) {
    if (!ids || ids->type != LYN_ARR) return true;
    for (size_t i = 0; i < lyn_arr_len(ids); i++) {
        int64_t rid = id_of(lyn_arr_get(ids, i));
        LynVal *a = params1(lyn_int(rid)), *row = rid > 0 ? lyn_db_query_one(db, "SELECT rid FROM lyn_roles WHERE rid = ?", a) : NULL;
        lyn_free(a);
        if (!row) {
            char *said = lyn_to_cstr_alloc(lyn_arr_get(ids, i));
            snprintf(err, cap, "Role #%.60s not found.", said);
            free(said);
            return false;
        }
        lyn_free(row);
    }
    return true;
}

static void set_group_links(LynDb *db, int64_t gid, const LynVal *role_ids, const LynVal *member_ids) {
    LynVal *g = params1(lyn_int(gid));
    if (role_ids && role_ids->type == LYN_ARR) {
        run(db, "DELETE FROM lyn_user_group_roles WHERE group_id = ?", g);
        for (size_t i = 0; i < lyn_arr_len(role_ids); i++) {
            int64_t rid = id_of(lyn_arr_get(role_ids, i));
            LynVal *b = lyn_arr();
            lyn_arr_push(b, lyn_int(gid));
            lyn_arr_push(b, lyn_int(rid));
            run(db, "INSERT OR IGNORE INTO lyn_user_group_roles (group_id, role_name) SELECT ?, name FROM lyn_roles WHERE rid = ?", b);
            lyn_free(b);
        }
    }
    if (member_ids && member_ids->type == LYN_ARR) {
        run(db, "DELETE FROM lyn_user_group_members WHERE group_id = ?", g);
        for (size_t i = 0; i < lyn_arr_len(member_ids); i++) {
            char *raw = lyn_to_cstr_alloc(lyn_arr_get(member_ids, i)), *uid = lyn_trim_alloc(raw);
            free(raw);
            if (*uid) {
                LynVal *b = lyn_arr();
                lyn_arr_push(b, lyn_int(gid));
                lyn_arr_push(b, lyn_str(uid));
                run(db, "INSERT OR IGNORE INTO lyn_user_group_members (group_id, user_id) VALUES (?, ?)", b);
                lyn_free(b);
            }
            free(uid);
        }
    }
    lyn_free(g);
}

LynVal *lyn_rbac_save_group(LynDb *db, const LynVal *body, char *err, size_t cap) {
    int64_t id = lyn_as_int(lyn_obj_get(body, "id"), 0);
    char *name = lyn_trim_alloc(lyn_obj_get_str(body, "name", "")), *desc = lyn_trim_alloc(lyn_obj_get_str(body, "description", ""));
    char *slug_in = lyn_trim_alloc(lyn_obj_get_str(body, "slug", ""));
    LynVal *out = NULL;
    if (!*name) { snprintf(err, cap, "User group name is required."); goto done; }
    if (id > 0) {
        LynVal *a = params1(lyn_int(id));
        LynVal *row = lyn_db_query_one(db, "SELECT id FROM lyn_user_groups WHERE id = ?", a);
        lyn_free(a);
        if (!row) { snprintf(err, cap, "User group #%lld not found.", (long long)id); goto done; }
        lyn_free(row);
        if (!roles_exist(db, lyn_obj_get(body, "roleIds"), err, cap)) goto done;
        if (*slug_in) {
            char *slug = slugify(slug_in);
            LynVal *c = params1(lyn_str(slug));
            LynVal *clash = lyn_db_query_one(db, "SELECT id FROM lyn_user_groups WHERE slug = ?", c);
            lyn_free(c);
            if (clash && lyn_obj_get_int(clash, "id", 0) != id) {
                lyn_free(clash);
                snprintf(err, cap, "User group slug '%s' is already in use.", slug);
                free(slug);
                goto done;
            }
            lyn_free(clash);
            LynVal *b = lyn_arr();
            lyn_arr_push(b, lyn_str(slug));
            lyn_arr_push(b, lyn_int(id));
            run(db, "UPDATE lyn_user_groups SET slug = ? WHERE id = ?", b);
            lyn_free(b);
            free(slug);
        }
        LynVal *u = lyn_arr();
        lyn_arr_push(u, lyn_str(name));
        lyn_arr_push(u, lyn_str(desc));
        lyn_arr_push(u, lyn_int(id));
        run(db, "UPDATE lyn_user_groups SET name = ?, description = ? WHERE id = ?", u);
        lyn_free(u);
        set_group_links(db, id, lyn_obj_get(body, "roleIds"), lyn_obj_get(body, "memberIds"));
        out = lyn_rbac_group(db, id);
    } else {
        if (!roles_exist(db, lyn_obj_get(body, "roleIds"), err, cap)) goto done;
        char *slug = slugify(*slug_in ? slug_in : name);
        LynVal *c = params1(lyn_str(slug));
        LynVal *clash = lyn_db_query_one(db, "SELECT id FROM lyn_user_groups WHERE slug = ?", c);
        lyn_free(c);
        if (clash) { lyn_free(clash); snprintf(err, cap, "User group slug '%s' already exists.", slug); free(slug); goto done; }
        LynVal *b = lyn_arr();
        lyn_arr_push(b, lyn_str(slug));
        lyn_arr_push(b, lyn_str(name));
        lyn_arr_push(b, lyn_str(desc));
        run(db, "INSERT INTO lyn_user_groups (slug, name, description) VALUES (?, ?, ?)", b);
        lyn_free(b);
        free(slug);
        int64_t gid = lyn_db_last_insert_id(db);
        set_group_links(db, gid, lyn_obj_get(body, "roleIds"), lyn_obj_get(body, "memberIds"));
        out = lyn_rbac_group(db, gid);
        if (!out) snprintf(err, cap, "The user group can't be saved");
    }
done:
    free(name);
    free(desc);
    free(slug_in);
    return out;
}

bool lyn_rbac_delete_group(LynDb *db, int64_t id) {
    LynVal *a = params1(lyn_int(id));
    run(db, "DELETE FROM lyn_user_group_roles WHERE group_id = ?", a);
    run(db, "DELETE FROM lyn_user_group_members WHERE group_id = ?", a);
    bool deleted = run(db, "DELETE FROM lyn_user_groups WHERE id = ?", a) > 0;
    lyn_free(a);
    return deleted;
}

/* =========================================================================
 * What a user may do
 * ========================================================================= */

/* The rules of a user: those of their roles, their groups' roles and their own */
static LynVal *rules_of(LynDb *db, const char *uid, const char *role) {
    LynVal *a = lyn_arr();
    lyn_arr_push(a, lyn_str(uid));
    lyn_arr_push(a, lyn_str(uid));
    lyn_arr_push(a, lyn_str(role ? role : ""));
    lyn_arr_push(a, lyn_str(uid));
    LynVal *rows = lyn_db_query(db,
        "WITH r(name) AS (SELECT role_name FROM lyn_user_roles WHERE user_id = ?1 "
        "UNION SELECT gr.role_name FROM lyn_user_group_roles gr JOIN lyn_user_group_members gm ON gm.group_id = gr.group_id "
        "JOIN lyn_user_groups g ON g.id = gr.group_id WHERE gm.user_id = ?2 "
        "UNION SELECT ?3 WHERE ?3 <> '') "
        "SELECT permission_name AS k, effect FROM lyn_role_permissions WHERE role_name IN (SELECT name FROM r) AND role_name IN (SELECT name FROM lyn_roles) "
        "UNION ALL SELECT permission_name, effect FROM lyn_user_permissions WHERE user_id = ?4", a);
    lyn_free(a);
    return rows;
}

/* May a user hand out key? They hold it, and nothing it covers is denied to them: someone with tasks.* but without
 * tasks.delete gives away neither tasks.delete nor tasks.* */
bool lyn_rbac_holds(LynDb *db, const char *uid, const char *role, const char *key) {
    char *k = norm_key(key);
    unsigned failures = lyn_db_read_failures(NULL);
    bool given = false, denied = !valid_key(k);
    LynVal *rows = denied ? NULL : rules_of(db, uid, role);
    for (size_t i = 0; i < lyn_arr_len(rows) && !denied; i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        const char *rule = lyn_obj_get_str(r, "k", "");
        if (strcmp(lyn_obj_get_str(r, "effect", "allow"), "deny") != 0) { given = given || lyn_rbac_matches(rule, k); continue; }
        /* two patterns may meet anywhere: then no */
        denied = lyn_rbac_matches(rule, k) || lyn_rbac_matches(k, rule) || (strchr(k, '*') && strchr(rule, '*'));
    }
    lyn_free(rows);
    free(k);
    return given && !denied && lyn_db_read_failures(NULL) == failures; /* the denials come last */
}

/* All that a role says: what it gives and what it denies */
void lyn_rbac_role_keys(LynDb *db, int64_t id, LynVal *keys) {
    LynVal *a = params1(lyn_int(id));
    LynVal *rows = lyn_db_query(db, "SELECT p.permission_name AS k FROM lyn_role_permissions p JOIN lyn_roles r ON r.name = p.role_name WHERE r.rid = ?", a);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) push_unique(keys, lyn_obj_get_str(lyn_arr_get(rows, i), "k", ""));
    lyn_free(rows);
    lyn_free(a);
}

/* The permission keys a user holds (wildcards as they are): their roles' allow rules and their own, without the
 * keys a deny rule names */
LynVal *lyn_rbac_effective(LynDb *db, const char *uid, const char *role) {
    LynVal *out = lyn_arr();
    if (!db || !uid || !*uid) return out;
    LynVal *rows = rules_of(db, uid, role);
    LynVal *deny = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const LynVal *r = lyn_arr_get(rows, i);
        char *k = norm_key(lyn_obj_get_str(r, "k", ""));
        if (*k) push_unique(strcmp(lyn_obj_get_str(r, "effect", "allow"), "deny") == 0 ? deny : out, k);
        free(k);
    }
    lyn_free(rows);
    for (size_t i = 0; i < lyn_arr_len(deny); i++) {
        const char *d = lyn_as_str(lyn_arr_get(deny, i), "");
        for (size_t j = 0; j < out->u.a.len; j++)
            if (strcmp(lyn_as_str(out->u.a.items[j], ""), d) == 0) {
                lyn_free(out->u.a.items[j]);
                memmove(&out->u.a.items[j], &out->u.a.items[j + 1], (out->u.a.len - j - 1) * sizeof(LynVal *));
                out->u.a.len--;
                break;
            }
    }
    lyn_free(deny);
    sort_strs(out);
    return out;
}

/* {id, name, email, role} of a row of the accounts table */
static LynVal *user_summary(const LynVal *row) {
    LynVal *u = lyn_obj();
    char *id = lyn_to_cstr_alloc(lyn_obj_get(row, "id"));
    lyn_obj_set_str(u, "id", id);
    const char *name = lyn_obj_get_str(row, "name", lyn_obj_get_str(row, "email", ""));
    if (*name) lyn_obj_set_str(u, "name", name);
    else {
        char n[80];
        snprintf(n, sizeof(n), "#%.60s", id);
        lyn_obj_set_str(u, "name", n);
    }
    lyn_obj_set_str(u, "email", lyn_obj_get_str(row, "email", ""));
    lyn_obj_set_str(u, "role", lyn_obj_get_str(row, "role", ""));
    free(id);
    return u;
}

LynVal *lyn_rbac_users(const LynApp *app) {
    LynVal *rows = lyn_accounts_list(app, 200), *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) lyn_arr_push(out, user_summary(lyn_arr_get(rows, i)));
    lyn_free(rows);
    return out;
}

LynVal *lyn_rbac_inspect(LynApp *app, const char *uid, const char *check) {
    LynDb *db = app->db;
    LynVal *user = NULL;
    LynVal *accounts = lyn_accounts_list(app, 100000);
    for (size_t i = 0; i < lyn_arr_len(accounts) && !user; i++) {
        char *id = lyn_to_cstr_alloc(lyn_obj_get(lyn_arr_get(accounts, i), "id"));
        if (strcmp(id, uid) == 0) user = user_summary(lyn_arr_get(accounts, i));
        free(id);
    }
    lyn_free(accounts);
    char table[97];
    bool account = user != NULL;
    if (!account && lyn_accounts_table(app, table)) return NULL; /* the users table doesn't have it */
    if (!user) {
        user = lyn_obj();
        lyn_obj_set_str(user, "id", uid);
    }
    const char *role = lyn_obj_get_str(user, "role", "");
    char *role_slug = lyn_strdup(role); /* as the check reads it: capitals count */
    LynVal *groups = lyn_arr(), *roles = lyn_arr(), *sources = lyn_obj();
    LynVal *all_roles = lyn_rbac_roles(db), *all_groups = lyn_rbac_groups(db);
    for (size_t i = 0; i < lyn_arr_len(all_groups); i++) {
        const LynVal *g = lyn_arr_get(all_groups, i), *mids = lyn_obj_get(g, "memberIds");
        bool member = false;
        for (size_t j = 0; j < lyn_arr_len(mids) && !member; j++) member = strcmp(lyn_as_str(lyn_arr_get(mids, j), ""), uid) == 0;
        if (!member) continue;
        LynVal *go = lyn_obj();
        lyn_obj_set_int(go, "id", lyn_obj_get_int(g, "id", 0));
        lyn_obj_set_str(go, "slug", lyn_obj_get_str(g, "slug", ""));
        lyn_obj_set_str(go, "name", lyn_obj_get_str(g, "name", ""));
        lyn_arr_push(groups, go);
        const LynVal *rs = lyn_obj_get(g, "roles");
        for (size_t j = 0; j < lyn_arr_len(rs); j++) {
            const char *slug = lyn_obj_get_str(lyn_arr_get(rs, j), "slug", "");
            if (!lyn_obj_get(sources, slug)) lyn_obj_set(sources, slug, lyn_arr());
            char s[300];
            snprintf(s, sizeof(s), "group: %.280s", lyn_obj_get_str(g, "name", ""));
            push_unique(lyn_obj_get(sources, slug), s);
        }
    }
    if (db) {
        LynVal *a = params1(lyn_str(uid));
        LynVal *rows = lyn_db_query(db, "SELECT role_name FROM lyn_user_roles WHERE user_id = ?", a);
        for (size_t i = 0; i < lyn_arr_len(rows); i++) {
            const char *slug = lyn_obj_get_str(lyn_arr_get(rows, i), "role_name", "");
            if (!lyn_obj_get(sources, slug)) lyn_obj_set(sources, slug, lyn_arr());
            push_unique(lyn_obj_get(sources, slug), "direct assignment");
        }
        lyn_free(rows);
        lyn_free(a);
    }
    if (*role_slug) {
        if (!lyn_obj_get(sources, role_slug)) lyn_obj_set(sources, role_slug, lyn_arr());
        char s[200];
        snprintf(s, sizeof(s), "user.role (%.150s)", role_slug);
        push_unique(lyn_obj_get(sources, role_slug), s);
    }
    for (size_t i = 0; i < sources->u.o.len; i++) {
        const char *slug = sources->u.o.entries[i].key;
        for (size_t j = 0; j < lyn_arr_len(all_roles); j++) {
            const LynVal *r = lyn_arr_get(all_roles, j);
            if (strcmp(lyn_obj_get_str(r, "slug", ""), slug) != 0) continue;
            LynVal *ro = lyn_obj();
            lyn_obj_set_int(ro, "id", lyn_obj_get_int(r, "id", 0));
            lyn_obj_set_str(ro, "slug", slug);
            lyn_obj_set_str(ro, "name", lyn_obj_get_str(r, "name", ""));
            lyn_obj_set(ro, "sources", lyn_clone(sources->u.o.entries[i].val));
            lyn_obj_set(ro, "permissions", lyn_clone(lyn_obj_get(r, "permissions")));
            lyn_arr_push(roles, ro);
        }
    }
    if (!account && !lyn_arr_len(groups) && !lyn_arr_len(roles)) { /* no users table: an id nothing names */
        lyn_free(user); lyn_free(groups); lyn_free(roles); lyn_free(all_roles); lyn_free(all_groups); lyn_free(sources);
        free(role_slug);
        return NULL;
    }
    LynVal *eff = lyn_rbac_effective(db, uid, role_slug);
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", true);
    lyn_obj_set(o, "user", user);
    lyn_obj_set(o, "groups", groups);
    lyn_obj_set(o, "roles", roles);
    lyn_obj_set(o, "permissions", eff);
    if (check && *check) {
        LynVal *c = lyn_obj();
        char *k = norm_key(check);
        lyn_obj_set_str(c, "key", k);
        lyn_obj_set_bool(c, "allowed", app->perms && lyn_perms_can_as(app->perms, uid, role_slug, k));
        lyn_obj_set(o, "check", c);
        free(k);
    }
    lyn_free(all_roles);
    lyn_free(all_groups);
    lyn_free(sources);
    free(role_slug);
    return o;
}
