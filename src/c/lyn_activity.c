/* Studio's Activity pages, and what is kept for them (see lyn_activity.h) */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"
#include "lyn_devtools.h"
#include "lyn_lang.h"

#include <stdarg.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define KEPT_SECONDS 86400
#define MAILS        50
#define MAIL_BYTES   (8 * 1024 * 1024)
#define BODY_BYTES   (256 * 1024)
#define CHARACTERS   1000
#define ITEMS        100
#define MASK         "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
#define DOTS         "\xE2\x80\xA6"
#define RUN_WAIT_MS  3000        /* how long schedules/run waits for the end of the task */
#define PAYLOAD_MAX  (64 * 1024) /* of live/send */
#define PAYLOAD_SHOWN 8192

/* =========================================================================
 * Texts of any origin: UTF-8, cut without half a character at the end, and without secrets
 * ========================================================================= */

/* The start of a text: at most so many bytes, then "…" when there was more. The rest is never looked at, so a mail of many
 * megabytes costs no more than what is kept of it. */
static char *start_of(const char *s, size_t len, size_t bytes, bool *cut) {
    LynBuf b;
    lynbuf_init_cap(&b, (len < bytes ? len : bytes) + 8);
    for (size_t i = 0; i < len;) {
        size_t n = lyn_utf8_at((const unsigned char *)s + i, len - i);
        if (b.len + (n ? n : 3) > bytes) { lynbuf_puts(&b, DOTS); if (cut) *cut = true; break; }
        if (n) lynbuf_append(&b, s + i, n); else lynbuf_puts(&b, "\xEF\xBF\xBD");
        i += n ? n : 1;
    }
    return b.data ? lynbuf_steal(&b) : lyn_strdup("");
}

/* At most 1,000 characters of a UTF-8 text, in its own memory */
static char *cut_text(char *s) {
    size_t n = 0;
    for (char *p = s; *p; p++) {
        if (((unsigned char)*p & 0xC0) == 0x80 || n++ < CHARACTERS) continue;
        char *out = lyn_strndup(s, (size_t)(p - s) + 3);
        memcpy(out + (p - s), DOTS, 4);
        free(s);
        return out;
    }
    return s;
}

static char *short_text(const char *s) { return cut_text(start_of(s, strlen(s), 4 * CHARACTERS, NULL)); }

/* The value of a secret setting that begins at p, as it is or as it stands in an address: its length, the longest one */
static size_t secret_at(const LynVal *secrets, const char *p) {
    size_t most = 0;
    for (size_t i = 0; i < lyn_arr_len(secrets); i++) {
        const LynVal *s = lyn_arr_get(secrets, i);
        if (s->u.s.len > most && strncmp(p, s->u.s.ptr, s->u.s.len) == 0) most = s->u.s.len;
    }
    return most;
}

/* The length of "password = the value" at p, and of its part before the value; 0: it isn't there */
static size_t password_at(const char *p, size_t *before) {
    static const char *const NAMES[] = {"password", "passwd", "pwd", NULL};
    for (int i = 0; NAMES[i]; i++) {
        const char *q = p + strlen(NAMES[i]), *v;
        if (lyn_strncasecmp(p, NAMES[i], strlen(NAMES[i])) != 0) continue;
        while (isspace((unsigned char)*q)) q++;
        if (*q++ != '=') return 0;
        while (isspace((unsigned char)*q)) q++;
        v = q;
        if (*q == '"' || *q == '\'') { char quote = *q++; while (*q && *q != quote) q++; if (*q) q++; }
        else while (*q && !isspace((unsigned char)*q) && !strchr(";,&)", *q)) q++;
        *before = (size_t)(v - p);
        return q > v ? (size_t)(q - p) : 0;
    }
    return 0;
}

/* Do the first n characters of a word end with a quote that closes, as in {"id":7? One at the start, or after a sign as in
 * dsn=":secret@host", opens. */
static bool quote_ends(const char *w, size_t n) {
    if (!n || (w[n - 1] != '"' && w[n - 1] != '\'')) return false;
    while (n && strchr("\"'\\", w[n - 1])) n--; /* (also \", in JSON that is a text of other JSON) */
    return n && !strchr("(<[{=,;:`", w[n - 1]);
}

/* %3F is ?, and a NUL is a blank: it would hide what follows it */
static char *plain_of(const char *s) {
    char *out = lyn_strdup(s), *w = out;
    for (const char *p = s; *p; p++) {
        char hex[3] = {0};
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
            memcpy(hex, p + 1, 2);
            *w = (char)strtol(hex, NULL, 16);
            if (!*w) *w = ' ';
            w++;
            p += 2;
        } else *w++ = *p;
    }
    *w = '\0';
    return out;
}

static bool secret_name(const char *s, size_t len) {
    char *raw = lyn_strndup(s, len), *name = plain_of(raw);
    bool yes = lyn_sensitive_key(name) || lyn_db_is_secret_column(name);
    free(raw);
    free(name);
    return yes;
}

#define VALUE_ENDS "&;# \t\r\n\"'<>"

/* At p, behind one of ?&; : the length of a name with a value behind it; 0: it isn't name=value, or is hidden already. The value
 * isn't measured here: in ?a=?a=?a=... each one is the rest of the text */
static size_t name_of(const char *p) {
    size_t n = strcspn(p, "=&;?# \t\r\n");
    return n && p[n] == '=' && p[n + 1] && !strchr(VALUE_ENDS, p[n + 1]) && strncmp(p + n + 1, MASK, strlen(MASK)) != 0 ? n : 0;
}

/* Has it name=value with the name of a secret, in one of its layers? depth: how often it was encoded; more than 4 times is what no
 * program does, and then what it says isn't known */
static bool holds_secret(const char *value, LynVal *found, int depth) {
    bool yes = false;
    for (const char *p = value; (p = strpbrk(p, "?&;"));) {
        size_t n = name_of(++p);
        if (!n || !secret_name(p, n)) continue;
        yes = true;
        if (!found) return true;
        size_t len = strcspn(p + n + 1, VALUE_ENDS);
        char *raw = lyn_strndup(p + n + 1, len), *plain = plain_of(raw);
        LynVal *v = lyn_str(plain);
        lyn_secrets_remember(found, v);
        lyn_free(v);
        free(raw);
        free(plain);
        p += n + 1 + len;
    }
    if (!strchr(value, '%')) return yes;
    char *plain = plain_of(value);
    if (strcmp(plain, value) != 0) yes = depth == 4 || holds_secret(plain, found, depth + 1) || yes;
    free(plain);
    return yes;
}

