#ifndef LYN_SERVE_H
#define LYN_SERVE_H

#include "lyn_project.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Serves the app in dir until SIGINT or SIGTERM; gives the exit code of the program */
int  lyn_serve(const char *dir, const char *host, int port);
int  lyn_queue_work(const char *dir, bool once);
/* Runs the scheduled task with this id once, for Studio's Run now: {status, durationMs, error} goes to descriptor out */
int  lyn_schedule_run(const char *dir, const char *id, int out);
/* lync schedule:run: the tasks that are due in this minute, once, for a cron of the system. 1 when one of them failed */
int  lyn_schedule_run_due(const char *dir);

/* "path:line: message [CODE]" on stderr */
void lyn_print_errors(const LynVal *errors);

#ifdef __cplusplus
}
#endif

#endif
