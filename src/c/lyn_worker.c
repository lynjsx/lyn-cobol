/* What runs without a visitor: jobs from the queue (@Job) and programs by the clock (@Scheduled). In `lyncb serve`
 * one thread does both; `lyncb queue:work` does it in a process of its own. COBOL runs one program at a time, so
 * while a job runs in the server, visitors wait for it: long work belongs in queue:work. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_worker.h"
#include "lyn_cobol_abi.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void begin(LynReqCtx *rc, LynApp *app, LynVal **req, const char *path, bool lock) {
    *req = lyn_obj();
    lyn_obj_set_str(*req, "method", "JOB");
    lyn_obj_set_str(*req, "path", path);
    if (lock) lyn_cobol_lock();
    lyn_req_init(rc, app, *req);
}

static void end(LynReqCtx *rc, LynVal *req, const char *what, bool lock) {
    if (rc->app->db && lyn_db_end_request(rc->app->db)) fprintf(stderr, "[lyn] %s left a transaction open: rolled back\n", what);
    lyn_req_free(rc);
    if (lock) lyn_cobol_unlock();
    lyn_free(req);
}

static bool one_job(LynApp *app, bool lock) {
    LynVal *job = lyn_queue_pop(&app->queue, LYN_QUEUE_LEASE), *req;
    if (!job) return false;
    int64_t id = lyn_obj_get_int(job, "id", 0);
    const char *type = lyn_obj_get_str(job, "type", ""), *lease = lyn_obj_get_str(job, "lease", "");
    LynReqCtx rc;
    char err[512] = "", what[160];
    snprintf(what, sizeof(what), "job %lld (%.100s)", (long long)id, type);
    begin(&rc, app, &req, "/_lyn/job", lock);
    LynVal *result = lyn_run_job(&rc, job, err, sizeof(err));
    end(&rc, req, what, lock);
    bool mine = result ? lyn_queue_complete(&app->queue, id, lease, result) : lyn_queue_fail(&app->queue, id, lease, err);
    if (!result) fprintf(stderr, "[lyn] %s: %s\n", what, err);
    if (!mine) fprintf(stderr, "[lyn] %s took longer than its lease and another worker has it now: this result is dropped\n", what);
    lyn_free(result);
    lyn_free(job);
    return true;
}

bool lyn_work_one_job(LynApp *app) { return one_job(app, true); }
bool lyn_work_one_job_locked(LynApp *app) { return one_job(app, false); }

bool lyn_work_one_task(LynApp *app, int64_t now) {
    char *name = lyn_schedule_due(&app->schedule, now);
    if (!name) return false;
    LynReqCtx rc;
    LynVal *req;
    int status = 200;
    char err[512] = "";
    begin(&rc, app, &req, "/_lyn/schedule", true);
    LynVal *r = lyn_call_function(&rc, name, NULL, LYN_CALL_SERVER, &status, err, sizeof(err));
    end(&rc, req, name, true);
    if (!r) fprintf(stderr, "[lyn] @Scheduled %s: %s\n", name, err);
    lyn_free(r);
    lyn_schedule_unlock(&app->schedule, name);
    free(name);
    return true;
}

struct LynWorker {
    LynApp     *app;
    atomic_bool running;
    pthread_t   thread;
};

static void *work(void *arg) {
    LynWorker *w = arg;
    struct timespec nap = {0, 250 * 1000000L};
    while (atomic_load(&w->running)) {
        while (atomic_load(&w->running) && lyn_work_one_task(w->app, (int64_t)time(NULL))) {}
        if (!lyn_work_one_job(w->app)) nanosleep(&nap, NULL);
    }
    return NULL;
}

LynWorker *lyn_worker_start(LynApp *app) {
    LynWorker *w = calloc(1, sizeof(*w));
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 8 * 1024 * 1024);
    w->app = app;
    atomic_store(&w->running, true);
    if (pthread_create(&w->thread, &at, work, w) != 0) { free(w); w = NULL; }
    pthread_attr_destroy(&at);
    return w;
}

void lyn_worker_stop(LynWorker *w) {
    if (!w) return;
    atomic_store(&w->running, false);
    pthread_join(w->thread, NULL);
    free(w);
}