char *lyn_mask_url(const char *value, LynVal *found) {
    if (!strpbrk(value, "?&;%") || !holds_secret(value, found, 0)) return lyn_strdup(value);
    LynBuf b;
    lynbuf_init(&b);
    for (const char *p = value; *p;) {
        char c = *p++;
        lynbuf_putc(&b, c);
        size_t n = strchr("?&;", c) ? name_of(p) : 0;
        if (!n) continue;
        lynbuf_append(&b, p, n + 1);
        bool secret = secret_name(p, n);
        p += n + 1;
        size_t len = secret ? strcspn(p, VALUE_ENDS) : strcspn(p, "?" VALUE_ENDS); /* (an address in it that isn't encoded goes on here) */
        if (!secret) {
            char *part = lyn_strndup(p, len);
            secret = strchr(part, '%') && holds_secret(part, NULL, 0);
            free(part);
        }
        if (secret) lynbuf_puts(&b, MASK);
        else lynbuf_append(&b, p, len);
        p += len;
    }
    if (holds_secret(b.data, NULL, 0)) { b.len = 0; lynbuf_puts(&b, MASK); } /* all of it is encoded */
    return lynbuf_steal(&b);
}

/* A word without what an address in it has before its last @ (S3cr/et@1 is a password somebody has): redis://app:secret@host,
 * and app:secret@host, as many clients are given it. ann@x.example has no password and stays. */
static void without_password(LynBuf *out, const char *w, size_t len) {
    size_t at = len, from = len;
    while (at > 0 && w[at - 1] != '@') at--;
    if (!at--) { lynbuf_append(out, w, len); return; }
    for (size_t i = 0; i + 3 <= at && from == len; i++) if (memcmp(w + i, "://", 3) == 0) from = i + 3;
    /* else from the user before the first colon with something behind it; not those of {"id":7,"to":"ann@x.example"} */
    for (size_t i = 0; i < at && from == len; i++) {
        if (w[i] != ':' || i + 1 == at || quote_ends(w, i)) continue;
        for (from = i; from > 0 && !strchr("\"'`(<[{=,;", w[from - 1]);) from--;
    }
    if (from == len) { lynbuf_append(out, w, len); return; }
    lynbuf_append(out, w, from);
    lynbuf_puts(out, MASK);
    lynbuf_append(out, w + at, len - at);
}

char *lyn_mask_secrets(const LynEnv *env, const char *text) {
    char *t = start_of(text ? text : "", text ? strlen(text) : 0, SIZE_MAX - 8, NULL);
    LynVal *secrets = lyn_arr();
    for (size_t i = 0; env && env->vars && env->vars->type == LYN_OBJ && i < env->vars->u.o.len; i++) {
        const char *v = lyn_as_str(env->vars->u.o.entries[i].val, "");
        struct stat st;
        if (strlen(v) < 4 || !lyn_env_key_is_secret(env->vars->u.o.entries[i].key)) continue; /* (a shorter one is in every text) */
        if (strcmp(env->vars->u.o.entries[i].key, "SSH_AUTH_SOCK") == 0) continue; /* a file's path, which every shell has */
        if (*v == '/' && stat(v, &st) == 0 && S_ISDIR(st.st_mode)) continue; /* KEYS_FOLDER: the app's own is in every message that names a file */
        lyn_arr_push(secrets, lyn_str(v));
        char *coded = lyn_url_encode(v, strlen(v));
        lyn_arr_push(secrets, lyn_str(coded));
        free(coded);
    }
    LynBuf a, b, c;
    lynbuf_init(&a);
    for (const char *p = t; *p;) {
        size_t n = secret_at(secrets, p);
        if (n) { lynbuf_puts(&a, MASK); p += n; } else lynbuf_putc(&a, *p++);
    }
    free(t);
    lyn_free(secrets);
    lynbuf_init(&b);
    for (const char *p = a.data ? a.data : ""; *p;) {
        if (isspace((unsigned char)*p)) { lynbuf_putc(&b, *p++); continue; }
        size_t len = 0;
        while (p[len] && !isspace((unsigned char)p[len])) len++;
        LynBuf w;
        lynbuf_init(&w);
        without_password(&w, p, len);
        char *clean = lyn_mask_url(w.data ? w.data : "", NULL);
        lynbuf_puts(&b, clean);
        free(clean);
        lynbuf_free(&w);
        p += len;
    }
    lynbuf_free(&a);
    lynbuf_init(&c);
    for (const char *p = b.data ? b.data : ""; *p;) {
        size_t before = 0, n = password_at(p, &before);
        if (n) { lynbuf_append(&c, p, before); lynbuf_puts(&c, MASK); p += n; } else lynbuf_putc(&c, *p++);
    }
    lynbuf_free(&b);
    return c.data ? lynbuf_steal(&c) : lyn_strdup("");
}

void lyn_log(const LynEnv *env, const char *where, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(NULL, 0, format, ap);
    va_end(ap);
    char *said = calloc(1, (size_t)(n > 0 ? n : 0) + 1);
    va_start(ap, format);
    vsnprintf(said, (size_t)(n > 0 ? n : 0) + 1, format, ap);
    va_end(ap);
    char *m = lyn_mask_secrets(env, said);
    fprintf(stderr, "[lyn] %s%s\n", where, m);
    free(m);
    free(said);
}

char *lyn_mask_message(const LynEnv *env, const char *text) {
    char *s = start_of(text ? text : "", text ? strlen(text) : 0, 64 * 1024, NULL), *m = lyn_mask_secrets(env, s);
    free(s);
    return cut_text(m);
}

void lyn_studio_fail(const LynApp *app, LynHttpResponse *resp, int status, const char *msg) {
    LynVal *e = lyn_obj();
    char *m = lyn_mask_message(app ? &app->env : NULL, msg);
    lyn_obj_set_str(e, "error", m);
    free(m);
    lyn_dev_reply(resp, status, e);
}

/* =========================================================================
 * Files
 * ========================================================================= */

