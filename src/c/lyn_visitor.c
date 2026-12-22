/* Is this the developer, at this computer?
 *
 * A connection from 127.0.0.1 isn't enough: a tunnel (ngrok, cloudflared) or a reverse proxy runs on this computer too,
 * and connects from 127.0.0.1 for a visitor anywhere. Most say in a header whom they connect for, so every address in
 * such a header has to be this computer's as well. Headers only ever make a visitor less local: one who connects from
 * elsewhere and sends X-Forwarded-For: 127.0.0.1 stays remote. What counts is the address that connected ("peer"),
 * never the "ip" that TRUSTED_PROXIES took from a header.
 *
 * What passes on no address can't be told from a browser here: raw TCP (ssh -R, ngrok tcp), and a proxy that isn't
 * set to send X-Forwarded-For, such as nginx with only proxy_pass. */
#define _POSIX_C_SOURCE 200809L
#include "lyn_visitor.h"
#include "lyn_http.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* A piece of a header's value; not a string of its own */
typedef struct { const char *p; size_t n; } Part;

static Part trimmed(const char *p, size_t n) {
    while (n && (*p == ' ' || *p == '\t')) p++, n--;
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    return (Part){p, n};
}

static bool loopback(Part a) {
    char text[64];
    unsigned char b[16];
    if (!a.n || a.n >= sizeof(text)) return false;
    memcpy(text, a.p, a.n);
    text[a.n] = '\0';
    if (strspn(text, "0123456789abcdefABCDEF:.") != a.n) return false; /* no %zone */
    if (inet_pton(AF_INET, text, b) == 1) return b[0] == 127;
    if (inet_pton(AF_INET6, text, b) != 1) return false;
    static const unsigned char MAPPED[12] = {[10] = 0xff, [11] = 0xff}, ONE[16] = {[15] = 1};
    return memcmp(b, ONE, 16) == 0 || (memcmp(b, MAPPED, 12) == 0 && b[12] == 127);
}

bool lyn_is_loopback(const char *address) { return address && loopback(trimmed(address, strlen(address))); }

/* host, host:80, [::1], [::1]:80 or ::1 without the port and the brackets; anything else as it is */
static Part without_port(Part h) {
    const char *end = h.p + h.n, *stop = NULL;
    Part name = h;
    if (h.n && *h.p == '[') {
        const char *close = memchr(h.p, ']', h.n);
        if (!close) return h;
        name = (Part){h.p + 1, (size_t)(close - h.p - 1)};
        stop = close + 1;
    } else {
        stop = memchr(h.p, ':', h.n);
        if (!stop || memchr(stop + 1, ':', (size_t)(end - stop - 1))) return h;
        name.n = (size_t)(stop - h.p);
    }
    if (stop == end) return name;
    if (*stop++ != ':' || stop == end) return h;
    for (; stop < end; stop++) if (!isdigit((unsigned char)*stop)) return h;
    return name;
}

static bool same_text(Part a, Part b) { return a.n == b.n && lyn_strncasecmp(a.p, b.p, a.n) == 0; }

static bool local_host(Part host) {
    static const Part LOCALHOST = {"localhost", 9}, DOT = {".localhost", 10};
    Part name = without_port(host);
    return same_text(name, LOCALHOST) || (name.n > DOT.n && same_text((Part){name.p + name.n - DOT.n, DOT.n}, DOT)) || loopback(name);
}

bool lyn_is_local_host(const char *host) { return host && local_host(trimmed(host, strlen(host))); }

/* One hop: an address, maybe with a port, maybe in quotes. Anything else ("unknown", "_hidden", two addresses, a quote
 * left open) counts as another computer; an empty place in a list says nothing. */
static bool remote_hop(Part hop) {
    hop = trimmed(hop.p, hop.n);
    if (hop.n > 1 && *hop.p == '"' && hop.p[hop.n - 1] == '"') hop = trimmed(hop.p + 1, hop.n - 2);
    return hop.n && !loopback(without_port(hop));
}

/* X-Forwarded-Host: a tunnel that asks for localhost here says in it which name the visitor used */
static bool other_host(Part one, Part host) {
    one = trimmed(one.p, one.n);
    if (one.n > 1 && *one.p == '"' && one.p[one.n - 1] == '"') one = trimmed(one.p + 1, one.n - 2);
    return one.n && !local_host(one) && !same_text(without_port(one), without_port(host));
}

