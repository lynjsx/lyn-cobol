#define _POSIX_C_SOURCE 200809L
#include "lyn_db.h"
#include "lyn_cobol_rt.h"

#include <ctype.h>
#include <dirent.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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

/* SQLite asks this while it reads a statement: so the tables that it writes are known by their own names, whatever is in front of
 * them (UPDATE OR IGNORE notes, main.notes), those of a trigger included */
static int authorize(void *ud, int action, const char *a, const char *b, const char *schema, const char *trigger) {
    LynDb *db = ud;
    (void)b; (void)schema; (void)trigger;
    if (action == SQLITE_TRANSACTION && db->one_transaction) { db->ended_it = true; return SQLITE_DENY; }
    if ((action == SQLITE_INSERT || action == SQLITE_UPDATE || action == SQLITE_DELETE) && db->hook && a && a[0] != '_' && strncmp(a, "sqlite_", 7) != 0) {
        if (!db->wrote) db->wrote = lyn_obj();
        lyn_obj_set_bool(db->wrote, a, true);
    }
    return SQLITE_OK;
}

static void forget(LynVal **tables) { lyn_free(*tables); *tables = NULL; }

/* With the database's lock, right after a statement: the tables that the hook hears of now. Those that a transaction writes are
 * held until it is committed: who is told earlier reads what was there before, and is never told again. After a ROLLBACK
 * there is nothing to tell (on_rollback). sql: NULL after a script. */
static LynVal *to_tell(LynDb *db, const char *sql) {
    if (!db->hook) return NULL;
    LynVal *out = lyn_arr(), *named = lyn_arr();
    detect_tables(sql, named);
    for (size_t i = 0; i < lyn_arr_len(named); i++) {
        const LynVal *t = lyn_arr_get(named, i);
        const char *table = lyn_as_str(lyn_arr_get(t, 0), "");
        if (!lyn_as_bool(lyn_arr_get(t, 1), false)) { name_table(out, table, false); continue; }
        /* a page may listen to the name as the program writes it: NOTES, of a table that was made as notes */
        for (size_t k = 0; db->wrote && k < db->wrote->u.o.len; k++)
            if (lyn_strcasecmp(db->wrote->u.o.entries[k].key, table) == 0) { lyn_obj_set_bool(db->wrote, table, true); break; }
    }
    lyn_free(named);
    for (size_t i = 0; db->wrote && i < db->wrote->u.o.len; i++) {
        if (!db->held) db->held = lyn_obj();
        lyn_obj_set_bool(db->held, db->wrote->u.o.entries[i].key, true);
    }
    forget(&db->wrote);
    if (sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle)) {
        for (size_t i = 0; db->held && i < db->held->u.o.len; i++) name_table(out, db->held->u.o.entries[i].key, true);
        forget(&db->held);
    }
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
static void on_rollback(void *ud) { LynDb *db = ud; forget(&db->held); forget(&db->wrote); }

/* ---------------- The file, and the connection to it ----------------
 * One connection serves the app for as long as it runs. The file may be damaged and mended meanwhile, or another one may be put
 * in its place (a backup that is restored, by a rename): then the connection has the old file, whose rows it would go on showing,
 * and what it writes would be lost with it. So lyn_db_refresh looks before each request. */

static bool in_memory(const LynDb *db) { return strcmp(db->path, ":memory:") == 0; }

static void beside(const LynDb *db, const char *suffix, char *out, size_t cap) { snprintf(out, cap, "%s%s", db->path, suffix); }

/* The connection's file isn't at its place any more: another one is there, or none */
static bool replaced(const LynDb *db) {
    struct stat st;
    return !in_memory(db) && (stat(db->path, &st) != 0 || (int64_t)st.st_dev != db->dev || (int64_t)st.st_ino != db->ino);
}

