#ifndef LYN_DB_H
#define LYN_DB_H

#include "lyn_val.h"
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*LynDbTableHook)(const char *table, bool is_write, void *userdata);

typedef struct {
    void           *sqlite_handle; /* sqlite3* */
    char           *path;
    pthread_mutex_t mu;
    LynDbTableHook  hook;
    void           *hook_ud;
    LynVal         *query_log;     /* profiler ring buffer (dev) */
    bool            log_queries;
    size_t          query_count;   /* every statement logged so far; query_log keeps the last ones */
    bool            quiet;         /* no log line for a failing statement (tests that mean it to fail) */
    char            last_err[512];
} LynDb;

LynDb  *lyn_db_open(const char *path);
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
void    lyn_db_drop_secrets(LynVal *row_or_rows);
bool    lyn_db_begin(LynDb *db);
bool    lyn_db_commit(LynDb *db);
bool    lyn_db_rollback(LynDb *db);
LynVal *lyn_db_tables(LynDb *db);
LynVal *lyn_db_table_info(LynDb *db, const char *table);

/* Migrations */
typedef struct {
    const char *id;
    const char *up_sql;
    const char *down_sql;
} LynMigration;

bool    lyn_migrator_init(LynDb *db);
/* Runs the .sql files of dir that haven't run (one batch), or with back undoes the last batch; the names, or NULL
 * with the reason in db->last_err */
LynVal *lyn_migrate_dir(LynDb *db, const char *dir, bool back);
/* [{migration, status: "ran"|"pending", batch, ran_at}] */
LynVal *lyn_migrate_dir_status(LynDb *db, const char *dir);
/* One statement that only reads (SELECT, WITH, VALUES, EXPLAIN, PRAGMA without =), or NULL with why; *refused
 * when it was refused for being more than that, rather than for a mistake */
LynVal *lyn_db_query_readonly(LynDb *db, const char *sql, char *why, size_t cap, bool *refused);
/* Any SQL (one or more statements); the rows it changed */
bool    lyn_db_run_sql(LynDb *db, const char *sql, int64_t *affected, char *why, size_t cap);
int     lyn_migrator_run(LynDb *db, const LynMigration *migs, size_t count);
bool    lyn_migrator_rollback(LynDb *db, const LynMigration *migs, size_t count);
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
