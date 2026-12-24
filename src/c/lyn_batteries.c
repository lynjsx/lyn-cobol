#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_batteries.h"
#include "lyn_cobol_rt.h"
#include "lyn_lang.h"
#include "lyn_runtime_files.h"
#include "lyn_crypto.h"
#include "lyn_cobol_abi.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* ---------------- CSV ---------------- */

static bool looks_like_number(const char *s) {
    if (!*s) return false;
    char *end;
    strtod(s, &end);
    return *end == '\0' && !isspace((unsigned char)*s) && strpbrk(s, "xXnNiI") == NULL;
}

static void csv_cell(LynBuf *out, const char *s) {
    bool formula = *s && strchr("=+-@\t\r", *s) != NULL && !looks_like_number(s);
    if (!formula && !strpbrk(s, ",\"\r\n")) { lynbuf_puts(out, s); return; }
    lynbuf_putc(out, '"');
    if (formula) lynbuf_putc(out, '\'');
    for (; *s; s++) {
        if (*s == '"') lynbuf_putc(out, '"');
        lynbuf_putc(out, *s);
    }
    lynbuf_putc(out, '"');
}

char *lyn_csv_from_rows(const LynVal *rows) {
    LynBuf b; lynbuf_init_cap(&b, 256);
    for (size_t i = 0; i < lyn_arr_len(rows); i++) {
        LynVal *r = lyn_arr_get(rows, i);
        if (!r || r->type != LYN_OBJ) continue;
        for (size_t c = 0; i == 0 && c < r->u.o.len; c++) {
            if (c) lynbuf_putc(&b, ',');
            csv_cell(&b, r->u.o.entries[c].key);
        }
        if (i == 0) lynbuf_putc(&b, '\n');
        for (size_t c = 0; c < r->u.o.len; c++) {
            if (c) lynbuf_putc(&b, ',');
            char *v = lyn_to_cstr_alloc(r->u.o.entries[c].val);
            csv_cell(&b, v);
            free(v);
        }
        lynbuf_putc(&b, '\n');
    }
    return lynbuf_steal(&b);
}

/* =========================================================================
 * Validator
 * ========================================================================= */

/* A blank, a line break ("a@b.example\n") or another control character */
static bool has_space(const char *s) {
    for (; *s; s++) if ((unsigned char)*s <= ' ' || *s == 0x7f) return true;
    return false;
}

static bool is_valid_email(const char *s) {
    if (!s || !*s || has_space(s)) return false;
    const char *at = strchr(s, '@');
    if (!at || at == s || strchr(at + 1, '@')) return false;
    const char *dot = strchr(at + 1, '.');
    return dot && dot > at + 1 && dot[1] != '\0';
}

/* 12, -3.5, .5: what a person writes for a number. Not 1e5, 0x10, inf or nan */
static bool is_numeric_str(const char *s) {
    int digits = 0;
    if (*s == '-' || *s == '+') s++;
    for (; isdigit((unsigned char)*s); s++) digits++;
    if (*s == '.') for (s++; isdigit((unsigned char)*s); s++) digits++;
    return digits && !*s;
}

static void add_verr(LynVal *errors, const char *field, const char *msg) {
    LynVal *arr = lyn_obj_get(errors, field);
    if (!arr) { arr = lyn_arr(); lyn_obj_set(errors, field, arr); }
    lyn_arr_push(arr, lyn_str(msg));
}

