/* Jobs that run later (a table in the app's database) and programs that run by the clock. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_batteries.h"
#include "lyn_crypto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= Queue =================
 * A worker claims a job with one UPDATE that only succeeds for one of them, and gets a lease: a random word and
 * a time. Until then the job is the worker's. A worker that dies lets the lease run out, and another one takes the
 * job over with a lease of its own. What the first still has to say (progress, result, failure) is conditional on
 * its lease, so it comes too late and changes nothing. */

static const char *QUEUE_SQL =
    "CREATE TABLE IF NOT EXISTS lyn_jobs ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "type TEXT NOT NULL,"
    "payload TEXT NOT NULL,"
    "status TEXT NOT NULL DEFAULT 'pending',"
    "priority INTEGER NOT NULL DEFAULT 0,"
    "unique_key TEXT,"
    "owner_id TEXT DEFAULT '',"
    "attempts INTEGER NOT NULL DEFAULT 0,"
    "max_attempts INTEGER NOT NULL DEFAULT 3,"
    "progress INTEGER NOT NULL DEFAULT 0,"
    "progress_msg TEXT DEFAULT '',"
    "result TEXT DEFAULT '',"
    "last_error TEXT DEFAULT '',"
    "public_error TEXT DEFAULT ''," /* last_error, when the job's program wrote it for visitors */
    "lease TEXT DEFAULT '',"
    "lease_until INTEGER NOT NULL DEFAULT 0,"
    "available_at INTEGER NOT NULL,"
    "created_at INTEGER NOT NULL,"
    "updated_at INTEGER NOT NULL);";

#define SAME_KEY "CREATE UNIQUE INDEX IF NOT EXISTS lyn_jobs_unique ON lyn_jobs(unique_key) " \
                 "WHERE unique_key IS NOT NULL AND status IN ('pending','running')"

static int64_t now_s(void) { return (int64_t)time(NULL); }

/* For live channels with the policy "owner": who may see the progress of this job */
static char *job_owner(void *queue, int64_t job_id) {
    LynVal *j = lyn_queue_get_job((LynQueue *)queue, job_id, NULL, true);
    const char *owner = lyn_obj_get_str(j, "owner_id", "");
    char *out = *owner ? lyn_strdup(owner) : NULL;
    lyn_free(j);
    return out;
}

void lyn_queue_init(LynQueue *q, LynDb *db, LynLive *live) {
    memset(q, 0, sizeof(*q));
    q->db = db;
    q->live = live;
    if (live) { live->queue = q; live->job_owner = job_owner; }
    q->mem_jobs = lyn_arr();
    q->unsaved = lyn_arr();
    q->next_id = 1;
    pthread_mutex_init(&q->mu, NULL);
    if (db && db->sqlite_handle && !db->bad_file) lyn_queue_ensure_schema(db);
}

void lyn_queue_ensure_schema(LynDb *db) {
    lyn_db_exec_script(db, QUEUE_SQL);
    /* a table made before jobs had leases */
    LynVal *cols = lyn_db_table_info(db, "lyn_jobs");
    bool lease = false, public_error = false;
    for (size_t i = 0; i < lyn_arr_len(cols); i++) {
        const char *name = lyn_obj_get_str(lyn_arr_get(cols, i), "name", "");
        lease = lease || strcmp(name, "lease") == 0;
        public_error = public_error || strcmp(name, "public_error") == 0;
    }
    lyn_free(cols);
    if (!lease) lyn_db_exec_script(db, "ALTER TABLE lyn_jobs ADD COLUMN lease TEXT DEFAULT '';"
                                       "ALTER TABLE lyn_jobs ADD COLUMN lease_until INTEGER NOT NULL DEFAULT 0;");
    if (!public_error) lyn_db_exec_script(db, "ALTER TABLE lyn_jobs ADD COLUMN public_error TEXT DEFAULT ''");
    lyn_db_exec_script(db, SAME_KEY);
}

void lyn_queue_free(LynQueue *q) {
    if (!q) return;
    if (q->live && q->live->queue == q) { q->live->queue = NULL; q->live->job_owner = NULL; }
    pthread_mutex_destroy(&q->mu);
    lyn_free(q->mem_jobs);
    lyn_free(q->unsaved);
    memset(q, 0, sizeof(*q));
}

