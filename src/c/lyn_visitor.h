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

/* No Host (a program here), or one that names this computer: not merely an allowed name, which may be a tunnel's */
bool lyn_asks_for_this_computer(const LynVal *req);

/* The Host's name in small letters, without its port and the brackets of an IPv6 address. "" when there is none or it is
 * cap bytes or longer; what is more than a name and a port stays as it is (localhost:80@evil.example), and is nobody's */
void lyn_host_name(const char *host, char *out, size_t cap);

/* For a refusal: ". This request is from another computer ... (Name: value) ...", or "" */
void lyn_local_reason(const LynVal *req, char *out, size_t cap);

#endif /* LYN_VISITOR_H */
