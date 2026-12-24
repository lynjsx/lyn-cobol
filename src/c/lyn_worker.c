/* What runs without a visitor: jobs from the queue (@Job) and programs by the clock (@Scheduled). In `lyncb serve`
 * one thread does both; `lyncb queue:work` does it in a process of its own. COBOL runs one program at a time, so
 * while a job runs in the server, visitors wait for it: long work belongs in queue:work. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_worker.h"
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"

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
    if (app->life) atomic_store(&app->life->working, true);
    lyn_req_init(rc, app, *req);
}

static void end(LynReqCtx *rc, LynVal *req, const char *what) {
    if (rc->app->db && lyn_db_end_request(rc->app->db)) fprintf(stderr, "[lyn] %s left a transaction open: rolled back\n", what);
    if (rc->app->life) { atomic_store(&rc->app->life->worked, true); atomic_store(&rc->app->life->working, false); }
    lyn_req_free(rc);
    lyn_cobol_unlock();
    lyn_free(req);
}

/* The job's program ends the whole process: it has failed, with this reason, and isn't "running" until its lease is over */
typedef struct { LynApp *app; int64_t id; const char *lease; } Job;
static void job_cut_off(void *ctx, const char *what) {
    const Job *j = ctx;
    if (j->app->db) lyn_db_end_request(j->app->db);
    lyn_queue_fail(&j->app->queue, j->id, j->lease, what, false);
}

static bool one_job(LynApp *app) {
    LynVal *job = lyn_queue_pop(&app->queue, LYN_QUEUE_LEASE), *req;
    if (!job) return false;
    int64_t id = lyn_obj_get_int(job, "id", 0);
    const char *type = lyn_obj_get_str(job, "type", ""), *lease = lyn_obj_get_str(job, "lease", "");
    LynReqCtx rc;
    char err[512] = "", what[160], at[sizeof(rc.threw_at)];
    snprintf(what, sizeof(what), "job %lld (%.100s)", (long long)id, type);
    Job mine_now = {app, id, lease};
    LynAtEnd at_end = {job_cut_off, &mine_now, NULL};
    int status = 200;
    begin(&rc, app, &req, "/_lyn/job");
    lyn_cobrt_at_end(&at_end);
    LynVal *result = lyn_run_job(&rc, job, &status, err, sizeof(err));
    lyn_cobrt_went_well(&at_end);
    memcpy(at, rc.threw_at, sizeof(at));
    end(&rc, req, what);
    bool mine = result ? lyn_queue_complete(&app->queue, id, lease, result) : lyn_queue_fail(&app->queue, id, lease, err, status < 500);
    if (!result) lyn_log(&app->env, at, "%s: %s", what, err);
    if (!mine) fprintf(stderr, "[lyn] %s took longer than its lease and another worker has it now: this result is dropped\n", what);
    lyn_free(result);
    lyn_free(job);
    return true;
}

/* No request runs from taking the job to noting its end: both use the app's one connection, and what a request left open is undone
 * at its end, which would undo that the job was taken, or that it is done. It would run twice. */
bool lyn_work_one_job(LynApp *app) {
    lyn_cobol_lock();
    lyn_app_database(app);
    bool ready = !app->db || app->db_ready;
    if (ready) lyn_queue_catch_up(&app->queue);
    bool did = ready && one_job(app);
    lyn_cobol_unlock();
    return did;
}

bool lyn_work_catch_up(LynApp *app) {
    lyn_cobol_lock();
    lyn_app_database(app);
    bool all = lyn_queue_catch_up(&app->queue);
    lyn_cobol_unlock();
    return all;
}

void lyn_work_ends(LynApp *app) {
    if (!lyn_work_catch_up(app)) fprintf(stderr, "[lyn] The database can't be written, so it isn't told how the last jobs ended: they run again later\n");
}

typedef struct { LynApp *app; LynRunMark *mark; struct timespec since; double *ms; char *err; size_t cap; } Run;

static double ms_of(const Run *r) {
    struct timespec b;
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (double)(int64_t)(((b.tv_sec - r->since.tv_sec) * 1000.0 + (b.tv_nsec - r->since.tv_nsec) / 1e6) * 100 + 0.5) / 100;
}

/* The task ends the whole process: this was its last run, and why it failed */
static void run_cut_off(void *ctx, const char *what) {
    Run *r = ctx;
    *r->ms = ms_of(r);
    snprintf(r->err, r->cap, "%s", what);
    lyn_activity_run_end(r->app, r->mark, *r->ms, what);
}

bool lyn_run_task(LynApp *app, size_t index, const char *name, double *ms, char *err, size_t cap) {
    LynReqCtx rc;
    LynVal *req;
    char at[sizeof(rc.threw_at)];
    int status = 200;
    *err = '\0';
    LynRunMark *mark = lyn_activity_run_start(app, index);
    Run run = {.app = app, .mark = mark, .ms = ms, .err = err, .cap = cap};
    LynAtEnd at_end = {run_cut_off, &run, NULL};
    clock_gettime(CLOCK_MONOTONIC, &run.since);
    begin(&rc, app, &req, "/_lyn/schedule");
    lyn_cobrt_at_end(&at_end);
    LynVal *r = lyn_call_function(&rc, name, NULL, LYN_CALL_SERVER, &status, err, cap);
    lyn_cobrt_went_well(&at_end);
    memcpy(at, rc.threw_at, sizeof(at));
    end(&rc, req, name);
    *ms = ms_of(&run);
    if (!r && !*err) snprintf(err, cap, "The task failed");
    lyn_activity_run_end(app, mark, *ms, r ? NULL : err);
    if (!r) lyn_log(&app->env, at, "@Scheduled %s: %s", name, err);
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
    LynAtEnd    at_end;
};

static void *work(void *arg) {
    LynWorker *w = arg;
    struct timespec nap = {0, 250 * 1000000L};
    lyn_cobrt_at_end(&w->at_end); /* (the job's own comes first) */
    while (atomic_load(&w->running)) {
        while (atomic_load(&w->running) && lyn_work_one_task(w->app, (int64_t)time(NULL))) {}
        if (!lyn_work_one_job(w->app)) nanosleep(&nap, NULL);
    }
    return NULL;
}

LynWorker *lyn_worker_start(LynApp *app, void (*cut_off)(void *ctx, const char *what), void *ctx) {
    LynWorker *w = calloc(1, sizeof(*w));
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 8 * 1024 * 1024);
    w->app = app;
    w->at_end = (LynAtEnd){cut_off, ctx, NULL};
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