static bool is_open(const LynVal *j) {
    const char *st = lyn_obj_get_str(j, "status", "");
    return strcmp(st, "pending") == 0 || strcmp(st, "running") == 0;
}

int64_t lyn_queue_push(LynQueue *q, const char *job_type, const LynVal *payload, int priority, int delay_sec,
                       const char *unique_key, const char *owner_id, int max_attempts) {
    if (!q || !job_type || !*job_type) return -1;
    const char *key = unique_key && *unique_key ? unique_key : NULL;
    int64_t now = now_s(), avail = now + (delay_sec > 0 ? delay_sec : 0), id = -1;
    int max_att = max_attempts > 0 ? max_attempts : 3;
    char *pjson = payload ? lyn_json_stringify(payload) : lyn_strdup("{}");
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        /* With a key the index lets one open job in. When another one is there, that is the answer; when it
         * finished in between, the second time round adds ours. */
        for (int round = 0; round < 3 && id < 0; round++) {
            LynVal *a = lyn_arr();
            lyn_arr_push(a, lyn_str(job_type));
            lyn_arr_push(a, lyn_str(pjson));
            lyn_arr_push(a, lyn_int(priority));
            lyn_arr_push(a, key ? lyn_str(key) : lyn_null());
            lyn_arr_push(a, lyn_str(owner_id ? owner_id : ""));
            lyn_arr_push(a, lyn_int(max_att));
            lyn_arr_push(a, lyn_int(avail));
            lyn_arr_push(a, lyn_int(now));
            lyn_arr_push(a, lyn_int(now));
            LynVal *row = lyn_db_query_one(q->db,
                "INSERT INTO lyn_jobs (type,payload,priority,unique_key,owner_id,max_attempts,available_at,created_at,updated_at) "
                "VALUES (?,?,?,?,?,?,?,?,?) ON CONFLICT DO NOTHING RETURNING id", a);
            lyn_free(a);
            if (!row && key) {
                a = lyn_arr();
                lyn_arr_push(a, lyn_str(key));
                row = lyn_db_query_one(q->db, "SELECT id FROM lyn_jobs WHERE unique_key = ? AND status IN ('pending','running')", a);
                lyn_free(a);
            }
            if (row) id = lyn_obj_get_int(row, "id", -1);
            lyn_free(row);
            if (!key) break;
        }
    } else {
        for (size_t i = 0; key && i < lyn_arr_len(q->mem_jobs); i++) {
            LynVal *j = lyn_arr_get(q->mem_jobs, i);
            if (is_open(j) && strcmp(lyn_obj_get_str(j, "unique_key", ""), key) == 0) id = lyn_obj_get_int(j, "id", -1);
        }
        if (id < 0) {
            id = q->next_id++;
            LynVal *j = lyn_obj();
            lyn_obj_set_int(j, "id", id);
            lyn_obj_set_str(j, "type", job_type);
            lyn_obj_set_str(j, "payload", pjson);
            lyn_obj_set_str(j, "status", "pending");
            lyn_obj_set_int(j, "priority", priority);
            lyn_obj_set_str(j, "unique_key", key ? key : "");
            lyn_obj_set_str(j, "owner_id", owner_id ? owner_id : "");
            lyn_obj_set_int(j, "attempts", 0);
            lyn_obj_set_int(j, "max_attempts", max_att);
            lyn_obj_set_int(j, "progress", 0);
            lyn_obj_set_str(j, "progress_msg", "");
            lyn_obj_set_str(j, "lease", "");
            lyn_obj_set_int(j, "lease_until", 0);
            lyn_obj_set_int(j, "available_at", avail);
            lyn_obj_set_int(j, "created_at", now);
            lyn_arr_push(q->mem_jobs, j);
        }
    }
    free(pjson);
    pthread_mutex_unlock(&q->mu);
    return id;
}

/* " AND id NOT IN (7, 9)": the jobs that have ended here, which their rows don't say yet; "" for none */
static char *not_unsaved(const LynQueue *q) {
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i < lyn_arr_len(q->unsaved); i++)
        lynbuf_appendf(&b, "%s%lld", i ? ", " : " AND id NOT IN (", (long long)lyn_obj_get_int(lyn_arr_get(q->unsaved, i), "id", 0));
    if (b.len) lynbuf_putc(&b, ')');
    return b.len ? lynbuf_steal(&b) : lyn_strdup("");
}