static size_t characters(const char *s) {
    size_t n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

/* "a,b,c" holds v */
static bool one_of(const char *list, const char *v) {
    size_t n = strlen(v);
    for (const char *p = list;; p = strchr(p, ',') + 1) {
        size_t l = strcspn(p, ",");
        if (l == n && memcmp(p, v, n) == 0) return true;
        if (!p[l]) return false;
    }
}

/* One rule for one value. A rule nobody knows is an error of the value: nothing passes by a spelling mistake */
static void check_rule(LynVal *errors, const char *field, const char *rule, const LynVal *fv, const char *sval, bool number) {
    bool empty = !*sval;
    char msg[160];
    const char *arg = strchr(rule, ':');
    size_t rl = arg ? (size_t)(arg - rule) : strlen(rule);
#define RULE(n) (rl == strlen(n) && strncmp(rule, n, rl) == 0)
    if (RULE("required")) { if (empty) add_verr(errors, field, "This field is required."); }
    else if (RULE("email")) { if (!empty && !is_valid_email(sval)) add_verr(errors, field, "Must be a valid email address."); }
    else if (RULE("numeric")) { if (!empty && !is_numeric_str(sval)) add_verr(errors, field, "Must be a number."); }
    else if (RULE("integer")) {
        if (!empty && (!is_numeric_str(sval) || strchr(sval, '.'))) add_verr(errors, field, "Must be a whole number.");
    } else if (RULE("url")) {
        if (!empty && ((lyn_strncasecmp(sval, "http://", 7) && lyn_strncasecmp(sval, "https://", 8)) || !strstr(sval, "://")[3] || strpbrk(sval, "\"<>") || has_space(sval)))
            add_verr(errors, field, "Must be a valid http(s) URL.");
    } else if ((RULE("min") || RULE("max")) && arg && is_numeric_str(arg + 1)) {
        /* of a number its size, of text its length, of a list how many are in it */
        double lim = strtod(arg + 1, NULL);
        bool list = fv && fv->type == LYN_ARR, size = number && is_numeric_str(sval);
        double have = list ? (double)lyn_arr_len(fv) : size ? strtod(sval, NULL) : (double)characters(sval);
        bool low = RULE("min") && have < lim, high = RULE("max") && have > lim;
        if (!empty && (low || high)) {
            snprintf(msg, sizeof(msg), "Must be at %s %s%s.", low ? "least" : "most", arg + 1, list ? " items" : size ? "" : " characters");
            add_verr(errors, field, msg);
        }
    } else if (RULE("in") && arg) { if (!empty && !one_of(arg + 1, sval)) add_verr(errors, field, "Invalid selection."); }
    else {
        snprintf(msg, sizeof(msg), "Unknown rule \"%.80s\".", rule);
        fprintf(stderr, "[lyn] %svalidation of \"%s\": unknown rule \"%s\"\n", lyn_cobrt_place(), field, rule);
        add_verr(errors, field, msg);
    }
#undef RULE
}

LynVal *lyn_validate(const LynVal *data, const LynVal *rules) {
    LynVal *res = lyn_obj(), *errors = lyn_obj();
    for (size_t i = 0; rules && rules->type == LYN_OBJ && i < rules->u.o.len; i++) {
        const char *field = rules->u.o.entries[i].key;
        const LynVal *fv = data ? lyn_obj_get(data, field) : NULL;
        char *sval = fv ? lyn_to_cstr_alloc(fv) : lyn_strdup("");
        if (fv && (fv->type == LYN_ARR || fv->type == LYN_OBJ) && !(fv->type == LYN_ARR ? lyn_arr_len(fv) : fv->u.o.len)) *sval = '\0';
        char *copy = lyn_strdup(lyn_as_str(rules->u.o.entries[i].val, ""));
        bool number = (fv && (fv->type == LYN_INT || fv->type == LYN_DOUBLE)) || strstr(copy, "numeric") || strstr(copy, "integer");
        /* What stands behind a NUL no rule would see */
        bool hidden = fv && fv->type == LYN_STR && strlen(sval) != fv->u.s.len;
        if (hidden) add_verr(errors, field, "Must not contain a NUL character.");
        for (char *tok = hidden ? NULL : copy; tok;) {
            char *bar = strchr(tok, '|');
            if (bar) *bar = '\0';
            char *rule = lyn_trim_alloc(tok);
            check_rule(errors, field, rule, fv, sval, number);
            free(rule);
            tok = bar ? bar + 1 : NULL;
        }
        free(copy);
        free(sval);
    }
    lyn_obj_set_bool(res, "valid", errors->u.o.len == 0);
    lyn_obj_set(res, "errors", errors);
    return res;
}

/* =========================================================================
 * RateLimiter & Trusted Proxies (H-07)
 * ========================================================================= */

void lyn_rl_init(LynRateLimiter *rl) {
    rl->buckets = lyn_obj();
    rl->swept = 0;
    pthread_mutex_init(&rl->mu, NULL);
}

void lyn_rl_free(LynRateLimiter *rl) {
    if (!rl) return;
    pthread_mutex_destroy(&rl->mu);
    lyn_free(rl->buckets);
    rl->buckets = NULL;
}

/* Addresses that came by once don't stay in memory: past a thousand keys, those that were quiet for an hour go.
 * Past 100,000 at once the oldest half goes too; that is an attack from many addresses, which a limit per address
 * doesn't stop anyway. What begins with keep| stays for its 30 days, then too. */
static void forget_old(LynRateLimiter *rl, int64_t now) {
    size_t n = rl->buckets->u.o.len;
    if (n < 1000 || (n < 100000 && now - rl->swept < 60)) return;
    rl->swept = now;
    LynVal *keep = lyn_obj();
    for (size_t i = 0; i < n; i++) {
        LynKV *kv = &rl->buckets->u.o.entries[i];
        bool stays = strncmp(kv->key, "keep|", 5) == 0;
        int64_t last = lyn_to_int(lyn_arr_get(kv->val, lyn_arr_len(kv->val) - 1));
        if (now - last > (stays ? 30 * 86400 : 3600) || (n >= 100000 && i < n / 2 && !stays)) continue;
        lyn_obj_set(keep, kv->key, kv->val);
        kv->val = NULL;
    }
    lyn_free(rl->buckets);
    rl->buckets = keep;
}

bool lyn_rl_allow(LynRateLimiter *rl, const char *key, int max_hits, int window_sec, int *retry_after_out) {
    if (retry_after_out) *retry_after_out = 0;
    if (!rl || !key || max_hits <= 0 || window_sec <= 0) return true;
    pthread_mutex_lock(&rl->mu);
    int64_t now = (int64_t)time(NULL);
    int64_t cutoff = now - window_sec;
    forget_old(rl, now);
    LynVal *old = lyn_obj_get(rl->buckets, key);
    LynVal *fresh = lyn_arr();
    int64_t earliest = now;
    if (old && old->type == LYN_ARR) {
        for (size_t i = 0; i < old->u.a.len; i++) {
            int64_t ts = lyn_to_int(old->u.a.items[i]);
            if (ts > cutoff) {
                if (ts < earliest) earliest = ts;
                lyn_arr_push(fresh, lyn_int(ts));
            }
        }
    }
    bool allowed = ((int)fresh->u.a.len < max_hits);
    if (allowed) {
        lyn_arr_push(fresh, lyn_int(now));
    } else if (retry_after_out) {
        int rem = (int)((earliest + window_sec) - now);
        *retry_after_out = rem > 0 ? rem : 1;
    }
    lyn_obj_set(rl->buckets, key, fresh);
    pthread_mutex_unlock(&rl->mu);
    return allowed;
}

int lyn_rl_hits(LynRateLimiter *rl, const char *key, int window_sec) {
    if (!rl || !key) return 0;
    pthread_mutex_lock(&rl->mu);
    int64_t cutoff = (int64_t)time(NULL) - window_sec;
    const LynVal *b = lyn_obj_get(rl->buckets, key);
    int n = 0;
    for (size_t i = 0; i < lyn_arr_len(b); i++) n += lyn_to_int(lyn_arr_get(b, i)) > cutoff;
    pthread_mutex_unlock(&rl->mu);
    return n;
}

void lyn_rl_clear(LynRateLimiter *rl, const char *key) {
    if (!rl || !key) return;
    pthread_mutex_lock(&rl->mu);
    lyn_obj_del(rl->buckets, key);
    pthread_mutex_unlock(&rl->mu);
}

static const unsigned char IPV4_IN_IPV6[12] = {[10] = 0xff, [11] = 0xff};

/* An address as 16 bytes, one of IPv4 as ::ffff:1.2.3.4. A proxy may write a port behind it: 1.2.3.4:5678, [2001:db8::1]:443 */
static bool ip_bytes(const char *s, unsigned char out[16]) {
    char text[80], *a = text, *end, *port = NULL;
    if (snprintf(text, sizeof(text), "%s", s) >= (int)sizeof(text)) return false;
    if (*a == '[') {
        if (!(end = strchr(++a, ']')) || (end[1] && end[1] != ':')) return false;
        port = end[1] ? end + 2 : NULL;
        *end = '\0';
    } else if ((end = strchr(a, ':')) && !strchr(end + 1, ':')) {
        port = end + 1;
        *end = '\0';
    }
    if (port && (!*port || port[strspn(port, "0123456789")])) return false;
    if ((end = strchr(a, '%'))) *end = '\0'; /* fe80::1%en0 */
    if (inet_pton(AF_INET6, a, out) == 1) return true;
    memcpy(out, IPV4_IN_IPV6, 12);
    return inet_pton(AF_INET, a, out + 12) == 1;
}

static void ip_text(const unsigned char ip[16], char out[INET6_ADDRSTRLEN]) {
    bool four = memcmp(ip, IPV4_IN_IPV6, 12) == 0;
    if (!inet_ntop(four ? AF_INET : AF_INET6, four ? ip + 12 : ip, out, INET6_ADDRSTRLEN)) out[0] = '\0';
}

static bool ip_in_csv(const unsigned char ip[16], const char *csv) {
    bool found = false;
    for (const char *p = csv; p && *p && !found;) {
        size_t n = strcspn(p, ",");
        char *raw = lyn_strndup(p, n), *one = lyn_trim_alloc(raw);
        unsigned char b[16];
        found = ip_bytes(one, b) && memcmp(b, ip, 16) == 0;
        free(raw); free(one);
        p += n + (p[n] == ',');
    }
    return found;
}

static bool trusts_everybody(const char *csv) {
    for (const char *p = csv; p && *p; p += strcspn(p, ","), p += *p == ',') {
        p += strspn(p, " \t");
        if (*p == '*' && strspn(p + 1, " \t") == strcspn(p + 1, ",")) return true;
    }
    return false;
}

char *lyn_resolve_client_ip(const char *remote_addr, const char *xff_hdr, const char *trusted_proxies_csv) {
    unsigned char ip[16];
    if (!remote_addr || !*remote_addr) return lyn_strdup(""); /* nobody knows who it is: not this computer, and no proxy that somebody trusts */
    /* H-07: anybody can send X-Forwarded-For, so it counts only from a proxy that the app trusts */
    if (!xff_hdr || !*xff_hdr || !(trusts_everybody(trusted_proxies_csv) || (ip_bytes(remote_addr, ip) && ip_in_csv(ip, trusted_proxies_csv))))
        return lyn_strdup(remote_addr);
    /* Each proxy adds at the end whom it was connected from. So from the right: the first who isn't one of ours is the
     * visitor. What stands left of that, or of something that is no address, the visitor may have written. */
    char client[INET6_ADDRSTRLEN] = "", *list = lyn_strdup(xff_hdr);
    for (char *comma = list; comma;) {
        comma = strrchr(list, ',');
        char *hop = lyn_trim_alloc(comma ? comma + 1 : list);
        bool good = ip_bytes(hop, ip);
        free(hop);
        if (!good) break;
        ip_text(ip, client);
        if (!ip_in_csv(ip, trusted_proxies_csv)) break;
        if (comma) *comma = '\0';
    }
    free(list);
    return lyn_strdup(*client ? client : remote_addr);
}

void lyn_address_key(const char *ip, char out[64]) {
    static const unsigned char SELF[16] = {[15] = 1};
    unsigned char b[16];
    char text[INET6_ADDRSTRLEN];
    if (!ip || !ip_bytes(ip, b)) { snprintf(out, 64, "%s", ip ? ip : "?"); return; }
    bool network = memcmp(b, IPV4_IN_IPV6, 12) != 0 && memcmp(b, SELF, 16) != 0;
    if (network) memset(b + 8, 0, 8);
    ip_text(b, text);
    snprintf(out, 64, "%s%s", text, network ? "/64" : "");
}

/* =========================================================================
 * Cache (Memory / File / Redis RESP2)
 * ========================================================================= */

void lyn_cache_init_mem(LynCache *c) {
    memset(c, 0, sizeof(*c));
    c->kind = LYN_CACHE_MEM;
    c->mem = lyn_obj();
    pthread_mutex_init(&c->mu, NULL);
}

void lyn_cache_init_file(LynCache *c, const char *dir) {
    memset(c, 0, sizeof(*c));
    c->kind = LYN_CACHE_FILE;
    c->path_or_host = lyn_strdup(dir);
    lyn_mkdir_p(c->path_or_host);
    pthread_mutex_init(&c->mu, NULL);
}

void lyn_cache_init_redis(LynCache *c, const char *host, int port) {
    memset(c, 0, sizeof(*c));
    c->kind = LYN_CACHE_REDIS;
    c->path_or_host = lyn_strdup(host ? host : "127.0.0.1");
    c->port = port > 0 ? port : 6379;
    pthread_mutex_init(&c->mu, NULL);
}

void lyn_cache_free(LynCache *c) {
    if (!c) return;
    pthread_mutex_destroy(&c->mu);
    free(c->path_or_host);
    lyn_free(c->mem);
    memset(c, 0, sizeof(*c));
}

static void cache_file_path(const LynCache *c, const char *key, char *out, size_t cap) {
    char h[65];
    lyn_sha256_hex((const uint8_t *)key, strlen(key), h);
    snprintf(out, cap, "%s/%s.cache", c->path_or_host, h);
}

/* A connection to a server of the app's own choosing (Redis, a mail relay), with one deadline for everything */
static int dial(const char *host, int port, int seconds) {
    char p[12];
    struct addrinfo want, *all = NULL;
    memset(&want, 0, sizeof(want));
    want.ai_socktype = SOCK_STREAM;
    snprintf(p, sizeof(p), "%d", port);
    if (getaddrinfo(host, p, &want, &all) != 0) return -1;
    int fd = -1;
    for (struct addrinfo *a = all; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM, 0);
        if (fd < 0) continue;
        struct timeval tv = {seconds, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, a->ai_addr, a->ai_addrlen) != 0) { close(fd); fd = -1; }
    }
    freeaddrinfo(all);
    return fd;
}

static bool send_all(int fd, const char *d, size_t n) {
    while (n) {
        ssize_t w = send(fd, d, n, 0);
        if (w <= 0) return false;
        d += w;
        n -= (size_t)w;
    }
    return true;
}

/* Up to and with the next CR LF; false when there is none in the first cap bytes */
static bool read_line(int fd, char *line, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap && recv(fd, line + n, 1, 0) == 1) {
        if (line[n++] != '\n') continue;
        line[n] = '\0';
        return true;
    }
    return false;
}

#define REDIS_PREFIX "lyn:cache:" /* others keep things in the same Redis: Lyn lists and deletes only its own */

static bool read_n(int fd, char *out, size_t n) {
    for (size_t got = 0; got < n;) {
        ssize_t r = recv(fd, out + got, n - got, 0);
        if (r <= 0) return false;
        got += (size_t)r;
    }
    return true;
}

/* One answer of Redis: a string, null, or a list of them (a number comes as text, too). NULL when it isn't whole. */
static LynVal *redis_answer(int fd, int depth) {
    char line[512], crlf[2];
    if (depth > 4 || !read_line(fd, line, sizeof(line))) return NULL;
    line[strcspn(line, "\r\n")] = '\0';
    long len = strtol(line + 1, NULL, 10);
    if (*line == '+' || *line == ':') return lyn_str(line + 1);
    if (*line == '-') { lyn_log(NULL, "", "Redis: %s", line + 1); return lyn_null(); }
    if (*line == '$') {
        if (len < 0) return lyn_null();
        if (len > 16 * 1024 * 1024) return NULL;
        char *t = (char *)malloc((size_t)len + 1);
        LynVal *v = read_n(fd, t, (size_t)len) && read_n(fd, crlf, 2) ? lyn_strn(t, (size_t)len) : NULL;
        free(t);
        return v;
    }
    if (*line != '*') return NULL;
    LynVal *list = lyn_arr();
    for (long i = 0; i < len; i++) {
        LynVal *v = redis_answer(fd, depth + 1);
        if (!v) { lyn_free(list); return NULL; }
        lyn_arr_push(list, v);
    }
    return list;
}