static bool folder_name(const LynApp *app, const char *name, char *out, size_t cap) {
    return app->paths && app->paths->cache[0] && (size_t)snprintf(out, cap, "%s/studio%s%s", app->paths->cache, *name ? "/" : "", name) < cap;
}

/* A folder that only this user can open; not a link to one elsewhere */
static bool is_private(const char *dir) {
    struct stat st;
    return lstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 0077) == 0;
}

/* studio/ or a folder in it, made if needed */
static bool folder(const LynApp *app, const char *name, char *out, size_t cap) {
    if (!folder_name(app, "", out, cap)) return false;
    for (int i = 0; i < 2; i++) {
        if (i && !folder_name(app, name, out, cap)) return false;
        if (!is_private(out)) {
            struct stat st;
            if (i == 0) lyn_mkdir_p(app->paths->cache);
            mkdir(out, 0700);
            if (lstat(out, &st) == 0 && S_ISDIR(st.st_mode)) chmod(out, 0700);
            if (!is_private(out)) return false;
        }
    }
    return true;
}

/* An object of JSON, or NULL: also when it can't be read */
static LynVal *read_json(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    if (fd < 0) return NULL;
    char *raw = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= MAIL_BYTES ? malloc((size_t)st.st_size) : NULL;
    size_t len = 0;
    for (ssize_t n; raw && len < (size_t)st.st_size && (n = read(fd, raw + len, (size_t)st.st_size - len)) > 0;) len += (size_t)n;
    close(fd);
    LynVal *v = raw ? lyn_json_parse_ex(raw, len, MAIL_BYTES + 1, 16, NULL, 0) : NULL;
    free(raw);
    if (v && v->type != LYN_OBJ) { lyn_free(v); v = NULL; }
    return v;
}

static bool write_json(const char *path, const LynVal *v) {
    char *js = lyn_json_stringify(v);
    bool ok = lyn_write_file_atomic(path, js, strlen(js), 0600);
    free(js);
    return ok;
}

/* A name that sorts by time: 16 digits of microseconds, "-" and 8 that no other has */
static void stamp(int64_t us, char out[32]) {
    char *r = lyn_random_hex(4);
    snprintf(out, 32, "%016lld-%.8s", (long long)us, r);
    free(r);
}

static int64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int by_name(const void *a, const void *b) { return strcmp(lyn_as_str(*(LynVal *const *)a, ""), lyn_as_str(*(LynVal *const *)b, "")); }

static bool ends_with(const char *s, const char *end) {
    size_t n = strlen(s), k = strlen(end);
    return n >= k && strcmp(s + n - k, end) == 0;
}

/* The names of a folder that end so, oldest first */
static LynVal *names_in(const char *dir, const char *end) {
    LynVal *out = lyn_arr();
    DIR *d = opendir(dir);
    struct dirent *de;
    while (d && (de = readdir(d)) != NULL) if (ends_with(de->d_name, end)) lyn_arr_push(out, lyn_str(de->d_name));
    if (d) closedir(d);
    if (lyn_arr_len(out) > 1) qsort(out->u.a.items, out->u.a.len, sizeof(LynVal *), by_name);
    return out;
}

/* =========================================================================
 * May something be kept?
 * ========================================================================= */

static void machine(char out[256]) {
    memset(out, 0, 256);
    gethostname(out, 255);
}

/* 0001700000000000-0a1b2c3d.json: only what has the name of one is deleted, because "cache" in lyn.json may be a folder of the app */
static bool mail_file(const char *name) { return strspn(name, "0123456789") == 16 && name[16] == '-' && strstr(name, ".json"); }

static void clear_mails(const LynApp *app) {
    char dir[PATH_MAX], p[PATH_MAX + 300];
    if (!folder_name(app, "mail", dir, sizeof(dir)) || !is_private(dir)) return;
    LynVal *files = names_in(dir, "");
    for (size_t i = 0; i < lyn_arr_len(files); i++) {
        const char *name = lyn_as_str(lyn_arr_get(files, i), "");
        if (!mail_file(name)) continue;
        snprintf(p, sizeof(p), "%s/%s", dir, name);
        unlink(p);
    }
    lyn_free(files);
}

static bool keeping(const LynApp *app) {
    char p[PATH_MAX], here[256];
    if (!app->keeps_activity || lyn_env_is_prod(&app->env) || !folder_name(app, "on.json", p, sizeof(p))) return false;
    LynVal *on = read_json(p);
    int64_t until = lyn_obj_get_int(on, "until", 0);
    machine(here);
    bool ours = strcmp(lyn_obj_get_str(on, "machine", ""), here) == 0 && *here;
    lyn_free(on);
    if (!ours || !folder_name(app, "", p, sizeof(p))) return false;
    if (until <= (int64_t)time(NULL)) { if (until > 0) clear_mails(app); return false; } /* nobody looks at them any more */
    return is_private(p);
}

void lyn_activity_renew(const LynApp *app) {
    char p[PATH_MAX], here[256];
    if (lyn_env_is_prod(&app->env) || !folder_name(app, "on.json", p, sizeof(p))) return;
    int64_t until = (int64_t)time(NULL) + KEPT_SECONDS;
    LynVal *on = read_json(p);
    int64_t was = lyn_obj_get_int(on, "until", 0);
    machine(here);
    bool fresh = strcmp(lyn_obj_get_str(on, "machine", ""), here) == 0 && was <= until && until - was < 60; /* a page of Studio makes several requests */
    lyn_free(on);
    char dir[PATH_MAX];
    if (fresh || !*here || !folder(app, "", dir, sizeof(dir))) return;
    on = lyn_obj();
    lyn_obj_set_str(on, "machine", here);
    lyn_obj_set_int(on, "until", until);
    write_json(p, on);
    lyn_free(on);
}

/* =========================================================================
 * Mails
 * ========================================================================= */