LynVal *lyn_queue_pop(LynQueue *q, int lease_seconds) {
    if (!q) return NULL;
    char *lease = lyn_random_hex(16);
    int64_t now = now_s(), until = now + lease_seconds;
    LynVal *job = NULL;
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        char *skip = not_unsaved(q), sql[2][4096];
        bool few = snprintf(sql[0], sizeof(sql[0]), "UPDATE lyn_jobs SET status='dead', lease='', last_error='the worker stopped before the job was done', public_error='', updated_at=? "
                                                    "WHERE status='running' AND lease_until<=? AND attempts>=max_attempts%s", skip) < (int)sizeof(sql[0]) &&
                   snprintf(sql[1], sizeof(sql[1]), "UPDATE lyn_jobs SET status='running', attempts=attempts+1, lease=?, lease_until=?, updated_at=? WHERE id=("
                                                    "SELECT id FROM lyn_jobs WHERE ((status='pending' AND available_at<=?) OR (status='running' AND lease_until<=?))%s "
                                                    "ORDER BY priority DESC, id LIMIT 1) RETURNING *", skip) < (int)sizeof(sql[1]);
        free(skip);
        if (!few) { pthread_mutex_unlock(&q->mu); free(lease); return NULL; } /* hundreds that can't be written: no more until they are */
        /* Workers that died, and no attempts left */
        LynVal *a = lyn_arr();
        lyn_arr_push(a, lyn_int(now));
        lyn_arr_push(a, lyn_int(now));
        lyn_db_exec(q->db, sql[0], a);
        lyn_free(a);
        a = lyn_arr();
        lyn_arr_push(a, lyn_str(lease));
        lyn_arr_push(a, lyn_int(until));
        lyn_arr_push(a, lyn_int(now));
        lyn_arr_push(a, lyn_int(now));
        lyn_arr_push(a, lyn_int(now));
        job = lyn_db_query_one(q->db, sql[1], a);
        lyn_free(a);
    } else {
        LynVal *best = NULL;
        for (size_t i = 0; i < lyn_arr_len(q->mem_jobs); i++) {
            LynVal *j = lyn_arr_get(q->mem_jobs, i);
            const char *st = lyn_obj_get_str(j, "status", "");
            bool late = strcmp(st, "running") == 0 && lyn_obj_get_int(j, "lease_until", 0) <= now;
            if (late && lyn_obj_get_int(j, "attempts", 0) >= lyn_obj_get_int(j, "max_attempts", 3)) {
                lyn_obj_set_str(j, "status", "dead");
                lyn_obj_set_str(j, "lease", "");
                lyn_obj_set_str(j, "last_error", "the worker stopped before the job was done");
                lyn_obj_set_str(j, "public_error", "");
                continue;
            }
            if (!late && (strcmp(st, "pending") != 0 || lyn_obj_get_int(j, "available_at", 0) > now)) continue;
            if (!best || lyn_obj_get_int(j, "priority", 0) > lyn_obj_get_int(best, "priority", 0)) best = j;
        }
        if (best) {
            lyn_obj_set_str(best, "status", "running");
            lyn_obj_set_int(best, "attempts", lyn_obj_get_int(best, "attempts", 0) + 1);
            lyn_obj_set_str(best, "lease", lease);
            lyn_obj_set_int(best, "lease_until", until);
            job = lyn_clone(best);
        }
    }
    pthread_mutex_unlock(&q->mu);
    free(lease);
    return job;
}

/* The job, when it still runs under this lease (memory only) */
static LynVal *leased(LynQueue *q, int64_t id, const char *lease) {
    for (size_t i = 0; i < lyn_arr_len(q->mem_jobs); i++) {
        LynVal *j = lyn_arr_get(q->mem_jobs, i);
        if (lyn_obj_get_int(j, "id", 0) == id)
            return strcmp(lyn_obj_get_str(j, "status", ""), "running") == 0 && lease && *lease &&
                   strcmp(lyn_obj_get_str(j, "lease", ""), lease) == 0 ? j : NULL;
    }
    return NULL;
}

/* sql ends in "... WHERE id=? AND lease=? AND status='running'": 1 when that was still so, 0 when it wasn't, -1 when the
 * database can't be written */