/* Commands to Redis on one connection, each a list of strings; the answers, or NULL when Redis doesn't answer */
static LynVal *redis_all(const LynCache *c, const LynVal *commands) {
    int fd = dial(c->path_or_host, c->port, 2);
    if (fd < 0) return NULL;
    LynVal *out = lyn_arr();
    for (size_t i = 0; out && i < lyn_arr_len(commands); i++) {
        const LynVal *args = lyn_arr_get(commands, i);
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_appendf(&b, "*%zu\r\n", lyn_arr_len(args));
        for (size_t k = 0; k < lyn_arr_len(args); k++) {
            const char *a = lyn_as_str(lyn_arr_get(args, k), "");
            lynbuf_appendf(&b, "$%zu\r\n", strlen(a));
            lynbuf_puts(&b, a);
            lynbuf_puts(&b, "\r\n");
        }
        LynVal *v = send_all(fd, b.data, b.len) ? redis_answer(fd, 0) : NULL;
        lynbuf_free(&b);
        if (v) lyn_arr_push(out, v);
        else { lyn_free(out); out = NULL; }
    }
    close(fd);
    return out;
}

static LynVal *redis_cmd(const char *const *args, int n) {
    LynVal *c = lyn_arr();
    for (int i = 0; i < n; i++) lyn_arr_push(c, lyn_str(args[i]));
    return c;
}

/* One command. Gives the text of the answer ("OK", a number, a value), or NULL */
static char *redis(const LynCache *c, const char *const *args, int n) {
    LynVal *cmds = lyn_arr();
    lyn_arr_push(cmds, redis_cmd(args, n));
    LynVal *all = redis_all(c, cmds), *first = lyn_arr_len(all) ? lyn_arr_get(all, 0) : NULL;
    char *out = first && first->type == LYN_STR ? lyn_strndup(first->u.s.ptr, first->u.s.len) : NULL;
    lyn_free(all);
    lyn_free(cmds);
    return out;
}

/* The keys of this cache in Redis, without the prefix; NULL when Redis doesn't answer */
static LynVal *redis_keys(const LynCache *c, size_t limit) {
    LynVal *keys = lyn_arr();
    char cursor[32] = "0";
    do {
        const char *scan[] = {"SCAN", cursor, "MATCH", REDIS_PREFIX "*", "COUNT", "500"};
        LynVal *cmds = lyn_arr();
        lyn_arr_push(cmds, redis_cmd(scan, 6));
        LynVal *all = redis_all(c, cmds), *a = lyn_arr_len(all) ? lyn_arr_get(all, 0) : NULL;
        lyn_free(cmds);
        const LynVal *found = lyn_arr_get(a, 1);
        if (!a || a->type != LYN_ARR || !found) { lyn_free(all); lyn_free(keys); return NULL; }
        snprintf(cursor, sizeof(cursor), "%s", lyn_as_str(lyn_arr_get(a, 0), "0"));
        for (size_t i = 0; i < lyn_arr_len(found) && lyn_arr_len(keys) < limit; i++) {
            const char *k = lyn_as_str(lyn_arr_get(found, i), "");
            if (strncmp(k, REDIS_PREFIX, sizeof(REDIS_PREFIX) - 1) == 0) lyn_arr_push(keys, lyn_str(k + sizeof(REDIS_PREFIX) - 1));
        }
        lyn_free(all);
    } while (strcmp(cursor, "0") != 0 && lyn_arr_len(keys) < limit);
    return keys;
}

static char *redis_key(const char *key) {
    size_t n = strlen(key) + sizeof(REDIS_PREFIX);
    char *k = (char *)malloc(n);
    snprintf(k, n, REDIS_PREFIX "%s", key);
    return k;
}

/* Values that are over go when there are many; what is still too much then goes from the front */
static void cache_room(LynCache *c, int64_t now) {
    size_t n = c->mem->u.o.len;
    if (n < 10000) return;
    LynVal *keep = lyn_obj();
    for (size_t i = 0; i < n; i++) {
        LynKV *kv = &c->mem->u.o.entries[i];
        int64_t exp = lyn_obj_get_int(kv->val, "exp", 0);
        if ((exp > 0 && now >= exp) || i < n / 4) continue;
        lyn_obj_set(keep, kv->key, kv->val);
        kv->val = NULL;
    }
    lyn_free(c->mem);
    c->mem = keep;
}

bool lyn_cache_set(LynCache *c, const char *key, const LynVal *val, int ttl_sec) {
    if (!c || !key) return false;
    pthread_mutex_lock(&c->mu);
    int64_t exp = ttl_sec > 0 ? (int64_t)time(NULL) + ttl_sec : 0;
    bool ok = true;
    if (c->kind == LYN_CACHE_MEM) {
        cache_room(c, (int64_t)time(NULL));
        LynVal *e = lyn_obj();
        lyn_obj_set(e, "v", lyn_clone(val));
        lyn_obj_set_int(e, "exp", exp);
        lyn_obj_set(c->mem, key, e);
    } else if (c->kind == LYN_CACHE_FILE) {
        LynVal *e = lyn_obj();
        lyn_obj_set_str(e, "k", key); /* the name, for Studio's list */
        lyn_obj_set(e, "v", lyn_clone(val));
        lyn_obj_set_int(e, "exp", exp);
        char *js = lyn_json_stringify(e);
        char p[PATH_MAX];
        cache_file_path(c, key, p, sizeof(p));
        ok = lyn_write_file_atomic(p, js, strlen(js), 0600);
        free(js); lyn_free(e);
    } else if (c->kind == LYN_CACHE_REDIS) {
        char *js = lyn_json_stringify(val), secs[16];
        snprintf(secs, sizeof(secs), "%d", ttl_sec);
        char *k = redis_key(key);
        const char *args[] = {"SET", k, js, "EX", secs};
        char *reply = redis(c, args, ttl_sec > 0 ? 5 : 3);
        ok = reply && strcmp(reply, "OK") == 0;
        free(reply);
        free(k);
        free(js);
    }
    pthread_mutex_unlock(&c->mu);
    return ok;
}

LynVal *lyn_cache_get(LynCache *c, const char *key) {
    if (!c || !key) return NULL;
    pthread_mutex_lock(&c->mu);
    LynVal *res = NULL;
    int64_t now = (int64_t)time(NULL);
    if (c->kind == LYN_CACHE_MEM) {
        LynVal *e = lyn_obj_get(c->mem, key);
        if (e) {
            int64_t exp = lyn_obj_get_int(e, "exp", 0);
            if (exp > 0 && now >= exp) lyn_obj_del(c->mem, key);
            else res = lyn_clone(lyn_obj_get(e, "v"));
        }
    } else if (c->kind == LYN_CACHE_FILE) {
        char p[PATH_MAX];
        cache_file_path(c, key, p, sizeof(p));
        char *raw = lyn_read_file_alloc(p, NULL);
        if (raw) {
            LynVal *e = lyn_json_parse(raw, NULL, 0);
            free(raw);
            if (e) {
                int64_t exp = lyn_obj_get_int(e, "exp", 0);
                if (exp > 0 && now >= exp) unlink(p);
                else res = lyn_clone(lyn_obj_get(e, "v"));
                lyn_free(e);
            }
        }
    } else if (c->kind == LYN_CACHE_REDIS) {
        char *k = redis_key(key);
        const char *args[] = {"GET", k};
        char *reply = redis(c, args, 2);
        free(k);
        if (reply) res = lyn_json_parse_ex(reply, strlen(reply), 16 * 1024 * 1024, 64, NULL, 0);
        free(reply);
    }
    pthread_mutex_unlock(&c->mu);
    return res;
}

bool lyn_cache_del(LynCache *c, const char *key) {
    if (!c || !key) return false;
    pthread_mutex_lock(&c->mu);
    bool ok = false;
    if (c->kind == LYN_CACHE_MEM) {
        ok = lyn_obj_del(c->mem, key);
    } else if (c->kind == LYN_CACHE_FILE) {
        char p[PATH_MAX]; cache_file_path(c, key, p, sizeof(p));
        ok = (unlink(p) == 0);
    } else if (c->kind == LYN_CACHE_REDIS) {
        char *k = redis_key(key);
        const char *args[] = {"DEL", k};
        char *reply = redis(c, args, 2);
        free(k);
        ok = reply && strcmp(reply, "1") == 0;
        free(reply);
    }
    pthread_mutex_unlock(&c->mu);
    return ok;
}

static bool cache_file_name(const char *n) { return strlen(n) == 70 && strcmp(n + 64, ".cache") == 0; }

bool lyn_cache_flush(LynCache *c) {
    if (!c) return false;
    bool ok = true;
    pthread_mutex_lock(&c->mu);
    if (c->kind == LYN_CACHE_MEM) {
        lyn_free(c->mem);
        c->mem = lyn_obj();
    } else if (c->kind == LYN_CACHE_FILE) {
        DIR *d = opendir(c->path_or_host);
        for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
            char p[PATH_MAX];
            if (!cache_file_name(e->d_name) || snprintf(p, sizeof(p), "%s/%s", c->path_or_host, e->d_name) >= (int)sizeof(p)) continue;
            ok = unlink(p) == 0 && ok;
        }
        if (d) closedir(d);
    } else if (c->kind == LYN_CACHE_REDIS) {
        LynVal *keys = redis_keys(c, 1000000), *cmds = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(keys); i++) {
            char *k = redis_key(lyn_as_str(lyn_arr_get(keys, i), ""));
            const char *args[] = {"DEL", k};
            lyn_arr_push(cmds, redis_cmd(args, 2));
            free(k);
        }
        LynVal *all = keys && lyn_arr_len(cmds) ? redis_all(c, cmds) : NULL;
        ok = keys && (all || !lyn_arr_len(cmds));
        lyn_free(all); lyn_free(cmds); lyn_free(keys);
    }
    pthread_mutex_unlock(&c->mu);
    return ok;
}