/* Forwarded (RFC 7239): is one of its for= another computer? Each value goes up to the next separator, also one in
 * quotes: what follows an address belongs to it, and makes it unreadable. */
static bool forwarded_remote(const char *v) {
    for (;;) {
        v += strspn(v, " \t");
        const char *end = v + strcspn(v, ";,");
        if (lyn_strncasecmp(v, "for", 3) == 0) {
            const char *is = v + 3 + strspn(v + 3, " \t");
            if (*is == '=' && remote_hop((Part){is + 1, (size_t)(end - is - 1)})) return true;
        }
        if (!*end) return false;
        v = end + 1;
    }
}

/* What a header is, as the place in the order in which they are asked; the refusal names the first that tells */
enum { ADDRESSES = 4, FORWARDED = ADDRESSES, FORWARDED_HOST, VIA, OTHER };

static int kind_of(const char *key) {
    /* X-Forwarded-For and X-Original-Forwarded-For, X-Real-IP, CF-Connecting-IP, and True-, X-, X-Cluster- and
     * Fly-Client-IP */
    static const char *const ENDS[ADDRESSES] = {"forwarded-for", "real-ip", "connecting-ip", "client-ip"};
    size_t n = strlen(key);
    for (int i = 0; i < ADDRESSES; i++) {
        size_t m = strlen(ENDS[i]);
        if (n >= m && strcmp(key + n - m, ENDS[i]) == 0) return i;
    }
    return strcmp(key, "forwarded") == 0 ? FORWARDED : strcmp(key, "x-forwarded-host") == 0 ? FORWARDED_HOST : strcmp(key, "via") == 0 ? VIA : OTHER;
}

static bool names_another(int kind, const char *v, Part host) {
    if (kind == FORWARDED) return forwarded_remote(v);
    if (kind == VIA) return v[strspn(v, " \t")] != '\0'; /* a proxy: it doesn't say for whom */
    for (;;) {
        Part one = {v, strcspn(v, ",")};
        if (kind == FORWARDED_HOST ? other_host(one, host) : remote_hop(one)) return true;
        if (!v[one.n]) return false;
        v += one.n + 1;
    }
}

bool lyn_remote_header(const LynVal *req, char *why, size_t cap) {
    const LynVal *hdrs = lyn_obj_get(req, "headers");
    const char *h = lyn_http_header(hdrs, "Host"), *value = "";
    Part host = trimmed(h ? h : "", h ? strlen(h) : 0);
    int first = OTHER;
    char *name = NULL;
    for (size_t i = 0; hdrs && hdrs->type == LYN_OBJ && i < hdrs->u.o.len; i++) {
        /* X_Forwarded_For and X.Forwarded.For are X-Forwarded-For to many servers */
        char *key = lyn_strdup(hdrs->u.o.entries[i].key);
        for (char *p = key; *p; p++) *p = isalnum((unsigned char)*p) ? (char)tolower((unsigned char)*p) : '-';
        const char *v = lyn_as_str(hdrs->u.o.entries[i].val, "");
        int kind = kind_of(key);
        if (kind < first && names_another(kind, v, host)) {
            char *before = name;
            first = kind, value = v, name = key, key = before;
        }
        free(key);
    }
    if (name && why && cap) {
        /* It goes into an answer: 100 characters of it, ASCII only */
        size_t w = 0;
        for (const char *k = name; *k && w + 1 < cap; k++) why[w++] = k == name || k[-1] == '-' ? (char)toupper((unsigned char)*k) : *k;
        for (const char *k = ": "; *k && w + 1 < cap; k++) why[w++] = *k;
        for (size_t i = 0; value[i] && i < 100 && w + 1 < cap; i++) why[w++] = value[i] >= 32 && value[i] < 127 ? value[i] : '?';
        why[w] = '\0';
    }
    free(name);
    return first != OTHER;
}

bool lyn_local_visitor(const LynVal *req) {
    return lyn_is_loopback(lyn_obj_get_str(req, "peer", "")) && !lyn_remote_header(req, NULL, 0);
}