static int64_t while_leased(LynQueue *q, const char *sql, LynVal *args, int64_t id, const char *lease) {
    lyn_arr_push(args, lyn_int(id));
    lyn_arr_push(args, lyn_str(lease));
    int64_t n = lease && *lease ? lyn_db_exec(q->db, sql, args) : 0;
    lyn_free(args);
    return n;
}

/* With the queue's lock: how a job ended goes into its row (an answer like while_leased) */
static int64_t store_end(LynQueue *q, int64_t id, const char *lease, bool done, const char *result, const char *why, const char *for_visitors) {
    int64_t now = now_s();
    LynVal *a = lyn_arr();
    if (done) {
        lyn_arr_push(a, lyn_str(result));
        lyn_arr_push(a, lyn_int(now));
        return while_leased(q, "UPDATE lyn_jobs SET status='completed', progress=100, result=?, lease='', updated_at=? "
                               "WHERE id=? AND lease=? AND status='running'", a, id, lease);
    }
    lyn_arr_push(a, lyn_str(why));
    lyn_arr_push(a, lyn_str(for_visitors));
    lyn_arr_push(a, lyn_int(now));
    lyn_arr_push(a, lyn_int(now));
    return while_leased(q, "UPDATE lyn_jobs SET status=CASE WHEN attempts>=max_attempts THEN 'dead' ELSE 'pending' END, "
                           "last_error=?, public_error=?, lease='', available_at=?+(5<<min(attempts,10)), updated_at=? "
                           "WHERE id=? AND lease=? AND status='running'", a, id, lease);
}

/* The same; and when the database can't be written, it is kept until it can: the job would run a second time when its lease is over,
 * though it has sent its mails already. True unless another worker has the job. */
static bool end_job(LynQueue *q, int64_t id, const char *lease, bool done, const char *result, const char *why, const char *for_visitors) {
    int64_t n = store_end(q, id, lease, done, result, why, for_visitors);
    if (n >= 0) return n == 1;
    LynVal *u = lyn_obj();
    lyn_obj_set_int(u, "id", id);
    lyn_obj_set_str(u, "lease", lease);
    lyn_obj_set_bool(u, "done", done);
    lyn_obj_set_str(u, "result", result);
    lyn_obj_set_str(u, "error", why);
    lyn_obj_set_str(u, "visitors", for_visitors);
    lyn_arr_push(q->unsaved, u);
    fprintf(stderr, "[lyn] job %lld has %s, and the database can't be told now: it is told as soon as it can be written\n", (long long)id, done ? "ended" : "failed");
    return true;
}

bool lyn_queue_catch_up(LynQueue *q) {
    if (!q || !q->db) return true;
    pthread_mutex_lock(&q->mu);
    LynVal *all = q->unsaved;
    size_t kept = 0;
    for (size_t i = 0; i < lyn_arr_len(all); i++) {
        LynVal *u = all->u.a.items[i];
        int64_t id = lyn_obj_get_int(u, "id", 0);
        int64_t n = store_end(q, id, lyn_obj_get_str(u, "lease", ""), lyn_obj_get_bool(u, "done", false), lyn_obj_get_str(u, "result", ""),
                              lyn_obj_get_str(u, "error", ""), lyn_obj_get_str(u, "visitors", ""));
        if (n < 0) { all->u.a.items[kept++] = u; continue; }
        if (n == 0) fprintf(stderr, "[lyn] job %lld ended while the database was away, and it isn't this worker's any more: its end is dropped\n", (long long)id);
        lyn_free(u);
    }
    all->u.a.len = kept;
    pthread_mutex_unlock(&q->mu);
    return kept == 0;
}