const char *lyn_cache_store_name(const LynCache *c) {
    return !c ? "none" : c->kind == LYN_CACHE_FILE ? "file" : c->kind == LYN_CACHE_REDIS ? "redis" : "memory";
}

static void cache_entry(LynVal *out, const char *key, size_t bytes, int64_t exp) {
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "key", key);
    lyn_obj_set_int(o, "bytes", (int64_t)bytes);
    lyn_obj_set(o, "expiresAt", exp > 0 ? lyn_int(exp) : lyn_null());
    lyn_arr_push(out, o);
}

LynVal *lyn_cache_list(LynCache *c, size_t limit) {
    if (!c) return NULL;
    LynVal *out = lyn_arr();
    int64_t now = (int64_t)time(NULL);
    pthread_mutex_lock(&c->mu);
    if (c->kind == LYN_CACHE_MEM) {
        for (size_t i = 0; c->mem && i < c->mem->u.o.len && lyn_arr_len(out) < limit; i++) {
            const LynKV *kv = &c->mem->u.o.entries[i];
            int64_t exp = lyn_obj_get_int(kv->val, "exp", 0);
            if (exp > 0 && now >= exp) continue;
            char *js = lyn_json_stringify(lyn_obj_get(kv->val, "v"));
            cache_entry(out, kv->key, js ? strlen(js) : 0, exp);
            free(js);
        }
    } else if (c->kind == LYN_CACHE_FILE) {
        DIR *d = opendir(c->path_or_host);
        for (struct dirent *e; d && lyn_arr_len(out) < limit && (e = readdir(d)) != NULL;) {
            char p[PATH_MAX];
            if (!cache_file_name(e->d_name) || snprintf(p, sizeof(p), "%s/%s", c->path_or_host, e->d_name) >= (int)sizeof(p)) continue;
            size_t n = 0;
            char *raw = lyn_read_file_alloc(p, &n);
            LynVal *en = raw ? lyn_json_parse_ex(raw, n, 16 * 1024 * 1024, 64, NULL, 0) : NULL;
            free(raw);
            int64_t exp = lyn_obj_get_int(en, "exp", 0);
            if (en && !(exp > 0 && now >= exp)) {
                char *js = lyn_json_stringify(lyn_obj_get(en, "v"));
                cache_entry(out, lyn_obj_get_str(en, "k", e->d_name), js ? strlen(js) : 0, exp); /* older files have no name in them */
                free(js);
            }
            lyn_free(en);
        }
        if (d) closedir(d);
    } else {
        LynVal *keys = redis_keys(c, limit), *cmds = lyn_arr();
        for (size_t i = 0; i < lyn_arr_len(keys); i++) {
            char *k = redis_key(lyn_as_str(lyn_arr_get(keys, i), ""));
            const char *len[] = {"STRLEN", k}, *ttl[] = {"TTL", k};
            lyn_arr_push(cmds, redis_cmd(len, 2));
            lyn_arr_push(cmds, redis_cmd(ttl, 2));
            free(k);
        }
        LynVal *all = keys && lyn_arr_len(cmds) ? redis_all(c, cmds) : NULL;
        if (!keys || (lyn_arr_len(cmds) && !all)) { lyn_free(out); out = NULL; }
        for (size_t i = 0; all && i < lyn_arr_len(keys); i++) {
            long long left = atoll(lyn_as_str(lyn_arr_get(all, 2 * i + 1), "-1"));
            if (left != -2) cache_entry(out, lyn_as_str(lyn_arr_get(keys, i), ""), (size_t)atoll(lyn_as_str(lyn_arr_get(all, 2 * i), "0")), left >= 0 ? now + left : 0);
        }
        lyn_free(all); lyn_free(cmds); lyn_free(keys);
    }
    pthread_mutex_unlock(&c->mu);
    return out;
}

/* =========================================================================
 * Storage (LocalDisk symlink containment H-10 + MIME H-11 + Signed URL + S3)
 * ========================================================================= */

void lyn_disk_init(LynDisk *d, const char *root_dir, const char *secret) {
    memset(d, 0, sizeof(*d));
    /* The folder is made with the first file. Until then its real path is that of the folders above it that are there. */
    char rp[PATH_MAX], up[PATH_MAX], full[PATH_MAX * 2];
    snprintf(up, sizeof(up), "%s", root_dir);
    snprintf(full, sizeof(full), "%s", root_dir);
    for (char *cut = up; cut;) {
        if (realpath(up, rp)) {
            const char *rest = root_dir + strlen(up);
            snprintf(full, sizeof(full), "%s%s", strcmp(rp, "/") == 0 && *rest == '/' ? "" : rp, rest);
            break;
        }
        cut = strrchr(up, '/');
        if (cut) *cut = '\0';
        if (!up[0]) break;
    }
    d->root_dir = lyn_strdup(full);
    d->signing_secret = secret && *secret ? lyn_strdup(secret) : lyn_random_hex(32); /* none: links end with this process */
}

void lyn_disk_free(LynDisk *d) {
    if (!d) return;
    free(d->root_dir);
    free(d->signing_secret);
    memset(d, 0, sizeof(*d));
}

bool lyn_disk_resolve_safe(const LynDisk *d, const char *rel_path, char *out_abs, size_t cap) {
    if (!d || !d->root_dir || !rel_path || !*rel_path) return false;
    if (rel_path[0] == '/' || strstr(rel_path, "..") != NULL) return false;
    if (lyn_has_crlf(rel_path, strlen(rel_path))) return false;
    if (lyn_path_has_dotfile(rel_path, strlen(rel_path))) return false;

    char candidate[PATH_MAX];
    snprintf(candidate, sizeof(candidate), "%s/%s", d->root_dir, rel_path);

    /* H-10: Check realpath of existing target OR its parent directory to block symlink escapes */
    char resolved[PATH_MAX];
    size_t rlen = strlen(d->root_dir);
    if (realpath(candidate, resolved)) {
        if (strncmp(resolved, d->root_dir, rlen) != 0 ||
            (resolved[rlen] != '/' && resolved[rlen] != '\0')) {
            return false;
        }
        snprintf(out_abs, cap, "%s", resolved);
        return true;
    }
    /* File doesn't exist yet: check deepest existing ancestor + verify no symlink segment */
    char dirpart[PATH_MAX];
    snprintf(dirpart, sizeof(dirpart), "%s", candidate);
    char *slash = strrchr(dirpart, '/');
    if (slash) *slash = '\0';
    char p_res[PATH_MAX];
    if (realpath(dirpart, p_res)) {
        if (strncmp(p_res, d->root_dir, rlen) != 0 ||
            (p_res[rlen] != '/' && p_res[rlen] != '\0')) {
            return false;
        }
    } else {
        /* Verify root itself is prefix and no component is a symlink */
        char walk[PATH_MAX];
        snprintf(walk, sizeof(walk), "%s", d->root_dir);
        char *cp = lyn_strdup(rel_path);
        char *seg = cp;
        while (seg) {
            char *sl = strchr(seg, '/');
            if (sl) *sl = '\0';
            if (strcmp(seg, "..") == 0 || strcmp(seg, ".") == 0) { free(cp); return false; }
            size_t wl = strlen(walk);
            snprintf(walk + wl, sizeof(walk) - wl, "/%s", seg);
            struct stat st;
            if (lstat(walk, &st) == 0 && S_ISLNK(st.st_mode)) { free(cp); return false; }
            seg = sl ? sl + 1 : NULL;
        }
        free(cp);
    }
    snprintf(out_abs, cap, "%s", candidate);
    return true;
}

bool lyn_disk_put(const LynDisk *d, const char *rel_path, const void *data, size_t len) {
    char abs[PATH_MAX];
    if (!lyn_disk_resolve_safe(d, rel_path, abs, sizeof(abs))) return false;
    return lyn_write_file_atomic(abs, data, len, 0640);
}

char *lyn_disk_get(const LynDisk *d, const char *rel_path, size_t *out_len) {
    char abs[PATH_MAX];
    if (!lyn_disk_resolve_safe(d, rel_path, abs, sizeof(abs))) return NULL;
    return lyn_read_file_alloc(abs, out_len);
}

bool lyn_disk_exists(const LynDisk *d, const char *rel_path) {
    char abs[PATH_MAX];
    if (!lyn_disk_resolve_safe(d, rel_path, abs, sizeof(abs))) return false;
    struct stat st;
    return stat(abs, &st) == 0 && S_ISREG(st.st_mode);
}

bool lyn_disk_delete(const LynDisk *d, const char *rel_path) {
    char abs[PATH_MAX];
    if (!lyn_disk_resolve_safe(d, rel_path, abs, sizeof(abs))) return false;
    return unlink(abs) == 0;
}

