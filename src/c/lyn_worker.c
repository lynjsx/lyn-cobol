/* What runs without a visitor: jobs from the queue (@Job) and programs by the clock (@Scheduled). In `lyncb serve`
 * one thread does both; `lyncb queue:work` does it in a process of its own. COBOL runs one program at a time, so
 * while a job runs in the server, visitors wait for it: long work belongs in queue:work. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_worker.h"
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void begin(LynReqCtx *rc, LynApp *app, LynVal **req, const char *path) {
    *req = lyn_obj();
    lyn_obj_set_str(*req, "method", "JOB");
    lyn_obj_set_str(*req, "path", path);
    lyn_cobol_lock();
    lyn_req_init(rc, app, *req);
}

static void end(LynReqCtx *rc, LynVal *req, const char *what) {
    if (rc->app->db && lyn_db_end_request(rc->app->db)) fprintf(stderr, "[lyn] %s left a transaction open: rolled back\n", what);
    lyn_req_free(rc);
    lyn_cobol_unlock();
    lyn_free(req);
}

bool lyn_work_one_job(LynApp *app) {
    LynVal *job = lyn_queue_pop(&app->queue, LYN_QUEUE_LEASE), *req;
    if (!job) return false;
    int64_t id = lyn_obj_get_int(job, "id", 0);
    const char *type = lyn_obj_get_str(job, "type", ""), *lease = lyn_obj_get_str(job, "lease", "");
    LynReqCtx rc;
    char err[512] = "", what[160];
    snprintf(what, sizeof(what), "job %lld (%.100s)", (long long)id, type);
    begin(&rc, app, &req, "/_lyn/job");
    LynVal *result = lyn_run_job(&rc, job, err, sizeof(err));
    end(&rc, req, what);
    bool mine = result ? lyn_queue_complete(&app->queue, id, lease, result) : lyn_queue_fail(&app->queue, id, lease, err);
    if (!result) fprintf(stderr, "[lyn] %s: %s\n", what, err);
    if (!mine) fprintf(stderr, "[lyn] %s took longer than its lease and another worker has it now: this result is dropped\n", what);
    lyn_free(result);
    lyn_free(job);
    return true;
}

bool lyn_run_task(LynApp *app, size_t index, const char *name, double *ms, char *err, size_t cap) {
    LynReqCtx rc;
    LynVal *req;
    int status = 200;
    struct timespec a, b;
    *err = '\0';
    LynRunMark *mark = lyn_activity_run_start(app, index);
    clock_gettime(CLOCK_MONOTONIC, &a);
    begin(&rc, app, &req, "/_lyn/schedule");
    LynVal *r = lyn_call_function(&rc, name, NULL, LYN_CALL_SERVER, &status, err, cap);
    end(&rc, req, name);
    clock_gettime(CLOCK_MONOTONIC, &b);
    *ms = (double)(int64_t)(((b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6) * 100 + 0.5) / 100;
    if (!r && !*err) snprintf(err, cap, "The task failed");
    lyn_activity_run_end(app, mark, *ms, r ? NULL : err);
    if (!r) fprintf(stderr, "[lyn] @Scheduled %s: %s\n", name, err);
    lyn_free(r);
    return r != NULL;
}

bool lyn_work_one_task(LynApp *app, int64_t now) {
    size_t index = 0;
    char *name = lyn_schedule_due(&app->schedule, now, &index), err[512];
    double ms = 0;
    if (!name) return false;
    lyn_run_task(app, index, name, &ms, err, sizeof(err));
    lyn_schedule_release(&app->schedule, index);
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
