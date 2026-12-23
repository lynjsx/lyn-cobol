#define _POSIX_C_SOURCE 200809L
#include "lyn_db.h"
#include "lyn_cobol_rt.h"

#include <ctype.h>
#include <dirent.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static void name_table(LynVal *out, const char *table, bool is_write) {
    LynVal *t = lyn_arr();
    lyn_arr_push(t, lyn_str(table));
    lyn_arr_push(t, lyn_bool(is_write));
    lyn_arr_push(out, t);
}

/* Inspect SQL for FROM/JOIN (read) and INSERT INTO / UPDATE / DELETE FROM (write): onto out as [table, written] */
static void detect_tables(const char *sql, LynVal *out) {
    size_t len = sql ? strlen(sql) : 0;
    for (size_t i = 0; i < len; i++) {
        if (i > 0 && is_ident_char(sql[i - 1])) continue;
        bool is_write = false;
        size_t adv = 0;
        if (lyn_strncasecmp(sql + i, "INTO", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = true; adv = 4;
        } else if (lyn_strncasecmp(sql + i, "UPDATE", 6) == 0 && !is_ident_char(sql[i + 6])) {
            is_write = true; adv = 6;
        } else if (lyn_strncasecmp(sql + i, "DELETE", 6) == 0 && !is_ident_char(sql[i + 6])) {
            /* skip to FROM */
            const char *f = sql + i + 6;
            while (*f && isspace((unsigned char)*f)) f++;
            if (lyn_strncasecmp(f, "FROM", 4) == 0 && !is_ident_char(f[4])) {
                is_write = true; adv = (size_t)((f + 4) - (sql + i));
            }
        } else if (lyn_strncasecmp(sql + i, "FROM", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = false; adv = 4;
        } else if (lyn_strncasecmp(sql + i, "JOIN", 4) == 0 && !is_ident_char(sql[i + 4])) {
            is_write = false; adv = 4;
        }
        if (adv > 0) {
            size_t j = i + adv;
            while (j < len && isspace((unsigned char)sql[j])) j++;
            if (j < len && (sql[j] == '"' || sql[j] == '`' || sql[j] == '[')) j++;
            size_t st = j;
            while (j < len && is_ident_char(sql[j])) j++;
            if (j > st && j - st < 64) {
                char tbl[64];
                memcpy(tbl, sql + st, j - st);
                tbl[j - st] = '\0';
                if (lyn_strcasecmp(tbl, "sqlite_master") != 0 && lyn_strcasecmp(tbl, "SET") != 0 /* ON CONFLICT DO UPDATE SET */ && tbl[0] != '_') {
                    name_table(out, tbl, is_write);
                }
            }
            i = j;
        }
    }
}

/* With the database's lock, right after a statement: the tables that the hook hears of now. Those that a transaction writes are
 * held until it is committed: who is told earlier reads what was there before, and is never told again. After a ROLLBACK
 * there is nothing to tell. sql: NULL after a script, which may have ended the transaction. */
static LynVal *to_tell(LynDb *db, const char *sql) {
    if (!db->hook) return NULL;
    bool open = !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
    LynVal *out = lyn_arr(), *named = lyn_arr();
    if (!db->rolled_back && !open) for (size_t i = 0; db->held && i < db->held->u.o.len; i++) name_table(out, db->held->u.o.entries[i].key, true);
    if (db->rolled_back || !open) { lyn_free(db->held); db->held = NULL; }
    db->rolled_back = false;
    detect_tables(sql, named);
    for (size_t i = 0; i < lyn_arr_len(named); i++) {
        const LynVal *t = lyn_arr_get(named, i);
        const char *table = lyn_as_str(lyn_arr_get(t, 0), "");
        bool is_write = lyn_as_bool(lyn_arr_get(t, 1), false);
        if (!open || !is_write) { name_table(out, table, is_write); continue; }
        if (!db->held) db->held = lyn_obj();
        lyn_obj_set_bool(db->held, table, true);
    }
    lyn_free(named);
    return out;
}

static void tell(const LynDb *db, LynVal *tables) {
    for (size_t i = 0; i < lyn_arr_len(tables); i++) {
        const LynVal *t = lyn_arr_get(tables, i);
        db->hook(lyn_as_str(lyn_arr_get(t, 0), ""), lyn_as_bool(lyn_arr_get(t, 1), false), db->hook_ud);
    }
    lyn_free(tables);
}

/* Also when a statement took the transaction with it (INSERT OR ROLLBACK) */
static void on_rollback(void *db) { ((LynDb *)db)->rolled_back = true; }

LynDb *lyn_db_open(const char *path) {
    if (!path) path = ":memory:";
    if (strcmp(path, ":memory:") != 0) {
        const char *slash = strrchr(path, '/');
        if (slash && slash > path) {
            char *dir = lyn_strndup(path, (size_t)(slash - path));
            lyn_mkdir_p(dir);
            free(dir);
        }
    }
    sqlite3 *h = NULL;
    if (sqlite3_open(path, &h) != SQLITE_OK) {
        if (h) sqlite3_close(h);
        return NULL;
    }
    sqlite3_busy_timeout(h, 5000);
    sqlite3_exec(h, "PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON;", NULL, NULL, NULL);
    LynDb *db = (LynDb *)calloc(1, sizeof(LynDb));
    db->sqlite_handle = h;
    db->path = lyn_strdup(path);
    pthread_mutex_init(&db->mu, NULL);
    db->query_log = lyn_arr();
    db->log_queries = true;
    sqlite3_rollback_hook(h, on_rollback, db);
    return db;
}

void lyn_db_close(LynDb *db) {
    if (!db) return;
    pthread_mutex_lock(&db->mu);
    if (db->sqlite_handle) sqlite3_close((sqlite3 *)db->sqlite_handle);
    db->sqlite_handle = NULL;
    pthread_mutex_unlock(&db->mu);
    pthread_mutex_destroy(&db->mu);
    free(db->path);
    lyn_free(db->query_log);
    lyn_free(db->held);
    free(db);
}

void lyn_db_set_hook(LynDb *db, LynDbTableHook hook, void *ud) {
    if (!db) return;
    db->hook = hook;
    db->hook_ud = ud;
}

static void bind_params(sqlite3_stmt *stmt, const LynVal *params) {
    if (!params) return;
    if (params->type == LYN_ARR) {
        for (size_t i = 0; i < params->u.a.len; i++) {
            int idx = (int)i + 1;
            const LynVal *v = params->u.a.items[i];
            if (!v || v->type == LYN_NULL) sqlite3_bind_null(stmt, idx);
            else if (v->type == LYN_BOOL)  sqlite3_bind_int(stmt, idx, v->u.b ? 1 : 0);
            else if (v->type == LYN_INT)   sqlite3_bind_int64(stmt, idx, v->u.i);
            else if (v->type == LYN_DOUBLE) sqlite3_bind_double(stmt, idx, v->u.d);
            else if (v->type == LYN_STR)   sqlite3_bind_text(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else {
                char *js = lyn_json_stringify(v);
                sqlite3_bind_text(stmt, idx, js, -1, SQLITE_TRANSIENT);
                free(js);
            }
        }
    } else if (params->type == LYN_OBJ) {
        for (size_t i = 0; i < params->u.o.len; i++) {
            char pname[128];
            const char *k = params->u.o.entries[i].key;
            if (k[0] == ':' || k[0] == '@' || k[0] == '$') snprintf(pname, sizeof(pname), "%s", k);
            else snprintf(pname, sizeof(pname), ":%s", k);
            int idx = sqlite3_bind_parameter_index(stmt, pname);
            if (idx <= 0) continue;
            const LynVal *v = params->u.o.entries[i].val;
            if (!v || v->type == LYN_NULL) sqlite3_bind_null(stmt, idx);
            else if (v->type == LYN_BOOL)  sqlite3_bind_int(stmt, idx, v->u.b ? 1 : 0);
            else if (v->type == LYN_INT)   sqlite3_bind_int64(stmt, idx, v->u.i);
            else if (v->type == LYN_DOUBLE) sqlite3_bind_double(stmt, idx, v->u.d);
            else if (v->type == LYN_STR)   sqlite3_bind_text(stmt, idx, v->u.s.ptr, (int)v->u.s.len, SQLITE_TRANSIENT);
            else {
                char *js = lyn_json_stringify(v);
                sqlite3_bind_text(stmt, idx, js, -1, SQLITE_TRANSIENT);
                free(js);
            }
        }
    }
}

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + (double)(t.tv_nsec / 1000000) / 1000.0;
}

size_t lyn_utf8_bytes(const char *s, size_t len, size_t characters) {
    size_t i = 0;
    while (i < len && (((unsigned char)s[i] & 0xC0) == 0x80 || characters-- > 0)) i++;
    return i;
}

/* A text, or the start of one that is too long to be kept */
static LynVal *start_of(const char *s, size_t len, size_t most) {
    if (len <= most) return lyn_strn(s, len);
    while (most > 0 && ((unsigned char)s[most] & 0xC0) == 0x80) most--; /* whole characters */
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_append(&b, s, most);
    lynbuf_puts(&b, "\xE2\x80\xA6");
    LynVal *v = lyn_strn(b.data, b.len);
    lynbuf_free(&b);
    return v;
}

/* Studio's profiler: the last statements, with their values and how many rows they gave or changed */
enum { SQL_KEPT = LYN_SQL_SHOWN + 1000, VALUE_KEPT = 2000 };
static void record_query(LynDb *db, const char *sql, const LynVal *params, int64_t rows, double elapsed_ms) {
    if (!db->log_queries || !db->query_log) return;
    LynVal *all = db->query_log;
    if (lyn_arr_len(all) >= 400) { /* the older half goes */
        for (size_t i = 0; i < 200; i++) lyn_free(all->u.a.items[i]);
        all->u.a.len -= 200;
        memmove(all->u.a.items, all->u.a.items + 200, all->u.a.len * sizeof(LynVal *));
    }
    LynVal *entry = lyn_obj();
    LynVal *values = lyn_arr();
    for (size_t i = 0; params && params->type == LYN_ARR && i < params->u.a.len; i++) {
        const LynVal *v = params->u.a.items[i];
        lyn_arr_push(values, v && v->type == LYN_STR ? start_of(v->u.s.ptr, v->u.s.len, VALUE_KEPT) : lyn_clone(v));
    }
    size_t len = strlen(sql);
    lyn_obj_set(entry, "sql", lyn_strn(sql, lyn_utf8_bytes(sql, len, SQL_KEPT)));
    lyn_obj_set_bool(entry, "cut", lyn_utf8_bytes(sql, len, LYN_SQL_SHOWN) < len); /* what its values are for isn't known then */
    lyn_obj_set(entry, "bindings", values);
    lyn_obj_set_int(entry, "rows", rows);
    lyn_obj_set_double(entry, "ms", elapsed_ms);
    lyn_obj_set_double(entry, "time", now_s());
    lyn_arr_push(all, entry);
    db->query_count++;
}

/* A failed statement is always in the server's log; the visitor never sees its text */
static void db_failed(LynDb *db, const char *msg, const char *sql) {
    snprintf(db->last_err, sizeof(db->last_err), "%s", msg);
    char one_line[200];
    size_t i = 0;
    for (; sql[i] && i + 1 < sizeof(one_line); i++) one_line[i] = (unsigned char)sql[i] < 0x20 ? ' ' : sql[i];
    one_line[i] = '\0';
    if (!db->quiet) fprintf(stderr, "[lyn] %sSQL: %s in: %s\n", lyn_cobrt_place(), msg, one_line);
}

static __thread unsigned read_failures;
static __thread char read_error[512];

static void read_failed(LynDb *db, const char *msg, const char *sql) {
    db_failed(db, msg, sql);
    snprintf(read_error, sizeof(read_error), "%s", msg);
    read_failures++;
}

unsigned lyn_db_read_failures(const char **why) {
    if (why) *why = read_error;
    return read_failures;
}

LynVal *lyn_db_query(LynDb *db, const char *sql, const LynVal *params) {
    if (!db || !db->sqlite_handle || !sql) return lyn_arr();
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    LynVal *rows = lyn_arr();
    db->last_err[0] = '\0';

    if (sqlite3_prepare_v2(h, sql, -1, &stmt, NULL) != SQLITE_OK) {
        read_failed(db, sqlite3_errmsg(h), sql);
        pthread_mutex_unlock(&db->mu);
        return rows;
    }
    bind_params(stmt, params);
    int ncols = sqlite3_column_count(stmt), step;
    while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
        LynVal *row = lyn_obj();
        for (int c = 0; c < ncols; c++) {
            const char *name = sqlite3_column_name(stmt, c);
            int ct = sqlite3_column_type(stmt, c);
            if (ct == SQLITE_NULL) lyn_obj_set(row, name, lyn_null());
            else if (ct == SQLITE_INTEGER) lyn_obj_set_int(row, name, sqlite3_column_int64(stmt, c));
            else if (ct == SQLITE_FLOAT)   lyn_obj_set_double(row, name, sqlite3_column_double(stmt, c));
            else {
                const char *txt = (const char *)sqlite3_column_text(stmt, c);
                int bytes = sqlite3_column_bytes(stmt, c);
                lyn_obj_set(row, name, lyn_strn(txt ? txt : "", (size_t)bytes));
            }
        }
        lyn_arr_push(rows, row);
    }
    if (step != SQLITE_DONE) read_failed(db, sqlite3_errmsg(h), sql);
    sqlite3_finalize(stmt);
    record_query(db, sql, params, (int64_t)lyn_arr_len(rows), now_ms() - t0);
    LynVal *tables = to_tell(db, sql);
    pthread_mutex_unlock(&db->mu);
    tell(db, tables);
    return rows;
}

LynVal *lyn_db_query_one(LynDb *db, const char *sql, const LynVal *params) {
    LynVal *rows = lyn_db_query(db, sql, params);
    LynVal *first = NULL;
    if (lyn_arr_len(rows) > 0) first = lyn_clone(lyn_arr_get(rows, 0));
    lyn_free(rows);
    return first;
}

/* Is there another statement in this, or only blanks, semicolons and comments? */
static bool more_sql(sqlite3 *h, const char *rest) {
    while (rest && *rest) {
        sqlite3_stmt *next = NULL;
        const char *from = rest;
        int rc = sqlite3_prepare_v2(h, from, -1, &next, &rest);
        sqlite3_finalize(next);
        if (rc != SQLITE_OK || next) return true;
        if (rest == from) break;
    }
    return false;
}

int64_t lyn_db_exec(LynDb *db, const char *sql, const LynVal *params) {
    if (!db || !db->sqlite_handle || !sql) return -1;
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    db->last_err[0] = '\0';

    const char *rest = NULL;
    if (sqlite3_prepare_v2(h, sql, -1, &stmt, &rest) != SQLITE_OK) {
        db_failed(db, sqlite3_errmsg(h), sql);
        pthread_mutex_unlock(&db->mu);
        return -1;
    }
    if (more_sql(h, rest)) { /* LYN-DB-EXEC always has a list of values: a text in its SQL can't bring a second statement along */
        sqlite3_finalize(stmt);
        if (params) db_failed(db, "this is more than one statement, and none of them ran: LYN-DB-EXEC-SCRIPT runs several, without values", sql);
        pthread_mutex_unlock(&db->mu);
        return !params && lyn_db_exec_script(db, sql) ? 0 : -1;
    }
    bind_params(stmt, params);
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        db_failed(db, sqlite3_errmsg(h), sql);
        sqlite3_finalize(stmt);
        pthread_mutex_unlock(&db->mu);
        return -1;
    }
    int64_t ch = sqlite3_changes(h);
    sqlite3_finalize(stmt);
    record_query(db, sql, params, ch, now_ms() - t0);
    LynVal *tables = to_tell(db, sql);
    pthread_mutex_unlock(&db->mu);
    tell(db, tables);
    return ch;
}