/* H-11: Magic-byte MIME sniffing */
const char *lyn_sniff_mime(const uint8_t *data, size_t len, const char *filename) {
    if (data && len >= 4) {
        if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) return "image/png";
        if (data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return "image/jpeg";
        if (len >= 6 && (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0)) return "image/gif";
        if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0) return "image/webp";
        if (memcmp(data, "%PDF", 4) == 0) return "application/pdf";
        if (memcmp(data, "PK\x03\x04", 4) == 0) return "application/zip";
        /* Detect HTML / SVG active XSS payloads regardless of extension! */
        size_t i = 0;
        while (i < len && isspace(data[i])) i++;
        if (i + 4 < len && (lyn_strncasecmp((const char *)data + i, "<svg", 4) == 0 ||
                            lyn_strncasecmp((const char *)data + i, "<?xml", 5) == 0)) {
            /* Check if <svg appears inside xml */
            if (lyn_strncasecmp((const char *)data + i, "<svg", 4) == 0) return "image/svg+xml";
        }
        if (i + 5 < len && (lyn_strncasecmp((const char *)data + i, "<!doc", 5) == 0 ||
                            lyn_strncasecmp((const char *)data + i, "<html", 5) == 0 ||
                            lyn_strncasecmp((const char *)data + i, "<scri", 5) == 0)) {
            return "text/html";
        }
    }
    if (filename) {
        const char *dot = strrchr(filename, '.');
        if (dot) {
            if (lyn_strcasecmp(dot, ".png") == 0)  return "image/png";
            if (lyn_strcasecmp(dot, ".jpg") == 0 || lyn_strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
            if (lyn_strcasecmp(dot, ".gif") == 0)  return "image/gif";
            if (lyn_strcasecmp(dot, ".webp") == 0) return "image/webp";
            if (lyn_strcasecmp(dot, ".svg") == 0)  return "image/svg+xml";
            if (lyn_strcasecmp(dot, ".pdf") == 0)  return "application/pdf";
            if (lyn_strcasecmp(dot, ".txt") == 0)  return "text/plain";
            if (lyn_strcasecmp(dot, ".csv") == 0)  return "text/csv";
            if (lyn_strcasecmp(dot, ".json") == 0) return "application/json";
            if (lyn_strcasecmp(dot, ".css") == 0)  return "text/css";
            if (lyn_strcasecmp(dot, ".js") == 0)   return "application/javascript";
            if (lyn_strcasecmp(dot, ".html") == 0 || lyn_strcasecmp(dot, ".htm") == 0) return "text/html";
        }
    }
    return "application/octet-stream";
}

bool lyn_mime_is_safe_upload(const char *mime) {
    if (!mime) return false;
    /* Block active browser-executable MIME types (H-11) */
    if (lyn_strcasecmp(mime, "text/html") == 0 ||
        lyn_strcasecmp(mime, "image/svg+xml") == 0 ||
        lyn_strcasecmp(mime, "application/javascript") == 0 ||
        lyn_strcasecmp(mime, "text/javascript") == 0 ||
        lyn_strcasecmp(mime, "application/xhtml+xml") == 0) {
        return false;
    }
    return true;
}

char *lyn_disk_signed_url(const LynDisk *d, const char *rel_path, int ttl_sec) {
    int64_t exp = (int64_t)time(NULL) + (ttl_sec > 0 ? ttl_sec : 300);
    char msg[1024];
    snprintf(msg, sizeof(msg), "%s:%lld", rel_path, (long long)exp);
    char sig[65];
    lyn_hmac_sha256_hex((const uint8_t *)d->signing_secret, strlen(d->signing_secret),
                        (const uint8_t *)msg, strlen(msg), sig);
    char *enc = lyn_url_encode(rel_path, strlen(rel_path));
    LynBuf b; lynbuf_init(&b);
    lynbuf_appendf(&b, "/_lyn/storage?path=%s&exp=%lld&sig=%s", enc, (long long)exp, sig);
    free(enc);
    return lynbuf_steal(&b);
}

bool lyn_disk_verify_signed_url(const LynDisk *d, const char *rel_path, int64_t exp_ts, const char *sig) {
    if (!d || !rel_path || !sig || (int64_t)time(NULL) > exp_ts) return false;
    char msg[1024];
    snprintf(msg, sizeof(msg), "%s:%lld", rel_path, (long long)exp_ts);
    char expected[65];
    lyn_hmac_sha256_hex((const uint8_t *)d->signing_secret, strlen(d->signing_secret),
                        (const uint8_t *)msg, strlen(msg), expected);
    return lyn_ct_equal(expected, 64, sig, strlen(sig));
}

char *lyn_s3_sigv4_auth(const char *access_key, const char *secret_key,
                        const char *region, const char *method,
                        const char *host, const char *canonical_uri,
                        const char *payload_sha256, const char *amz_date) {
    char date_stamp[9];
    memcpy(date_stamp, amz_date, 8);
    date_stamp[8] = '\0';

    LynBuf canon; lynbuf_init(&canon);
    lynbuf_appendf(&canon, "%s\n%s\n\nhost:%s\nx-amz-content-sha256:%s\nx-amz-date:%s\n\n"
                           "host;x-amz-content-sha256;x-amz-date\n%s",
                   method, canonical_uri, host, payload_sha256, amz_date, payload_sha256);
    char canon_hash[65];
    lyn_sha256_hex((const uint8_t *)canon.data, canon.len, canon_hash);
    lynbuf_free(&canon);

    LynBuf sts; lynbuf_init(&sts);
    lynbuf_appendf(&sts, "AWS4-HMAC-SHA256\n%s\n%s/%s/s3/aws4_request\n%s",
                   amz_date, date_stamp, region, canon_hash);

    char k_secret[256];
    snprintf(k_secret, sizeof(k_secret), "AWS4%s", secret_key);
    uint8_t k_date[32], k_region[32], k_svc[32], k_sign[32];
    lyn_hmac_sha256((const uint8_t *)k_secret, strlen(k_secret), (const uint8_t *)date_stamp, 8, k_date);
    lyn_hmac_sha256(k_date, 32, (const uint8_t *)region, strlen(region), k_region);
    lyn_hmac_sha256(k_region, 32, (const uint8_t *)"s3", 2, k_svc);
    lyn_hmac_sha256(k_svc, 32, (const uint8_t *)"aws4_request", 12, k_sign);
    char sig_hex[65];
    lyn_hmac_sha256_hex(k_sign, 32, (const uint8_t *)sts.data, sts.len, sig_hex);
    lynbuf_free(&sts);

    LynBuf auth; lynbuf_init(&auth);
    lynbuf_appendf(&auth, "AWS4-HMAC-SHA256 Credential=%s/%s/%s/s3/aws4_request, "
                          "SignedHeaders=host;x-amz-content-sha256;x-amz-date, Signature=%s",
                   access_key, date_stamp, region, sig_hex);
    return lynbuf_steal(&auth);
}

/* =========================================================================
 * Mailer (Log 0600, Fake, SMTP CR/LF + RFC 5321 Dot-Stuffing H-31)
 * ========================================================================= */

void lyn_mailer_init_fake(LynMailer *m) {
    memset(m, 0, sizeof(*m));
    m->driver = LYN_MAIL_FAKE;
    m->sent = lyn_arr();
    pthread_mutex_init(&m->mu, NULL);
}

void lyn_mailer_init_log(LynMailer *m, const char *log_path) {
    memset(m, 0, sizeof(*m));
    m->driver = LYN_MAIL_LOG;
    m->log_path = lyn_strdup(log_path);
    m->sent = lyn_arr();
    pthread_mutex_init(&m->mu, NULL);
}

void lyn_mailer_init_none(LynMailer *m) {
    lyn_mailer_init_fake(m);
    m->driver = LYN_MAIL_NONE;
}

void lyn_mailer_init_smtp(LynMailer *m, const char *host, int port) {
    memset(m, 0, sizeof(*m));
    m->driver = LYN_MAIL_SMTP;
    m->smtp_host = lyn_strdup(host ? host : "127.0.0.1");
    m->smtp_port = port > 0 ? port : 25;
    m->sent = lyn_arr();
    pthread_mutex_init(&m->mu, NULL);
}

void lyn_mailer_free(LynMailer *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->mu);
    free(m->log_path);
    free(m->smtp_host);
    lyn_free(m->sent);
    memset(m, 0, sizeof(*m));
}

char *lyn_smtp_format_message(const char *from, const char *to, const char *subject,
                              const char *body, bool is_html, char *err_buf, size_t err_cap) {
    /* H-31: Reject CR/LF/NUL in mail headers to prevent SMTP header injection */
    if (!from || !to || !subject ||
        lyn_has_crlf(from, strlen(from)) ||
        lyn_has_crlf(to, strlen(to)) ||
        lyn_has_crlf(subject, strlen(subject))) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "SMTP header injection rejected (CR/LF detected)");
        return NULL;
    }
    LynBuf b;
    lynbuf_init(&b);
    bool ascii = true;
    for (const char *p = subject; *p; p++) ascii = ascii && (unsigned char)*p < 0x80;
    char date[64], *enc = ascii ? NULL : lyn_b64_encode((const uint8_t *)subject, strlen(subject), false), *id = lyn_random_hex(12);
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S +0000", &tm);
    lynbuf_appendf(&b, "From: %s\r\nTo: %s\r\nSubject: %s%s%s\r\nDate: %s\r\nMessage-ID: <%s@lyn>\r\nMIME-Version: 1.0\r\n"
                       "Content-Type: %s; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n",
                   from, to, enc ? "=?utf-8?B?" : "", enc ? enc : subject, enc ? "?=" : "", date, id, is_html ? "text/html" : "text/plain");
    free(enc);
    free(id);
    /* H-31: RFC 5321 dot-stuffing (any line starting with '.' gets an extra '.') */
    const char *p = body ? body : "";
    bool at_sol = true;
    while (*p) {
        if (at_sol && *p == '.') lynbuf_putc(&b, '.');
        if (*p == '\r' && p[1] == '\n') {
            lynbuf_puts(&b, "\r\n"); p += 2; at_sol = true;
        } else if (*p == '\n') {
            lynbuf_puts(&b, "\r\n"); p++; at_sol = true;
        } else {
            lynbuf_putc(&b, *p++); at_sol = false;
        }
    }
    lynbuf_puts(&b, "\r\n.\r\n");
    return lynbuf_steal(&b);
}

/* "Ann <ann@example.com>" -> "ann@example.com"; "" when it can't stand in an SMTP command. A name in quotes may have
 * anything in it: "Lee, \"A\" <x>" <a@example.com> */