/* The names of the mails that stay, newest first, after the others are gone */
static LynVal *prune_mails(const LynApp *app) {
    char dir[PATH_MAX], p[PATH_MAX + 300], oldest[32];
    LynVal *keep = lyn_arr();
    if (!folder_name(app, "mail", dir, sizeof(dir)) || !is_private(dir)) return keep;
    LynVal *files = names_in(dir, "");
    int64_t bytes = 0;
    snprintf(oldest, sizeof(oldest), "%016lld", (long long)(now_us() - (int64_t)KEPT_SECONDS * 1000000));
    for (size_t i = lyn_arr_len(files); i > 0; i--) {
        const char *name = lyn_as_str(lyn_arr_get(files, i - 1), "");
        struct stat st;
        if (!mail_file(name) || (size_t)snprintf(p, sizeof(p), "%s/%s", dir, name) >= sizeof(p) || lstat(p, &st) != 0) continue;
        if (!ends_with(name, ".json")) { /* one that is being written, or was when its process died */
            if (strstr(name, ".tmp.") && time(NULL) - st.st_mtime > 60) unlink(p);
            continue;
        }
        bytes += st.st_size;
        if (lyn_arr_len(keep) >= MAILS || bytes > MAIL_BYTES || strncmp(name, oldest, 16) < 0) unlink(p);
        else lyn_arr_push(keep, lyn_str(name));
    }
    lyn_free(files);
    return keep;
}

void lyn_activity_prune(const LynApp *app) { lyn_free(prune_mails(app)); }

static void set_own(LynVal *o, const char *key, char *text) {
    lyn_obj_set_str(o, key, text);
    free(text);
}

/* The headers of the message that is sent, besides those the page shows by name */
static LynVal *other_headers(const char *raw) {
    LynVal *out = lyn_arr();
    static const char *const SHOWN[] = {"From", "To", "Cc", "Bcc", "Reply-To", "Subject", NULL};
    while (*raw && *raw != '\r' && lyn_arr_len(out) < ITEMS) {
        const char *end = strstr(raw, "\r\n"), *colon = strchr(raw, ':');
        if (!end || !colon || colon > end) break;
        char *name = lyn_strndup(raw, (size_t)(colon - raw)), *value = lyn_strndup(colon + 1, (size_t)(end - colon - 1)), *v = lyn_trim_alloc(value);
        bool shown = false;
        for (int i = 0; SHOWN[i]; i++) shown = shown || lyn_strcasecmp(SHOWN[i], name) == 0;
        if (!shown) {
            LynVal *h = lyn_obj();
            set_own(h, "name", short_text(name));
            set_own(h, "value", short_text(v));
            lyn_arr_push(out, h);
        }
        free(name); free(value); free(v);
        raw = end + 2;
    }
    return out;
}

/* lyn_mailer_send handed a message over */
static void note_mail(void *ctx, const LynMailNote *n) {
    const LynApp *app = ctx;
    char dir[PATH_MAX], p[PATH_MAX + 64], name[32];
    if (!keeping(app) || !folder(app, "mail", dir, sizeof(dir))) return;
    int64_t at = now_us();
    bool cut = false;
    LynVal *m = lyn_obj(), *to = lyn_arr();
    char *t = short_text(n->to), *body = start_of(n->body, strlen(n->body), BODY_BYTES, &cut);
    lyn_arr_push(to, lyn_str(t));
    free(t);
    lyn_obj_set_int(m, "sentAt", at / 1000000);
    set_own(m, "from", short_text(n->from));
    lyn_obj_set(m, "replyTo", lyn_null());
    lyn_obj_set(m, "to", to);
    lyn_obj_set(m, "cc", lyn_arr());
    lyn_obj_set(m, "bcc", lyn_arr());
    lyn_obj_set_int(m, "recipients", 1);
    set_own(m, "subject", short_text(n->subject));
    lyn_obj_set_str(m, "transport", n->transport);
    lyn_obj_set_str(m, "status", n->status);
    lyn_obj_set(m, "error", strcmp(n->status, "failed") == 0 ? lyn_str("The mail wasn't sent") : lyn_null());
    lyn_obj_set(m, "text", *body && !n->is_html ? lyn_str(body) : lyn_null());
    lyn_obj_set(m, "html", *body && n->is_html ? lyn_str(body) : lyn_null());
    lyn_obj_set_bool(m, "cut", cut);
    lyn_obj_set(m, "headers", other_headers(n->raw));
    lyn_obj_set(m, "attachments", lyn_arr());
    free(body);
    stamp(at, name);
    snprintf(p, sizeof(p), "%s/%s.json", dir, name);
    write_json(p, m);
    lyn_free(m);
    lyn_free(prune_mails(app));
}

/* Is it one that this version wrote? */
static bool is_mail(const LynVal *m) {
    static const struct { const char *key; char type; bool may_be_null; } HAS[] = {
        {"sentAt", 'n', false}, {"from", 's', true}, {"replyTo", 's', true}, {"to", 'l', false}, {"cc", 'l', false}, {"bcc", 'l', false}, {"recipients", 'n', false},
        {"subject", 's', false}, {"transport", 's', false}, {"status", 's', false}, {"error", 's', true}, {"text", 's', true}, {"html", 's', true}, {"cut", 'b', false},
        {"headers", 'l', false}, {"attachments", 'l', false}};
    for (size_t i = 0; m && i < sizeof(HAS) / sizeof(*HAS); i++) {
        const LynVal *v = lyn_obj_get(m, HAS[i].key);
        LynType is = HAS[i].type == 'n' ? LYN_INT : HAS[i].type == 's' ? LYN_STR : HAS[i].type == 'l' ? LYN_ARR : LYN_BOOL;
        if (!v || (v->type != is && !(HAS[i].may_be_null && v->type == LYN_NULL))) return false;
    }
    return m != NULL;
}

/* The kept mail of a file in studio/mail, with its id first */
static LynVal *read_mail(const LynApp *app, const char *file) {
    char p[PATH_MAX], name[300];
    if ((size_t)snprintf(name, sizeof(name), "mail/%s", file) >= sizeof(name) || !folder_name(app, name, p, sizeof(p))) return NULL;
    LynVal *m = read_json(p), *out = NULL;
    if (is_mail(m)) {
        out = lyn_obj();
        lyn_obj_set(out, "id", lyn_strn(file, strlen(file) - 5));
        for (size_t i = 0; i < m->u.o.len; i++) lyn_obj_set(out, m->u.o.entries[i].key, lyn_clone(m->u.o.entries[i].val));
    }
    lyn_free(m);
    return out;
}

/* =========================================================================
 * Runs of scheduled tasks
 * ========================================================================= */

struct LynRunMark { int fd; char file[PATH_MAX]; char at[32]; char key[41]; };