bool lyn_db_exec_script(LynDb *db, const char *sql) {
    if (!db || !db->sqlite_handle || !sql) return false;
    pthread_mutex_lock(&db->mu);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    char *err = NULL;
    int rc = sqlite3_exec(h, sql, NULL, NULL, &err);
    if (err) {
        db_failed(db, err, sql);
        sqlite3_free(err);
    }
    LynVal *tables = to_tell(db, NULL);
    pthread_mutex_unlock(&db->mu);
    tell(db, tables);
    return rc == SQLITE_OK;
}

int64_t lyn_db_last_insert_id(LynDb *db) {
    if (!db || !db->sqlite_handle) return 0;
    pthread_mutex_lock(&db->mu);
    int64_t id = sqlite3_last_insert_rowid((sqlite3 *)db->sqlite_handle);
    pthread_mutex_unlock(&db->mu);
    return id;
}

int64_t lyn_db_changes(LynDb *db) {
    if (!db || !db->sqlite_handle) return 0;
    pthread_mutex_lock(&db->mu);
    int64_t c = sqlite3_changes((sqlite3 *)db->sqlite_handle);
    pthread_mutex_unlock(&db->mu);
    return c;
}

/* Called after every request: work that was begun and not committed must not leak into the next
 * visitor's request, which uses the same connection. True when something was rolled back. */