bool lyn_queue_progress(LynQueue *q, int64_t job_id, const char *lease, int pct, const char *message) {
    if (!q) return false;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    const char *msg = message ? message : "";
    int64_t now = now_s(), until = now + LYN_QUEUE_LEASE;
    bool ok;
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        LynVal *a = lyn_arr();
        lyn_arr_push(a, lyn_int(pct));
        lyn_arr_push(a, lyn_str(msg));
        lyn_arr_push(a, lyn_int(until));
        lyn_arr_push(a, lyn_int(now));
        ok = while_leased(q, "UPDATE lyn_jobs SET progress=?, progress_msg=?, lease_until=?, updated_at=? "
                             "WHERE id=? AND lease=? AND status='running'", a, job_id, lease) == 1;
    } else {
        LynVal *j = leased(q, job_id, lease);
        if (j) {
            lyn_obj_set_int(j, "progress", pct);
            lyn_obj_set_str(j, "progress_msg", msg);
            lyn_obj_set_int(j, "lease_until", until);
        }
        ok = j != NULL;
    }
    pthread_mutex_unlock(&q->mu);
    if (ok && q->live) {
        char ch[64];
        snprintf(ch, sizeof(ch), "job:%lld", (long long)job_id);
        LynVal *ev = lyn_obj();
        lyn_obj_set_int(ev, "id", job_id);
        lyn_obj_set_int(ev, "progress", pct);
        lyn_obj_set_str(ev, "message", msg);
        lyn_live_emit(q->live, ch, ev);
        lyn_free(ev);
    }
    return ok;
}

bool lyn_queue_complete(LynQueue *q, int64_t job_id, const char *lease, const LynVal *result) {
    if (!q) return false;
    char *rjson = result ? lyn_json_stringify(result) : lyn_strdup("{}");
    bool ok;
    pthread_mutex_lock(&q->mu);
    if (q->db) ok = end_job(q, job_id, lease, true, rjson, "", "");
    else {
        LynVal *j = leased(q, job_id, lease);
        if (j) {
            lyn_obj_set_str(j, "status", "completed");
            lyn_obj_set_int(j, "progress", 100);
            lyn_obj_set_str(j, "result", rjson);
            lyn_obj_set_str(j, "lease", "");
        }
        ok = j != NULL;
    }
    pthread_mutex_unlock(&q->mu);
    free(rjson);
    return ok;
}

/* What a page may show of a job. Why it failed (a table, a path, an address) is for Studio and the log, unless the program said it
 * with LYN-RPC-THROW: that text is written for whoever asked for the job. */
static void for_pages(LynVal *job) {
    const char *said = lyn_obj_get_str(job, "public_error", "");
    if (*lyn_obj_get_str(job, "last_error", "")) { char *text = lyn_strdup(*said ? said : "The job failed"); lyn_obj_set_str(job, "last_error", text); free(text); }
    lyn_obj_del(job, "public_error");
    lyn_obj_del(job, "lease"); /* the worker's, nobody else's */
}

/* Tries again after 10, 20, 40 ... seconds; after the last attempt the job is "dead" and stays for a look */
bool lyn_queue_fail(LynQueue *q, int64_t job_id, const char *lease, const char *error, bool for_visitors) {
    if (!q) return false;
    const char *why = error && *error ? error : "failed";
    int64_t now = now_s();
    bool ok;
    pthread_mutex_lock(&q->mu);
    if (q->db) ok = end_job(q, job_id, lease, false, "", why, for_visitors ? why : "");
    else {
        LynVal *j = leased(q, job_id, lease);
        if (j) {
            int64_t att = lyn_obj_get_int(j, "attempts", 1);
            lyn_obj_set_str(j, "status", att >= lyn_obj_get_int(j, "max_attempts", 3) ? "dead" : "pending");
            lyn_obj_set_str(j, "last_error", why);
            lyn_obj_set_str(j, "public_error", for_visitors ? why : "");
            lyn_obj_set_str(j, "lease", "");
            lyn_obj_set_int(j, "available_at", now + (5LL << (att < 10 ? att : 10)));
        }
        ok = j != NULL;
    }
    pthread_mutex_unlock(&q->mu);
    return ok;
}

/* Whoever asks gets their own job only (H-19) */
LynVal *lyn_queue_get_job(LynQueue *q, int64_t job_id, const char *requester_id, bool is_admin) {
    if (!q) return NULL;
    LynVal *j = NULL;
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(job_id));
        j = lyn_db_query_one(q->db, "SELECT * FROM lyn_jobs WHERE id=?", p);
        lyn_free(p);
    } else {
        for (size_t i = 0; i < lyn_arr_len(q->mem_jobs) && !j; i++)
            if (lyn_obj_get_int(lyn_arr_get(q->mem_jobs, i), "id", 0) == job_id) j = lyn_clone(lyn_arr_get(q->mem_jobs, i));
    }
    pthread_mutex_unlock(&q->mu);
    if (!j) return NULL;
    const char *owner = lyn_obj_get_str(j, "owner_id", "");
    if (!is_admin && *owner && (!requester_id || strcmp(owner, requester_id) != 0)) { lyn_free(j); return NULL; }
    if (is_admin) lyn_obj_del(j, "lease");
    else for_pages(j);
    return j;
}

