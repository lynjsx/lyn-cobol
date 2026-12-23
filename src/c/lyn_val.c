#define _POSIX_C_SOURCE 200809L
#include "lyn_val.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libcob.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The shortest text that reads back as the same number */
static void lyn_double_text(double d, char *out, size_t cap) {
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(out, cap, "%.*g", digits, d);
        if (strtod(out, NULL) == d) return;
    }
}

/* ---------------- COBOL ABI C Wrappers (Thread-Safe + cob_call_params) ---------------- */

/* libcob keeps its call state in one place for the whole process, so only one thread at a time
 * may run COBOL. One recursive lock guards every way in: the library's own programs below, the
 * app's programs (lyn_cobrt_invoke) and the part of a request that runs the app. Recursive,
 * because COBOL calls back into C, which may call COBOL again. */
static pthread_mutex_t g_cobol_mu;
static pthread_once_t  g_cobol_once = PTHREAD_ONCE_INIT;

static void cobol_mu_init(void) {
    pthread_mutexattr_t at;
    pthread_mutexattr_init(&at);
    pthread_mutexattr_settype(&at, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_cobol_mu, &at);
    pthread_mutexattr_destroy(&at);
}

void lyn_cobol_lock(void) {
    pthread_once(&g_cobol_once, cobol_mu_init);
    pthread_mutex_lock(&g_cobol_mu);
}

void lyn_cobol_unlock(void) { pthread_mutex_unlock(&g_cobol_mu); }

/* A recursive lock refuses (EPERM) to be let go by a thread that doesn't hold it */
bool lyn_cobol_let_go(void) {
    pthread_once(&g_cobol_once, cobol_mu_init);
    return pthread_mutex_unlock(&g_cobol_mu) == 0;
}

static int cobol_enter(int nparams) {
    lyn_cobol_lock();
    cob_global *g = cob_get_global_ptr();
    int prev = g ? g->cob_call_params : 0;
    if (g) g->cob_call_params = nparams;
    return prev;
}

static void cobol_leave(int prev) {
    cob_global *g = cob_get_global_ptr();
    if (g) g->cob_call_params = prev;
    lyn_cobol_unlock();
}

static void trim_cob_fixed(const char *src, size_t src_len, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return;
    size_t end = src_len;
    while (end > 0 && (src[end - 1] == ' ' || src[end - 1] == '\0')) end--;
    size_t start = 0;
    while (start < end && src[start] == ' ') start++;
    size_t n = end - start;
    if (n >= dst_cap) n = dst_cap - 1;
    memcpy(dst, src + start, n);
    dst[n] = '\0';
}

void lyn_cob_version(char *buf, size_t cap) {
    char raw[64];
    memset(raw, ' ', sizeof(raw));
    int prev = cobol_enter(1);
    LYN__COBOL__VERSION(raw);
    cobol_leave(prev);
    trim_cob_fixed(raw, sizeof(raw), buf, cap);
}

void lyn_cob_fmt_money(int64_t cents, char *buf, size_t cap) {
    char raw[32];
    memset(raw, ' ', sizeof(raw));
    int64_t c = cents;
    int prev = cobol_enter(2);
    LYN__FMT__MONEY(&c, raw);
    cobol_leave(prev);
    trim_cob_fixed(raw, sizeof(raw), buf, cap);
}

/* ---------------- Plain checks ----------------
 * Simple byte checks run on every header, attribute and path of every request. They are C, look at
 * the whole value (no 512 or 1024 byte window) and need no lock. cobol/lyn-security.cob has the
 * same rules for COBOL programs; tests/run_all.c checks that the two agree. */

int lyn_html_needs_escape(const char *s, size_t len) {
    if (!s) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '<' || c == '>' || c == '&' || c == '"' || c == '\'') return 1;
    }
    return 0;
}

int lyn_has_crlf(const char *s, size_t len) {
    if (!s) return 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\r' || s[i] == '\n' || s[i] == '\0') return 1;
    }
    return 0;
}

int lyn_redirect_is_safe(const char *url, size_t len, int allow_external) {
    if (!url || len == 0) return 0;
    /* A browser drops tabs and newlines inside a URL ("/\t/evil.example" is "//evil.example")
     * and treats a backslash as a slash: no control character at all. */
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x20 || c == 0x7f) return 0;
    }
    if (url[0] == '/') return !(len >= 2 && (url[1] == '/' || url[1] == '\\'));
    if (!allow_external) return 0;
    return (len > 7 && lyn_strncasecmp(url, "http://", 7) == 0) ||
           (len > 8 && lyn_strncasecmp(url, "https://", 8) == 0);
}

int lyn_path_has_dotfile(const char *path, size_t len) {
    if (!path) return 0;
    bool at_seg = true;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/' || path[i] == '\\') { at_seg = true; continue; }
        if (at_seg && path[i] == '.') {
            bool well_known = len - i >= 11 && memcmp(path + i, ".well-known", 11) == 0 &&
                              (len - i == 11 || path[i + 11] == '/');
            if (!well_known) return 1;
        }
        at_seg = false;
    }
    return 0;
}

/* The same rules as COBOL programs, for apps that CALL them. They take a fixed window (1024 or 512
 * bytes) and answer "not allowed" for anything longer; the framework itself uses the C above. */
int lyn_cob_html_needs_escape(const char *s, size_t len) {
    if (!s || len == 0) return 0;
    if (len > 1024) return 1;
    char tmp[1024];
    memcpy(tmp, s, len);
    int32_t l = (int32_t)len, needs = 0;
    int prev = cobol_enter(3);
    LYN__HTML__ESCAPE__CHK(tmp, &l, &needs);
    cobol_leave(prev);
    return needs != 0;
}

