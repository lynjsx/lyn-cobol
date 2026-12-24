/* The HTTP/1.1 server: reads one request per connection, strictly and within limits, hands it to
 * lyn_http_handle and writes the answer. One thread per connection, with a cap on how many. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_HEAD          (32 * 1024)           /* request line and headers together */
#define MAX_TARGET        (8 * 1024)
#define MAX_HEADERS       100
#define MAX_BODY          (1024 * 1024)         /* JSON, forms, anything that isn't a file upload */
#define MAX_UPLOAD        (50 * 1024 * 1024)    /* multipart/form-data */
#define MAX_BODIES_TOTAL  (256L * 1024 * 1024)  /* all bodies in memory at one moment */
#define MAX_CONNECTIONS   256
#define MAX_STREAMS       128                   /* of those, long-lived event streams */
#define HEAD_SECONDS      10
#define BODY_SECONDS      60
#define SEND_SECONDS      60
#define LINGER_SECONDS    10                    /* for the rest of a request that is refused already */
#define STREAM_SECONDS    300                   /* then the browser connects again */
#define THREAD_STACK      (8 * 1024 * 1024)     /* macOS gives a thread 512 KB, too little for deep pages */

struct LynServer {
    LynApp       *app;
    int           listen_fd;
    int           port;
    bool          owns_fd;
    atomic_bool   running;
    atomic_int    connections;
    atomic_int    streams;
    atomic_long   body_bytes;
    pthread_mutex_t mu;     /* the connections, for the one whose program ends this process */
    struct Conn  *first;
    pthread_t     thread;
};

/* How far a connection is. Who has no answer yet can be told to come back by another thread, once: TOLD, or CUT when the
 * request may still be on its way (it has begun, or the connection is new): that is still read, for closing with a part
 * unread would take the answer back */
enum { READING, SENDING, ASKED, ANSWERING, STREAMING, CUT, TOLD, OVER };

typedef struct Conn {
    LynServer *srv;
    struct Conn *next, *prev;
    atomic_int state;
    int64_t    since;
    atomic_bool head;       /* it is a HEAD request */
    int        fd;
    char       remote_ip[64];
    long       reserved;    /* of MAX_BODIES_TOTAL, until the request is answered */
} Conn;

/* From one state to the next, unless this connection was told to come back meanwhile */
static bool goes_on(Conn *c, int from, int to) { return atomic_compare_exchange_strong(&c->state, &from, to); }

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 303: return "See Other";
        case 304: return "Not Modified";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 410: return "Gone";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 414: return "URI Too Long";
        case 415: return "Unsupported Media Type";
        case 419: return "Page Expired";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        case 505: return "HTTP Version Not Supported";
        default:  return code < 400 ? "OK" : code < 500 ? "Bad Request" : "Internal Server Error";
    }
}

/* ---------------- Socket reads and writes with one deadline for the whole step ---------------- */

/* > 0 bytes read, 0 closed by the other side, -1 out of time or broken */
static ssize_t read_some(int fd, char *buf, size_t cap, int64_t deadline) {
    for (;;) {
        int64_t left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, (int)(left > 1000 ? 1000 : left));
        if (r < 0 && errno != EINTR) return -1;
        if (r <= 0) continue;
        ssize_t n = recv(fd, buf, cap, 0);
        if (n >= 0) return n;
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) return -1;
    }
}

static bool write_all(int fd, const char *data, size_t len, int64_t deadline) {
    size_t sent = 0;
    while (sent < len) {
        int64_t left = deadline - now_ms();
        if (left <= 0) return false;
        struct pollfd pf = { fd, POLLOUT, 0 };
        int r = poll(&pf, 1, (int)(left > 1000 ? 1000 : left));
        if (r < 0 && errno != EINTR) return false;
        if (r <= 0) continue;
        ssize_t w = send(fd, data + sent, len - sent, 0);
        if (w > 0) { sent += (size_t)w; continue; }
        if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return false;
    }
    return true;
}

/* ---------------- Reading a request ---------------- */

static bool is_token_char(unsigned char c) {
    return isalnum(c) || (c && strchr("!#$%&'*+-.^_`|~", c) != NULL);
}