bool lyn_db_end_request(LynDb *db) {
    if (!db || !db->sqlite_handle) return false;
    pthread_mutex_lock(&db->mu);
    bool open = !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
    if (open) sqlite3_exec((sqlite3 *)db->sqlite_handle, "ROLLBACK", NULL, NULL, NULL);
    pthread_mutex_unlock(&db->mu);
    return open;
}

bool lyn_db_is_keyword(const char *name) { return name && sqlite3_keyword_check(name, (int)strlen(name)) != 0; }

/* A column that holds a secret: never in exports, Studio, the console or the signed-in user's data */
bool lyn_db_is_secret_column(const char *name) {
    static const char *const PARTS[] = {"password","passwd","pass_hash","pin_hash","secret","token","api_key","private_key","otp","salt",NULL};
    char low[128];
    size_t i = 0;
    for (; name && name[i] && i + 1 < sizeof(low); i++) low[i] = (char)tolower((unsigned char)name[i]);
    low[i] = '\0';
    for (int k = 0; PARTS[k]; k++) if (strstr(low, PARTS[k])) return true;
    return false;
}

void lyn_db_drop_secrets(LynVal *row) {
    if (!row) return;
    if (row->type == LYN_ARR) {
        for (size_t i = 0; i < row->u.a.len; i++) lyn_db_drop_secrets(row->u.a.items[i]);
    } else if (row->type == LYN_OBJ) {
        for (size_t i = row->u.o.len; i-- > 0;) {
            if (lyn_db_is_secret_column(row->u.o.entries[i].key)) {
                char *k = lyn_strdup(row->u.o.entries[i].key);
                lyn_obj_del(row, k);
                free(k);
            }
        }
    }
}

