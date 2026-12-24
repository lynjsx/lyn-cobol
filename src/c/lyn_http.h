#ifndef LYN_HTTP_H
#define LYN_HTTP_H

#include "lyn_eval.h"
#include <stdbool.h>
#include <stddef.h>
#include <netinet/in.h>
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int     status;
    char   *ctype;
    LynVal *headers;     /* key -> val */
    LynVal *set_cookies; /* array of Set-Cookie strings */
    char   *body;
    size_t  body_len;
    int     stream;          /* LYN_STREAM_*: an event stream instead of a body */
    char   *stream_channels; /* comma separated, already authorized */
    int64_t stream_since;
} LynHttpResponse;

enum { LYN_STREAM_NONE = 0, LYN_STREAM_LIVE, LYN_STREAM_HMR };

void lyn_http_resp_init(LynHttpResponse *r);
void lyn_http_resp_free(LynHttpResponse *r);
void lyn_http_resp_set_body(LynHttpResponse *r, int status, const char *ctype, const void *body, size_t len);
void lyn_http_resp_set_json(LynHttpResponse *r, int status, const LynVal *val);

/* In-process full HTTP dispatcher (used by TCP server AND direct tests) */
void lyn_http_handle(LynApp *app, LynVal *req, LynHttpResponse *resp);

/* Route pattern matcher: supports /a/:id and /a/[slug] */
bool lyn_route_match(const char *pattern, const char *path, LynVal *params_out);

/* Multipart parser (H-06: max 50 MB / 1000 parts) */
LynVal *lyn_parse_multipart(const char *content_type, const char *body, size_t body_len,
                            char *err_buf, size_t err_cap);

/* Request header by name, any case; NULL when it isn't there */
const char *lyn_http_header(const LynVal *headers, const char *name);

/* Was this sent on behalf of another site? (Sec-Fetch-Site, Origin against Host) */
bool lyn_http_is_cross_site(const LynVal *req);

/* May this request use the development tools? why (may be NULL) says why not */
bool lyn_http_dev_allowed(const LynApp *app, const LynVal *req, char *why, size_t cap);
/* The answer to a request in whose middle a program of the app ended the process (LynAtEnd); what says where and why */
void lyn_http_cut_off(LynApp *app, const LynVal *req, const char *what, LynHttpResponse *resp);

/* Event streams: what is new since *since, as "data: ..." lines; false ends the stream */
bool lyn_http_stream_next(LynApp *app, const LynHttpResponse *resp, int64_t *since, LynBuf *out);
bool lyn_http_stream_allowed(LynApp *app, LynVal *req, const char *channels);

/* HTTP/1.1 server (lyn_server.c) */
typedef struct LynServer LynServer;

/* The address that connected; false when the system no longer knows it: the connection is over already */
bool       lyn_server_peer(const struct sockaddr_in *from, socklen_t len, char *out, size_t cap);
/* macOS: does another program listen on this port at all addresses? One at 127.0.0.1 is let in beside it, and gets only
 * a part of what is asked */
bool       lyn_server_port_is_shared(const char *host, int port);
/* A listening socket, or -1 with the reason in err */
int        lyn_server_listen(const char *host, int port, int *actual_port_out, char *err, size_t err_cap);
LynServer *lyn_server_start_fd(LynApp *app, int listen_fd);
/* The whole answer for who has to ask again: the worker ended, or none runs. Gives its length (always under 512) */
size_t     lyn_server_come_back(char *out, size_t cap, long long seconds, bool head);
LynServer *lyn_server_start(LynApp *app, const char *host, int port, int *actual_port_out);
void       lyn_server_wait(LynServer *srv);
void       lyn_server_stop(LynServer *srv);
/* A program outside a request ends this process: visitors who wait for an answer read that they should come back */
void       lyn_server_cut_off(void *srv, const char *what);

/* Forward hooks implemented in lyn_admin.c and lyn_studio.c */
bool lyn_admin_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp);
/* How many items the Admin Console lists */
size_t lyn_admin_count(const LynApp *app);
bool lyn_studio_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp);

#ifdef __cplusplus
}
#endif

#endif /* LYN_HTTP_H */