/* One "Name: value" line into headers. A name that comes twice is joined with ", "; the names that
 * may be there only once are refused, because two readers could each believe another one. */
static bool add_header(LynVal *headers, const char *line, size_t len) {
    const char *colon = memchr(line, ':', len);
    if (!colon || colon == line) return false;
    size_t klen = (size_t)(colon - line);
    for (size_t i = 0; i < klen; i++) if (!is_token_char((unsigned char)line[i])) return false;
    const char *v = colon + 1, *end = line + len;
    while (v < end && (*v == ' ' || *v == '\t')) v++;
    while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
    for (const char *p = v; p < end; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c < 0x20 && c != '\t') || c == 0x7f) return false;
    }
    char *key = lyn_strndup(line, klen), *val = lyn_strndup(v, (size_t)(end - v));
    bool ok = true;
    for (size_t i = 0; i < headers->u.o.len; i++) {
        LynKV *kv = &headers->u.o.entries[i];
        if (lyn_strcasecmp(kv->key, key) != 0) continue;
        if (lyn_strcasecmp(key, "Host") == 0 || lyn_strcasecmp(key, "Content-Length") == 0 ||
            lyn_strcasecmp(key, "Transfer-Encoding") == 0 || lyn_strcasecmp(key, "Content-Type") == 0 ||
            lyn_strcasecmp(key, "Origin") == 0) {
            ok = false;
        } else {
            LynBuf b; lynbuf_init(&b);
            lynbuf_puts(&b, lyn_as_str(kv->val, ""));
            lynbuf_puts(&b, lyn_strcasecmp(key, "Cookie") == 0 ? "; " : ", ");
            lynbuf_puts(&b, val);
            lyn_free(kv->val);
            kv->val = lyn_str(b.data);
            lynbuf_free(&b);
        }
        free(key); free(val);
        return ok;
    }
    if (headers->u.o.len >= MAX_HEADERS) ok = false;
    else lyn_obj_set_str(headers, key, val);
    free(key); free(val);
    return ok;
}

/* Makes sure buf holds at least `need` bytes after `from`; 0 or the status to answer */
static int need_bytes(int fd, LynBuf *buf, size_t from, size_t need, int64_t deadline) {
    char chunk[16384];
    while (buf->len - from < need) {
        size_t want = need - (buf->len - from);
        ssize_t n = read_some(fd, chunk, want < sizeof(chunk) ? want : sizeof(chunk), deadline);
        if (n == 0) return 400;
        if (n < 0) return 408;
        lynbuf_append(buf, chunk, (size_t)n);
    }
    return 0;
}

/* A line of a chunked body (without CR LF); 0 or the status to answer */
static int chunk_line(int fd, LynBuf *buf, size_t *pos, char *out, size_t cap, int64_t deadline) {
    size_t n = 0;
    for (;;) {
        int st = need_bytes(fd, buf, *pos, 1, deadline);
        if (st) return st;
        char c = buf->data[(*pos)++];
        if (c == '\r') {
            st = need_bytes(fd, buf, *pos, 1, deadline);
            if (st) return st;
            if (buf->data[(*pos)++] != '\n') return 400;
            out[n] = '\0';
            return 0;
        }
        if (c == '\n' || c == '\0' || n + 1 >= cap) return 400;
        out[n++] = c;
    }
}

/* Reads "Transfer-Encoding: chunked"; buf starts with what came along with the headers */
static int read_chunked(int fd, LynBuf *buf, LynBuf *body, size_t max, int64_t deadline) {
    size_t pos = 0;
    char line[256];
    for (;;) {
        int st = chunk_line(fd, buf, &pos, line, sizeof(line), deadline);
        if (st) return st;
        size_t size = 0, digits = 0;
        for (; isxdigit((unsigned char)line[digits]); digits++) {
            if (digits >= 8) return 413;
            char c = (char)tolower((unsigned char)line[digits]);
            size = size * 16 + (size_t)(c <= '9' ? c - '0' : c - 'a' + 10);
        }
        if (digits == 0 || (line[digits] && line[digits] != ';' && line[digits] != ' ')) return 400;
        if (size == 0) break;
        if (size > max || body->len + size > max) return 413;
        st = need_bytes(fd, buf, pos, size + 2, deadline);
        if (st) return st;
        lynbuf_append(body, buf->data + pos, size);
        pos += size;
        if (buf->data[pos] != '\r' || buf->data[pos + 1] != '\n') return 400;
        pos += 2;
        memmove(buf->data, buf->data + pos, buf->len - pos);
        buf->len -= pos;
        pos = 0;
    }
    /* trailers are read and dropped */
    for (int i = 0; i < 32; i++) {
        int st = chunk_line(fd, buf, &pos, line, sizeof(line), deadline);
        if (st) return st;
        if (!line[0]) return 0;
    }
    return 400;
}