/* Somebody else writes: wait for 5 seconds, but not for a file that isn't the database any more */
static int wait_for_the_lock(void *ud, int tries) {
    LynDb *db = ud;
    if (tries == 0) db->waiting_since = now_ms();
    if (now_ms() - db->waiting_since > 5000) return 0;
    struct timespec nap = {0, (tries < 10 ? 1 + tries * 2 : 25) * 1000000L};
    nanosleep(&nap, NULL);
    db->moved = replaced(db);
    return !db->moved;
}

static void disconnect(LynDb *db) {
    sqlite3 *h = db->sqlite_handle;
    if (!h) return;
    /* Closing takes the -wal file away, by its name. When somebody has put another one there, it belongs to the new file */
    struct stat st;
    char wal[4200];
    int keep = 1;
    beside(db, "-wal", wal, sizeof(wal));
    if (!in_memory(db) && stat(wal, &st) == 0 && (int64_t)st.st_ino != db->wal_ino) sqlite3_file_control(h, NULL, SQLITE_FCNTL_PERSIST_WAL, &keep);
    sqlite3_close(h);
    db->sqlite_handle = NULL;
    if (stat(wal, &st) != 0) db->wal_ino = 0; /* gone, so its number may be another file's soon */
}

/* Another program has the replaced file open too: then its -wal is still there, and SQLite would put those rows into the new file */
static void remove_old_wal(const LynDb *db) {
    struct stat st;
    char f[4200];
    if (!db->wal_ino || stat(db->path, &st) != 0 || ((int64_t)st.st_dev == db->dev && (int64_t)st.st_ino == db->ino)) return;
    beside(db, "-wal", f, sizeof(f));
    if (stat(f, &st) != 0 || (int64_t)st.st_ino != db->wal_ino) return;
    unlink(f);
    beside(db, "-shm", f, sizeof(f));
    unlink(f);
}

/* A new connection. false: there is none, and last_err says why. A file that was there once isn't made anew: an empty one in its
 * place would take the rows meant for the one that is moved back. */
static bool connect_to(LynDb *db) {
    disconnect(db);
    sqlite3 *h = NULL;
    struct stat st;
    char wal[4200];
    db->opened++;
    db->bad_file = db->moved = false;
    if (db->was_there && stat(db->path, &st) != 0) {
        snprintf(db->last_err, sizeof(db->last_err), "The database's file isn't there any more. Put it back, or start the server again to make a new one");
        db->bad_file = true;
        return false;
    }
    remove_old_wal(db);
    if (sqlite3_open_v2(db->path, &h, SQLITE_OPEN_READWRITE | (db->was_there ? 0 : SQLITE_OPEN_CREATE), NULL) != SQLITE_OK) {
        snprintf(db->last_err, sizeof(db->last_err), "%s", h ? sqlite3_errmsg(h) : "out of memory");
        if (h) sqlite3_close(h);
        db->bad_file = true;
        return false;
    }
    sqlite3_busy_handler(h, wait_for_the_lock, db);
    if (stat(db->path, &st) == 0) { db->dev = (int64_t)st.st_dev; db->ino = (int64_t)st.st_ino; db->was_there = !in_memory(db); }
    sqlite3_exec(h, "PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; SELECT 1 FROM sqlite_master LIMIT 1;", NULL, NULL, NULL);
    beside(db, "-wal", wal, sizeof(wal));
    db->wal_ino = stat(wal, &st) == 0 ? (int64_t)st.st_ino : 0;
    sqlite3_rollback_hook(h, on_rollback, db);
    sqlite3_set_authorizer(h, authorize, db);
    db->sqlite_handle = h;
    return true;
}

LynDb *lyn_db_open_or_later(const char *path) {
    if (!path) path = ":memory:";
    LynDb *db = (LynDb *)calloc(1, sizeof(LynDb));
    db->path = lyn_strdup(path);
    pthread_mutex_init(&db->mu, NULL);
    db->query_log = lyn_arr();
    db->log_queries = true;
    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        char *dir = lyn_strndup(path, (size_t)(slash - path));
        lyn_mkdir_p(dir);
        free(dir);
    }
    connect_to(db);
    return db;
}