static void mail_address(const char *s, char *out, size_t cap) {
    const char *lt = NULL;
    bool quoted = false;
    for (const char *p = s; *p && !lt; p++) {
        if (quoted && *p == '\\' && p[1]) p++;
        else if (*p == '"') quoted = !quoted;
        else if (*p == '<' && !quoted) lt = p;
    }
    const char *from = lt ? lt + 1 : s, *end = lt ? strchr(from, '>') : s + strlen(s);
    out[0] = '\0';
    if (!end || end == from || (size_t)(end - from) >= cap || (lt && end[1 + strspn(end + 1, " ")])) return;
    for (const char *p = from; p < end; p++) if ((unsigned char)*p <= ' ' || *p == '<' || *p == '>') return;
    memcpy(out, from, (size_t)(end - from));
    out[end - from] = '\0';
    if (!strchr(out, '@')) out[0] = '\0';
}

/* An answer can have more lines: "250-..." and then "250 ..." */
static bool smtp_says(int fd, char want) {
    char line[1024];
    do if (!read_line(fd, line, sizeof(line))) return false; while (strlen(line) > 3 && line[3] == '-');
    if (*line != want) { line[strcspn(line, "\r\n")] = '\0'; lyn_log(NULL, "", "mail server: %s", line); }
    return *line == want;
}

static bool smtp_cmd(int fd, char want, const char *fmt, const char *arg) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, fmt, arg);
    lynbuf_puts(&b, "\r\n");
    bool ok = send_all(fd, b.data, b.len);
    lynbuf_free(&b);
    return ok && smtp_says(fd, want);
}

static bool address_is_near(int fd);

/* Hands the message to a relay. Without TLS, so only to one on this computer or this network */
static bool smtp_send(const LynMailer *m, const char *f, const char *t, const char *raw) {
    int fd = dial(m->smtp_host, m->smtp_port, 5);
    if (fd < 0) { fprintf(stderr, "[lyn] mail: no connection to %s:%d\n", m->smtp_host, m->smtp_port); return false; }
    bool ok = address_is_near(fd);
    if (!ok) fprintf(stderr, "[lyn] mail: %s is on another network and Lyn speaks no TLS: use a relay on this computer\n", m->smtp_host);
    ok = ok && smtp_says(fd, '2') && smtp_cmd(fd, '2', "EHLO %s", "localhost") && smtp_cmd(fd, '2', "MAIL FROM:<%s>", f) &&
         smtp_cmd(fd, '2', "RCPT TO:<%s>", t) && smtp_cmd(fd, '3', "DATA%s", "") && send_all(fd, raw, strlen(raw)) && smtp_says(fd, '2');
    if (ok) smtp_cmd(fd, '2', "QUIT%s", "");
    close(fd);
    return ok;
}

bool lyn_mailer_send(LynMailer *m, const char *from, const char *to,
                     const char *subject, const char *body, bool is_html) {
    if (!m) return false;
    char err[128] = "";
    char *raw = lyn_smtp_format_message(from, to, subject, body, is_html, err, sizeof(err));
    if (!raw) { fprintf(stderr, "[lyn] mail: %s\n", err); return false; }
    bool ok = false;
    char f[320], t[320];
    mail_address(from, f, sizeof(f));
    mail_address(to, t, sizeof(t));
    if (m->driver == LYN_MAIL_SMTP && (!*f || !*t)) { /* nothing is handed over */
        fprintf(stderr, "[lyn] mail: \"%s\" or \"%s\" is no address\n", from, to);
        free(raw);
        return false;
    }
    if (m->driver == LYN_MAIL_SMTP) ok = smtp_send(m, f, t, raw);
    else if (m->driver == LYN_MAIL_NONE) fprintf(stderr, "[lyn] mail not sent: set MAIL_DRIVER=smtp or log\n");
    else {
        pthread_mutex_lock(&m->mu);
        if (m->driver == LYN_MAIL_FAKE) {
            LynVal *rec = lyn_obj();
            lyn_obj_set_str(rec, "from", from);
            lyn_obj_set_str(rec, "to", to);
            lyn_obj_set_str(rec, "subject", subject);
            lyn_obj_set_str(rec, "body", body ? body : "");
            lyn_obj_set_bool(rec, "html", is_html);
            lyn_arr_push(m->sent, rec);
            ok = true;
        } else {
            char *dir = lyn_strdup(m->log_path), *sl = strrchr(dir, '/');
            if (sl && sl > dir) { *sl = '\0'; lyn_mkdir_p(dir); }
            free(dir);
            /* private from the first byte: mails hold links that sign somebody in */
            int fd = open(m->log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
            FILE *f = fd >= 0 ? fdopen(fd, "ab") : NULL;
            if (f) {
                fchmod(fd, 0600);
                ok = fprintf(f, "--- MAIL ---\n%s\n", raw) > 0;
                ok = fclose(f) == 0 && ok;
            } else if (fd >= 0) close(fd);
        }
        pthread_mutex_unlock(&m->mu);
    }
    if (m->note && m->driver != LYN_MAIL_FAKE) {
        LynMailNote n = {from, to, subject ? subject : "", body ? body : "", is_html, raw,
                         m->driver == LYN_MAIL_SMTP ? "smtp" : m->driver == LYN_MAIL_LOG ? "log" : "none",
                         !ok ? "failed" : m->driver == LYN_MAIL_LOG ? "logged" : "sent"};
        m->note(m->note_ctx, &n);
    }
    free(raw);
    return ok;
}

LynVal *lyn_mailer_sent(LynMailer *m) {
    if (!m) return lyn_arr();
    pthread_mutex_lock(&m->mu);
    LynVal *cp = lyn_clone(m->sent);
    pthread_mutex_unlock(&m->mu);
    return cp;
}

/* =========================================================================
 * Live Channels (Deny-by-default H-19, ETag 304, SSE)
 * ========================================================================= */

static int64_t clock_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void lyn_live_init(LynLive *l) {
    memset(l, 0, sizeof(*l));
    l->events = lyn_arr();
    l->allowed_channels = lyn_obj();
    l->gone = lyn_obj();
    l->cursor = l->lost = clock_ms(); /* what was before this start isn't here */
    pthread_mutex_init(&l->mu, NULL);
}

void lyn_live_free(LynLive *l) {
    if (!l) return;
    pthread_mutex_destroy(&l->mu);
    lyn_free(l->events);
    lyn_free(l->allowed_channels);
    lyn_free(l->gone);
    memset(l, 0, sizeof(*l));
}

void lyn_live_allow_channel(LynLive *l, const char *channel_or_prefix, const char *policy) {
    if (!l || !channel_or_prefix) return;
    pthread_mutex_lock(&l->mu);
    lyn_obj_set_str(l->allowed_channels, channel_or_prefix, policy ? policy : "auth");
    pthread_mutex_unlock(&l->mu);
}

static bool is_wildcard(const char *name) { size_t n = strlen(name); return n && name[n - 1] == '*'; }

/* A rule as the app wrote it, and a channel */
static bool rule_matches(const char *rule, const char *channel) {
    return strcmp(rule, channel) == 0 || (is_wildcard(rule) && strncmp(channel, rule, strlen(rule) - 1) == 0);
}

/* "owner": of "job:<number>" the account that queued the job, of any other channel the id after the last ':' */
static bool live_is_owner(LynLive *l, const char *channel, const char *user_id) {
    if (!user_id || !*user_id) return false;
    if (strncmp(channel, "job:", 4) == 0) {
        char *end = NULL;
        long long id = strtoll(channel + 4, &end, 10);
        if (id <= 0 || *end || !l->job_owner) return false;
        char *owner = l->job_owner(l->queue, id);
        bool same = owner && strcmp(owner, user_id) == 0;
        free(owner);
        return same;
    }
    const char *colon = strrchr(channel, ':');
    return colon && strcmp(colon + 1, user_id) == 0;
}

bool lyn_live_authorize(LynLive *l, const char *channel, const char *user_id, const char *user_role) {
    if (!l || !channel || !*channel) return false;
    bool is_owner = live_is_owner(l, channel, user_id); /* asks the queue, so before the lock */
    /* H-19: Deny by default unless an explicit channel rule matches */
    pthread_mutex_lock(&l->mu);
    bool allowed = false;
    for (size_t i = 0; i < l->allowed_channels->u.o.len; i++) {
        const char *pat = l->allowed_channels->u.o.entries[i].key;
        const char *pol = lyn_as_str(l->allowed_channels->u.o.entries[i].val, "deny");
        if (!rule_matches(pat, channel)) continue;
        if (strcmp(pol, "public") == 0) { allowed = true; break; }
        if (strcmp(pol, "auth") == 0 && user_id && *user_id) { allowed = true; break; }
        if (strncmp(pol, "role:", 5) == 0 && user_role && strcmp(user_role, pol + 5) == 0) { allowed = true; break; }
        if (strcmp(pol, "owner") == 0 && is_owner) { allowed = true; break; }
    }
    pthread_mutex_unlock(&l->mu);
    return allowed;
}

#define GONE_CHANNELS 1000

/* Only the last so many stay; lost: the number of the newest one that isn't there any more. Of each channel the last of those is
 * remembered: a page that comes late still gets the value of today */
static void keep_newest(LynLive *l, size_t keep) {
    LynVal *all = l->events;
    if (all->u.a.len <= keep) return;
    size_t gone = all->u.a.len - keep;
    l->lost = lyn_obj_get_int(all->u.a.items[gone - 1], "cursor", l->lost);
    for (size_t i = 0; i < gone; i++) {
        char *name = lyn_strdup(lyn_obj_get_str(all->u.a.items[i], "channel", ""));
        lyn_obj_del(l->gone, name); /* to the end of the list: whose turn it is to be forgotten */
        lyn_obj_set(l->gone, name, all->u.a.items[i]);
        free(name);
    }
    while (l->gone->u.o.len > GONE_CHANNELS) { char *oldest = lyn_strdup(l->gone->u.o.entries[0].key); lyn_obj_del(l->gone, oldest); free(oldest); }
    memmove(all->u.a.items, all->u.a.items + gone, keep * sizeof(*all->u.a.items));
    all->u.a.len = keep;
}

/* An open page asks for what came after the last number it saw, also when the server started again since then: numbers from 1
 * would be older than that, and the page would stand still. So a number is never below the clock's milliseconds. */
int64_t lyn_live_emit(LynLive *l, const char *channel, const LynVal *payload) {
    if (!l || !channel) return 0;
    int64_t now = clock_ms();
    pthread_mutex_lock(&l->mu);
    l->cursor = l->cursor < now ? now : l->cursor + 1;
    LynVal *ev = lyn_obj();
    lyn_obj_set_int(ev, "cursor", l->cursor);
    lyn_obj_set_str(ev, "channel", channel);
    lyn_obj_set(ev, "payload", payload ? lyn_clone(payload) : lyn_obj());
    lyn_obj_set_int(ev, "ts", (int64_t)time(NULL));
    lyn_arr_push(l->events, ev);
    if (l->events->u.a.len > 1000) keep_newest(l, 500);
    int64_t c = l->cursor;
    pthread_mutex_unlock(&l->mu);
    return c;
}

int64_t lyn_live_last(LynLive *l) {
    pthread_mutex_lock(&l->mu);
    int64_t c = l->cursor;
    pthread_mutex_unlock(&l->mu);
    return c;
}

/* Is channel one of the comma separated names? */
static bool in_channel_list(const char *list, const char *channel) {
    size_t n = strlen(channel);
    for (const char *p = list; *p;) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == n && memcmp(p, channel, n) == 0) return true;
        p += len + (comma ? 1 : 0);
    }
    return false;
}