static bool ctype_is(const char *ct, const char *want) {
    size_t n = strlen(want);
    return ct && lyn_strncasecmp(ct, want, n) == 0 && (ct[n] == '\0' || ct[n] == ';' || ct[n] == ' ');
}

static void keep_reserved(Conn *c, long bytes) {
    atomic_fetch_sub(&c->srv->body_bytes, c->reserved - bytes);
    c->reserved = bytes;
}

/* Reads one request. Returns 0 with *out filled in, or the HTTP status to answer with (-1: say
 * nothing, the other side sent nothing at all). */
static int read_request(Conn *c, LynVal **out) {
    LynServer *srv = c->srv;
    int64_t deadline = now_ms() + HEAD_SECONDS * 1000;
    LynBuf raw; lynbuf_init_cap(&raw, 4096);
    LynBuf body; lynbuf_init(&body);
    LynVal *headers = lyn_obj();
    char chunk[4096];
    char method[24];
    char *target = NULL;
    size_t head_len = 0, scan = 0;
    int status = 0;

    /* The head: everything up to the empty line */
    while (!head_len) {
        ssize_t n = read_some(c->fd, chunk, sizeof(chunk), deadline);
        if (n <= 0) { status = raw.len == 0 ? -1 : (n == 0 ? 400 : 408); goto done; }
        goes_on(c, READING, SENDING);
        lynbuf_append(&raw, chunk, (size_t)n);
        for (; scan + 4 <= raw.len; scan++) {
            if (memcmp(raw.data + scan, "\r\n\r\n", 4) == 0) { head_len = scan + 4; break; }
        }
        if ((head_len ? head_len : raw.len) > MAX_HEAD) { status = 431; goto done; }
    }
    if (memchr(raw.data, '\0', head_len)) { status = 400; goto done; }

    /* METHOD SP target SP HTTP/1.x */
    {
        const char *line = raw.data;
        const char *eol = strstr(line, "\r\n");
        const char *sp1 = memchr(line, ' ', (size_t)(eol - line));
        const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', (size_t)(eol - sp1 - 1)) : NULL;
        if (!sp1 || !sp2 || sp1 == line || (size_t)(sp1 - line) >= sizeof(method)) { status = 400; goto done; }
        for (const char *p = line; p < sp1; p++) if (*p < 'A' || *p > 'Z') { status = 400; goto done; }
        memcpy(method, line, (size_t)(sp1 - line)); method[sp1 - line] = '\0';
        size_t tlen = (size_t)(sp2 - sp1 - 1), vlen = (size_t)(eol - sp2 - 1);
        if (tlen > MAX_TARGET) { status = 414; goto done; }
        if (vlen != 8 || memcmp(sp2 + 1, "HTTP/", 5) != 0) { status = 400; goto done; }
        bool http10 = memcmp(sp2 + 1, "HTTP/1.0", 8) == 0;
        if (!http10 && memcmp(sp2 + 1, "HTTP/1.1", 8) != 0) { status = 505; goto done; }
        if (tlen == 0 || sp1[1] != '/') { status = 400; goto done; }
        for (size_t i = 0; i < tlen; i++) {
            unsigned char ch = (unsigned char)sp1[1 + i];
            if (ch <= 0x20 || ch == 0x7f || ch == '#') { status = 400; goto done; }
        }
        target = lyn_strndup(sp1 + 1, tlen);
        const char *p = eol + 2;
        while (p < raw.data + head_len - 2) {
            const char *nl = strstr(p, "\r\n");
            if (!add_header(headers, p, (size_t)(nl - p))) { status = 400; goto done; }
            p = nl + 2;
        }
        if (!http10 && !lyn_http_header(headers, "Host")) { status = 400; goto done; }
    }

    /* The body: its size is known before any of it is kept */
    {
        const char *te = lyn_http_header(headers, "Transfer-Encoding");
        const char *cl = lyn_http_header(headers, "Content-Length");
        const char *ct = lyn_http_header(headers, "Content-Type");
        size_t max = ctype_is(ct, "multipart/form-data") ? MAX_UPLOAD : MAX_BODY;
        size_t want = 0;
        bool chunked = false;
        if (te) {
            if (cl) { status = 400; goto done; }
            if (lyn_strcasecmp(te, "chunked") != 0) { status = 501; goto done; }
            chunked = true;
        } else if (cl) {
            if (!*cl) { status = 400; goto done; }
            for (const char *p = cl; *p; p++) {
                if (!isdigit((unsigned char)*p)) { status = 400; goto done; }
                if (want > max) { status = 413; goto done; }
                want = want * 10 + (size_t)(*p - '0');
            }
            if (want > max) { status = 413; goto done; }
        }
        if (chunked || want) {
            c->reserved = (long)(chunked ? max : want);
            if (atomic_fetch_add(&srv->body_bytes, c->reserved) + c->reserved > MAX_BODIES_TOTAL) { status = 503; goto done; }
            const char *expect = lyn_http_header(headers, "Expect");
            if (expect && lyn_strcasecmp(expect, "100-continue") == 0)
                write_all(c->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25, deadline);
            deadline = now_ms() + BODY_SECONDS * 1000;
            if (chunked) {
                LynBuf rest; lynbuf_init_cap(&rest, 4096);
                lynbuf_append(&rest, raw.data + head_len, raw.len - head_len);
                status = read_chunked(c->fd, &rest, &body, max, deadline);
                lynbuf_free(&rest);
            } else {
                size_t have = raw.len - head_len;
                lynbuf_append(&body, raw.data + head_len, have < want ? have : want);
                status = need_bytes(c->fd, &body, 0, want, deadline);
            }
            if (status) goto done;
            keep_reserved(c, (long)body.len); /* chunked: now the size is known */
        }

        char *qmark = strchr(target, '?');
        LynVal *req = lyn_obj();
        lyn_obj_set_str(req, "method", method);
        lyn_obj_set(req, "path", lyn_strn(target, qmark ? (size_t)(qmark - target) : strlen(target)));
        lyn_obj_set(req, "query", lyn_parse_query(qmark ? qmark + 1 : ""));
        lyn_obj_set_str(req, "query_string", qmark ? qmark + 1 : "");
        lyn_obj_set(req, "params", lyn_obj());
        lyn_obj_set(req, "cookies", lyn_parse_cookies(lyn_http_header(headers, "Cookie")));
        lyn_obj_set(req, "raw_body", lyn_strn(body.data, body.len));
        const char *trusted = lyn_env_get(&srv->app->env, "TRUSTED_PROXIES", "");
        char *ip = lyn_resolve_client_ip(c->remote_ip, lyn_http_header(headers, "X-Forwarded-For"), trusted);
        lyn_obj_set_str(req, "ip", ip);
        lyn_obj_set_str(req, "peer", c->remote_ip);
        free(ip);

        LynVal *fields = NULL, *files = NULL;
        bool bad_json = false;
        if (body.len > 0 && ctype_is(ct, "application/json")) {
            fields = lyn_json_parse_ex(body.data, body.len, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, NULL, 0);
            for (size_t i = 0; !fields && i < body.len && !bad_json; i++) bad_json = !isspace((unsigned char)body.data[i]);
        } else if (body.len > 0 && ctype_is(ct, "application/x-www-form-urlencoded")) {
            if (memchr(body.data, '\0', body.len)) status = 400;
            else fields = lyn_parse_query(body.data);
        } else if (body.len > 0 && ctype_is(ct, "multipart/form-data")) {
            char merr[128];
            LynVal *mp = lyn_parse_multipart(ct, body.data, body.len, merr, sizeof(merr));
            if (mp) {
                fields = lyn_clone(lyn_obj_get(mp, "fields"));
                files  = lyn_clone(lyn_obj_get(mp, "files"));
                lyn_free(mp);
            } else status = 413;
        }
        lyn_obj_set(req, "headers", headers);
        headers = NULL;
        lyn_obj_set(req, "body", fields ? fields : lyn_obj());
        if (bad_json) lyn_obj_set_bool(req, "bad_json", true); /* the app's own addresses refuse it; Lyn's say it their own way */
        if (files) lyn_obj_set(req, "files", files);
        if (status) lyn_free(req);
        else *out = req;
    }

done:
    lynbuf_free(&raw);
    lynbuf_free(&body);
    lyn_free(headers);
    free(target);
    return status;
}