/* A key for a task that stays the same when another one is added or moved: its name, and which one of that name */
static void task_key(const LynVal *tasks, size_t index, char out[41]) {
    const char *name = lyn_obj_get_str(lyn_arr_get(tasks, index), "name", "");
    int which = 1;
    for (size_t i = 0; i < index; i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(tasks, i), "name", ""), name) == 0) which++;
    LynBuf b;
    char hex[65];
    lynbuf_init(&b);
    lynbuf_appendf(&b, "%s\n%d", name, which);
    lyn_sha256_hex((const uint8_t *)b.data, b.len, hex);
    lynbuf_free(&b);
    snprintf(out, 41, "%.40s", hex);
}

static bool all_of(const char *s, size_t n, const char *set) { return strspn(s, set) >= n; }

/* The runs that have a file: going gets the keys of those whose process still holds it, dead {key: run} of those whose
 * process is gone, files their names */
static void read_marks(const LynApp *app, LynVal *going, LynVal *dead, LynVal *files) {
    char dir[PATH_MAX], p[PATH_MAX + 300];
    if (!folder_name(app, "runs", dir, sizeof(dir)) || !is_private(dir)) return;
    LynVal *names = names_in(dir, ".run");
    for (size_t i = 0; i < lyn_arr_len(names); i++) {
        const char *name = lyn_as_str(lyn_arr_get(names, i), ""); /* 16 digits - 8 hex - 40 hex .run */
        if (strlen(name) != 70 || !all_of(name, 16, "0123456789") || name[16] != '-' || name[25] != '-' || !all_of(name + 26, 40, "0123456789abcdef")) continue;
        char at[32], key[41];
        snprintf(at, sizeof(at), "%.25s", name);
        snprintf(key, sizeof(key), "%.40s", name + 26);
        snprintf(p, sizeof(p), "%s/%s", dir, name);
        int fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) continue; /* it ended just now */
        struct stat st;
        if (flock(fd, LOCK_SH | LOCK_NB) != 0) lyn_obj_set_bool(going, key, true);
        else if (fstat(fd, &st) == 0 && st.st_size > 0 && access(p, F_OK) == 0) { /* (not one that is about to be locked) */
            LynVal *r = lyn_obj();
            lyn_obj_set_str(r, "at", at);
            lyn_obj_set_str(r, "status", "failed");
            lyn_obj_set(r, "durationMs", lyn_null());
            lyn_obj_set_str(r, "error", "The task's process ended before it finished");
            lyn_obj_set(dead, key, r); /* (oldest first: the last one stays) */
            if (files) lyn_arr_push(files, lyn_str(p));
        }
        close(fd);
    }
    lyn_free(names);
}

/* The last runs that are written down: {key: {at, status, durationMs, error}}; what can't be read isn't there */
static LynVal *last_runs(const LynApp *app) {
    char p[PATH_MAX];
    LynVal *out = lyn_obj(), *all = folder_name(app, "schedule.json", p, sizeof(p)) ? read_json(p) : NULL;
    for (size_t i = 0; all && i < all->u.o.len; i++) {
        const LynVal *r = all->u.o.entries[i].val, *ms = lyn_obj_get(r, "durationMs"), *err = lyn_obj_get(r, "error");
        const char *at = lyn_obj_get_str(r, "at", ""), *st = lyn_obj_get_str(r, "status", "");
        if (strlen(at) == 25 && all_of(at, 16, "0123456789") && (!strcmp(st, "ran") || !strcmp(st, "failed")) && ms &&
            (ms->type == LYN_NULL || ms->type == LYN_INT || ms->type == LYN_DOUBLE) && err && (err->type == LYN_NULL || err->type == LYN_STR))
            lyn_obj_set(out, all->u.o.entries[i].key, lyn_clone(r));
    }
    lyn_free(all);
    return out;
}

/* Of each task the run that started last stays in runs */
static void newest(LynVal *runs, const LynVal *others) {
    for (size_t i = 0; i < others->u.o.len; i++) {
        const char *key = others->u.o.entries[i].key;
        if (strcmp(lyn_obj_get_str(others->u.o.entries[i].val, "at", ""), lyn_obj_get_str(lyn_obj_get(runs, key), "at", "")) > 0)
            lyn_obj_set(runs, key, lyn_clone(others->u.o.entries[i].val));
    }
}

LynRunMark *lyn_activity_run_start(LynApp *app, size_t task) {
    char dir[PATH_MAX];
    if (!keeping(app) || !folder(app, "runs", dir, sizeof(dir))) return NULL;
    LynRunMark *m = calloc(1, sizeof(*m));
    LynVal *tasks = lyn_schedule_list(&app->schedule);
    task_key(tasks, task, m->key);
    lyn_free(tasks);
    stamp(now_us(), m->at);
    bool ok = (size_t)snprintf(m->file, sizeof(m->file), "%s/%s-%s.run", dir, m->at, m->key) < sizeof(m->file);
    m->fd = ok ? open(m->file, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600) : -1; /* (a program that the task starts doesn't get the lock) */
    if (m->fd < 0) { free(m); return NULL; }
    if (flock(m->fd, LOCK_EX) != 0 || write(m->fd, "1", 1) != 1) { close(m->fd); unlink(m->file); free(m); return NULL; } /* (empty: not locked yet) */
    return m;
}

