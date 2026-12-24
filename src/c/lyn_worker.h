#ifndef LYN_WORKER_H
#define LYN_WORKER_H

#include "lyn_eval.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynWorker LynWorker;

/* Each does one thing and says whether there was something to do */
bool lyn_work_one_job(LynApp *app);
bool lyn_work_one_task(LynApp *app, int64_t now);
/* Writes down how jobs ended that the database couldn't be told at the time; false: something is left */
bool lyn_work_catch_up(LynApp *app);
/* The same before this program ends, for the last time */
void lyn_work_ends(LynApp *app);
/* Runs a scheduled task now, as from the scheduler, whose locks are the caller's; false: err says why (never empty) */
bool lyn_run_task(LynApp *app, size_t index, const char *name, double *ms, char *err, size_t cap);

/* A thread that does both for as long as it runs. cut_off is called when a program in it ends the whole process */
LynWorker *lyn_worker_start(LynApp *app, void (*cut_off)(void *ctx, const char *what), void *ctx);
void       lyn_worker_stop(LynWorker *w);

#ifdef __cplusplus
}
#endif

#endif