bool lyn_db_begin(LynDb *db)    { return lyn_db_exec(db, "BEGIN IMMEDIATE", NULL) >= 0; }
/* When it fails (a deferred foreign key, a full disk) nothing of it stays, and what comes next isn't part of it */
bool lyn_db_commit(LynDb *db) {
    if (lyn_db_exec(db, "COMMIT", NULL) >= 0) return true;
    lyn_db_end_request(db);
    return false;
}
bool lyn_db_rollback(LynDb *db) { return lyn_db_exec(db, "ROLLBACK", NULL) >= 0; }

LynVal *lyn_db_tables(LynDb *db) {
    LynVal *rows = lyn_db_query(db, "SELECT name FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%' ORDER BY name", NULL);
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        lyn_arr_push(out, lyn_str(lyn_obj_get_str(lyn_arr_get(rows, i), "name", "")));
    }
    lyn_free(rows);
    return out;
}

bool lyn_db_unreadable(LynDb *db) {
    unsigned before = read_failures;
    lyn_free(lyn_db_query(db, "SELECT 1 FROM sqlite_master LIMIT 1", NULL));
    return read_failures != before;
}

LynVal *lyn_db_table_info(LynDb *db, const char *table) {
    if (!table) return lyn_arr();
    /* the name as a value, not as a part of the SQL: it may be any text */
    LynVal *name = lyn_arr();
    lyn_arr_push(name, lyn_str(table));
    LynVal *cols = lyn_db_query(db, "SELECT * FROM pragma_table_info(?)", name);
    lyn_free(name);
    return cols;
}

static bool has_secret_column(LynDb *db, const char *table) {
    sqlite3_stmt *st = NULL;
    bool yes = true;
    pthread_mutex_lock(&db->mu);
    if (sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, "SELECT name FROM pragma_table_info(?)", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, table, -1, SQLITE_TRANSIENT);
        for (yes = false; !yes && sqlite3_step(st) == SQLITE_ROW;) yes = lyn_db_is_secret_column((const char *)sqlite3_column_text(st, 0));
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return yes;
}

/* WHERE (SELECT * FROM accounts) = ?: a query in brackets that gives all columns, so what it is compared with may be a secret.
 * True when a table that the statement names has one. (COUNT(*) gives none, and the * of a product has a value before it.) */
static bool all_columns_inside(LynDb *db, const char *sql) {
    LynBuf name;
    lynbuf_init(&name);
    int depth = 0, words = 0;
    bool all = false, secret = false;
    char before = '\0'; /* the sign before, or a for a word after which a * is all columns, or x for any other */
    for (const char *p = sql; *p && !(secret && all);) {
        char end = *p == '"' || *p == '`' || *p == '\'' ? *p : *p == '[' ? ']' : '\0';
        if (isspace((unsigned char)*p)) { p++; continue; }
        if (p[0] == '-' && p[1] == '-') { p += strcspn(p, "\n"); continue; }
        if (p[0] == '/' && p[1] == '*') { const char *e = strstr(p + 2, "*/"); if (!e) break; p = e + 2; continue; }
        if (end || is_ident_char(*p) || (unsigned char)*p >= 0x80) {
            bool text = *p == '\'';
            lynbuf_clear(&name);
            if (end) for (p++; *p && (*p != end || (end != ']' && p[1] == end)); p++) { if (*p == end) p++; lynbuf_putc(&name, *p); }
            else while (is_ident_char(*p) || (unsigned char)*p >= 0x80) lynbuf_putc(&name, *p++);
            if (end && *p) p++;
            before = !end && name.data && (!lyn_strcasecmp(name.data, "SELECT") || !lyn_strcasecmp(name.data, "DISTINCT") || !lyn_strcasecmp(name.data, "ALL")) ? 'a' : 'x';
            if (before == 'x' && !text && !secret && name.len) secret = ++words > 200 || has_secret_column(db, name.data); /* (so many: not read any further) */
            continue;
        }
        if (*p == '(') depth++;
        else if (*p == ')') depth--;
        else if (*p == '*' && depth > 0 && strchr("a,.", before) && before) all = true;
        before = *p++;
    }
    lynbuf_free(&name);
    return all && secret;
}