void lyn_activity_run_end(LynApp *app, LynRunMark *m, double ms, const char *error) {
    char p[PATH_MAX];
    if (!m) return;
    int lock = folder_name(app, "schedule.lock", p, sizeof(p)) ? open(p, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600) : -1;
    bool got = false;
    struct timespec begun, now, t = {0, 5000000L};
    clock_gettime(CLOCK_MONOTONIC, &begun);
    while (lock >= 0 && !(got = flock(lock, LOCK_EX | LOCK_NB) == 0)) { /* half a second, enough on a busy computer: the task isn't held up for longer */
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - begun.tv_sec) * 1000 + (now.tv_nsec - begun.tv_nsec) / 1000000 >= 500) break;
        nanosleep(&t, NULL);
    }
    if (got) {
        LynVal *runs = last_runs(app), *going = lyn_obj(), *dead = lyn_obj(), *files = lyn_arr(), *mine = lyn_obj(), *run = lyn_obj(), *there = lyn_obj();
        LynVal *tasks = lyn_schedule_list(&app->schedule);
        char *why = error ? lyn_mask_message(&app->env, error) : NULL;
        lyn_obj_set_str(run, "at", m->at);
        lyn_obj_set_str(run, "status", error ? "failed" : "ran");
        lyn_obj_set(run, "durationMs", lyn_double(ms));
        lyn_obj_set(run, "error", why ? lyn_str(why) : lyn_null());
        lyn_obj_set(mine, m->key, run);
        read_marks(app, going, dead, files);
        newest(runs, dead);
        newest(runs, mine);
        for (size_t i = 0; i < lyn_arr_len(tasks); i++) { /* tasks that are gone are forgotten */
            char key[41];
            task_key(tasks, i, key);
            if (lyn_obj_has(runs, key)) lyn_obj_set(there, key, lyn_clone(lyn_obj_get(runs, key)));
        }
        if (folder_name(app, "schedule.json", p, sizeof(p)) && write_json(p, there))
            for (size_t i = 0; i < lyn_arr_len(files); i++) unlink(lyn_as_str(lyn_arr_get(files, i), ""));
        free(why);
        lyn_free(runs); lyn_free(going); lyn_free(dead); lyn_free(files); lyn_free(mine); lyn_free(there); lyn_free(tasks);
    }
    if (lock >= 0) close(lock);
    unlink(m->file);
    close(m->fd);
    free(m);
}

int lyn_activity_run_lock(const LynApp *app, size_t task) {
    char dir[PATH_MAX], p[PATH_MAX + 64], key[41];
    if (!folder(app, "locks", dir, sizeof(dir))) return -2;
    LynVal *tasks = lyn_schedule_list((LynSchedule *)&app->schedule);
    task_key(tasks, task, key);
    lyn_free(tasks);
    snprintf(p, sizeof(p), "%s/%s.lock", dir, key);
    int fd = open(p, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -3;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
    close(fd);
    return -1;
}

void lyn_activity_keep(LynApp *app) {
    app->keeps_activity = true;
    app->mailer.note = note_mail;
    app->mailer.note_ctx = app;
}

/* =========================================================================
 * Studio's actions
 * ========================================================================= */

/* ---------------- Live Hub ---------------- */

static bool is_pattern(const char *channel) { size_t n = strlen(channel); return n && channel[n - 1] == '*'; }

static void api_live(LynApp *app, LynHttpResponse *resp) {
    LynVal *o = lyn_live_overview(&app->live, 200, 50);
    LynVal *events = lyn_obj_get(o, "events");
    for (size_t i = 0; i < lyn_arr_len(events); i++) {
        LynVal *e = lyn_arr_get(events, i);
        const LynVal *payload = lyn_obj_get(e, "payload");
        char *js = lyn_json_stringify(payload);
        set_own(e, "payload", start_of(js, strlen(js), PAYLOAD_SHOWN, NULL));
        free(js);
    }
    lyn_obj_set_str(o, "transport", "memory");
    lyn_obj_set_str(o, "scope", "process");
    lyn_obj_set_str(o, "history", "all");
    lyn_obj_set_bool(o, "payloads", true);
    lyn_obj_set(o, "error", lyn_null());
    lyn_dev_reply(resp, 200, o);
}

/* A number that JSON can't say, such as 1e400 */
static bool has_infinity(const LynVal *v) {
    if (!v) return false;
    if (v->type == LYN_DOUBLE) return !isfinite(v->u.d);
    if (v->type == LYN_ARR) for (size_t i = 0; i < v->u.a.len; i++) if (has_infinity(v->u.a.items[i])) return true;
    if (v->type == LYN_OBJ) for (size_t i = 0; i < v->u.o.len; i++) if (has_infinity(v->u.o.entries[i].val)) return true;
    return false;
}

static void api_live_send(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    char wrong[160] = "", *channel = lyn_body_text(lyn_body(rc->req), "channel", wrong, sizeof(wrong));
    const LynVal *p = lyn_obj_get(lyn_body(rc->req), "payload");
    LynVal *payload = NULL;
    int status = 422;
    if (p && p->type != LYN_NULL && p->type != LYN_STR && !*wrong) snprintf(wrong, sizeof(wrong), "\"payload\" has to be text");
    if (!*wrong && !*channel) { status = 400; snprintf(wrong, sizeof(wrong), "A channel is required"); }
    if (!*wrong && p && p->type == LYN_STR && p->u.s.len > PAYLOAD_MAX) snprintf(wrong, sizeof(wrong), "\"payload\" is longer than 64 KiB");
    if (!*wrong && p && p->type == LYN_STR) {
        size_t n = 0;
        while (n < p->u.s.len && strchr(" \t\r\n", p->u.s.ptr[n]) && p->u.s.ptr[n]) n++;
        if (n < p->u.s.len) {
            payload = lyn_json_parse_ex(p->u.s.ptr, p->u.s.len, PAYLOAD_MAX, 64, NULL, 0);
            if (!payload || has_infinity(payload)) snprintf(wrong, sizeof(wrong), "\"payload\" isn't valid JSON");
        }
    }
    if (!*wrong && is_pattern(channel)) {
        LynBuf b;
        char *name = short_text(channel);
        lynbuf_init(&b);
        lynbuf_appendf(&b, "\"%s\" stands for many channels: write the name of one", name);
        free(name);
        lyn_studio_fail(app, resp, 422, b.data);
        lynbuf_free(&b);
    } else if (*wrong) lyn_studio_fail(app, resp, status, wrong);
    else {
        if (!payload) payload = lyn_null();
        lyn_live_emit(&app->live, channel, payload);
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set_bool(o, "registered", lyn_live_has_rule(&app->live, channel));
        lyn_dev_reply(resp, 200, o);
    }
    lyn_free(payload);
    free(channel);
}

/* ---------------- Schedules ---------------- */

static void task_id(const LynVal *tasks, size_t i, LynBuf *out) {
    lynbuf_clear(out);
    lynbuf_appendf(out, "%zu:%s", i, lyn_obj_get_str(lyn_arr_get(tasks, i), "name", ""));
}

bool lyn_activity_find_task(LynApp *app, const char *id, size_t *index, char **name) {
    LynVal *tasks = lyn_schedule_list(&app->schedule);
    LynBuf b;
    bool found = false;
    lynbuf_init(&b);
    for (size_t i = 0; i < lyn_arr_len(tasks) && !found; i++) {
        task_id(tasks, i, &b);
        if (strcmp(b.data, id) != 0) continue;
        found = true;
        *index = i;
        *name = lyn_strdup(lyn_obj_get_str(lyn_arr_get(tasks, i), "name", ""));
    }
    lynbuf_free(&b);
    lyn_free(tasks);
    return found;
}

static void api_schedules(LynApp *app, LynHttpResponse *resp) {
    char dir[PATH_MAX];
    bool shared = folder(app, "", dir, sizeof(dir)); /* (else nothing is written down, and only this process knows what runs) */
    LynVal *o = lyn_obj(), *out = lyn_arr(), *tasks = lyn_schedule_list(&app->schedule), *runs = last_runs(app), *going = lyn_obj(), *dead = lyn_obj();
    read_marks(app, going, dead, NULL);
    newest(runs, dead);
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i < lyn_arr_len(tasks); i++) {
        const LynVal *t = lyn_arr_get(tasks, i);
        const char *name = lyn_obj_get_str(t, "name", ""), *cron = lyn_obj_get_str(t, "cron", "");
        char key[41], problem[200] = "";
        task_key(tasks, i, key);
        if (!lyn_cron_valid(cron)) snprintf(problem, sizeof(problem), "\"%.100s\" isn't a time: minute hour day month weekday", cron);
        else if (!lyn_app_find_cobol_fn(app, lyn_obj_get_str(lyn_obj_get(app->functions, name), "program", ""))) snprintf(problem, sizeof(problem), "This app has no program %.100s", name);
        int64_t next = *problem ? 0 : lyn_cron_next(cron, (int64_t)time(NULL));
        LynVal *task = lyn_obj();
        const LynVal *last = lyn_obj_get(runs, key);
        task_id(tasks, i, &b);
        lyn_obj_set_str(task, "id", b.data);
        lyn_obj_set_str(task, "name", name);
        lyn_obj_set(task, "description", lyn_null());
        lyn_obj_set_str(task, "expression", cron);
        lyn_obj_set(task, "timezone", lyn_null()); /* the computer's local time */
        if (*problem) set_own(task, "problem", lyn_mask_message(&app->env, problem)); else lyn_obj_set(task, "problem", lyn_null());
        lyn_obj_set(task, "nextRun", next ? lyn_int(next) : lyn_null());
        lyn_obj_set_bool(task, "running", lyn_obj_get_bool(t, "running", false) || lyn_obj_has(going, key));
        if (last) {
            LynVal *r = lyn_obj();
            lyn_obj_set_int(r, "startedAt", strtoll(lyn_obj_get_str(last, "at", ""), NULL, 10) / 1000000);
            lyn_obj_set_str(r, "status", lyn_obj_get_str(last, "status", ""));
            lyn_obj_set(r, "durationMs", lyn_clone(lyn_obj_get(last, "durationMs")));
            lyn_obj_set(r, "error", lyn_clone(lyn_obj_get(last, "error")));
            lyn_obj_set(task, "lastRun", r);
        } else lyn_obj_set(task, "lastRun", lyn_null());
        lyn_arr_push(out, task);
    }
    lynbuf_free(&b);
    lyn_free(tasks); lyn_free(runs); lyn_free(going); lyn_free(dead);
    lyn_obj_set_str(o, "scope", shared ? "shared" : "process");
    lyn_obj_set(o, "tasks", out);
    lyn_dev_reply(resp, 200, o);
}

