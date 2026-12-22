#ifndef LYN_VISITOR_H
#define LYN_VISITOR_H

#include "lyn_val.h"

#include <stdbool.h>
#include <stddef.h>

/* Is this the developer, at this computer? Studio, reloading, the Admin Console without signing in and its quick
 * sign-in ask here: they are for nobody else. */

/* The address that connected ("peer") is this computer's, and no header says that somebody elsewhere is behind it */
bool lyn_local_visitor(const LynVal *req);

/* The first header that says so, as "X-Forwarded-For: 203.0.113.7" in why (may be NULL) */
bool lyn_remote_header(const LynVal *req, char *why, size_t cap);

/* 127.0.0.0/8, ::1 or ::ffff:127.x.y.z, written in full: not 127.1, 2130706433 or 127.evil.example */
bool lyn_is_loopback(const char *address);

/* A Host that names this computer: localhost, *.localhost or a loopback address, with any port */
bool lyn_is_local_host(const char *host);

#endif /* LYN_VISITOR_H */