int lyn_cob_check_crlf(const char *s, size_t len) {
    if (!s || len == 0) return 0;
    if (len > 1024) return 1;
    char tmp[1024];
    memcpy(tmp, s, len);
    int32_t l = (int32_t)len, has = 0;
    int prev = cobol_enter(3);
    LYN__CHECK__CRLF(tmp, &l, &has);
    cobol_leave(prev);
    return has != 0;
}

int lyn_cob_check_redirect(const char *url, size_t len, int allow_external) {
    if (!url || len == 0 || len > 512) return 0;
    char tmp[512];
    memcpy(tmp, url, len);
    int32_t l = (int32_t)len, ext = allow_external ? 1 : 0, safe = 0;
    int prev = cobol_enter(4);
    LYN__CHECK__REDIRECT(tmp, &l, &ext, &safe);
    cobol_leave(prev);
    return safe != 0;
}

int lyn_cob_check_dotfile(const char *path, size_t len) {
    if (!path || len == 0) return 0;
    if (len > 512) return 1;
    char tmp[512];
    memcpy(tmp, path, len);
    int32_t l = (int32_t)len, blocked = 0;
    int prev = cobol_enter(3);
    LYN__CHECK__DOTFILE(tmp, &l, &blocked);
    cobol_leave(prev);
    return blocked != 0;
}

void lyn_cob_amort_calc(double principal, double annual_rate_pct, int months,
                        double fee_pct, int is_flat, LynAmortResult *out) {
    memset(out, 0, sizeof(*out));
    int64_t p_cents = (int64_t)llround(principal * 100.0);
    int32_t r_bps   = (int32_t)llround(annual_rate_pct * 100.0);
    int32_t m       = months < 1 ? 1 : months;
    int32_t f_bps   = (int32_t)llround(fee_pct * 100.0);
    int32_t flat    = is_flat ? 1 : 0;
    char raw[256];
    memset(raw, ' ', sizeof(raw));
    int prev = cobol_enter(6);
    LYN__AMORT__CALC(&p_cents, &r_bps, &m, &f_bps, &flat, raw);
    cobol_leave(prev);
    char csv[257];
    trim_cob_fixed(raw, sizeof(raw), csv, sizeof(csv));
    sscanf(csv, "%lf,%lf,%lf,%lf,%lf",
           &out->processing_fee, &out->net_proceeds,
           &out->monthly_payment, &out->total_interest,
           &out->total_payable);
}

void lyn_cob_payroll_calc(double hours, double regular_cap, double hourly_rate,
                          LynPayrollResult *out) {
    memset(out, 0, sizeof(*out));
    int32_t hrs_x100 = (int32_t)llround(hours * 100.0);
    int32_t cap_x100 = (int32_t)llround(regular_cap * 100.0);
    int32_t rate_c   = (int32_t)llround(hourly_rate * 100.0);
    char raw[128];
    memset(raw, ' ', sizeof(raw));
    int prev = cobol_enter(4);
    LYN__PAYROLL__CALC(&hrs_x100, &cap_x100, &rate_c, raw);
    cobol_leave(prev);
    char csv[129];
    trim_cob_fixed(raw, sizeof(raw), csv, sizeof(csv));
    sscanf(csv, "%lf,%lf,%lf",
           &out->regular_pay, &out->overtime_pay, &out->total_pay);
}

/* ---------------- LynBuf ---------------- */

