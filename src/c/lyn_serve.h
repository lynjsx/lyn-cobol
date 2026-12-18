#ifndef LYN_SERVE_H
#define LYN_SERVE_H

#include "lyn_project.h"

/* Serves the app in dir until SIGINT or SIGTERM; gives the exit code of the program */
int  lyn_serve(const char *dir, const char *host, int port);
int  lyn_queue_work(const char *dir, bool once);

/* "path:line: message [CODE]" on stderr */
void lyn_print_errors(const LynVal *errors);

#endif