bool lyn_db_fills_a_secret(LynDb *db, const char *sql) {
    if (!db || !db->sqlite_handle) return false;
    if (all_columns_inside(db, sql)) return true;
    int into = 0;
    for (const char *p = sql; *p; p++) {
        if (lyn_strncasecmp(p, "INTO", 4) != 0 || is_ident_char(p[4]) || (p > sql && is_ident_char(p[-1]))) continue;
        if (++into > 20) return true; /* no statement that somebody wrote: not read any further, so nothing of it is shown */
        const char *s = p + 4;
        LynBuf name;
        lynbuf_init(&name);
        for (;;) { /* main.accounts, "accounts", [accounts] or `accounts` */
            while (isspace((unsigned char)*s)) s++;
            char end = *s == '"' || *s == '`' ? *s : *s == '[' ? ']' : '\0';
            lynbuf_clear(&name);
            if (end) for (s++; *s && (*s != end || (end != ']' && s[1] == end)); s++) { if (*s == end) s++; lynbuf_putc(&name, *s); }
            else while (is_ident_char(*s) || (unsigned char)*s >= 0x80) lynbuf_putc(&name, *s++);
            if (end && *s) s++;
            while (isspace((unsigned char)*s)) s++;
            if (*s != '.') break;
            s++;
        }
        bool secret = *s != '(' && (!name.len || has_secret_column(db, name.data)); /* no name: something in between, such as a comment */
        lynbuf_free(&name);
        if (secret) return true;
    }
    return false;
}

char *lyn_db_name(const char *name) {
    if (!name) name = "";
    size_t n = 0;
    while (is_ident_char(name[n])) n++;
    if (n && !name[n] && !isdigit((unsigned char)name[0]) && !sqlite3_keyword_check(name, (int)n)) return lyn_strdup(name);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_putc(&b, '"');
    for (const char *p = name; *p; p++) { if (*p == '"') lynbuf_putc(&b, '"'); lynbuf_putc(&b, *p); }
    lynbuf_putc(&b, '"');
    return lynbuf_steal(&b);
}

/* ---------------- Migrations ---------------- */

bool lyn_migrator_init(LynDb *db) {
    return lyn_db_exec_script(db,
        "CREATE TABLE IF NOT EXISTS _lyn_migrations ("
        "id TEXT PRIMARY KEY, batch INTEGER NOT NULL, applied_at TEXT NOT NULL)");
}

int lyn_migrator_run(LynDb *db, const LynMigration *migs, size_t count) {
    if (!lyn_migrator_init(db)) return -1;
    LynVal *row = lyn_db_query_one(db, "SELECT COALESCE(MAX(batch), 0) AS b FROM _lyn_migrations", NULL);
    int64_t batch = row ? lyn_obj_get_int(row, "b", 0) + 1 : 1;
    lyn_free(row);
    int applied = 0;
    for (size_t i = 0; i < count; i++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(migs[i].id));
        LynVal *ex = lyn_db_query_one(db, "SELECT id FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        if (ex) { lyn_free(ex); continue; }
        if (!lyn_db_exec_script(db, migs[i].up_sql)) return -1;
        LynVal *ins = lyn_arr();
        lyn_arr_push(ins, lyn_str(migs[i].id));
        lyn_arr_push(ins, lyn_int(batch));
        lyn_db_exec(db, "INSERT INTO _lyn_migrations (id, batch, applied_at) VALUES (?, ?, datetime('now'))", ins);
        lyn_free(ins);
        applied++;
    }
    return applied;
}

bool lyn_migrator_rollback(LynDb *db, const LynMigration *migs, size_t count) {
    if (!lyn_migrator_init(db)) return false;
    LynVal *row = lyn_db_query_one(db, "SELECT MAX(batch) AS b FROM _lyn_migrations", NULL);
    int64_t batch = row ? lyn_obj_get_int(row, "b", 0) : 0;
    lyn_free(row);
    if (batch <= 0) return true;
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(batch));
    LynVal *rows = lyn_db_query(db, "SELECT id FROM _lyn_migrations WHERE batch = ? ORDER BY id DESC", p);
    lyn_free(p);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        const char *mid = lyn_obj_get_str(lyn_arr_get(rows, i), "id", "");
        for (size_t j = 0; j < count; j++) {
            if (strcmp(migs[j].id, mid) == 0 && migs[j].down_sql) {
                if (!lyn_db_exec_script(db, migs[j].down_sql)) { lyn_free(rows); return false; }
                break;
            }
        }
        LynVal *dp = lyn_arr(); lyn_arr_push(dp, lyn_str(mid));
        lyn_db_exec(db, "DELETE FROM _lyn_migrations WHERE id = ?", dp);
        lyn_free(dp);
    }
    lyn_free(rows);
    return true;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Every .sql file of dir, in the order of their names */
static char **migration_files(const char *dir, size_t *n_out) {
    char **names = NULL;
    size_t n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < 5 || strcmp(e->d_name + l - 4, ".sql") != 0) continue;
        names = (char **)realloc(names, (n + 1) * sizeof(*names));
        names[n++] = lyn_strdup(e->d_name);
    }
    if (d) closedir(d);
    if (n) qsort(names, n, sizeof(*names), by_name);
    *n_out = n;
    return names;
}