/* A task that runs in a process of its own. Two hold it: the thread that waits for the process, and the request. */
typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t  ended;
    LynApp         *app;
    size_t          index;
    pid_t           pid;
    int             fd;      /* the process writes its result here */
    int             refs;
    bool            over;
    int             status;  /* of waitpid */
    LynBuf          said;
} TaskRun;

static void let_go(TaskRun *r) {
    pthread_mutex_lock(&r->mu);
    int left = --r->refs;
    pthread_mutex_unlock(&r->mu);
    if (left) return;
    pthread_cond_destroy(&r->ended);
    pthread_mutex_destroy(&r->mu);
    lynbuf_free(&r->said);
    free(r);
}

static void *wait_for_task(void *arg) {
    TaskRun *r = arg;
    int fd = r->fd, st = 0;
    for (bool over = false;;) {
        struct pollfd pf = {fd, POLLIN, 0};
        over = waitpid(r->pid, &st, WNOHANG) != 0;
        for (int more = poll(&pf, fd >= 0, over ? 0 : fd >= 0 ? 200 : 10); more > 0; more = poll(&pf, 1, 0)) { /* (something that the task left behind may still have its end) */
            char buf[4096];
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0 && r->said.len < 65536) lynbuf_append(&r->said, buf, (size_t)n);
            else if (n <= 0) { close(fd); fd = -1; break; }
        }
        if (over) break;
    }
    if (fd >= 0) close(fd);
    lyn_schedule_release(&r->app->schedule, r->index);
    pthread_mutex_lock(&r->mu);
    r->status = st;
    r->over = true;
    pthread_cond_signal(&r->ended);
    pthread_mutex_unlock(&r->mu);
    let_go(r);
    return NULL;
}

/* `lyncb schedule:run` for this task, with its result on descriptor 3 and nothing else of this process: not the socket the
 * server listens on, which a restarted server would find taken as long as the task runs. NULL: it can't be started. */
static TaskRun *start_task(LynApp *app, size_t index, const char *id) {
    char self[PATH_MAX];
    int fd[2];
    if (!lyn_own_path(self, sizeof(self)) || pipe(fd) != 0) return NULL;
    char *const argv[] = {LYN_TOOL, "schedule:run", (char *)id, app->root_dir, "--studio", NULL};
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0); /* Ctrl-C on the server doesn't end it */
        int null = open("/dev/null", O_RDONLY);
        dup2(null, 0);
        dup2(2, 1); /* what the task prints is for the server's log */
        if (fd[1] != 3) dup2(fd[1], 3);
        lyn_close_rest(4);
        execv(self, argv);
        _exit(127);
    }
    close(fd[1]);
    TaskRun *r = pid > 0 ? calloc(1, sizeof(*r)) : NULL;
    if (!r) { close(fd[0]); return NULL; }
    pthread_mutex_init(&r->mu, NULL);
    pthread_cond_init(&r->ended, NULL);
    lynbuf_init(&r->said);
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    r->app = app; r->index = index; r->pid = pid; r->fd = fd[0]; r->refs = 2;
    pthread_t t;
    if (pthread_create(&t, NULL, wait_for_task, r) == 0) pthread_detach(t);
    else { kill(-pid, SIGKILL); wait_for_task(r); }
    return r;
}