/* Events of the named channels (comma separated) after since_cursor. NULL or "*" means every channel
 * and is for code inside the server only: what a visitor asks for is authorized name by name. */
LynVal *lyn_live_since(LynLive *l, const char *channel, int64_t since_cursor, int64_t *latest_cursor_out) {
    LynVal *out = lyn_arr();
    if (!l) return out;
    pthread_mutex_lock(&l->mu);
    int64_t latest = l->cursor;
    /* Who comes with a number from before this start, or slept through more than is kept, may have missed something: one event
     * without a payload for each channel says "read again", and the last one that isn't kept has the value a page would show by
     * now. The same when the clock was set back since. */
    if (since_cursor > 0 && channel && strcmp(channel, "*") != 0 && (since_cursor < l->lost || since_cursor > latest)) {
        for (const char *p = channel; *p;) {
            size_t len = strcspn(p, ",");
            char *name = lyn_strndup(p, len);
            LynVal *ev = lyn_obj();
            lyn_obj_set_int(ev, "cursor", since_cursor > latest ? latest : l->lost);
            lyn_obj_set_str(ev, "channel", name);
            lyn_obj_set(ev, "payload", lyn_null());
            lyn_obj_set_int(ev, "ts", (int64_t)time(NULL));
            if (*name) lyn_arr_push(out, ev); else lyn_free(ev);
            const LynVal *last = lyn_obj_get(l->gone, name);
            if (lyn_obj_get_int(last, "cursor", 0) > since_cursor) {
                LynVal *again = lyn_clone(last);
                lyn_obj_set_int(again, "cursor", l->lost); /* (numbers go up in a stream, also here) */
                lyn_arr_push(out, again);
            }
            free(name);
            p += len + (p[len] ? 1 : 0);
        }
    }
    for (size_t i = 0; i < l->events->u.a.len; i++) {
        LynVal *ev = l->events->u.a.items[i];
        int64_t c = lyn_obj_get_int(ev, "cursor", 0);
        if (c <= since_cursor) continue;
        if (!channel || strcmp(channel, "*") == 0 ||
            in_channel_list(channel, lyn_obj_get_str(ev, "channel", ""))) {
            lyn_arr_push(out, lyn_clone(ev));
        }
    }
    if (latest_cursor_out) *latest_cursor_out = latest;
    pthread_mutex_unlock(&l->mu);
    return out;
}

void lyn_live_prune(LynLive *l, size_t keep_max) {
    if (!l) return;
    pthread_mutex_lock(&l->mu);
    keep_newest(l, keep_max);
    pthread_mutex_unlock(&l->mu);
}

char *lyn_live_etag(int64_t cursor) {
    char buf[64];
    snprintf(buf, sizeof(buf), "W/\"live-%lld\"", (long long)cursor);
    return lyn_strdup(buf);
}

void lyn_live_follow(LynLive *l, LynLiveStream *s) {
    pthread_mutex_lock(&l->mu);
    s->next = l->streams;
    l->streams = s;
    pthread_mutex_unlock(&l->mu);
}

void lyn_live_unfollow(LynLive *l, LynLiveStream *s) {
    pthread_mutex_lock(&l->mu);
    for (LynLiveStream **p = &l->streams; *p; p = &(*p)->next) if (*p == s) { *p = s->next; break; }
    pthread_mutex_unlock(&l->mu);
}

bool lyn_live_has_rule(LynLive *l, const char *channel) {
    bool has = false;
    pthread_mutex_lock(&l->mu);
    /* (a page names its channels with commas between them, so it can't follow one that has a comma) */
    for (size_t i = 0; i < l->allowed_channels->u.o.len && !strchr(channel, ','); i++) has = has || rule_matches(l->allowed_channels->u.o.entries[i].key, channel);
    pthread_mutex_unlock(&l->mu);
    return has;
}

/* The streams that follow a channel this rule matches; each counts once */
static int64_t subscribers_of(const LynLive *l, const char *rule) {
    int64_t n = 0;
    for (const LynLiveStream *s = l->streams; s; s = s->next) {
        bool one = false;
        for (const char *p = s->channels; *p && !one;) {
            size_t len = strcspn(p, ",");
            char *name = lyn_strndup(p, len);
            one = rule_matches(rule, name);
            free(name);
            p += len + (p[len] ? 1 : 0);
        }
        n += one;
    }
    return n;
}

static void add_channel(const LynLive *l, LynVal *seen, LynVal *out, const char *name, size_t most) {
    if (lyn_arr_len(out) >= most || !*name || lyn_obj_has(seen, name)) return;
    LynVal *c = lyn_obj();
    lyn_obj_set_bool(seen, name, true);
    lyn_obj_set_str(c, "name", name);
    lyn_obj_set_bool(c, "pattern", is_wildcard(name));
    lyn_obj_set_int(c, "subscribers", subscribers_of(l, name));
    lyn_arr_push(out, c);
}

LynVal *lyn_live_overview(LynLive *l, size_t max_channels, size_t max_events) {
    LynVal *o = lyn_obj(), *channels = lyn_arr(), *events = lyn_arr(), *seen = lyn_obj();
    pthread_mutex_lock(&l->mu);
    for (size_t i = 0; i < l->allowed_channels->u.o.len; i++) add_channel(l, seen, channels, l->allowed_channels->u.o.entries[i].key, max_channels);
    for (size_t i = l->events->u.a.len; i > 0; i--) {
        const LynVal *ev = l->events->u.a.items[i - 1];
        add_channel(l, seen, channels, lyn_obj_get_str(ev, "channel", ""), max_channels);
        if (lyn_arr_len(events) >= max_events) continue;
        LynVal *e = lyn_obj();
        lyn_obj_set_int(e, "id", lyn_obj_get_int(ev, "cursor", 0));
        lyn_obj_set_str(e, "channel", lyn_obj_get_str(ev, "channel", ""));
        lyn_obj_set(e, "event", lyn_null());
        lyn_obj_set(e, "payload", lyn_clone(lyn_obj_get(ev, "payload")));
        lyn_obj_set_int(e, "createdAt", lyn_obj_get_int(ev, "ts", 0));
        lyn_arr_push(events, e);
    }
    for (const LynLiveStream *s = l->streams; s; s = s->next) {
        for (const char *p = s->channels; *p;) {
            size_t len = strcspn(p, ",");
            char *name = lyn_strndup(p, len);
            add_channel(l, seen, channels, name, max_channels);
            free(name);
            p += len + (p[len] ? 1 : 0);
        }
    }
    pthread_mutex_unlock(&l->mu);
    lyn_free(seen);
    lyn_obj_set(o, "channels", channels);
    lyn_obj_set(o, "events", events);
    return o;
}

/* =========================================================================
 * Microservices Mesh, ServiceAuth (HMAC/Ed25519 + Replay) & Outbound SSRF (H-32)
 * ========================================================================= */

void lyn_replay_init(LynReplayCache *rc) {
    rc->nonces = lyn_obj();
    pthread_mutex_init(&rc->mu, NULL);
}

void lyn_replay_free(LynReplayCache *rc) {
    if (!rc) return;
    pthread_mutex_destroy(&rc->mu);
    lyn_free(rc->nonces);
    rc->nonces = NULL;
}

bool lyn_replay_check_and_record(LynReplayCache *rc, const char *nonce, int ttl_sec) {
    if (!rc || !nonce || !*nonce) return false;
    pthread_mutex_lock(&rc->mu);
    int64_t now = (int64_t)time(NULL);
    LynVal *ex = lyn_obj_get(rc->nonces, nonce);
    if (ex && lyn_to_int(ex) > now) {
        pthread_mutex_unlock(&rc->mu);
        return false; /* Replay detected! */
    }
    /* a nonce that is over may go; when there are too many at once nothing new is accepted */
    if (rc->nonces->u.o.len >= 10000) {
        LynVal *keep = lyn_obj();
        for (size_t i = 0; i < rc->nonces->u.o.len; i++)
            if (lyn_to_int(rc->nonces->u.o.entries[i].val) > now) lyn_obj_set(keep, rc->nonces->u.o.entries[i].key, lyn_clone(rc->nonces->u.o.entries[i].val));
        lyn_free(rc->nonces);
        rc->nonces = keep;
        if (keep->u.o.len >= 100000) { pthread_mutex_unlock(&rc->mu); return false; }
    }
    lyn_obj_set_int(rc->nonces, nonce, now + (ttl_sec > 0 ? ttl_sec : 300));
    pthread_mutex_unlock(&rc->mu);
    return true;
}