LynVal *lyn_migrate_dir(LynDb *db, const char *dir, bool back) {
    if (!db || !lyn_migrator_init(db)) return NULL;
    size_t n = 0;
    char **names = migration_files(dir, &n);
    LynVal *done = lyn_arr(), *row = lyn_db_query_one(db, "SELECT COALESCE(MAX(batch), 0) AS b FROM _lyn_migrations", NULL);
    int64_t batch = lyn_obj_get_int(row, "b", 0) + (back ? 0 : 1);
    lyn_free(row);
    char why[sizeof(db->last_err)] = "";
    bool ok = lyn_db_begin(db);
    for (size_t k = 0; ok && k < n; k++) {
        const char *name = names[back ? n - 1 - k : k];
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(name));
        row = lyn_db_query_one(db, "SELECT batch FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        bool todo = back ? row && batch > 0 && lyn_obj_get_int(row, "batch", 0) == batch : !row;
        lyn_free(row);
        if (!todo) continue;
        char *path = (char *)malloc(strlen(dir) + strlen(name) + 2);
        sprintf(path, "%s/%s", dir, name);
        char *sql = lyn_read_file_alloc(path, NULL), *down = NULL;
        free(path);
        for (char *l = sql; l && !down; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
            if (lyn_strncasecmp(l, "-- down", 7) == 0 && (!l[7] || isspace((unsigned char)l[7]))) down = l;
        if (!sql) { snprintf(why, sizeof(why), "%s can't be read", name); ok = false; }
        else if (back && !down) { snprintf(why, sizeof(why), "%s has no part \"-- down\"", name); ok = false; }
        else {
            if (!back && down) *down = '\0';
            ok = lyn_db_exec_script(db, back ? down : sql);
            if (!ok) snprintf(why, sizeof(why), "%s: %.400s", name, db->last_err);
        }
        free(sql);
        if (!ok) break;
        p = lyn_arr(); lyn_arr_push(p, lyn_str(name));
        if (!back) lyn_arr_push(p, lyn_int(batch));
        ok = lyn_db_exec(db, back ? "DELETE FROM _lyn_migrations WHERE id = ?"
                                  : "INSERT INTO _lyn_migrations (id, batch, applied_at) VALUES (?, ?, datetime('now'))", p) >= 0;
        lyn_free(p);
        lyn_arr_push(done, lyn_str(name));
    }
    if (ok) ok = lyn_db_commit(db);
    if (!ok) {
        if (!why[0]) snprintf(why, sizeof(why), "%.500s", db->last_err);
        lyn_db_end_request(db); /* rolls back */
        snprintf(db->last_err, sizeof(db->last_err), "%s", why);
        lyn_free(done);
        done = NULL;
    }
    for (size_t k = 0; k < n; k++) free(names[k]);
    free(names);
    return done;
}

LynVal *lyn_migrate_dir_status(LynDb *db, const char *dir) {
    LynVal *out = lyn_arr(), *kept = db ? lyn_db_query_one(db, "SELECT 1 AS n FROM sqlite_master WHERE type = 'table' AND name = '_lyn_migrations'", NULL) : NULL;
    size_t n = 0; /* (only looking makes no table) */
    char **names = migration_files(dir, &n);
    for (size_t k = 0; k < n; k++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(names[k]));
        LynVal *row = kept ? lyn_db_query_one(db, "SELECT batch, applied_at FROM _lyn_migrations WHERE id = ?", p) : NULL;
        lyn_free(p);
        LynVal *m = lyn_obj();
        lyn_obj_set_str(m, "migration", names[k]);
        lyn_obj_set_str(m, "status", row ? "ran" : "pending");
        lyn_obj_set(m, "batch", row ? lyn_int(lyn_obj_get_int(row, "batch", 0)) : lyn_null());
        lyn_obj_set(m, "ran_at", row ? lyn_str(lyn_obj_get_str(row, "applied_at", "")) : lyn_null());
        lyn_arr_push(out, m);
        lyn_free(row);
        free(names[k]);
    }
    free(names);
    lyn_free(kept);
    return out;
}

LynVal *lyn_migrator_status(LynDb *db, const LynMigration *migs, size_t count) {
    lyn_migrator_init(db);
    LynVal *out = lyn_arr();
    for (size_t i = 0; i < count; i++) {
        LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_str(migs[i].id));
        LynVal *ex = lyn_db_query_one(db, "SELECT batch, applied_at FROM _lyn_migrations WHERE id = ?", p);
        lyn_free(p);
        LynVal *item = lyn_obj();
        lyn_obj_set_str(item, "id", migs[i].id);
        lyn_obj_set_bool(item, "applied", ex != NULL);
        if (ex) {
            lyn_obj_set_int(item, "batch", lyn_obj_get_int(ex, "batch", 0));
            lyn_obj_set_str(item, "applied_at", lyn_obj_get_str(ex, "applied_at", ""));
        }
        lyn_free(ex);
        lyn_arr_push(out, item);
    }
    return out;
}

/* ---------------- ActiveRecord Model (H-27 Fail-Closed guarded=["*"]) ---------------- */

static bool list_contains(const char **list, const char *item) {
    if (!list) return false;
    for (size_t i = 0; list[i]; i++) {
        if (strcmp(list[i], item) == 0) return true;
    }
    return false;
}

LynVal *lyn_model_filter_attrs(const LynModelSchema *schema, const LynVal *attrs) {
    LynVal *filtered = lyn_obj();
    if (!schema || !attrs || attrs->type != LYN_OBJ) return filtered;
    /* H-27: Fail closed when fillable is empty/NULL and guarded is not explicitly empty */
    bool guarded_all = (!schema->guarded) || list_contains(schema->guarded, "*");
    for (size_t i = 0; i < attrs->u.o.len; i++) {
        const char *k = attrs->u.o.entries[i].key;
        bool valid_ident = k[0] != '\0';
        for (const char *p = k; *p; p++) if (!is_ident_char(*p)) { valid_ident = false; break; }
        if (!valid_ident) continue;
        if (schema->fillable) {
            if (!list_contains(schema->fillable, k)) continue;
        } else if (guarded_all || list_contains(schema->guarded, k)) {
            continue;
        }
        lyn_obj_set(filtered, k, lyn_clone(attrs->u.o.entries[i].val));
    }
    return filtered;
}

