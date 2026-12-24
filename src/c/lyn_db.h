#ifndef LYN_DB_H
#define LYN_DB_H

#include "lyn_val.h"
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A statement has read this table, or written it: in a transaction that is told after its COMMIT, and never after a ROLLBACK */
typedef void (*LynDbTableHook)(const char *table, bool is_write, void *userdata);

typedef struct {
    void           *sqlite_handle; /* sqlite3*; NULL while the file can't be opened (last_err says why) */
    char           *path;
    int64_t         dev, ino, wal_ino; /* the file that the connection has, and the -wal beside it */
    unsigned        opened;        /* how many connections there were */
    bool            was_there;     /* the file: it isn't made anew when it is gone */
    bool            bad_file;      /* the last error was about the file, not about a statement */
    bool            moved;         /* another file was put in its place while a statement waited for the lock */
    double          waiting_since;
    bool            one_transaction, ended_it; /* what runs is part of a transaction and may not end it (a migration); it tried to */
    pthread_mutex_t mu;
    LynDbTableHook  hook;
    void           *hook_ud;
    LynVal         *wrote;         /* the tables that this statement writes, for the hook, */
    LynVal         *held;          /* and those that the open transaction has written */
    LynVal         *query_log;     /* profiler ring buffer (dev) */
    bool            log_queries;
    bool            quiet;         /* no log line for a failing statement (tests that mean it to fail) */
    char         *(*mask)(const void *with, const char *text); /* what the terminal gets of a message: without secrets (to free) */
    const void     *mask_with;
    char            last_err[512];
    char            told[512];     /* the last error about the file that the terminal has, and when it was told */
    double          told_at;
    size_t          query_count; /* all that were logged; query_log keeps the last ones */
} LynDb;

LynDb  *lyn_db_open(const char *path);
/* The same, but never NULL: while the file can't be opened every statement fails, and lyn_db_refresh tries again */
LynDb  *lyn_db_open_or_later(const char *path);
/* Before a request or a job: connects anew when the last error was about the file, or another file has taken its place. Never
 * inside a transaction. The number of connections there have been */
unsigned lyn_db_refresh(LynDb *db);
void    lyn_db_close(LynDb *db);
void    lyn_db_set_hook(LynDb *db, LynDbTableHook hook, void *ud);

/* Parameterized Queries */
LynVal *lyn_db_query(LynDb *db, const char *sql, const LynVal *params);
LynVal *lyn_db_query_one(LynDb *db, const char *sql, const LynVal *params);
int64_t lyn_db_exec(LynDb *db, const char *sql, const LynVal *params);
bool    lyn_db_exec_script(LynDb *db, const char *sql);
int64_t lyn_db_last_insert_id(LynDb *db);
int64_t lyn_db_changes(LynDb *db);
bool    lyn_db_end_request(LynDb *db);
bool    lyn_db_is_secret_column(const char *name);
bool    lyn_db_names_a_secret(const char *sql);
bool    lyn_db_is_keyword(const char *name);  /* a word of SQL ("order"): a column of this name goes in [] */
/* INSERT INTO accounts VALUES (?, ?): it names no column, and one of the table's is a secret; nor does
 * WHERE ? IN (SELECT * FROM accounts), nor a view that gives the secret another name. Not in the query log. */
bool    lyn_db_fills_a_secret(LynDb *db, const char *sql);
void    lyn_db_drop_secrets(LynVal *row_or_rows);
bool    lyn_db_begin(LynDb *db);
bool    lyn_db_commit(LynDb *db);
bool    lyn_db_rollback(LynDb *db);
LynVal *lyn_db_tables(LynDb *db);
/* Studio's profiler shows so many characters of a statement. A little more is kept: secrets are taken out before it is cut. */
#define LYN_SQL_SHOWN 100000
/* The bytes that the first so many characters of a text have */
size_t  lyn_utf8_bytes(const char *s, size_t len, size_t characters);
/* How many reads have failed in this thread, and why the last one did. A read that fails gives the rows it has got so
 * far, or none: where that would mean "nobody forbids it", or a list gets saved again, compare the number before and
 * after. */
unsigned lyn_db_read_failures(const char **why);
/* No file of SQLite, a schema with a mistake, a disk that fails: db->last_err says why. An empty database can be read. */
bool    lyn_db_unreadable(LynDb *db);
LynVal *lyn_db_table_info(LynDb *db, const char *table);
/* A table's or column's name as SQL takes it: users stays, order-items and order (a word of SQL) get quotes (free it) */
char   *lyn_db_name(const char *name);

/* Migrations */
typedef struct {
    const char *id;
    const char *up_sql;
    const char *down_sql;
} LynMigration;

bool    lyn_migrator_init(LynDb *db);
int     lyn_migrator_run(LynDb *db, const LynMigration *migs, size_t count);
bool    lyn_migrator_rollback(LynDb *db, const LynMigration *migs, size_t count);
/* The files *.sql of a folder, in the order of their names. What stands after a line "-- down" undoes a file.
 * Runs what hasn't run yet, or undoes the last batch. Gives the names, or NULL (db->last_err): then nothing has changed. */
LynVal *lyn_migrate_dir(LynDb *db, const char *dir, bool back);
/* [{migration, status: "ran"|"pending", batch, ran_at}] */
LynVal *lyn_migrate_dir_status(LynDb *db, const char *dir);
/* One statement that only reads (SELECT, WITH, VALUES, EXPLAIN, a PRAGMA without =), or NULL with why. *refused: it
 * isn't one, so nothing was run; otherwise it has a mistake or takes too long. The first keep rows; count: of all. */
LynVal *lyn_db_query_readonly(LynDb *db, const char *sql, size_t keep, int64_t *count, char *why, size_t cap, bool *refused);
/* Any SQL, one statement or more; *affected: the rows it changed */
bool    lyn_db_run_sql(LynDb *db, const char *sql, int64_t *affected, bool *left_open, char *why, size_t cap);
LynVal *lyn_migrator_status(LynDb *db, const LynMigration *migs, size_t count);

/* ActiveRecord Model with H-27 Fail-Closed guarded = ["*"] */
typedef struct {
    const char  *table;
    const char  *pk;
    const char **fillable; /* NULL-terminated whitelist; NULL => fail-closed! */
    const char **guarded;  /* NULL-terminated blacklist; default {"*", NULL} */
} LynModelSchema;

LynVal *lyn_model_filter_attrs(const LynModelSchema *schema, const LynVal *attrs);
int64_t lyn_model_create(LynDb *db, const LynModelSchema *schema, const LynVal *attrs);
bool    lyn_model_update(LynDb *db, const LynModelSchema *schema, int64_t id, const LynVal *attrs);
LynVal *lyn_model_find(LynDb *db, const LynModelSchema *schema, int64_t id);
LynVal *lyn_model_all(LynDb *db, const LynModelSchema *schema);
bool    lyn_model_delete(LynDb *db, const LynModelSchema *schema, int64_t id);

#ifdef __cplusplus
}
#endif

#endif /* LYN_DB_H */
