#ifndef LYN_WORKER_H
#define LYN_WORKER_H

#include "lyn_eval.h"
#include <stdint.h>

typedef struct LynWorker LynWorker;

/* Each does one thing and says whether there was something to do */
bool lyn_work_one_job(LynApp *app);
bool lyn_work_one_task(LynApp *app, int64_t now);

/* A thread that does both for as long as it runs */
LynWorker *lyn_worker_start(LynApp *app);
void       lyn_worker_stop(LynWorker *w);

#endif