int64_t lyn_model_create(LynDb *db, const LynModelSchema *schema, const LynVal *attrs) {
    LynVal *f = lyn_model_filter_attrs(schema, attrs);
    if (f->u.o.len == 0) { lyn_free(f); return -1; }
    LynBuf sql, vals;
    lynbuf_init(&sql); lynbuf_init(&vals);
    LynVal *params = lyn_arr();
    lynbuf_appendf(&sql, "INSERT INTO %s (", schema->table);
    for (size_t i = 0; i < f->u.o.len; i++) {
        if (i > 0) { lynbuf_puts(&sql, ", "); lynbuf_puts(&vals, ", "); }
        lynbuf_puts(&sql, f->u.o.entries[i].key);
        lynbuf_putc(&vals, '?');
        lyn_arr_push(params, lyn_clone(f->u.o.entries[i].val));
    }
    lynbuf_appendf(&sql, ") VALUES (%s)", vals.data);
    int64_t rc = lyn_db_exec(db, sql.data, params);
    int64_t id = (rc >= 0) ? lyn_db_last_insert_id(db) : -1;
    lynbuf_free(&sql); lynbuf_free(&vals); lyn_free(params); lyn_free(f);
    return id;
}

bool lyn_model_update(LynDb *db, const LynModelSchema *schema, int64_t id, const LynVal *attrs) {
    LynVal *f = lyn_model_filter_attrs(schema, attrs);
    if (f->u.o.len == 0) { lyn_free(f); return false; }
    LynBuf sql;
    lynbuf_init(&sql);
    LynVal *params = lyn_arr();
    lynbuf_appendf(&sql, "UPDATE %s SET ", schema->table);
    for (size_t i = 0; i < f->u.o.len; i++) {
        if (i > 0) lynbuf_puts(&sql, ", ");
        lynbuf_appendf(&sql, "%s = ?", f->u.o.entries[i].key);
        lyn_arr_push(params, lyn_clone(f->u.o.entries[i].val));
    }
    lynbuf_appendf(&sql, " WHERE %s = ?", schema->pk ? schema->pk : "id");
    lyn_arr_push(params, lyn_int(id));
    int64_t rc = lyn_db_exec(db, sql.data, params);
    lynbuf_free(&sql); lyn_free(params); lyn_free(f);
    return rc >= 0;
}

LynVal *lyn_model_find(LynDb *db, const LynModelSchema *schema, int64_t id) {
    char sql[128];
    snprintf(sql, sizeof(sql), "SELECT * FROM %s WHERE %s = ?", schema->table, schema->pk ? schema->pk : "id");
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(id));
    LynVal *row = lyn_db_query_one(db, sql, p);
    lyn_free(p);
    return row;
}

LynVal *lyn_model_all(LynDb *db, const LynModelSchema *schema) {
    char sql[128];
    snprintf(sql, sizeof(sql), "SELECT * FROM %s", schema->table);
    return lyn_db_query(db, sql, NULL);
}

bool lyn_model_delete(LynDb *db, const LynModelSchema *schema, int64_t id) {
    char sql[128];
    snprintf(sql, sizeof(sql), "DELETE FROM %s WHERE %s = ?", schema->table, schema->pk ? schema->pk : "id");
    LynVal *p = lyn_arr(); lyn_arr_push(p, lyn_int(id));
    int64_t rc = lyn_db_exec(db, sql, p);
    lyn_free(p);
    return rc > 0;
}

/* ---------------- Studio's SQL Runner ---------------- */

/* What comes after blanks and comments */
static const char *skip_blank(const char *p) {
    for (;;) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (p[0] == '-' && p[1] == '-') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') { const char *e = strstr(p + 2, "*/"); p = e ? e + 2 : p + strlen(p); continue; }
        return p;
    }
}

/* The first word of a statement, after blanks and comments, in capitals */
static const char *first_word(const char *sql, char *out, size_t cap) {
    const char *p = skip_blank(sql);
    size_t n = 0;
    while (isalpha((unsigned char)p[n]) && n + 1 < cap) { out[n] = (char)toupper((unsigned char)p[n]); n++; }
    out[n] = '\0';
    return p + n;
}

/* A statement that must not change anything: one statement, a SELECT (WITH, VALUES, EXPLAIN, or a PRAGMA that
 * only reads), and sqlite3_stmt_readonly says so before it runs. ATTACH and BEGIN count as read-only for SQLite
 * (they change no table), but ATTACH can make a file: only the statements above are let through. NULL with why;
 * *refused tells "not read-only" (run it with Allow write) from a mistake in the SQL. */
/* May this PRAGMA (p: what stands after the word) run as a read? Only those that show something; name(value) sets a
 * value, except for the ones that are about one table. NULL: yes. */