/* ---------------- Writing an answer ---------------- */

static void put_headers(LynBuf *wire, const LynHttpResponse *resp) {
    for (size_t i = 0; i < resp->headers->u.o.len; i++) {
        const char *hk = resp->headers->u.o.entries[i].key;
        const char *hv = lyn_as_str(resp->headers->u.o.entries[i].val, "");
        if (!lyn_has_crlf(hk, strlen(hk)) && !lyn_has_crlf(hv, strlen(hv))) lynbuf_appendf(wire, "%s: %s\r\n", hk, hv);
    }
    for (size_t i = 0; i < lyn_arr_len(resp->set_cookies); i++) {
        const char *ck = lyn_as_str(lyn_arr_get(resp->set_cookies, i), "");
        if (!lyn_has_crlf(ck, strlen(ck))) lynbuf_appendf(wire, "Set-Cookie: %s\r\n", ck);
    }
}

static void send_response(int fd, const LynHttpResponse *resp, bool head_only) {
    LynBuf wire; lynbuf_init_cap(&wire, resp->body_len + 1024);
    lynbuf_appendf(&wire, "HTTP/1.1 %d %s\r\nConnection: close\r\n", resp->status, status_text(resp->status));
    if (!lyn_has_crlf(resp->ctype, strlen(resp->ctype))) lynbuf_appendf(&wire, "Content-Type: %s\r\n", resp->ctype);
    if (resp->status != 304 && resp->status != 204) lynbuf_appendf(&wire, "Content-Length: %zu\r\n", resp->body_len);
    put_headers(&wire, resp);
    lynbuf_puts(&wire, "\r\n");
    if (!head_only && resp->status != 304 && resp->status != 204) lynbuf_append(&wire, resp->body, resp->body_len);
    write_all(fd, wire.data, wire.len, now_ms() + SEND_SECONDS * 1000);
    lynbuf_free(&wire);
}