void lynbuf_init(LynBuf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void lynbuf_init_cap(LynBuf *b, size_t cap) {
    b->len = 0;
    b->cap = cap < 16 ? 16 : cap;
    b->data = (char *)malloc(b->cap);
    if (b->data) b->data[0] = '\0';
}

void lynbuf_free(LynBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void lynbuf_clear(LynBuf *b) {
    b->len = 0;
    if (b->data) b->data[0] = '\0';
}

void lynbuf_reserve(LynBuf *b, size_t extra) {
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    size_t ncap = b->cap ? b->cap : 64;
    while (ncap < need) ncap *= 2;
    char *p = (char *)realloc(b->data, ncap);
    if (!p) abort();
    b->data = p;
    b->cap = ncap;
}

void lynbuf_putc(LynBuf *b, char c) {
    lynbuf_reserve(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void lynbuf_append(LynBuf *b, const char *s, size_t len) {
    if (!s || (len == 0 && b->data)) return;
    lynbuf_reserve(b, len); /* also for "": then there is text, an empty one */
    memcpy(b->data + b->len, s, len);
    b->len += len;
    b->data[b->len] = '\0';
}

void lynbuf_puts(LynBuf *b, const char *s) {
    if (!s) return;
    lynbuf_append(b, s, strlen(s));
}

void lynbuf_appendf(LynBuf *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need > 0) {
        lynbuf_reserve(b, (size_t)need);
        vsnprintf(b->data + b->len, (size_t)need + 1, fmt, ap2);
        b->len += (size_t)need;
    }
    va_end(ap2);
}

char *lynbuf_steal(LynBuf *b) {
    if (!b->data) {
        char *empty = (char *)malloc(1);
        empty[0] = '\0';
        return empty;
    }
    char *p = b->data;
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
    return p;
}

/* ---------------- String Utils ---------------- */

char *lyn_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (!p) abort();
    memcpy(p, s, n + 1);
    return p;
}

char *lyn_strndup(const char *s, size_t n) {
    if (!s) return NULL;
    char *p = (char *)malloc(n + 1);
    if (!p) abort();
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

int lyn_strcasecmp(const char *a, const char *b) {
    if (!a && !b) return 0;
    if (!a) return -1;
    if (!b) return 1;
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int lyn_strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb || ca == 0) return ca - cb;
    }
    return 0;
}

char *lyn_trim_alloc(const char *s) {
    if (!s) return lyn_strdup("");
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    return lyn_strndup(s, n);
}

/* ---------------- LynVal ---------------- */

static LynVal *val_alloc(LynType t) {
    LynVal *v = (LynVal *)calloc(1, sizeof(LynVal));
    if (!v) abort();
    v->type = t;
    return v;
}

LynVal *lyn_null(void)           { return val_alloc(LYN_NULL); }
LynVal *lyn_bool(bool b)         { LynVal *v = val_alloc(LYN_BOOL); v->u.b = b; return v; }
LynVal *lyn_int(int64_t i)       { LynVal *v = val_alloc(LYN_INT); v->u.i = i; return v; }
LynVal *lyn_double(double d)     { LynVal *v = val_alloc(LYN_DOUBLE); v->u.d = d; return v; }
LynVal *lyn_arr(void)            { return val_alloc(LYN_ARR); }
LynVal *lyn_obj(void)            { return val_alloc(LYN_OBJ); }

LynVal *lyn_strn(const char *s, size_t len) {
    LynVal *v = val_alloc(LYN_STR);
    v->u.s.ptr = (char *)malloc(len + 1);
    if (!v->u.s.ptr) abort();
    if (s && len > 0) memcpy(v->u.s.ptr, s, len);
    v->u.s.ptr[len] = '\0';
    v->u.s.len = len;
    return v;
}

LynVal *lyn_str(const char *s) {
    if (!s) return lyn_strn("", 0);
    return lyn_strn(s, strlen(s));
}

void lyn_free(LynVal *v) {
    if (!v) return;
    switch (v->type) {
        case LYN_STR:
            free(v->u.s.ptr);
            break;
        case LYN_ARR:
            for (size_t i = 0; i < v->u.a.len; i++) lyn_free(v->u.a.items[i]);
            free(v->u.a.items);
            break;
        case LYN_OBJ:
            for (size_t i = 0; i < v->u.o.len; i++) {
                free(v->u.o.entries[i].key);
                lyn_free(v->u.o.entries[i].val);
            }
            free(v->u.o.entries);
            free(v->u.o.index);
            break;
        default:
            break;
    }
    free(v);
}

LynVal *lyn_clone(const LynVal *v) {
    if (!v) return lyn_null();
    switch (v->type) {
        case LYN_NULL:   return lyn_null();
        case LYN_BOOL:   return lyn_bool(v->u.b);
        case LYN_INT:    return lyn_int(v->u.i);
        case LYN_DOUBLE: return lyn_double(v->u.d);
        case LYN_STR:    return lyn_strn(v->u.s.ptr, v->u.s.len);
        case LYN_ARR: {
            LynVal *a = lyn_arr();
            for (size_t i = 0; i < v->u.a.len; i++) lyn_arr_push(a, lyn_clone(v->u.a.items[i]));
            return a;
        }
        case LYN_OBJ: {
            LynVal *o = lyn_obj();
            for (size_t i = 0; i < v->u.o.len; i++) {
                lyn_obj_set(o, v->u.o.entries[i].key, lyn_clone(v->u.o.entries[i].val));
            }
            return o;
        }
    }
    return lyn_null();
}

bool lyn_is_truthy(const LynVal *v) {
    if (!v) return false;
    switch (v->type) {
        case LYN_NULL:   return false;
        case LYN_BOOL:   return v->u.b;
        case LYN_INT:    return v->u.i != 0;
        case LYN_DOUBLE: return v->u.d != 0.0 && !isnan(v->u.d);
        case LYN_STR:    return v->u.s.len > 0 && strcmp(v->u.s.ptr, "0") != 0 && strcmp(v->u.s.ptr, "false") != 0;
        case LYN_ARR:    return v->u.a.len > 0;
        case LYN_OBJ:    return v->u.o.len > 0;
    }
    return false;
}

bool lyn_equal(const LynVal *a, const LynVal *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if ((a->type == LYN_INT || a->type == LYN_DOUBLE) &&
        (b->type == LYN_INT || b->type == LYN_DOUBLE)) {
        return lyn_to_double(a) == lyn_to_double(b);
    }
    if (a->type != b->type) return false;
    switch (a->type) {
        case LYN_NULL: return true;
        case LYN_BOOL: return a->u.b == b->u.b;
        case LYN_STR:  return a->u.s.len == b->u.s.len && memcmp(a->u.s.ptr, b->u.s.ptr, a->u.s.len) == 0;
        case LYN_ARR:
            if (a->u.a.len != b->u.a.len) return false;
            for (size_t i = 0; i < a->u.a.len; i++) {
                if (!lyn_equal(a->u.a.items[i], b->u.a.items[i])) return false;
            }
            return true;
        case LYN_OBJ:
            if (a->u.o.len != b->u.o.len) return false;
            for (size_t i = 0; i < a->u.o.len; i++) {
                LynVal *bv = lyn_obj_get(b, a->u.o.entries[i].key);
                if (!bv || !lyn_equal(a->u.o.entries[i].val, bv)) return false;
            }
            return true;
        default:
            return false;
    }
}

int64_t lyn_to_int(const LynVal *v) {
    if (!v) return 0;
    switch (v->type) {
        case LYN_INT:    return v->u.i;
        case LYN_DOUBLE: /* what no int64_t holds would be undefined */
            if (isnan(v->u.d)) return 0;
            return v->u.d >= 9223372036854775807.0 ? INT64_MAX : v->u.d <= -9223372036854775808.0 ? INT64_MIN : (int64_t)v->u.d;
        case LYN_BOOL:   return v->u.b ? 1 : 0;
        case LYN_STR:    return strtoll(v->u.s.ptr, NULL, 10);
        default:         return 0;
    }
}

double lyn_to_double(const LynVal *v) {
    if (!v) return 0.0;
    switch (v->type) {
        case LYN_DOUBLE: return v->u.d;
        case LYN_INT:    return (double)v->u.i;
        case LYN_BOOL:   return v->u.b ? 1.0 : 0.0;
        case LYN_STR:    return strtod(v->u.s.ptr, NULL);
        default:         return 0.0;
    }
}

char *lyn_to_cstr_alloc(const LynVal *v) {
    if (!v) return lyn_strdup("");
    char tmp[64];
    switch (v->type) {
        case LYN_NULL: return lyn_strdup("");
        case LYN_BOOL: return lyn_strdup(v->u.b ? "true" : "false");
        case LYN_INT:
            snprintf(tmp, sizeof(tmp), "%lld", (long long)v->u.i);
            return lyn_strdup(tmp);
        case LYN_DOUBLE:
            if (floor(v->u.d) == v->u.d && fabs(v->u.d) < 1e15) {
                snprintf(tmp, sizeof(tmp), "%.0f", v->u.d);
            } else {
                lyn_double_text(v->u.d, tmp, sizeof(tmp));
            }
            return lyn_strdup(tmp);
        case LYN_STR:
            return lyn_strndup(v->u.s.ptr, v->u.s.len);
        case LYN_ARR:
        case LYN_OBJ:
            return lyn_json_stringify(v);
    }
    return lyn_strdup("");
}

const char *lyn_as_str(const LynVal *v, const char *fallback) {
    if (v && v->type == LYN_STR) return v->u.s.ptr;
    return fallback;
}

int64_t lyn_as_int(const LynVal *v, int64_t fallback) {
    if (!v || v->type == LYN_NULL) return fallback;
    return lyn_to_int(v);
}

double lyn_as_double(const LynVal *v, double fallback) {
    if (!v || v->type == LYN_NULL) return fallback;
    return lyn_to_double(v);
}

bool lyn_as_bool(const LynVal *v, bool fallback) {
    if (!v || v->type == LYN_NULL) return fallback;
    return lyn_is_truthy(v);
}

/* ---------------- Array Ops ---------------- */

void lyn_arr_push(LynVal *arr, LynVal *item) {
    if (!arr || arr->type != LYN_ARR) { lyn_free(item); return; }
    if (arr->u.a.len >= arr->u.a.cap) {
        size_t ncap = arr->u.a.cap ? arr->u.a.cap * 2 : 8;
        arr->u.a.items = (LynVal **)realloc(arr->u.a.items, ncap * sizeof(LynVal *));
        arr->u.a.cap = ncap;
    }
    arr->u.a.items[arr->u.a.len++] = item ? item : lyn_null();
}

size_t lyn_arr_len(const LynVal *arr) {
    return (arr && arr->type == LYN_ARR) ? arr->u.a.len : 0;
}

LynVal *lyn_arr_get(const LynVal *arr, size_t idx) {
    if (!arr || arr->type != LYN_ARR || idx >= arr->u.a.len) return NULL;
    return arr->u.a.items[idx];
}

void lyn_arr_set(LynVal *arr, size_t idx, LynVal *item) {
    if (!arr || arr->type != LYN_ARR) { lyn_free(item); return; }
    while (arr->u.a.len <= idx) lyn_arr_push(arr, lyn_null());
    lyn_free(arr->u.a.items[idx]);
    arr->u.a.items[idx] = item ? item : lyn_null();
}

/* ---------------- Object Ops ---------------- */

/* SipHash-1-3 with a key of this process: nobody can send keys that all land on one place */
static uint64_t g_key[2];
static pthread_once_t g_key_once = PTHREAD_ONCE_INIT;
static void key_init(void) { lyn_random_bytes((uint8_t *)g_key, sizeof g_key); }

#define ROTL(x, n) (((x) << (n)) | ((x) >> (64 - (n))))
#define SIP_ROUND() do { v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32); v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2; \
                         v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0; v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32); } while (0)