LynVal *lyn_queue_stats(LynQueue *q) {
    static const char *const S[] = {"pending", "running", "completed", "dead"};
    LynVal *s = lyn_obj();
    for (int i = 0; i < 4; i++) lyn_obj_set_int(s, S[i], 0);
    if (!q) return s;
    pthread_mutex_lock(&q->mu);
    LynVal *rows = q->db ? lyn_db_query(q->db, "SELECT status, COUNT(*) AS c FROM lyn_jobs GROUP BY status", NULL) : lyn_clone(q->mem_jobs);
    pthread_mutex_unlock(&q->mu);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *r = lyn_arr_get(rows, i);
        const char *st = lyn_obj_get_str(r, "status", "");
        if (lyn_obj_has(s, st)) lyn_obj_set_int(s, st, lyn_obj_get_int(s, st, 0) + lyn_obj_get_int(r, "c", 1));
    }
    lyn_free(rows);
    return s;
}

LynVal *lyn_queue_list(LynQueue *q, int limit) {
    if (!q) return lyn_arr();
    pthread_mutex_lock(&q->mu);
    LynVal *out;
    if (q->db) {
        LynVal *p = lyn_arr();
        lyn_arr_push(p, lyn_int(limit > 0 ? limit : 50));
        out = lyn_db_query(q->db, "SELECT * FROM lyn_jobs ORDER BY id DESC LIMIT ?", p);
        lyn_free(p);
    } else out = lyn_clone(q->mem_jobs);
    pthread_mutex_unlock(&q->mu);
    for (size_t i = 0; i < lyn_arr_len(out); i++) for_pages(lyn_arr_get(out, i));
    return out;
}

/* A job that failed for good ("dead") runs again: once more from the start. id 0: every one of them.
 * The number that runs again. */
int64_t lyn_queue_retry(LynQueue *q, int64_t job_id) {
    if (!q) return 0;
    int64_t n = 0, now = now_s();
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        LynVal *a = lyn_arr();
        lyn_arr_push(a, lyn_int(now));
        lyn_arr_push(a, lyn_int(now));
        if (job_id > 0) lyn_arr_push(a, lyn_int(job_id));
        n = lyn_db_exec(q->db, job_id > 0
            ? "UPDATE lyn_jobs SET status='pending', attempts=0, last_error='', public_error='', lease='', lease_until=0, available_at=?, updated_at=? WHERE status='dead' AND id=?"
            : "UPDATE lyn_jobs SET status='pending', attempts=0, last_error='', public_error='', lease='', lease_until=0, available_at=?, updated_at=? WHERE status='dead'", a);
        lyn_free(a);
    } else {
        for (size_t i = 0; i < lyn_arr_len(q->mem_jobs); i++) {
            LynVal *j = lyn_arr_get(q->mem_jobs, i);
            if (strcmp(lyn_obj_get_str(j, "status", ""), "dead") != 0 || (job_id > 0 && lyn_obj_get_int(j, "id", 0) != job_id)) continue;
            lyn_obj_set_str(j, "status", "pending");
            lyn_obj_set_int(j, "attempts", 0);
            lyn_obj_set_str(j, "last_error", "");
            lyn_obj_set_int(j, "available_at", now);
            n++;
        }
    }
    pthread_mutex_unlock(&q->mu);
    return n < 0 ? 0 : n;
}

/* Removes a job that failed for good; id 0: all of them. The number removed. */
int64_t lyn_queue_forget(LynQueue *q, int64_t job_id) {
    if (!q) return 0;
    int64_t n = 0;
    pthread_mutex_lock(&q->mu);
    if (q->db) {
        LynVal *a = lyn_arr();
        if (job_id > 0) lyn_arr_push(a, lyn_int(job_id));
        n = lyn_db_exec(q->db, job_id > 0 ? "DELETE FROM lyn_jobs WHERE status='dead' AND id=?" : "DELETE FROM lyn_jobs WHERE status='dead'", a);
        lyn_free(a);
    } else {
        LynVal *keep = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(q->mem_jobs); i++) {
            LynVal *j = lyn_arr_get(q->mem_jobs, i);
            bool gone = strcmp(lyn_obj_get_str(j, "status", ""), "dead") == 0 && (job_id <= 0 || lyn_obj_get_int(j, "id", 0) == job_id);
            if (gone) n++;
            else lyn_arr_push(keep, lyn_clone(j));
        }
        lyn_free(q->mem_jobs);
        q->mem_jobs = keep;
    }
    pthread_mutex_unlock(&q->mu);
    return n < 0 ? 0 : n;
}