static void send_error(int fd, int status) {
    char msg[96], out[320];
    snprintf(msg, sizeof(msg), "%d %s\n", status, status_text(status));
    int n = snprintf(out, sizeof(out),
        "HTTP/1.1 %d %s\r\nConnection: close\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\nContent-Length: %zu\r\n%s\r\n%s",
        status, status_text(status), strlen(msg), status == 503 ? "Retry-After: 2\r\n" : "", msg);
    write_all(fd, out, (size_t)n, now_ms() + 2000);
}

/* Closing a socket with unread bytes in it makes the system drop the answer on its way out: say
 * "that was all", then read on for as long as the other side is still sending, within limits, before closing. */
static void close_gently(int fd) {
    char sink[8192];
    shutdown(fd, SHUT_WR);
    int64_t end = now_ms() + LINGER_SECONDS * 1000;
    for (size_t total = 0; total < MAX_UPLOAD + 16 * 1024 * 1024;) {
        int64_t quiet = now_ms() + 1000; /* nothing for a second: it isn't sending any more */
        ssize_t n = read_some(fd, sink, sizeof(sink), quiet < end ? quiet : end);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
}

/* True when the browser closed its end of an event stream */
static bool peer_gone(int fd) {
    struct pollfd pf = { fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) <= 0) return false;
    char b[64];
    ssize_t n = recv(fd, b, sizeof(b), 0);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

static void nap_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* Server-sent events: /_lyn/live?stream=1 and /_lyn/hmr. Stays open until the browser leaves, the
 * visitor may no longer read the channels, or STREAM_SECONDS are over (EventSource connects again
 * and goes on from its Last-Event-ID). */
static void run_stream(Conn *c, LynVal *req, const LynHttpResponse *resp) {
    LynServer *srv = c->srv;
    if (atomic_fetch_add(&srv->streams, 1) >= MAX_STREAMS) {
        atomic_fetch_sub(&srv->streams, 1);
        send_error(c->fd, 503);
        return;
    }
    LynBuf wire; lynbuf_init_cap(&wire, 1024);
    lynbuf_puts(&wire, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/event-stream; charset=utf-8\r\n"
                       "X-Accel-Buffering: no\r\n");
    put_headers(&wire, resp);
    lynbuf_puts(&wire, "\r\n");
    bool ok = write_all(c->fd, wire.data, wire.len, now_ms() + 5000);

    int64_t end = now_ms() + STREAM_SECONDS * 1000, next_ping = now_ms() + 15000, next_auth = now_ms() + 2000;
    int64_t since = resp->stream_since;
    LynLiveStream me = {resp->stream_channels, NULL};
    bool follows = resp->stream == LYN_STREAM_LIVE && me.channels; /* Studio's Live Hub counts these */
    if (follows) lyn_live_follow(&srv->app->live, &me);
    while (ok && atomic_load(&srv->running) && now_ms() < end && !peer_gone(c->fd)) {
        lynbuf_clear(&wire);
        ok = lyn_http_stream_next(srv->app, resp, &since, &wire);
        if (ok && wire.len == 0 && now_ms() >= next_ping) {
            lynbuf_puts(&wire, ": still here\n\n");
            next_ping = now_ms() + 15000;
        }
        if (ok && wire.len) ok = write_all(c->fd, wire.data, wire.len, now_ms() + 5000);
        if (ok && resp->stream == LYN_STREAM_LIVE && now_ms() >= next_auth) {
            ok = lyn_http_stream_allowed(srv->app, req, resp->stream_channels);
            next_auth = now_ms() + 2000;
        }
        if (ok) nap_ms(150);
    }
    if (follows) lyn_live_unfollow(&srv->app->live, &me);
    lynbuf_free(&wire);
    atomic_fetch_sub(&srv->streams, 1);
}

size_t lyn_server_come_back(char *out, size_t cap, long long seconds, bool head) {
    static const char text[] = "The site is starting again. Please try again in a moment.\n";
    return (size_t)snprintf(out, cap, "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "X-Content-Type-Options: nosniff\r\nCache-Control: no-store\r\nRetry-After: %lld\r\nContent-Length: %zu\r\n\r\n%s",
        seconds, sizeof(text) - 1, head ? "" : text);
}

/* This process ends: those who wait for their turn read that they should come back, and answers on their way are finished */
static void tell_the_others(LynServer *srv, const Conn *mine) {
    char out[512];
    pthread_mutex_lock(&srv->mu);
    for (Conn *c = srv->first; c; c = c->next) {
        if (c == mine || !(goes_on(c, READING, now_ms() < c->since + 300 ? CUT : TOLD) || goes_on(c, SENDING, CUT) || goes_on(c, ASKED, TOLD))) continue;
        ssize_t sent = send(c->fd, out, lyn_server_come_back(out, sizeof(out), 1, atomic_load(&c->head)), 0);
        (void)sent;
        shutdown(c->fd, SHUT_WR);
    }
    pthread_mutex_unlock(&srv->mu);
    for (int i = 0; i < 100; i++) {
        bool busy = false;
        pthread_mutex_lock(&srv->mu);
        for (Conn *c = srv->first; c && !busy; c = c->next) busy = c != mine && (atomic_load(&c->state) == ANSWERING || (i < 60 && atomic_load(&c->state) == CUT));
        pthread_mutex_unlock(&srv->mu);
        if (!busy) break;
        nap_ms(5);
    }
}

void lyn_server_cut_off(void *srv, const char *what) {
    (void)what;
    atomic_store(&((LynServer *)srv)->running, false);
    tell_the_others(srv, NULL);
}

static bool is_head(const LynVal *req) { return strcmp(lyn_obj_get_str(req, "method", ""), "HEAD") == 0; }

/* The program that was to answer ends this process: the visitor still gets an answer. (Another worker starts then, lyn_serve.c) */
typedef struct { Conn *c; const LynVal *req; } Asked;
static void cut_off(void *ctx, const char *what) {
    const Asked *a = ctx;
    LynHttpResponse resp;
    lyn_http_cut_off(a->c->srv->app, a->req, what, &resp);
    atomic_store(&a->c->srv->running, false); /* who comes after this answer is for the next worker, not cut off with this one */
    send_response(a->c->fd, &resp, is_head(a->req));
    tell_the_others(a->c->srv, a->c);
}

static void keep(Conn *c) {
    pthread_mutex_lock(&c->srv->mu);
    c->next = c->srv->first;
    if (c->next) c->next->prev = c;
    c->srv->first = c;
    pthread_mutex_unlock(&c->srv->mu);
}

static void forget(Conn *c) {
    pthread_mutex_lock(&c->srv->mu);
    if (c->next) c->next->prev = c->prev;
    if (c->prev) c->prev->next = c->next; else c->srv->first = c->next;
    pthread_mutex_unlock(&c->srv->mu);
}

static void *connection_thread(void *arg) {
    Conn *c = (Conn *)arg;
    LynVal *req = NULL;
    int status = read_request(c, &req);
    if (status == 0) atomic_store(&c->head, is_head(req));
    if (!goes_on(c, status < 0 ? READING : SENDING, status == 0 ? ASKED : status > 0 ? ANSWERING : OVER)) {
        /* told to come back while it was still sending */
    } else if (status > 0) {
        send_error(c->fd, status);
    } else if (status == 0) {
        LynHttpResponse resp;
        Asked asked = {c, req};
        LynAtEnd at_end = {cut_off, &asked, NULL};
        lyn_cobrt_at_end(&at_end);
        if (c->srv->app->life) atomic_store(&c->srv->app->life->asked, true);
        lyn_http_handle(c->srv->app, req, &resp);
        lyn_cobrt_went_well(&at_end);
        if (!goes_on(c, ASKED, resp.stream ? STREAMING : ANSWERING)) { /* the same, while it waited for its turn */ }
        else if (resp.stream) { keep_reserved(c, 0); run_stream(c, req, &resp); }
        else send_response(c->fd, &resp, is_head(req));
        lyn_http_resp_free(&resp);
    }
    lyn_free(req);
    keep_reserved(c, 0);
    bool cut = atomic_load(&c->state) == CUT;
    if (cut) { /* what it still sends is read before the process ends, which waits for this a moment */
        pthread_mutex_lock(&c->srv->mu); /* (until it has its answer) */
        pthread_mutex_unlock(&c->srv->mu);
        close_gently(c->fd);
    }
    atomic_store(&c->state, OVER);
    forget(c); /* (waits for a thread that is just telling it something; from here on nobody else uses the socket) */
    if (!cut && status < 0) close(c->fd); else if (!cut) close_gently(c->fd);
    atomic_fetch_sub(&c->srv->connections, 1);
    free(c);
    return NULL;
}

/* accept() may give no address for a connection that is over already (len 0): what is in *from then says nothing */
bool lyn_server_peer(const struct sockaddr_in *from, socklen_t len, char *out, size_t cap) {
    return len >= sizeof(*from) && from->sin_family == AF_INET && inet_ntop(AF_INET, &from->sin_addr, out, (socklen_t)cap) != NULL;
}

static void *accept_loop(void *arg) {
    LynServer *srv = (LynServer *)arg;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, THREAD_STACK);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    while (atomic_load(&srv->running)) {
        struct pollfd pf = { srv->listen_fd, POLLIN, 0 };
        if (poll(&pf, 1, 200) <= 0 || !atomic_load(&srv->running)) continue;
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int fd = accept(srv->listen_fd, (struct sockaddr *)&cli, &clen);
        if (fd < 0) {
            /* out of file descriptors: wait for connections to end instead of spinning */
            if (errno == EMFILE || errno == ENFILE) nap_ms(50);
            continue;
        }
        char from[INET_ADDRSTRLEN];
        if (!lyn_server_peer(&cli, clen, from, sizeof(from))) { close(fd); continue; }
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        if (atomic_fetch_add(&srv->connections, 1) >= MAX_CONNECTIONS) {
            static const char busy[] = "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nRetry-After: 2\r\nContent-Length: 0\r\n\r\n";
            ssize_t ignored = send(fd, busy, sizeof(busy) - 1, 0);
            (void)ignored;
            shutdown(fd, SHUT_WR);
            char sink[8192];
            for (int i = 0; i < 8 && recv(fd, sink, sizeof(sink), 0) > 0; i++) { } /* what is there: closing with it unread would take the answer back */
            close(fd);
            atomic_fetch_sub(&srv->connections, 1);
            continue;
        }
        Conn *c = (Conn *)calloc(1, sizeof(Conn));
        pthread_t th;
        if (c) {
            c->srv = srv;
            c->fd = fd;
            c->since = now_ms();
            snprintf(c->remote_ip, sizeof(c->remote_ip), "%s", from);
        }
        if (c) keep(c);
        if (!c || pthread_create(&th, &at, connection_thread, c) != 0) {
            if (c) forget(c);
            close(fd);
            free(c);
            atomic_fetch_sub(&srv->connections, 1);
        }
    }
    pthread_attr_destroy(&at);
    return NULL;
}