static uint64_t key_hash(const char *s) {
    pthread_once(&g_key_once, key_init);
    uint64_t v0 = g_key[0] ^ 0x736f6d6570736575u, v1 = g_key[1] ^ 0x646f72616e646f6du, v2 = g_key[0] ^ 0x6c7967656e657261u, v3 = g_key[1] ^ 0x7465646279746573u;
    size_t len = strlen(s), left = len;
    for (;;) {
        uint64_t m = 0;
        size_t n = left < 8 ? left : 8;
        for (size_t i = 0; i < n; i++) m |= (uint64_t)(unsigned char)s[i] << (8 * i);
        if (n < 8) m |= (uint64_t)(len & 0xff) << 56;
        v3 ^= m; SIP_ROUND(); v0 ^= m;
        if (n < 8) break;
        s += 8; left -= 8;
    }
    v2 ^= 0xff;
    SIP_ROUND(); SIP_ROUND(); SIP_ROUND();
    return v0 ^ v1 ^ v2 ^ v3;
}

/* The index has two places for each entry there is room for; cap is a power of 2 */
static void index_add(LynVal *obj, size_t at) {
    size_t mask = obj->u.o.cap * 2 - 1, i = (size_t)key_hash(obj->u.o.entries[at].key) & mask;
    while (obj->u.o.index[i]) i = (i + 1) & mask;
    obj->u.o.index[i] = (uint32_t)at + 1;
}

static void index_make(LynVal *obj) {
    free(obj->u.o.index);
    obj->u.o.index = (uint32_t *)calloc(obj->u.o.cap * 2, sizeof(uint32_t));
    if (!obj->u.o.index) abort();
    for (size_t i = 0; i < obj->u.o.len; i++) index_add(obj, i);
}

