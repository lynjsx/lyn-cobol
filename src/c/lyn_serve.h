#ifndef LYN_SERVE_H
#define LYN_SERVE_H

#include "lyn_project.h"

/* Serves the app in dir until SIGINT or SIGTERM; gives the exit code of the program. reuse: a development server of this
 * app that has the port is fine, too. debug: in one process, compiled for a debugger */
int  lyn_serve(const char *dir, const char *host, int port, bool reuse, bool debug);
int  lyn_queue_work(const char *dir, bool once);

/* "path:line: message [CODE]" on stderr */
void lyn_print_errors(const LynVal *errors);

#endif