static const char *pragma_problem(const char *p, char *buf, size_t cap) {
    static const char *const SHOW[] = {"database_list", "collation_list", "compile_options", "function_list", "module_list", "pragma_list",
                                       "table_list", "user_version", "application_id", "encoding", "page_count", "page_size", "freelist_count",
                                       "schema_version", "data_version", "foreign_keys", "journal_mode", "integrity_check", "quick_check", NULL};
    static const char *const TABLE[] = {"table_info", "table_xinfo", "table_list", "index_list", "index_info", "index_xinfo", "foreign_key_list",
                                        "foreign_key_check", "integrity_check", "quick_check", NULL};
    while (isspace((unsigned char)*p)) p++;
    const char *dot = p;
    while (isalnum((unsigned char)*dot) || *dot == '_') dot++;
    if (*dot == '.') p = dot + 1; /* main.table_info */
    char name[48];
    size_t n = 0;
    while ((isalnum((unsigned char)p[n]) || p[n] == '_') && n + 1 < sizeof(name)) { name[n] = (char)tolower((unsigned char)p[n]); n++; }
    name[n] = '\0';
    const char *rest = p + n;
    while (isspace((unsigned char)*rest) || *rest == ';') rest++;
    bool shows = false, of_table = false;
    for (int i = 0; SHOW[i]; i++) shows = shows || strcmp(SHOW[i], name) == 0;
    for (int i = 0; TABLE[i]; i++) of_table = of_table || strcmp(TABLE[i], name) == 0;
    if (!shows && !of_table) { snprintf(buf, cap, "PRAGMA %s is not one of those that only read", name); return buf; }
    if (*rest && !(*rest == '(' && of_table)) { snprintf(buf, cap, "PRAGMA %s would set a value", name); return buf; }
    return NULL;
}

static int too_late(void *until) { return time(NULL) > *(time_t *)until; }

LynVal *lyn_db_query_readonly(LynDb *db, const char *sql, size_t keep, int64_t *count, char *why, size_t cap, bool *refused) {
    *refused = false;
    *count = 0;
    if (!db || !db->sqlite_handle || !sql) { snprintf(why, cap, "no database"); return NULL; }
    char kw[16];
    const char *after = first_word(sql, kw, sizeof(kw));
    bool reading = strcmp(kw, "SELECT") == 0 || strcmp(kw, "WITH") == 0 || strcmp(kw, "VALUES") == 0 || strcmp(kw, "EXPLAIN") == 0;
    if (strcmp(kw, "PRAGMA") == 0) { if (pragma_problem(after, why, cap)) { *refused = true; return NULL; } reading = true; }
    if (!reading) { *refused = true; snprintf(why, cap, *kw ? "%s isn't a query that only reads" : "it is empty", kw); return NULL; }
    pthread_mutex_lock(&db->mu);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    const char *tail = NULL;
    LynVal *rows = NULL;
    if (sqlite3_prepare_v2(h, sql, -1, &stmt, &tail) != SQLITE_OK) { snprintf(why, cap, "%s", sqlite3_errmsg(h)); goto out; }
    while (tail && (tail = skip_blank(tail)) && *tail == ';') tail++; /* (a comment after the ; is no statement) */
    if (tail && *tail) { *refused = true; snprintf(why, cap, "it is more than one statement"); goto out; }
    if (!stmt) { *refused = true; snprintf(why, cap, "it is empty"); goto out; }
    if (!sqlite3_stmt_readonly(stmt)) { *refused = true; snprintf(why, cap, "it isn't read-only"); goto out; }
    rows = lyn_arr();
    int ncols = sqlite3_column_count(stmt), step;
    time_t until = time(NULL) + 10; /* the app waits for it: a query without an end doesn't stop it for good */
    sqlite3_progress_handler(h, 100000, too_late, &until);
    sqlite3_exec(h, "PRAGMA query_only = ON", NULL, NULL, NULL); /* whatever it is, it changes nothing */
    while ((step = sqlite3_step(stmt)) == SQLITE_ROW) {
        if ((size_t)(*count)++ >= keep) continue;
        LynVal *row = lyn_obj();
        for (int c = 0; c < ncols; c++) {
            const char *name = sqlite3_column_name(stmt, c);
            int ct = sqlite3_column_type(stmt, c);
            if (ct == SQLITE_NULL) lyn_obj_set(row, name, lyn_null());
            else if (ct == SQLITE_INTEGER) lyn_obj_set_int(row, name, sqlite3_column_int64(stmt, c));
            else if (ct == SQLITE_FLOAT) lyn_obj_set_double(row, name, sqlite3_column_double(stmt, c));
            else {
                const char *txt = (const char *)sqlite3_column_text(stmt, c);
                lyn_obj_set(row, name, lyn_strn(txt ? txt : "", (size_t)sqlite3_column_bytes(stmt, c)));
            }
        }
        lyn_arr_push(rows, row);
    }
    if (step != SQLITE_DONE) {
        snprintf(why, cap, "%s", step == SQLITE_INTERRUPT ? "Stopped: it took more than 10 seconds" : sqlite3_errmsg(h));
        lyn_free(rows);
        rows = NULL;
    }
    sqlite3_progress_handler(h, 0, NULL, NULL);
    sqlite3_reset(stmt);
    sqlite3_exec(h, "PRAGMA query_only = OFF", NULL, NULL, NULL);
out:
    if (stmt) sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db->mu);
    return rows;
}

/* Any SQL, one statement or more (Studio's SQL Runner with "Allow write queries"); the rows it changed */
bool lyn_db_run_sql(LynDb *db, const char *sql, int64_t *affected, char *why, size_t cap) {
    *affected = 0;
    if (!db || !db->sqlite_handle || !sql) { snprintf(why, cap, "no database"); return false; }
    pthread_mutex_lock(&db->mu);
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    int64_t before = sqlite3_total_changes64(h);
    char *msg = NULL;
    bool ok = sqlite3_exec(h, sql, NULL, NULL, &msg) == SQLITE_OK;
    if (!ok) snprintf(why, cap, "%s", msg ? msg : sqlite3_errmsg(h));
    sqlite3_free(msg);
    *affected = sqlite3_total_changes64(h) - before;
    pthread_mutex_unlock(&db->mu);
    return ok;
}