#define NOT_THERE ((size_t)-1)
static size_t obj_find(const LynVal *obj, const char *key) {
    if (obj->u.o.index) {
        size_t mask = obj->u.o.cap * 2 - 1;
        for (size_t i = (size_t)key_hash(key) & mask; obj->u.o.index[i]; i = (i + 1) & mask) {
            if (strcmp(obj->u.o.entries[obj->u.o.index[i] - 1].key, key) == 0) return obj->u.o.index[i] - 1;
        }
        return NOT_THERE;
    }
    for (size_t i = 0; i < obj->u.o.len; i++) if (strcmp(obj->u.o.entries[i].key, key) == 0) return i;
    return NOT_THERE;
}

void lyn_obj_set(LynVal *obj, const char *key, LynVal *val) {
    if (!obj || obj->type != LYN_OBJ || !key) { lyn_free(val); return; }
    if (obj->u.o.len >= 16 && !obj->u.o.index) index_make(obj); /* only here, never while reading: others may read it, too */
    size_t at = obj_find(obj, key);
    if (at != NOT_THERE) {
        lyn_free(obj->u.o.entries[at].val);
        obj->u.o.entries[at].val = val ? val : lyn_null();
        return;
    }
    if (obj->u.o.len >= obj->u.o.cap) {
        size_t ncap = obj->u.o.cap ? obj->u.o.cap * 2 : 8;
        LynKV *more = (LynKV *)realloc(obj->u.o.entries, ncap * sizeof(LynKV));
        if (!more) abort();
        obj->u.o.entries = more;
        obj->u.o.cap = ncap;
        if (obj->u.o.index) index_make(obj);
    }
    obj->u.o.entries[obj->u.o.len].key = lyn_strdup(key);
    obj->u.o.entries[obj->u.o.len].val = val ? val : lyn_null();
    if (obj->u.o.index) index_add(obj, obj->u.o.len);
    obj->u.o.len++;
}

void lyn_obj_set_str(LynVal *obj, const char *key, const char *s) { lyn_obj_set(obj, key, lyn_str(s)); }
void lyn_obj_set_int(LynVal *obj, const char *key, int64_t i)     { lyn_obj_set(obj, key, lyn_int(i)); }
void lyn_obj_set_double(LynVal *obj, const char *key, double d)   { lyn_obj_set(obj, key, lyn_double(d)); }
void lyn_obj_set_bool(LynVal *obj, const char *key, bool b)       { lyn_obj_set(obj, key, lyn_bool(b)); }

LynVal *lyn_obj_get(const LynVal *obj, const char *key) {
    if (!obj || obj->type != LYN_OBJ || !key) return NULL;
    size_t at = obj_find(obj, key);
    return at == NOT_THERE ? NULL : obj->u.o.entries[at].val;
}

bool lyn_obj_has(const LynVal *obj, const char *key) {
    return lyn_obj_get(obj, key) != NULL;
}

bool lyn_obj_del(LynVal *obj, const char *key) {
    if (!obj || obj->type != LYN_OBJ || !key) return false;
    size_t at = obj_find(obj, key);
    if (at == NOT_THERE) return false;
    free(obj->u.o.entries[at].key);
    lyn_free(obj->u.o.entries[at].val);
    memmove(&obj->u.o.entries[at], &obj->u.o.entries[at + 1], (obj->u.o.len - at - 1) * sizeof(LynKV));
    obj->u.o.len--;
    free(obj->u.o.index); /* the places have moved; the next lyn_obj_set makes it anew */
    obj->u.o.index = NULL;
    return true;
}

const char *lyn_obj_get_str(const LynVal *obj, const char *key, const char *fallback) {
    return lyn_as_str(lyn_obj_get(obj, key), fallback);
}
int64_t lyn_obj_get_int(const LynVal *obj, const char *key, int64_t fallback) {
    return lyn_as_int(lyn_obj_get(obj, key), fallback);
}
double lyn_obj_get_double(const LynVal *obj, const char *key, double fallback) {
    return lyn_as_double(lyn_obj_get(obj, key), fallback);
}
bool lyn_obj_get_bool(const LynVal *obj, const char *key, bool fallback) {
    return lyn_as_bool(lyn_obj_get(obj, key), fallback);
}

void lyn_obj_merge(LynVal *dst, const LynVal *src) {
    if (!dst || dst->type != LYN_OBJ || !src || src->type != LYN_OBJ) return;
    for (size_t i = 0; i < src->u.o.len; i++) {
        lyn_obj_set(dst, src->u.o.entries[i].key, lyn_clone(src->u.o.entries[i].val));
    }
}

/* ---------------- Strict RFC 8259 JSON Parser (H-06 Depth 64 & 1 MB) ---------------- */

typedef struct {
    const char *src;
    size_t      len;
    size_t      pos;
    int         max_depth;
    char       *err;
    size_t      err_cap;
} JsonParser;

static void jerr(JsonParser *p, const char *msg) {
    if (p->err && p->err_cap > 0 && p->err[0] == '\0') {
        snprintf(p->err, p->err_cap, "%s at byte %zu", msg, p->pos);
    }
}