static char *service_canonical(const char *service, const char *method,
                               const char *path, const char *body,
                               int64_t ts, const char *nonce) {
    char bh[65];
    lyn_sha256_hex((const uint8_t *)(body ? body : ""), body ? strlen(body) : 0, bh);
    LynBuf b; lynbuf_init(&b);
    lynbuf_appendf(&b, "%s\n%s\n%s\n%lld\n%s\n%s",
                   service ? service : "", method ? method : "POST",
                   path ? path : "/", (long long)ts, nonce ? nonce : "", bh);
    return lynbuf_steal(&b);
}

char *lyn_service_sign_hmac(const char *secret, const char *service, const char *method,
                            const char *path, const char *body, int64_t ts, const char *nonce) {
    char *msg = service_canonical(service, method, path, body, ts, nonce);
    char hex[65];
    lyn_hmac_sha256_hex((const uint8_t *)secret, strlen(secret), (const uint8_t *)msg, strlen(msg), hex);
    free(msg);
    return lyn_strdup(hex);
}

bool lyn_service_verify_hmac(const char *secret, const char *service, const char *method,
                             const char *path, const char *body, int64_t ts,
                             const char *nonce, const char *sig_hex, LynReplayCache *rc) {
    int64_t now = (int64_t)time(NULL);
    if (llabs(now - ts) > 300) return false;
    char *exp = lyn_service_sign_hmac(secret, service, method, path, body, ts, nonce);
    bool ok = lyn_ct_equal(exp, strlen(exp), sig_hex ? sig_hex : "", sig_hex ? strlen(sig_hex) : 0);
    free(exp);
    if (!ok) return false;
    if (rc && !lyn_replay_check_and_record(rc, nonce, 601)) return false;
    return true;
}

char *lyn_service_sign_ed25519(const uint8_t sk[64], const char *service, const char *method,
                               const char *path, const char *body, int64_t ts, const char *nonce) {
    char *msg = service_canonical(service, method, path, body, ts, nonce);
    uint8_t sig[64];
    lyn_ed25519_sign((const uint8_t *)msg, strlen(msg), sk, sig);
    free(msg);
    return lyn_b64_encode(sig, 64, true);
}

bool lyn_service_verify_ed25519(const uint8_t pk[32], const char *service, const char *method,
                                const char *path, const char *body, int64_t ts,
                                const char *nonce, const char *sig_b64, LynReplayCache *rc) {
    int64_t now = (int64_t)time(NULL);
    if (llabs(now - ts) > 300) return false;
    size_t slen = 0;
    uint8_t *sig = lyn_b64_decode(sig_b64, &slen);
    if (!sig || slen != 64) { free(sig); return false; }
    char *msg = service_canonical(service, method, path, body, ts, nonce);
    bool ok = lyn_ed25519_verify((const uint8_t *)msg, strlen(msg), pk, sig);
    free(msg); free(sig);
    if (!ok) return false;
    if (rc && !lyn_replay_check_and_record(rc, nonce, 601)) return false;
    return true;
}

static bool ipv4_is_private(uint32_t ip) {
    uint8_t a = (ip >> 24) & 0xFF;
    uint8_t b = (ip >> 16) & 0xFF;
    if (a == 0 || a == 10 || a == 127) return true;
    if (a == 169 && b == 254) return true; /* Cloud metadata 169.254.169.254 */
    if (a == 172 && b >= 16 && b <= 31) return true;
    if (a == 192 && b == 168) return true;
    if (a == 100 && b >= 64 && b <= 127) return true; /* CGNAT */
    if (a >= 224) return true;
    return false;
}

static bool ipv6_is_private(const uint8_t *b) {
    static const uint8_t zero[12] = {0}, nat64[12] = {0, 0x64, 0xff, 0x9b};
    uint32_t v4 = ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) | ((uint32_t)b[14] << 8) | b[15];
    bool mapped = memcmp(b, zero, 10) == 0 && b[10] == 0xff && b[11] == 0xff;
    if (mapped || memcmp(b, zero, 12) == 0 || memcmp(b, nat64, 12) == 0) return ipv4_is_private(v4); /* ::, ::1, ::ffff:127.0.0.1 */
    if (b[0] == 0x20 && b[1] == 0x02) return ipv4_is_private(((uint32_t)b[2] << 24) | ((uint32_t)b[3] << 16) | ((uint32_t)b[4] << 8) | b[5]); /* 6to4 */
    return (b[0] & 0xfe) == 0xfc || (b[0] == 0xfe && (b[1] & 0xc0) >= 0x80) || b[0] == 0xff;
}

static bool address_is_near(int fd) {
    struct sockaddr_storage ss;
    socklen_t n = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &n) != 0) return false;
    return ss.ss_family == AF_INET6 ? ipv6_is_private(((struct sockaddr_in6 *)&ss)->sin6_addr.s6_addr)
                                    : ipv4_is_private(ntohl(((struct sockaddr_in *)&ss)->sin_addr.s_addr));
}

static bool host_ends(const char *host, const char *with) {
    size_t h = strlen(host), w = strlen(with);
    return h >= w && strcmp(host + h - w, with) == 0;
}

/* H-32: may the server fetch this address on somebody's behalf? Looks at the text only: a name is not looked
 * up here, so whoever connects must look at the address it got (a name can lead to 127.0.0.1) and follow no
 * redirects. Lyn itself has no HTTP client. */
bool lyn_outbound_url_allowed(const char *url, bool allow_private, char *err_buf, size_t err_cap) {
    char none[8], host[256] = "";
    char *err = err_buf && err_cap ? err_buf : none;
    size_t cap = err_buf && err_cap ? err_cap : sizeof(none);
    err[0] = '\0';
    if (!url || !*url) { snprintf(err, cap, "empty URL"); return false; }
    for (const char *p = url; *p; p++)
        if ((unsigned char)*p <= ' ' || *p == 0x7f || *p == '\\') { snprintf(err, cap, "a space, a control character or \\ in the URL"); return false; }
    const char *rest = lyn_strncasecmp(url, "https://", 8) == 0 ? url + 8 : lyn_strncasecmp(url, "http://", 7) == 0 ? url + 7 : NULL;
    if (!rest) { snprintf(err, cap, "only http:// and https:// schemes allowed"); return false; }
    size_t auth = strcspn(rest, "/?#");
    if (memchr(rest, '@', auth)) { snprintf(err, cap, "a name or password in the URL"); return false; }
    const char *close6 = *rest == '[' ? memchr(rest, ']', auth) : NULL;
    if (*rest == '[' && !close6) { snprintf(err, cap, "invalid IPv6 host"); return false; }
    const char *h = close6 ? rest + 1 : rest;
    size_t n = close6 ? (size_t)(close6 - h) : strcspn(rest, ":/?#");
    if (n == 0 || n >= sizeof(host)) { snprintf(err, cap, "missing host"); return false; }
    for (size_t i = 0; i < n; i++) host[i] = (char)tolower((unsigned char)h[i]);
    if (!close6 && host[n - 1] == '.') host[n - 1] = '\0'; /* "localhost." is localhost */
    if (allow_private) return true;

    struct in_addr a4;
    struct in6_addr a6;
    bool bad;
    if (close6) bad = inet_pton(AF_INET6, host, &a6) != 1 || ipv6_is_private(a6.s6_addr);
    else if (inet_aton(host, &a4)) bad = ipv4_is_private(ntohl(a4.s_addr)); /* 2130706433, 0x7f.1 and 127.1 as well */
    else bad = !strchr(host, '.') || host_ends(host, ".localhost") || host_ends(host, ".local") || host_ends(host, ".internal") || host_ends(host, ".home.arpa");
    if (bad) snprintf(err, cap, "SSRF blocked: private host '%s'", host);
    return !bad;
}

/* =========================================================================
 * The component kit: runtime/kit/, built into the binary
 * ========================================================================= */

LynVal *lyn_uikit_catalog(void) {
    static const char *const ITEMS[][3] = {
        {"Button", "actions", "A link that looks like a button"},
        {"Card", "layout", "A box with a heading around its children"},
        {"DataTable", "data", "Rows of a query with a search field that works in the browser"},
        {"Modal", "overlay", "A button that opens a dialog; Escape closes it"},
        {"Toast", "feedback", "Shows the message that another component put into the context \"toast\""},
        {"Badge", "display", "A small label for a status"},
        {"FormField", "forms", "A field of a form with its label and its error"},
        {"Tabs", "navigation", "Tabs that switch in the browser"},
        {"StatCard", "metrics", "One figure with its label and trend"},
        {NULL, NULL, NULL}
    };
    LynVal *arr = lyn_arr();
    for (int i = 0; ITEMS[i][0]; i++) {
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "name", ITEMS[i][0]);
        lyn_obj_set_str(o, "category", ITEMS[i][1]);
        lyn_obj_set_str(o, "description", ITEMS[i][2]);
        lyn_arr_push(arr, o);
    }
    return arr;
}

/* The source of a component of the kit; NULL when there is none with this name */
char *lyn_uikit_scaffold(const char *component_name) {
    char file[80];
    for (const char *p = component_name; p && *p; p++) if (!isalnum((unsigned char)*p)) return NULL;
    if (!component_name || snprintf(file, sizeof(file), "kit/%s" LYN_EXT, component_name) >= (int)sizeof(file)) return NULL;
    const LynRuntimeFile *f = lyn_runtime_file(file);
    return f ? lyn_strndup((const char *)f->data, f->len) : NULL;
}