/* ---------------- Start and stop ---------------- */

bool lyn_server_port_is_shared(const char *host, int port) {
#if defined(__APPLE__)
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (port <= 0 || (host && strcmp(host, "0.0.0.0") == 0)) return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    if (fd < 0) return false;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    bool taken = bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 && errno == EADDRINUSE;
    close(fd);
    return taken;
#else
    (void)host; (void)port;
    return false; /* listening fails there */
#endif
}

int lyn_server_listen(const char *host, int port, int *actual_port_out, char *err, size_t err_cap) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (port < 0 || port > 65535) { snprintf(err, err_cap, "%d is not a port", port); return -1; }
    if (!host || !*host || strcmp(host, "localhost") == 0) host = "127.0.0.1";
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        snprintf(err, err_cap, "--host takes an IPv4 address, not \"%s\"", host);
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { snprintf(err, err_cap, "%s", strerror(errno)); return -1; }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(fd, 512) != 0) {
        snprintf(err, err_cap, "cannot listen on %s:%d: %s", host, port, strerror(errno));
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof(sa);
    getsockname(fd, (struct sockaddr *)&sa, &slen);
    if (actual_port_out) *actual_port_out = ntohs(sa.sin_port);
    return fd;
}

LynServer *lyn_server_start_fd(LynApp *app, int fd) {
    signal(SIGPIPE, SIG_IGN);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    LynServer *srv = (LynServer *)calloc(1, sizeof(LynServer));
    srv->app = app;
    srv->listen_fd = fd;
    pthread_mutex_init(&srv->mu, NULL);
    atomic_store(&srv->running, true);
    if (pthread_create(&srv->thread, NULL, accept_loop, srv) != 0) { free(srv); return NULL; }
    return srv;
}

LynServer *lyn_server_start(LynApp *app, const char *host, int port, int *actual_port_out) {
    char err[256];
    int fd = lyn_server_listen(host, port, actual_port_out, err, sizeof(err));
    if (fd < 0) { fprintf(stderr, "%s\n", err); return NULL; }
    LynServer *srv = lyn_server_start_fd(app, fd);
    if (!srv) { close(fd); return NULL; }
    srv->owns_fd = true;
    return srv;
}

void lyn_server_wait(LynServer *srv) {
    if (srv) pthread_join(srv->thread, NULL);
}

void lyn_server_stop(LynServer *srv) {
    if (!srv) return;
    atomic_store(&srv->running, false);
    pthread_join(srv->thread, NULL);
    if (srv->owns_fd) close(srv->listen_fd);
    /* connections still use srv and the app: let them finish (none lives longer than its limits) */
    for (int i = 0; i < 5000 && atomic_load(&srv->connections) > 0; i++) nap_ms(2);
    if (atomic_load(&srv->connections) == 0) free(srv);
}