static void jskip(JsonParser *p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
        else break;
    }
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void append_utf8(LynBuf *b, uint32_t cp) {
    if (cp < 0x80) {
        lynbuf_putc(b, (char)cp);
    } else if (cp < 0x800) {
        lynbuf_putc(b, (char)(0xC0 | (cp >> 6)));
        lynbuf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        lynbuf_putc(b, (char)(0xE0 | (cp >> 12)));
        lynbuf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        lynbuf_putc(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        lynbuf_putc(b, (char)(0xF0 | (cp >> 18)));
        lynbuf_putc(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        lynbuf_putc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        lynbuf_putc(b, (char)(0x80 | (cp & 0x3F)));
    }
}

static char *jparse_string_raw(JsonParser *p, size_t *out_len) {
    if (p->pos >= p->len || p->src[p->pos] != '"') { jerr(p, "expected '\"'"); return NULL; }
    p->pos++;
    LynBuf b;
    lynbuf_init(&b);
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];
        if (c == '"') {
            *out_len = b.len;
            return lynbuf_steal(&b);
        }
        if (c < 0x20) {
            lynbuf_free(&b);
            jerr(p, "unescaped control character in JSON string");
            return NULL;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { lynbuf_free(&b); jerr(p, "unterminated escape"); return NULL; }
            char e = p->src[p->pos++];
            switch (e) {
                case '"':  lynbuf_putc(&b, '"'); break;
                case '\\': lynbuf_putc(&b, '\\'); break;
                case '/':  lynbuf_putc(&b, '/'); break;
                case 'b':  lynbuf_putc(&b, '\b'); break;
                case 'f':  lynbuf_putc(&b, '\f'); break;
                case 'n':  lynbuf_putc(&b, '\n'); break;
                case 'r':  lynbuf_putc(&b, '\r'); break;
                case 't':  lynbuf_putc(&b, '\t'); break;
                case 'u': {
                    if (p->pos + 4 > p->len) { lynbuf_free(&b); jerr(p, "bad \\u escape"); return NULL; }
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; i++) {
                        int hv = hex_val(p->src[p->pos++]);
                        if (hv < 0) { lynbuf_free(&b); jerr(p, "bad hex in \\u"); return NULL; }
                        cp = (cp << 4) | (uint32_t)hv;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && p->pos + 6 <= p->len &&
                        p->src[p->pos] == '\\' && p->src[p->pos + 1] == 'u') {
                        uint32_t lo = 0;
                        bool ok = true;
                        for (int i = 0; i < 4; i++) {
                            int hv = hex_val(p->src[p->pos + 2 + i]);
                            if (hv < 0) { ok = false; break; }
                            lo = (lo << 4) | (uint32_t)hv;
                        }
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            p->pos += 6;
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                        }
                    }
                    if (cp >= 0xD800 && cp <= 0xDFFF) { lynbuf_free(&b); jerr(p, "half a surrogate pair"); return NULL; } /* no character, so no UTF-8 */
                    append_utf8(&b, cp);
                    break;
                }
                default:
                    lynbuf_free(&b);
                    jerr(p, "invalid escape sequence");
                    return NULL;
            }
        } else {
            lynbuf_putc(&b, (char)c);
        }
    }
    lynbuf_free(&b);
    jerr(p, "unterminated string");
    return NULL;
}

static LynVal *jparse_value(JsonParser *p, int depth);

static LynVal *jparse_value(JsonParser *p, int depth) {
    if (depth > p->max_depth) {
        jerr(p, "JSON nesting depth exceeded");
        return NULL;
    }
    jskip(p);
    if (p->pos >= p->len) { jerr(p, "unexpected end of JSON"); return NULL; }
    char c = p->src[p->pos];
    if (c == 'n') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "null", 4) == 0) {
            p->pos += 4;
            return lyn_null();
        }
        jerr(p, "invalid literal"); return NULL;
    }
    if (c == 't') {
        if (p->pos + 4 <= p->len && memcmp(p->src + p->pos, "true", 4) == 0) {
            p->pos += 4;
            return lyn_bool(true);
        }
        jerr(p, "invalid literal"); return NULL;
    }
    if (c == 'f') {
        if (p->pos + 5 <= p->len && memcmp(p->src + p->pos, "false", 5) == 0) {
            p->pos += 5;
            return lyn_bool(false);
        }
        jerr(p, "invalid literal"); return NULL;
    }
    if (c == '"') {
        size_t slen = 0;
        char *s = jparse_string_raw(p, &slen);
        if (!s) return NULL;
        LynVal *v = val_alloc(LYN_STR);
        v->u.s.ptr = s;
        v->u.s.len = slen;
        return v;
    }
    if (c == '[') {
        p->pos++;
        LynVal *arr = lyn_arr();
        jskip(p);
        if (p->pos < p->len && p->src[p->pos] == ']') { p->pos++; return arr; }
        for (;;) {
            LynVal *el = jparse_value(p, depth + 1);
            if (!el) { lyn_free(arr); return NULL; }
            lyn_arr_push(arr, el);
            jskip(p);
            if (p->pos >= p->len) { lyn_free(arr); jerr(p, "unterminated array"); return NULL; }
            if (p->src[p->pos] == ']') { p->pos++; return arr; }
            if (p->src[p->pos] != ',') { lyn_free(arr); jerr(p, "expected ',' or ']'"); return NULL; }
            p->pos++;
        }
    }
    if (c == '{') {
        p->pos++;
        LynVal *obj = lyn_obj();
        jskip(p);
        if (p->pos < p->len && p->src[p->pos] == '}') { p->pos++; return obj; }
        for (;;) {
            jskip(p);
            size_t klen = 0;
            char *k = jparse_string_raw(p, &klen);
            if (!k) { lyn_free(obj); return NULL; }
            jskip(p);
            if (p->pos >= p->len || p->src[p->pos] != ':') {
                free(k); lyn_free(obj); jerr(p, "expected ':'"); return NULL;
            }
            p->pos++;
            LynVal *val = jparse_value(p, depth + 1);
            if (!val) { free(k); lyn_free(obj); return NULL; }
            lyn_obj_set(obj, k, val);
            free(k);
            jskip(p);
            if (p->pos >= p->len) { lyn_free(obj); jerr(p, "unterminated object"); return NULL; }
            if (p->src[p->pos] == '}') { p->pos++; return obj; }
            if (p->src[p->pos] != ',') { lyn_free(obj); jerr(p, "expected ',' or '}'"); return NULL; }
            p->pos++;
        }
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t start = p->pos;
        bool is_float = false;
        if (p->src[p->pos] == '-') p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) {
            jerr(p, "invalid number"); return NULL;
        }
        if (p->src[p->pos] == '0') {
            p->pos++;
        } else {
            while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
        }
        if (p->pos < p->len && p->src[p->pos] == '.') {
            is_float = true;
            p->pos++;
            if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) {
                jerr(p, "invalid fractional number"); return NULL;
            }
            while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
        }
        if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
            is_float = true;
            p->pos++;
            if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) p->pos++;
            if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) {
                jerr(p, "invalid exponent"); return NULL;
            }
            while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
        }
        char *num = lyn_strndup(p->src + start, p->pos - start);
        LynVal *res = NULL;
        if (is_float) {
            res = lyn_double(strtod(num, NULL));
        } else {
            errno = 0;
            long long iv = strtoll(num, NULL, 10);
            if (errno == ERANGE) res = lyn_double(strtod(num, NULL));
            else res = lyn_int((int64_t)iv);
        }
        free(num);
        return res;
    }
    jerr(p, "unexpected token in JSON");
    return NULL;
}