LynDb *lyn_db_open(const char *path) {
    LynDb *db = lyn_db_open_or_later(path);
    if (db->sqlite_handle) return db;
    lyn_db_close(db);
    return NULL;
}

unsigned lyn_db_refresh(LynDb *db) {
    pthread_mutex_lock(&db->mu);
    bool busy = db->sqlite_handle && !sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle);
    if (!busy && (!db->sqlite_handle || db->bad_file || replaced(db))) connect_to(db);
    unsigned n = db->opened;
    pthread_mutex_unlock(&db->mu);
    return n;
}

/* After a statement that waited, and found that the file was replaced meanwhile: it runs on the new one. (In a transaction it
 * can't: what was done before it is in the old file.) */
static bool again(LynDb *db) {
    return db->moved && sqlite3_get_autocommit((sqlite3 *)db->sqlite_handle) && connect_to(db);
}

/* The last error says something about the file, not about the statement: it is opened anew before the next request */
static void look_at_error(LynDb *db) {
    int code = db->sqlite_handle ? sqlite3_errcode((sqlite3 *)db->sqlite_handle) : SQLITE_CANTOPEN;
    if (code == SQLITE_NOTADB || code == SQLITE_CORRUPT || code == SQLITE_IOERR || code == SQLITE_CANTOPEN) db->bad_file = true;
}