static LynVal *run_result(const LynApp *app, const char *status, const LynVal *ms, const char *error) {
    LynVal *o = lyn_obj();
    lyn_obj_set_bool(o, "ok", strcmp(status, "ran") == 0 || strcmp(status, "running") == 0);
    lyn_obj_set_str(o, "status", status);
    lyn_obj_set(o, "durationMs", ms && (ms->type == LYN_DOUBLE || ms->type == LYN_INT) ? lyn_clone(ms) : lyn_null());
    if (error) set_own(o, "error", lyn_mask_message(&app->env, error)); else lyn_obj_set(o, "error", lyn_null());
    return o;
}

static void api_schedules_run(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    char wrong[160] = "", *id = lyn_body_text(lyn_body(rc->req), "id", wrong, sizeof(wrong)), *name = NULL;
    size_t index = 0;
    if (*wrong) lyn_studio_fail(app, resp, 422, wrong);
    else if (!*id) lyn_studio_fail(app, resp, 400, "An id is required");
    else if (!lyn_activity_find_task(app, id, &index, &name)) lyn_studio_fail(app, resp, 404, "No task has this id");
    else if (!app->paths->database[0] && (lyn_obj_has(app->config, "database") || lyn_obj_has(app->config, "db"))) lyn_dev_reply(resp, 200, run_result(app, "skipped", NULL, "Not run: this app keeps its database in memory, and a task from here runs in a process of its own, which can't see it"));
    else if (!lyn_schedule_take(&app->schedule, index)) lyn_dev_reply(resp, 200, run_result(app, "skipped", NULL, "Not run: it is still running"));
    else {
        TaskRun *r = start_task(app, index, id);
        if (!r) {
            lyn_schedule_release(&app->schedule, index);
            lyn_dev_reply(resp, 200, run_result(app, "failed", NULL, LYN_TOOL " can't be started again, so the task didn't run"));
        } else {
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += RUN_WAIT_MS / 1000;
            lyn_cobol_unlock(); /* the app answers others meanwhile, and the task may ask it something */
            pthread_mutex_lock(&r->mu);
            while (!r->over && pthread_cond_timedwait(&r->ended, &r->mu, &until) == 0) { }
            bool over = r->over;
            pthread_mutex_unlock(&r->mu);
            lyn_cobol_lock();
            LynVal *said = over ? lyn_json_parse_ex(r->said.data ? r->said.data : "", r->said.len, 65536, 8, NULL, 0) : NULL;
            const char *status = lyn_obj_get_str(said, "status", "");
            if (!over) lyn_dev_reply(resp, 200, run_result(app, "running", NULL, NULL));
            else if (*status) lyn_dev_reply(resp, 200, run_result(app, status, lyn_obj_get(said, "durationMs"), strcmp(status, "ran") == 0 ? NULL : lyn_obj_get_str(said, "error", "")));
            else {
                char why[96];
                if (WIFSIGNALED(r->status)) snprintf(why, sizeof(why), "The task ended its process (signal %d)", WTERMSIG(r->status));
                else snprintf(why, sizeof(why), "The task ended its process (exit code %d)", WEXITSTATUS(r->status));
                lyn_dev_reply(resp, 200, run_result(app, "failed", NULL, why));
            }
            lyn_free(said);
            let_go(r);
        }
    }
    free(id);
    free(name);
}

/* ---------------- Sent Mail ---------------- */

static void api_mail(LynApp *app, LynHttpResponse *resp) {
    static const char *const SHOWN[] = {"id", "sentAt", "to", "recipients", "subject", "transport", "status", "error", NULL};
    char dir[PATH_MAX];
    LynVal *o = lyn_obj(), *list = lyn_arr(), *files = prune_mails(app);
    for (size_t i = 0; i < lyn_arr_len(files); i++) {
        LynVal *m = read_mail(app, lyn_as_str(lyn_arr_get(files, i), ""));
        if (!m) continue; /* one that can't be read is passed over */
        LynVal *row = lyn_obj();
        for (int k = 0; SHOWN[k]; k++) lyn_obj_set(row, SHOWN[k], lyn_clone(lyn_obj_get(m, SHOWN[k])));
        lyn_arr_push(list, row);
        lyn_free(m);
    }
    lyn_free(files);
    lyn_obj_set_str(o, "scope", folder(app, "", dir, sizeof(dir)) ? "shared" : "process");
    lyn_obj_set(o, "messages", list);
    lyn_dev_reply(resp, 200, o);
}

static void api_mail_message(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    char wrong[160] = "", *id = lyn_body_text(lyn_obj_get(rc->req, "query"), "id", wrong, sizeof(wrong));
    LynVal *files = NULL, *found = NULL;
    if (*wrong) lyn_studio_fail(app, resp, 422, wrong);
    else if (!*id) lyn_studio_fail(app, resp, 400, "An id is required");
    else {
        files = prune_mails(app);
        for (size_t i = 0; i < lyn_arr_len(files) && !found; i++) { /* the id is compared with the names there are, and never makes one */
            const char *name = lyn_as_str(lyn_arr_get(files, i), "");
            if (strlen(id) == strlen(name) - 5 && strncmp(name, id, strlen(id)) == 0) found = read_mail(app, name);
        }
        if (found) lyn_dev_reply(resp, 200, found); else lyn_studio_fail(app, resp, 404, "This mail is no longer kept");
    }
    lyn_free(files);
    free(id);
}

void lyn_studio_activity(LynApp *app, LynReqCtx *rc, const char *action, LynHttpResponse *resp) {
#define IS(x) (strcmp(action, (x)) == 0)
    if (IS("live")) api_live(app, resp);
    else if (IS("live/send")) api_live_send(app, rc, resp);
    else if (IS("schedules")) api_schedules(app, resp);
    else if (IS("schedules/run")) api_schedules_run(app, rc, resp);
    else if (IS("mail")) api_mail(app, resp);
    else if (IS("mail/message")) api_mail_message(app, rc, resp);
    else {
        clear_mails(app);
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_dev_reply(resp, 200, o);
    }
#undef IS
}