LynVal *lyn_json_parse_ex(const char *json, size_t len, size_t max_bytes,
                          int max_depth, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!json) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "null JSON input");
        return NULL;
    }
    if (max_bytes > 0 && len > max_bytes) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "JSON payload exceeds maximum size (%zu bytes)", max_bytes);
        return NULL;
    }
    JsonParser p = { json, len, 0, max_depth > 0 ? max_depth : LYN_JSON_MAX_DEPTH, err_buf, err_cap };
    LynVal *v = jparse_value(&p, 0);
    if (!v) return NULL;
    jskip(&p);
    if (p.pos != p.len) {
        jerr(&p, "trailing garbage after JSON");
        lyn_free(v);
        return NULL;
    }
    return v;
}

LynVal *lyn_json_parse(const char *json, char *err_buf, size_t err_cap) {
    return lyn_json_parse_ex(json, json ? strlen(json) : 0, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, err_buf, err_cap);
}

/* The length of the UTF-8 sequence at s (1..4), or 0 when the bytes there aren't one */
static size_t utf8_len(const unsigned char *s, size_t n) {
    unsigned char c = s[0];
    size_t k = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    if (!k || k > n) return 0;
    unsigned char lo = 0x80, hi = 0xBF; /* no overlong forms, no surrogates, nothing above U+10FFFF */
    if (c == 0xE0) lo = 0xA0;
    else if (c == 0xED) hi = 0x9F;
    else if (c == 0xF0) lo = 0x90;
    else if (c == 0xF4) hi = 0x8F;
    if (s[1] < lo || s[1] > hi) return 0;
    for (size_t i = 2; i < k; i++)
        if (s[i] < 0x80 || s[i] > 0xBF) return 0;
    return k;
}

/* Bytes that aren't UTF-8 (a field cut in the middle of a character, Latin-1 text in the database)
 * become U+FFFD, so that the answer is always valid JSON */
static void json_write_str(const char *s, size_t len, LynBuf *out, bool html_safe) {
    lynbuf_putc(out, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"':  lynbuf_puts(out, "\\\""); break;
            case '\\': lynbuf_puts(out, "\\\\"); break;
            case '\b': lynbuf_puts(out, "\\b"); break;
            case '\f': lynbuf_puts(out, "\\f"); break;
            case '\n': lynbuf_puts(out, "\\n"); break;
            case '\r': lynbuf_puts(out, "\\r"); break;
            case '\t': lynbuf_puts(out, "\\t"); break;
            case '<':  lynbuf_puts(out, html_safe ? "\\u003c" : "<"); break;
            case '>':  lynbuf_puts(out, html_safe ? "\\u003e" : ">"); break;
            case '&':  lynbuf_puts(out, html_safe ? "\\u0026" : "&"); break;
            default:
                if (c < 0x20) {
                    lynbuf_appendf(out, "\\u%04x", (unsigned)c);
                } else if (c < 0x80) {
                    lynbuf_putc(out, (char)c);
                } else {
                    size_t k = utf8_len((const unsigned char *)s + i, len - i);
                    if (k) { lynbuf_append(out, s + i, k); i += k - 1; }
                    else lynbuf_puts(out, "\\ufffd");
                }
        }
    }
    lynbuf_putc(out, '"');
}

void lyn_json_write(const LynVal *v, LynBuf *out, bool html_safe) {
    if (!v || v->type == LYN_NULL) { lynbuf_puts(out, "null"); return; }
    switch (v->type) {
        case LYN_BOOL:
            lynbuf_puts(out, v->u.b ? "true" : "false");
            break;
        case LYN_INT:
            lynbuf_appendf(out, "%lld", (long long)v->u.i);
            break;
        case LYN_DOUBLE:
            if (isnan(v->u.d) || isinf(v->u.d)) lynbuf_puts(out, "null");
            else { char t[40]; lyn_double_text(v->u.d, t, sizeof(t)); lynbuf_puts(out, t); }
            break;
        case LYN_STR:
            json_write_str(v->u.s.ptr, v->u.s.len, out, html_safe);
            break;
        case LYN_ARR:
            lynbuf_putc(out, '[');
            for (size_t i = 0; i < v->u.a.len; i++) {
                if (i > 0) lynbuf_putc(out, ',');
                lyn_json_write(v->u.a.items[i], out, html_safe);
            }
            lynbuf_putc(out, ']');
            break;
        case LYN_OBJ:
            lynbuf_putc(out, '{');
            for (size_t i = 0; i < v->u.o.len; i++) {
                if (i > 0) lynbuf_putc(out, ',');
                json_write_str(v->u.o.entries[i].key, strlen(v->u.o.entries[i].key), out, html_safe);
                lynbuf_putc(out, ':');
                lyn_json_write(v->u.o.entries[i].val, out, html_safe);
            }
            lynbuf_putc(out, '}');
            break;
        default:
            lynbuf_puts(out, "null");
    }
}