/* ================= By the clock (lyn_cron.c reads the five fields) ================= */

void lyn_schedule_init(LynSchedule *s) {
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->mu, NULL);
}

void lyn_schedule_free(LynSchedule *s) {
    if (!s) return;
    pthread_mutex_destroy(&s->mu);
    for (size_t i = 0; i < s->count; i++) {
        free(s->tasks[i].name);
        free(s->tasks[i].cron_expr);
    }
    free(s->tasks);
    memset(s, 0, sizeof(*s));
}

void lyn_schedule_add(LynSchedule *s, const char *name, const char *cron_expr) {
    pthread_mutex_lock(&s->mu);
    if (s->count >= s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->tasks = (LynCronTask *)realloc(s->tasks, s->cap * sizeof(LynCronTask));
    }
    LynCronTask *t = &s->tasks[s->count++];
    memset(t, 0, sizeof(*t));
    t->name = lyn_strdup(name);
    t->cron_expr = lyn_strdup(cron_expr);
    pthread_mutex_unlock(&s->mu);
}

/* The place where it is written when this task began; NULL when there is none */
static LynBegun *begun(const LynSchedule *s, const LynCronTask *t) {
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = t->name; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    h = (h ^ ' ') * 1099511628211ULL;
    for (const char *p = t->cron_expr; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    LynBegun *oldest = s->begun;
    for (int i = 0; s->begun && i < LYN_BEGUN; i++) {
        if (s->begun[i].task == h) return &s->begun[i];
        if (s->begun[i].at < oldest->at) oldest = &s->begun[i];
    }
    if (oldest) *oldest = (LynBegun){h, 0};
    return oldest;
}

/* The name of a task that is due in this minute and hasn't run in it yet; it counts as running until
 * lyn_schedule_release(s, *index). Free it. */
char *lyn_schedule_due(LynSchedule *s, int64_t now, size_t *index) {
    time_t tt = (time_t)now;
    struct tm t;
    localtime_r(&tt, &t);
    char *name = NULL;
    pthread_mutex_lock(&s->mu);
    for (size_t i = 0; i < s->count && !name; i++) {
        LynCronTask *k = &s->tasks[i];
        if (k->running || k->last_run_ts / 60 == now / 60 || !lyn_cron_matches(k->cron_expr, &t)) continue;
        LynBegun *b = begun(s, k);
        k->last_run_ts = now;
        if (b && b->at / 60 == now / 60) continue; /* by the worker before this one */
        if (b) b->at = now;
        k->running = true;
        name = lyn_strdup(k->name);
        *index = i;
    }
    pthread_mutex_unlock(&s->mu);
    return name;
}

bool lyn_schedule_take(LynSchedule *s, size_t index) {
    pthread_mutex_lock(&s->mu);
    bool got = index < s->count && !s->tasks[index].running;
    if (got) s->tasks[index].running = true;
    pthread_mutex_unlock(&s->mu);
    return got;
}

void lyn_schedule_release(LynSchedule *s, size_t index) {
    pthread_mutex_lock(&s->mu);
    if (index < s->count) s->tasks[index].running = false;
    pthread_mutex_unlock(&s->mu);
}

LynVal *lyn_schedule_list(LynSchedule *s) {
    LynVal *out = lyn_arr();
    pthread_mutex_lock(&s->mu);
    for (size_t i = 0; i < s->count; i++) {
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "name", s->tasks[i].name);
        lyn_obj_set_str(o, "cron", s->tasks[i].cron_expr);
        lyn_obj_set_bool(o, "running", s->tasks[i].running);
        lyn_obj_set_int(o, "last_run_ts", s->tasks[i].last_run_ts);
        lyn_arr_push(out, o);
    }
    pthread_mutex_unlock(&s->mu);
    return out;
}