void lyn_db_close(LynDb *db) {
    if (!db) return;
    pthread_mutex_lock(&db->mu);
    disconnect(db);
    pthread_mutex_unlock(&db->mu);
    pthread_mutex_destroy(&db->mu);
    free(db->path);
    lyn_free(db->query_log);
    lyn_free(db->held);
    lyn_free(db->wrote);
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

/* A failed statement is always in the server's log; the visitor never sees its text. Of a file that can't be read each statement
 * says the same: once a minute is enough. The texts in a statement that has to do with a secret stay out. */
static void db_failed(LynDb *db, const char *msg, const char *sql) {
    if (msg != db->last_err) snprintf(db->last_err, sizeof(db->last_err), "%s", msg);
    look_at_error(db);
    if (db->quiet) return;
    double now = now_ms();
    if (db->bad_file && strcmp(db->told, db->last_err) == 0 && now - db->told_at < 60000) return;
    if (db->bad_file) { snprintf(db->told, sizeof(db->told), "%s", db->last_err); db->told_at = now; }
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s in: ", db->last_err);
    bool secret = lyn_db_names_a_secret(sql), text = false;
    size_t n = 0;
    for (const char *p = sql; *p && n < 200; p++) {
        if (*p == '\'') { text = !text; if (secret && !text) lynbuf_puts(&b, "..."); }
        if (secret && text && *p != '\'') continue;
        lynbuf_putc(&b, (unsigned char)*p < 0x20 ? ' ' : *p);
        n++;
    }
    char *shown = db->mask ? db->mask(db->mask_with, b.data) : lyn_strdup(b.data);
    fprintf(stderr, "[lyn] %sSQL: %s\n", lyn_cobrt_place(), shown);
    free(shown);
    lynbuf_free(&b);
}

/* No connection: whoever asks gets an error, never an answer as from an empty database */
static bool connected(LynDb *db, const char *sql) {
    if (db->sqlite_handle) return true;
    db_failed(db, db->last_err, sql);
    return false;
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
    if (!db || !sql) return lyn_arr();
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    sqlite3_stmt *stmt = NULL;
    LynVal *rows = lyn_arr();
    if (!db->sqlite_handle) {
        read_failed(db, db->last_err, sql);
        pthread_mutex_unlock(&db->mu);
        return rows;
    }
    bool twice = false;
once_more:;
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    db->last_err[0] = '\0';
    db->moved = false;

    if (sqlite3_prepare_v2(h, sql, -1, &stmt, NULL) != SQLITE_OK) {
        read_failed(db, sqlite3_errmsg(h), sql);
        forget(&db->wrote);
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
    if (step == SQLITE_BUSY && !twice && lyn_arr_len(rows) == 0) {
        sqlite3_finalize(stmt);
        stmt = NULL;
        twice = true;
        if (again(db)) goto once_more;
        read_failed(db, db->sqlite_handle ? "database is locked" : db->last_err, sql);
    } else if (step != SQLITE_DONE) read_failed(db, sqlite3_errmsg(h), sql);
    sqlite3_finalize(stmt);
    record_query(db, sql, params, (int64_t)lyn_arr_len(rows), now_ms() - t0);
    if (step != SQLITE_DONE) {
        forget(&db->wrote);
        pthread_mutex_unlock(&db->mu);
        return rows;
    }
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
    if (!db || !sql) return -1;
    pthread_mutex_lock(&db->mu);
    double t0 = now_ms();
    if (!connected(db, sql)) { pthread_mutex_unlock(&db->mu); return -1; }
    bool twice = false;
once_more:;
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    sqlite3_stmt *stmt = NULL;
    db->last_err[0] = '\0';
    db->moved = false;

    const char *rest = NULL;
    if (sqlite3_prepare_v2(h, sql, -1, &stmt, &rest) != SQLITE_OK) {
        db_failed(db, sqlite3_errmsg(h), sql);
        forget(&db->wrote);
        pthread_mutex_unlock(&db->mu);
        return -1;
    }
    if (more_sql(h, rest)) { /* LYN-DB-EXEC always has a list of values: a text in its SQL can't bring a second statement along */
        sqlite3_finalize(stmt);
        forget(&db->wrote);
        if (params) db_failed(db, "this is more than one statement, and none of them ran: LYN-DB-EXEC-SCRIPT runs several, without values", sql);
        pthread_mutex_unlock(&db->mu);
        return !params && lyn_db_exec_script(db, sql) ? 0 : -1;
    }
    bind_params(stmt, params);
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_BUSY && !twice) {
        sqlite3_finalize(stmt);
        stmt = NULL;
        twice = true;
        if (again(db)) goto once_more;
    }
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        db_failed(db, rc == SQLITE_BUSY && db->sqlite_handle ? "database is locked" : db->sqlite_handle ? sqlite3_errmsg(h) : db->last_err, sql);
        sqlite3_finalize(stmt);
        forget(&db->wrote);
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
    if (!db || !sql) return false;
    pthread_mutex_lock(&db->mu);
    if (!connected(db, sql)) { pthread_mutex_unlock(&db->mu); return false; }
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    char *err = NULL;
    db->last_err[0] = '\0';
    db->moved = false;
    int before = sqlite3_total_changes(h), rc = sqlite3_exec(h, sql, NULL, NULL, &err);
    if (rc == SQLITE_BUSY && sqlite3_total_changes(h) == before && again(db)) { /* (it had waited at its first change) */
        sqlite3_free(err);
        err = NULL;
        rc = sqlite3_exec(db->sqlite_handle, sql, NULL, NULL, &err);
    }
    if (err) {
        db_failed(db, err, sql);
        sqlite3_free(err);
    }
    LynVal *tables = db->sqlite_handle ? to_tell(db, NULL) : NULL;
    pthread_mutex_unlock(&db->mu);
    tell(db, tables);
    return rc == SQLITE_OK;
}

int64_t lyn_db_last_insert_id(LynDb *db) {
    if (!db || !db->sqlite_handle) return 0;
    pthread_mutex_lock(&db->mu);
    int64_t id = db->sqlite_handle ? sqlite3_last_insert_rowid((sqlite3 *)db->sqlite_handle) : 0;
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

/* Does the statement name a column that holds a secret? */
bool lyn_db_names_a_secret(const char *sql) {
    char word[128];
    for (const char *p = sql; p && *p;) {
        size_t n = 0;
        while (is_ident_char(p[n])) n++;
        if (n && n < sizeof(word)) { memcpy(word, p, n); word[n] = '\0'; if (lyn_db_is_secret_column(word)) return true; }
        p += n ? n : 1;
    }
    return false;
}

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
    if (db->sqlite_handle && sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, "SELECT name FROM pragma_table_info(?)", -1, &st, NULL) == SQLITE_OK) {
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
    char before = '\0'; /* the sign before, or a for a word after which a * is all columns, i for IN, or x for any other */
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
            if (before == 'i') all = true; /* IN accounts: the whole table */
            before = !end && name.data && !lyn_strcasecmp(name.data, "IN") ? 'i' : !end && name.data && (!lyn_strcasecmp(name.data, "SELECT") || !lyn_strcasecmp(name.data, "DISTINCT") || !lyn_strcasecmp(name.data, "ALL")) ? 'a' : 'x';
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

/* Is name a word of the statement? In quotes or not, in any case */
static bool says_name(const char *sql, const char *name) {
    size_t n = strlen(name);
    for (const char *p = sql; n && *p; p++)
        if (lyn_strncasecmp(p, name, n) == 0 && (p == sql || !is_ident_char(p[-1]) || !is_ident_char(*name)) && (!is_ident_char(p[n]) || !is_ident_char(name[n - 1]))) return true;
    return false;
}

/* The views, or the tables, as [{name, sql}]; not in the query log */
static LynVal *made_of(LynDb *db, const char *type) {
    LynVal *all = lyn_arr();
    sqlite3_stmt *st = NULL;
    pthread_mutex_lock(&db->mu);
    if (db->sqlite_handle && sqlite3_prepare_v2((sqlite3 *)db->sqlite_handle, "SELECT name, sql FROM sqlite_master WHERE type = ?", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, type, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            LynVal *o = lyn_obj();
            for (int i = 0; i < 2; i++) lyn_obj_set_str(o, i ? "sql" : "name", sqlite3_column_text(st, i) ? (const char *)sqlite3_column_text(st, i) : "");
            lyn_arr_push(all, o);
        }
        sqlite3_finalize(st);
    }
    pthread_mutex_unlock(&db->mu);
    return all;
}

/* CREATE VIEW codes AS SELECT id, api_token AS code FROM accounts: under another name it is still a secret. True when the
 * statement asks a view that has one, or a view of such a view */
static bool view_of_a_secret(LynDb *db, const char *sql) {
    LynVal *views = made_of(db, "view"), *tables = NULL;
    size_t n = lyn_arr_len(views), told = 0;
    bool yes = false;
    for (size_t i = 0; i < n; i++) if (says_name(sql, lyn_obj_get_str(lyn_arr_get(views, i), "name", ""))) told++;
    if (told) {
        bool *has = calloc(n, sizeof(bool));
        tables = made_of(db, "table");
        for (size_t i = 0; i < n; i++) {
            const char *own = lyn_obj_get_str(lyn_arr_get(views, i), "sql", "");
            has[i] = lyn_db_names_a_secret(own);
            for (size_t k = 0; !has[i] && strchr(own, '*') && k < lyn_arr_len(tables); k++) { /* CREATE VIEW codes (a, b) AS SELECT * FROM accounts */
                const LynVal *t = lyn_arr_get(tables, k);
                has[i] = lyn_db_names_a_secret(lyn_obj_get_str(t, "sql", "")) && says_name(own, lyn_obj_get_str(t, "name", ""));
            }
        }
        for (bool more = true; more;) {
            more = false;
            for (size_t i = 0; i < n; i++)
                for (size_t k = 0; k < n && !has[i]; k++)
                    if (has[k] && k != i && says_name(lyn_obj_get_str(lyn_arr_get(views, i), "sql", ""), lyn_obj_get_str(lyn_arr_get(views, k), "name", ""))) has[i] = more = true;
        }
        for (size_t i = 0; i < n && !yes; i++) yes = has[i] && says_name(sql, lyn_obj_get_str(lyn_arr_get(views, i), "name", ""));
        free(has);
    }
    lyn_free(tables);
    lyn_free(views);
    return yes;
}

bool lyn_db_fills_a_secret(LynDb *db, const char *sql) {
    if (!db) return false;
    if (all_columns_inside(db, sql) || view_of_a_secret(db, sql)) return true;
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
            db->one_transaction = true; /* with a COMMIT of its own, what stands before it would stay when the rest fails */
            db->ended_it = false;
            ok = lyn_db_exec_script(db, back ? down : sql);
            db->one_transaction = false;
            if (!ok) snprintf(why, sizeof(why), "%s: %.400s", name, db->ended_it ? "BEGIN, COMMIT and ROLLBACK can't stand in a migration: all that run together are one transaction" : db->last_err);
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
    if (!db || !sql) { snprintf(why, cap, "no database"); return NULL; }
    char kw[16];
    const char *after = first_word(sql, kw, sizeof(kw));
    bool reading = strcmp(kw, "SELECT") == 0 || strcmp(kw, "WITH") == 0 || strcmp(kw, "VALUES") == 0 || strcmp(kw, "EXPLAIN") == 0;
    if (strcmp(kw, "PRAGMA") == 0) { if (pragma_problem(after, why, cap)) { *refused = true; return NULL; } reading = true; }
    if (!reading) { *refused = true; snprintf(why, cap, *kw ? "%s isn't a query that only reads" : "it is empty", kw); return NULL; }
    /* On a connection of its own, which holds nobody up: a query without an end would keep the app waiting. (One in memory has only one.) */
    sqlite3 *h = NULL;
    bool own = !in_memory(db);
    if (own && sqlite3_open_v2(db->path, &h, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        snprintf(why, cap, "%s", h ? sqlite3_errmsg(h) : "out of memory");
        sqlite3_close(h);
        return NULL;
    }
    if (own) sqlite3_busy_timeout(h, 5000);
    else { pthread_mutex_lock(&db->mu); h = (sqlite3 *)db->sqlite_handle; }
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
    if (own) { sqlite3_close(h); return rows; }
    forget(&db->wrote);
    pthread_mutex_unlock(&db->mu);
    return rows;
}

/* Any SQL, one statement or more (Studio's SQL Runner with "Allow write queries"); the rows it changed. A transaction that
   it leaves open is rolled back at once: false, with *left_open */
bool lyn_db_run_sql(LynDb *db, const char *sql, int64_t *affected, bool *left_open, char *why, size_t cap) {
    *affected = 0;
    *left_open = false;
    if (!db || !sql) { snprintf(why, cap, "no database"); return false; }
    pthread_mutex_lock(&db->mu);
    if (!connected(db, sql)) { snprintf(why, cap, "%s", db->last_err); pthread_mutex_unlock(&db->mu); return false; }
    sqlite3 *h = (sqlite3 *)db->sqlite_handle;
    int64_t before = sqlite3_total_changes64(h);
    bool was_open = !sqlite3_get_autocommit(h); /* the app's, which ends it itself */
    char *msg = NULL;
    time_t until = time(NULL) + 10;
    sqlite3_progress_handler(h, 100000, too_late, &until);
    int rc = sqlite3_exec(h, sql, NULL, NULL, &msg);
    sqlite3_progress_handler(h, 0, NULL, NULL);
    if (rc != SQLITE_OK) snprintf(why, cap, "%s", rc == SQLITE_INTERRUPT ? "Stopped: it took more than 10 seconds" : msg ? msg : sqlite3_errmsg(h));
    look_at_error(db);
    sqlite3_free(msg);
    *affected = sqlite3_total_changes64(h) - before;
    if (!was_open && !sqlite3_get_autocommit(h)) {
        sqlite3_exec(h, "ROLLBACK", NULL, NULL, NULL);
        *left_open = rc == SQLITE_OK;
        if (*left_open) snprintf(why, cap, "This began a transaction and didn't end it, so what it did since then was rolled back");
    }
    LynVal *tables = to_tell(db, NULL); /* (also those of the statements before the one with a mistake) */
    pthread_mutex_unlock(&db->mu);
    tell(db, tables);
    return rc == SQLITE_OK && !*left_open;
}