char *lyn_json_stringify(const LynVal *v) {
    LynBuf b;
    lynbuf_init(&b);
    lyn_json_write(v, &b, false);
    return lynbuf_steal(&b);
}

char *lyn_json_stringify_safe(const LynVal *v) {
    LynBuf b;
    lynbuf_init(&b);
    lyn_json_write(v, &b, true);
    return lynbuf_steal(&b);
}

/* ---------------- URL / Query / Cookie / File Helpers ---------------- */

static char *url_decode(const char *s, size_t len, bool plus_is_space) {
    LynBuf b;
    lynbuf_init_cap(&b, len + 1);
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '+' && plus_is_space) {
            lynbuf_putc(&b, ' ');
        } else if (s[i] == '%' && i + 2 < len) {
            int h1 = hex_val(s[i + 1]);
            int h2 = hex_val(s[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                lynbuf_putc(&b, (char)((h1 << 4) | h2));
                i += 2;
            } else {
                lynbuf_putc(&b, '%');
            }
        } else {
            lynbuf_putc(&b, s[i]);
        }
    }
    return lynbuf_steal(&b);
}

/* Query strings and form bodies: "+" is a space. */
char *lyn_url_decode(const char *s, size_t len) { return url_decode(s, len, true); }

/* The path of a URL: "+" is a plus. */
char *lyn_path_decode(const char *s, size_t len) { return url_decode(s, len, false); }

char *lyn_url_encode(const char *s, size_t len) {
    static const char hex[] = "0123456789ABCDEF";
    LynBuf b;
    lynbuf_init_cap(&b, len * 3 + 1);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            lynbuf_putc(&b, (char)c);
        } else {
            lynbuf_putc(&b, '%');
            lynbuf_putc(&b, hex[c >> 4]);
            lynbuf_putc(&b, hex[c & 0xF]);
        }
    }
    return lynbuf_steal(&b);
}

LynVal *lyn_parse_query(const char *qs) {
    LynVal *obj = lyn_obj();
    if (!qs || !*qs) return obj;
    if (*qs == '?') qs++;
    const char *p = qs;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        if (seg_len > 0) {
            const char *eq = (const char *)memchr(p, '=', seg_len);
            if (eq) {
                char *k = lyn_url_decode(p, (size_t)(eq - p));
                char *v = lyn_url_decode(eq + 1, seg_len - (size_t)(eq - p) - 1);
                lyn_obj_set_str(obj, k, v);
                free(k); free(v);
            } else {
                char *k = lyn_url_decode(p, seg_len);
                lyn_obj_set_str(obj, k, "");
                free(k);
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
    return obj;
}

LynVal *lyn_parse_cookies(const char *hdr) {
    LynVal *obj = lyn_obj();
    if (!hdr || !*hdr) return obj;
    const char *p = hdr;
    while (*p) {
        while (*p == ' ' || *p == ';' || *p == '\t') p++;
        if (!*p) break;
        const char *semi = strchr(p, ';');
        size_t seg_len = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = (const char *)memchr(p, '=', seg_len);
        if (eq && eq > p) {
            char *k = lyn_strndup(p, (size_t)(eq - p));
            char *kt = lyn_trim_alloc(k);
            char *v = lyn_strndup(eq + 1, seg_len - (size_t)(eq - p) - 1);
            char *vt = lyn_trim_alloc(v);
            lyn_obj_set_str(obj, kt, vt);
            free(k); free(kt); free(v); free(vt);
        }
        if (!semi) break;
        p = semi + 1;
    }
    return obj;
}

char *lyn_read_file_alloc(const char *path, size_t *out_len) {
    if (out_len) *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    bool failed = ferror(f) != 0; /* a folder (macOS opens it), a disk that fails: not an empty file, nor half of one */
    fclose(f);
    if (failed) { free(buf); return NULL; }
    if (out_len) *out_len = n;
    return buf;
}

bool lyn_mkdir_p(const char *dir) {
    if (!dir || !*dir) return false;
    char *tmp = lyn_strdup(dir);
    size_t len = strlen(tmp);
    if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return false; }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) { free(tmp); return false; }
    free(tmp);
    return true;
}

bool lyn_write_file_atomic(const char *path, const void *data, size_t len, int mode) {
    if (!path) return false;
    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        char *dir = lyn_strndup(path, (size_t)(slash - path));
        lyn_mkdir_p(dir);
        free(dir);
    }
    /* a name of its own: two threads may write the same file */
    static atomic_uint counter;
    size_t cap = strlen(path) + 40;
    char *tmppath = (char *)malloc(cap);
    snprintf(tmppath, cap, "%s.tmp.%d.%u", path, (int)getpid(), atomic_fetch_add(&counter, 1));
    int fd = open(tmppath, O_WRONLY | O_CREAT | O_EXCL, mode > 0 ? (mode_t)mode : 0644);
    if (fd < 0) { free(tmppath); return false; }
    const uint8_t *p = (const uint8_t *)data;
    size_t rem = len;
    while (rem > 0) {
        ssize_t w = write(fd, p, rem);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { close(fd); unlink(tmppath); free(tmppath); return false; }
        p += w;
        rem -= (size_t)w;
    }
    bool ok = close(fd) == 0;
    if (mode > 0) chmod(tmppath, (mode_t)mode);
    ok = ok && rename(tmppath, path) == 0;
    if (!ok) unlink(tmppath);
    free(tmppath);
    return ok;
}
