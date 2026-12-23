#define _POSIX_C_SOURCE 200809L
#include "lyn_markup.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"
#include "lyn_crypto.h"
#include "lyn_module.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= Numbers ================= */

/* The digits that count and the power of ten of the first: 0.0125 -> "125", -2. Halves go up. */
static int digits_of(double v, int n, char *out) {
    char t[128];
    snprintf(t, sizeof(t), "%.70e", fabs(v));
    char *e = strchr(t, 'e');
    int exp = atoi(e + 1), k = 0;
    char d[80];
    for (char *p = t; p < e; p++) if (*p != '.' && *p != ',') d[k++] = *p;
    bool up = d[n] >= '5';
    memcpy(out, d, (size_t)n);
    out[n] = '\0';
    for (int i = n - 1; up && i >= 0; i--) {
        if (out[i] == '9') { out[i] = '0'; if (i == 0) { memmove(out + 1, out, (size_t)n - 1); out[0] = '1'; exp++; } }
        else { out[i]++; up = false; }
    }
    return exp;
}

double lyn_precise(double v, int digits) {
    if (!isfinite(v) || v == 0) return 0;
    char d[80], t[100];
    int exp = digits_of(v, digits, d);
    snprintf(t, sizeof(t), "%s%c.%se%d", v < 0 ? "-" : "", d[0], d + 1, exp);
    return strtod(t, NULL);
}

void lyn_number_text(double v, char out[40]) {
    if (!isfinite(v) || v == 0) { strcpy(out, "0"); return; }
    if (v == floor(v) && fabs(v) < 9007199254740992.0) { snprintf(out, 40, "%.0f", v); return; }
    char d[80];
    int exp = 0, n;
    for (n = 1; n <= 17; n++) { /* the fewest digits that give the same number again */
        char t[100];
        if (n < 17 && n > 1 && n < 15) { /* most numbers have few digits or many */
            snprintf(t, sizeof(t), "%.*e", n - 1, fabs(v));
            if (strtod(t, NULL) != fabs(v)) continue;
        }
        exp = digits_of(v, n, d);
        snprintf(t, sizeof(t), "%c.%se%d", d[0], d + 1, exp);
        if (strtod(t, NULL) == fabs(v)) break;
    }
    if (n > 17) n = 17;
    while (n > 1 && d[n - 1] == '0') n--;
    d[n] = '\0';
    char *o = out;
    if (v < 0) *o++ = '-';
    if (exp >= 0 && exp < 21) {
        int i = 0;
        for (; i <= exp; i++) *o++ = i < n ? d[i] : '0';
        if (i < n) { *o++ = '.'; while (i < n) *o++ = d[i++]; }
        *o = '\0';
    } else if (exp < 0 && exp >= -7) {
        *o++ = '0'; *o++ = '.';
        for (int i = -1; i > exp; i--) *o++ = '0';
        strcpy(o, d);
    } else {
        *o++ = d[0];
        if (n > 1) { *o++ = '.'; strcpy(o, d + 1); o += n - 1; }
        snprintf(o, 8, "e%c%d", exp < 0 ? '-' : '+', abs(exp));
    }
}

/* ================= Values ================= */

static bool is_num(const LynVal *v) { return v && (v->type == LYN_INT || v->type == LYN_DOUBLE); }
static bool is_str(const LynVal *v) { return v && v->type == LYN_STR; }
static bool is_nul(const LynVal *v) { return !v || v->type == LYN_NULL; }
static bool is_obj(const LynVal *v) { return v && (v->type == LYN_ARR || v->type == LYN_OBJ); }
static double dbl(const LynVal *v) { return v->type == LYN_INT ? (double)v->u.i : v->u.d; }

bool lyn_holds(const LynVal *v) {
    if (is_nul(v)) return false;
    switch (v->type) {
        case LYN_BOOL: return v->u.b;
        case LYN_INT: return v->u.i != 0;
        case LYN_DOUBLE: return v->u.d != 0 && !isnan(v->u.d);
        case LYN_STR: return strcmp(v->u.s.ptr, "0") != 0 && strspn(v->u.s.ptr, " ") < v->u.s.len;
        case LYN_ARR: return v->u.a.len > 0;
        case LYN_OBJ: return v->u.o.len > 0;
        default: return false;
    }
}

char *lyn_text_of(const LynVal *v) {
    char t[40];
    if (is_nul(v)) return lyn_strdup("");
    switch (v->type) {
        case LYN_BOOL: return lyn_strdup(v->u.b ? "1" : "");
        case LYN_INT: snprintf(t, sizeof(t), "%lld", (long long)v->u.i); return lyn_strdup(t);
        case LYN_DOUBLE: lyn_number_text(v->u.d == floor(v->u.d) && fabs(v->u.d) < 9007199254740992.0 ? v->u.d : lyn_precise(v->u.d, 14), t); return lyn_strdup(t);
        case LYN_STR: return lyn_strndup(v->u.s.ptr, v->u.s.len);
        default: return lyn_json_stringify(v);
    }
}

/* [+-]digits[.digits] at the start of s; *end behind it, or NULL when there is none */
static double number_at(const char *s, const char **end) {
    s += strspn(s, " \t\n\r\v\f");
    const char *p = s + (*s == '+' || *s == '-'), *d = p;
    size_t a = strspn(p, "0123456789"), b = 0;
    p += a;
    if (*p == '.') { b = strspn(p + 1, "0123456789"); if (a || b) p += b + 1; }
    if (!a && !b) { *end = NULL; return 0; }
    *end = p;
    char t[64], *big = NULL;
    size_t n = (size_t)(p - d);
    char *w = n < sizeof(t) ? t : (big = malloc(n + 1));
    memcpy(w, d, n);
    w[n] = '\0';
    double v = strtod(w, NULL);
    free(big);
    return *s == '-' ? 0 - v : v;
}

double lyn_number_of(const LynVal *v) {
    const char *e;
    if (is_nul(v)) return 0;
    if (is_num(v)) return isfinite(dbl(v)) ? dbl(v) : 0;
    if (v->type == LYN_BOOL) return v->u.b ? 1 : 0;
    return is_str(v) ? number_at(v->u.s.ptr, &e) : 0;
}

static bool numeric(const char *s) {
    const char *e;
    number_at(s, &e);
    return e && e[strspn(e, " \t\n\r\v\f")] == '\0';
}

static size_t rlen(const LynVal *s) { size_t n = s->u.s.len; while (n && s->u.s.ptr[n - 1] == ' ') n--; return n; }
static int order_n(const char *a, size_t al, const char *b, size_t bl) {
    int c = memcmp(a, b, al < bl ? al : bl);
    return c ? c : al < bl ? -1 : al > bl;
}

static bool equal(const LynVal *p, const LynVal *q) {
    if (is_nul(p) && is_nul(q)) return true;
    if ((p && p->type == LYN_BOOL) || (q && q->type == LYN_BOOL)) return lyn_holds(p) == lyn_holds(q);
    if (is_nul(p)) return is_str(q) && rlen(q) == 0;
    if (is_nul(q)) return is_str(p) && rlen(p) == 0;
    if (is_obj(p) || is_obj(q)) {
        if (!is_obj(p) || !is_obj(q)) return false;
        char *a = lyn_json_stringify(p), *b = lyn_json_stringify(q);
        bool same = strcmp(a, b) == 0;
        free(a); free(b);
        return same;
    }
    if (is_str(p) && is_str(q)) return order_n(p->u.s.ptr, rlen(p), q->u.s.ptr, rlen(q)) == 0;
    if (is_num(p) && is_num(q)) return p->type == LYN_INT && q->type == LYN_INT ? p->u.i == q->u.i : dbl(p) == dbl(q);
    const LynVal *n = is_num(p) ? p : q, *w = is_num(p) ? q : p;
    if (numeric(w->u.s.ptr)) return dbl(n) == lyn_number_of(w);
    char *s = lyn_text_of(n);
    bool same = order_n(s, strlen(s), w->u.s.ptr, rlen(w)) == 0;
    free(s);
    return same;
}

static double compare(const LynVal *p, const LynVal *q) {
    if (is_obj(p) || is_obj(q)) return 0;
    bool ps = is_str(p), qs = is_str(q);
    if ((ps && (qs || is_nul(q))) || (qs && is_nul(p)) || (ps && !numeric(p->u.s.ptr)) || (qs && !numeric(q->u.s.ptr))) {
        char *a = lyn_text_of(p), *b = lyn_text_of(q);
        size_t al = strlen(a), bl = strlen(b);
        while (al && a[al - 1] == ' ') al--;
        while (bl && b[bl - 1] == ' ') bl--;
        int c = order_n(a, al, b, bl);
        free(a); free(b);
        return c;
    }
    return lyn_number_of(p) - lyn_number_of(q);
}

/* n decimals, a half goes away from zero */
static void fixed(double v, double n, char *out, size_t cap) {
    int dec = n > 9 ? 9 : n < 0 ? 0 : (int)n;
    char d[64], t[80];
    double r = floor(lyn_precise(fabs(v) * pow(10, dec), 15) + 0.5);
    lyn_number_text(r, d);
    if (strchr(d, 'e')) { lyn_number_text(lyn_precise(v, 14), d); snprintf(out, cap, "%s", d); return; }
    size_t l = strlen(d);
    while (l <= (size_t)dec) { memmove(d + 1, d, l + 1); d[0] = '0'; l++; }
    if (dec) snprintf(t, sizeof(t), "%.*s.%s", (int)(l - (size_t)dec), d, d + l - dec);
    else snprintf(t, sizeof(t), "%s", d);
    snprintf(out, cap, "%s%s", v < 0 && strpbrk(t, "123456789") ? "-" : "", t);
}

static void commas(const char *in, LynBuf *b) {
    if (*in == '-') lynbuf_putc(b, *in++);
    size_t n = strspn(in, "0123456789");
    for (size_t i = 0; i < n; i++) { if (i && (n - i) % 3 == 0) lynbuf_putc(b, ','); lynbuf_putc(b, in[i]); }
    lynbuf_puts(b, in + n);
}

/* ================= One run through a view ================= */

typedef struct Local { const char *name; const LynVal *val; struct Local *up; } Local;

typedef struct {
    LynReqCtx    *rc;
    const LynVal *vars;
    const LynVal *choices;
    const char   *children;
    LynVal      **made;      /* values that live until the end */
    size_t        nmade, cmade;
    LynVal      **lists;     /* lists whose items belong to something else */
    size_t        nlists, clists;
    const char   *root;      /* attributes for the first element */
    const char   *chosen;    /* value of the <select> around an <option> */
    bool          mark;      /* write the places the browser looks for */
} Ev;

static const LynVal NONE = {.type = LYN_NULL};

static const LynVal *keep(Ev *e, LynVal *v) {
    if (!v) return &NONE;
    if (e->nmade == e->cmade) { e->cmade = e->cmade ? e->cmade * 2 : 32; e->made = realloc(e->made, e->cmade * sizeof(LynVal *)); }
    e->made[e->nmade++] = v;
    return v;
}
static LynVal *new_list(Ev *e) {
    if (e->nlists == e->clists) { e->clists = e->clists ? e->clists * 2 : 16; e->lists = realloc(e->lists, e->clists * sizeof(LynVal *)); }
    return e->lists[e->nlists++] = lyn_arr();
}
static void list_add(LynVal *l, const LynVal *v) { lyn_arr_push(l, (LynVal *)(v ? v : &NONE)); }
static void ev_end(Ev *e) {
    for (size_t i = 0; i < e->nlists; i++) { e->lists[i]->u.a.len = 0; lyn_free(e->lists[i]); }
    for (size_t i = 0; i < e->nmade; i++) lyn_free(e->made[i]);
    free(e->lists);
    free(e->made);
}

static const LynVal *mk_num(Ev *e, double d) {
    if (!isfinite(d)) d = 0;
    return keep(e, d == floor(d) && fabs(d) < 9007199254740992.0 ? lyn_int((int64_t)d) : lyn_double(d));
}
static const LynVal *mk_bool(Ev *e, bool b) { return keep(e, lyn_bool(b)); }
static const LynVal *mk_take(Ev *e, char *s) { LynVal *v = lyn_str(s); free(s); return keep(e, v); }
static const LynVal *mk_buf(Ev *e, LynBuf *b) { LynVal *v = lyn_strn(b->data ? b->data : "", b->len); lynbuf_free(b); return keep(e, v); }

static const LynVal *ev(Ev *e, Local *l, const LynVal *n);

/* ---- text ---- */

static size_t chars_in(const LynVal *s) { size_t n = 0; for (size_t i = 0; i < s->u.s.len; i++) n += ((unsigned char)s->u.s.ptr[i] & 0xC0) != 0x80; return n; }
static const char *char_at(const LynVal *s, size_t k) {
    const char *p = s->u.s.ptr, *e = p + s->u.s.len;
    while (p < e && k--) { p++; while (p < e && ((unsigned char)*p & 0xC0) == 0x80) p++; }
    return p;
}

static const LynVal *get(Ev *e, const LynVal *o, const char *k) {
    if (is_nul(o)) return &NONE;
    if (strcmp(k, "length") == 0) {
        if (o->type == LYN_STR) return mk_num(e, (double)chars_in(o));
        if (o->type == LYN_ARR) return mk_num(e, (double)o->u.a.len);
    }
    const LynVal *v = o->type == LYN_OBJ ? lyn_obj_get(o, k) : NULL;
    return v ? v : &NONE;
}

static const LynVal *at(Ev *e, const LynVal *o, const LynVal *k) {
    if (is_nul(o)) return &NONE;
    if (o->type == LYN_ARR || o->type == LYN_STR) {
        double i = -1;
        if (is_num(k)) i = dbl(k);
        else if (is_str(k) && k->u.s.len && strspn(k->u.s.ptr, "0123456789") == k->u.s.len) i = strtod(k->u.s.ptr, NULL);
        size_t n = o->type == LYN_ARR ? o->u.a.len : chars_in(o);
        if (i != floor(i) || i < 0 || i >= (double)n) return &NONE;
        if (o->type == LYN_ARR) return o->u.a.items[(size_t)i];
        const char *a = char_at(o, (size_t)i), *b = char_at(o, (size_t)i + 1);
        return keep(e, lyn_strn(a, (size_t)(b - a)));
    }
    char *s = lyn_text_of(k);
    const LynVal *v = o->type == LYN_OBJ ? lyn_obj_get(o, s) : NULL;
    free(s);
    return v ? v : &NONE;
}

static const LynVal *change_case(Ev *e, const LynVal *v, bool up) {
    char *s = lyn_text_of(v);
    for (unsigned char *p = (unsigned char *)s; *p; p++) {
        if (up && *p >= 'a' && *p <= 'z') *p -= 32;
        else if (!up && *p >= 'A' && *p <= 'Z') *p += 32;
        else if (*p == 0xC3 && p[1]) { /* the accented letters of Latin-1 */
            p++;
            if (up && *p >= 0xA0 && *p <= 0xBE && *p != 0xB7) *p -= 32;
            else if (!up && *p >= 0x80 && *p <= 0x9E && *p != 0x97) *p += 32;
        }
    }
    return mk_take(e, s);
}

static void cut_at(double from, const LynVal *to, size_t n, size_t *a, size_t *b) {
    double len = (double)n, s = trunc(from), t = is_nul(to) ? len : trunc(lyn_number_of(to));
    s = s < 0 ? fmax(0, len + s) : fmin(s, len);
    t = t < 0 ? fmax(0, len + t) : fmin(t, len);
    *a = (size_t)s;
    *b = (size_t)fmax(s, t);
}

/* ---- lists ---- */

static const LynVal *call_fn(Ev *e, Local *l, const LynVal *fn, const LynVal *a, const LynVal *b) {
    const LynVal *ps = lyn_obj_get(fn, "params");
    Local one = {lyn_as_str(AT(ps, 0), ""), a, l}, two = {lyn_as_str(AT(ps, 1), ""), b, &one};
    return ev(e, &two, lyn_obj_get(fn, "expr"));
}

static bool before(Ev *e, Local *l, const LynVal *fn, const LynVal *p, const LynVal *q) { /* q has to go in front of p */
    if (fn) return lyn_number_of(call_fn(e, l, fn, p, q)) > 0;
    char *a = lyn_text_of(p), *b = lyn_text_of(q);
    bool r = strcmp(a, b) > 0;
    free(a); free(b);
    return r;
}
static void merge_sort(Ev *e, Local *l, const LynVal *fn, LynVal **a, LynVal **t, size_t n) {
    if (n < 2) return;
    size_t m = n / 2;
    merge_sort(e, l, fn, a, t, m);
    merge_sort(e, l, fn, a + m, t, n - m);
    for (size_t i = 0, j = m, k = 0; k < n; k++) t[k] = j < n && (i == m || before(e, l, fn, a[i], a[j])) ? a[j++] : a[i++];
    memcpy(a, t, n * sizeof(*a));
}

static const LynVal *method(Ev *e, Local *l, const LynVal *n) {
    const LynVal *cal = lyn_obj_get(n, "callee"), *as = lyn_obj_get(n, "args");
    const char *m = STR(cal, "prop");
    const LynVal *o = ev(e, l, lyn_obj_get(cal, "obj")), *a0 = AT(as, 0);
    const bool arr = o->type == LYN_ARR;
    size_t len = arr ? o->u.a.len : 0;
    if (!strcmp(m, "map") || !strcmp(m, "filter")) {
        LynVal *r = new_list(e);
        for (size_t i = 0; i < len; i++) {
            const LynVal *v = call_fn(e, l, a0, o->u.a.items[i], mk_num(e, (double)i));
            if (*m == 'm') list_add(r, v); else if (lyn_holds(v)) list_add(r, o->u.a.items[i]);
        }
        return r;
    }
    if (!strcmp(m, "find") || !strcmp(m, "some") || !strcmp(m, "every")) {
        for (size_t i = 0; i < len; i++) {
            bool y = lyn_holds(call_fn(e, l, a0, o->u.a.items[i], mk_num(e, (double)i)));
            if (*m == 'f' && y) return o->u.a.items[i];
            if (*m == 's' && y) return mk_bool(e, true);
            if (*m == 'e' && !y) return mk_bool(e, false);
        }
        return *m == 'f' ? &NONE : mk_bool(e, *m == 'e');
    }
    if (!strcmp(m, "reduce")) {
        const LynVal *sum = ev(e, l, AT(as, 1));
        for (size_t i = 0; i < len; i++) sum = call_fn(e, l, a0, sum, o->u.a.items[i]);
        return sum;
    }
    if (!strcmp(m, "sort") || !strcmp(m, "reverse")) {
        LynVal *r = new_list(e);
        for (size_t i = 0; i < len; i++) list_add(r, o->u.a.items[*m == 'r' ? len - 1 - i : i]);
        if (*m == 's' && len > 1) { LynVal **t = malloc(len * sizeof(*t)); merge_sort(e, l, a0, r->u.a.items, t, len); free(t); }
        return r;
    }
    if (!strcmp(m, "join")) {
        LynBuf b; lynbuf_init(&b);
        char *sep = LEN(as) ? lyn_text_of(ev(e, l, a0)) : lyn_strdup(",");
        for (size_t i = 0; i < len; i++) { char *s = lyn_text_of(o->u.a.items[i]); if (i) lynbuf_puts(&b, sep); lynbuf_puts(&b, s); free(s); }
        free(sep);
        return mk_buf(e, &b);
    }
    if (!strcmp(m, "slice")) {
        const LynVal *from = ev(e, l, a0), *to = LEN(as) > 1 ? ev(e, l, AT(as, 1)) : &NONE;
        size_t a, b;
        if (o->type == LYN_STR) {
            cut_at(lyn_number_of(from), to, chars_in(o), &a, &b);
            const char *p = char_at(o, a), *q = char_at(o, b);
            return keep(e, lyn_strn(p, (size_t)(q - p)));
        }
        LynVal *r = new_list(e);
        cut_at(lyn_number_of(from), to, len, &a, &b);
        for (size_t i = a; i < b; i++) list_add(r, o->u.a.items[i]);
        return r;
    }
    if (!strcmp(m, "includes")) {
        const LynVal *v = ev(e, l, a0);
        if (o->type == LYN_STR) { char *s = lyn_text_of(v); bool r = strstr(o->u.s.ptr, s) != NULL; free(s); return mk_bool(e, r); }
        for (size_t i = 0; i < len; i++) if (equal(o->u.a.items[i], v)) return mk_bool(e, true);
        return mk_bool(e, false);
    }
    if (!strcmp(m, "toUpperCase")) return change_case(e, o, true);
    if (!strcmp(m, "toLowerCase")) return change_case(e, o, false);
    if (!strcmp(m, "trim")) {
        char *s = lyn_text_of(o), *p = s + strspn(s, " \t\n\r\v\f");
        size_t k = strlen(p);
        while (k && strchr(" \t\n\r\v\f", p[k - 1])) k--;
        const LynVal *v = keep(e, lyn_strn(p, k));
        free(s);
        return v;
    }
    if (!strcmp(m, "startsWith") || !strcmp(m, "endsWith")) {
        char *s = lyn_text_of(o), *p = lyn_text_of(ev(e, l, a0));
        size_t sl = strlen(s), pl = strlen(p);
        bool r = sl >= pl && memcmp(*m == 's' ? s : s + sl - pl, p, pl) == 0;
        free(s); free(p);
        return mk_bool(e, r);
    }
    if (!strcmp(m, "split")) {
        LynVal *r = new_list(e);
        char *s = lyn_text_of(o), *sep = lyn_text_of(ev(e, l, a0)), *p = s;
        size_t k = strlen(sep);
        for (char *q; k && (q = strstr(p, sep)); p = q + k) list_add(r, keep(e, lyn_strn(p, (size_t)(q - p))));
        list_add(r, keep(e, lyn_str(p)));
        free(s); free(sep);
        return r;
    }
    if (!strcmp(m, "toFixed")) { char t[80]; fixed(lyn_number_of(o), lyn_number_of(ev(e, l, a0)), t, sizeof(t)); return keep(e, lyn_str(t)); }
    return &NONE;
}

static LynVal *cobol_call(const char *name, const LynVal *const *a, size_t n) {
    if (!strcmp(name, "version")) { char v[80]; lyn_cob_version(v, sizeof(v)); return lyn_str(v); }
    if (!strcmp(name, "fmtMoney")) { char v[40]; lyn_cob_fmt_money((int64_t)lyn_number_of(a[0]), v, sizeof(v)); return lyn_str(v); }
    LynVal *o = lyn_obj();
    if (!strcmp(name, "amortCalc")) {
        LynAmortResult r;
        lyn_cob_amort_calc(lyn_number_of(a[0]), lyn_number_of(a[1]), n > 2 ? (int)lyn_number_of(a[2]) : 12, n > 3 ? lyn_number_of(a[3]) : 0, n > 4 && lyn_holds(a[4]), &r);
        lyn_obj_set_double(o, "processing_fee", r.processing_fee);
        lyn_obj_set_double(o, "net_proceeds", r.net_proceeds);
        lyn_obj_set_double(o, "monthly_payment", r.monthly_payment);
        lyn_obj_set_double(o, "total_interest", r.total_interest);
        lyn_obj_set_double(o, "total_payable", r.total_payable);
    } else {
        LynPayrollResult r;
        lyn_cob_payroll_calc(lyn_number_of(a[0]), lyn_number_of(a[1]), lyn_number_of(a[2]), &r);
        lyn_obj_set_double(o, "regular_pay", r.regular_pay);
        lyn_obj_set_double(o, "overtime_pay", r.overtime_pay);
        lyn_obj_set_double(o, "total_pay", r.total_pay);
    }
    return o;
}

/* Fmt.money, Math.round, Object.keys, Cobol.version */
static const LynVal *ns_call(Ev *e, Local *l, const LynVal *n) {
    const char *ns = STR(n, "ns"), *name = STR(n, "name");
    const LynVal *as = lyn_obj_get(n, "args"), *a[5] = {&NONE, &NONE, &NONE, &NONE, &NONE};
    size_t na = LEN(as) < 5 ? LEN(as) : 5;
    for (size_t i = 0; i < na; i++) a[i] = ev(e, l, AT(as, i));
    char t[80];
    if (!strcmp(ns, "Fmt")) {
        if (!strcmp(name, "fixed")) { fixed(lyn_number_of(a[0]), na > 1 ? lyn_number_of(a[1]) : 2, t, sizeof(t)); return keep(e, lyn_str(t)); }
        LynBuf b; lynbuf_init(&b);
        char *sign = na > 1 ? lyn_text_of(a[1]) : lyn_strdup("$");
        lynbuf_puts(&b, sign);
        free(sign);
        fixed(lyn_number_of(a[0]), 2, t, sizeof(t));
        commas(t, &b);
        return mk_buf(e, &b);
    }
    if (!strcmp(ns, "Math")) {
        double p = lyn_number_of(a[0]), q = lyn_number_of(a[1]);
        if (!strcmp(name, "round")) { fixed(p, na > 1 ? q : 0, t, sizeof(t)); return mk_num(e, strtod(t, NULL)); }
        return mk_num(e, !strcmp(name, "floor") ? floor(p) : !strcmp(name, "ceil") ? ceil(p) : !strcmp(name, "abs") ? fabs(p) : !strcmp(name, "min") ? fmin(p, q) : fmax(p, q));
    }
    if (!strcmp(ns, "Object")) {
        const LynVal *o = a[0];
        bool keys = !strcmp(name, "keys");
        if (o->type == LYN_ARR && !keys) return o;
        LynVal *r = new_list(e);
        for (size_t i = 0; o->type == LYN_ARR && i < o->u.a.len; i++) list_add(r, mk_num(e, (double)i));
        for (size_t i = 0; o->type == LYN_OBJ && i < o->u.o.len; i++) list_add(r, keys ? keep(e, lyn_str(o->u.o.entries[i].key)) : o->u.o.entries[i].val);
        return r;
    }
    return !strcmp(ns, "Cobol") ? keep(e, cobol_call(name, a, na)) : &NONE;
}

/* A FUNCTION-ID of the same file, through its program LYN-F-... that the compiler wrote */
static const LynVal *own_function(Ev *e, Local *l, const LynVal *n) {
    if (!e->rc) return &NONE;
    char prog[64];
    lyn_program_symbol("LYN-F-", "", STR(n, "name"), prog, sizeof(prog));
    void *fn = lyn_app_find_cobol_fn(e->rc->app, prog);
    if (!fn) { fprintf(stderr, "[lyn] program %s is not in the compiled app\n", prog); return &NONE; }
    const LynVal *as = lyn_obj_get(n, "args");
    LynVal *list = new_list(e);
    for (size_t i = 0; i < LEN(as); i++) list_add(list, ev(e, l, AT(as, i)));
    LynCobolExecCtx *prev = lyn_cobrt_current(), in;
    memset(&in, 0, sizeof(in));
    in.rc = e->rc;
    in.fn_args = list;
    lyn_cobrt_enter(&in);
    lyn_cobrt_invoke(fn);
    lyn_cobrt_leave(prev);
    return keep(e, in.fn_result);
}

static const LynVal *choice(const Ev *e, const LynVal *n) {
    if (!e->choices || !lyn_obj_has(n, "cid")) return NULL;
    char k[32];
    snprintf(k, sizeof(k), "c%lld", (long long)INT(n, "cid"));
    return lyn_obj_get(e->choices, k);
}

static const LynVal *ev(Ev *e, Local *l, const LynVal *n) {
    const char *k = KIND(n);
    if (!n || !strcmp(k, "lit")) { const LynVal *v = lyn_obj_get(n, "val"); return v ? v : &NONE; }
    if (!strcmp(k, "id")) {
        const char *name = STR(n, "name");
        for (Local *x = l; x; x = x->up) if (*x->name && !strcmp(x->name, name)) return x->val;
        const LynVal *v = lyn_obj_get(e->vars, name);
        if (v) return v;
        return !strcmp(name, "children") && e->children ? keep(e, lyn_str(e->children)) : &NONE;
    }
    if (!strcmp(k, "member")) return get(e, ev(e, l, lyn_obj_get(n, "obj")), STR(n, "prop"));
    if (!strcmp(k, "index")) { const LynVal *o = ev(e, l, lyn_obj_get(n, "obj")); return at(e, o, ev(e, l, lyn_obj_get(n, "idx"))); }
    if (!strcmp(k, "call")) {
        if (!IS(lyn_obj_get(n, "callee"), "id")) return method(e, l, n);
        char *s = lyn_text_of(ev(e, l, AT(lyn_obj_get(n, "args"), 0))); /* encodeURIComponent */
        LynBuf b; lynbuf_init(&b);
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            if (isalnum(*p) || strchr("-_.!~*'()", *p)) lynbuf_putc(&b, (char)*p);
            else lynbuf_appendf(&b, "%%%02X", *p);
        }
        free(s);
        return mk_buf(e, &b);
    }
    if (!strcmp(k, "nscall")) return ns_call(e, l, n);
    if (!strcmp(k, "ufn")) return own_function(e, l, n);
    if (!strcmp(k, "tern")) {
        const LynVal *c = choice(e, n);
        return ev(e, l, lyn_obj_get(n, (c ? lyn_as_int(c, 0) != 0 : lyn_holds(ev(e, l, lyn_obj_get(n, "cond")))) ? "then" : "else"));
    }
    if (!strcmp(k, "arr")) {
        LynVal *r = new_list(e);
        const LynVal *it = lyn_obj_get(n, "items");
        for (size_t i = 0; i < LEN(it); i++) list_add(r, ev(e, l, AT(it, i)));
        return r;
    }
    if (!strcmp(k, "un")) {
        const LynVal *v = ev(e, l, lyn_obj_get(n, "arg"));
        return STR(n, "op")[0] == '!' ? mk_bool(e, !lyn_holds(v)) : mk_num(e, 0 - lyn_number_of(v));
    }
    if (!strcmp(k, "isnum")) {
        const LynVal *v = ev(e, l, lyn_obj_get(n, "arg"));
        if (is_num(v)) return mk_bool(e, true);
        char *s = lyn_text_of(v);
        bool r = *s && strspn(s, "0123456789") == strlen(s);
        free(s);
        return mk_bool(e, r);
    }
    if (strcmp(k, "bin") != 0) return &NONE;
    const char *op = STR(n, "op");
    const LynVal *a = ev(e, l, lyn_obj_get(n, "left")), *rn = lyn_obj_get(n, "right");
    if (!strcmp(op, "&&")) return lyn_holds(a) ? ev(e, l, rn) : a;
    if (!strcmp(op, "||")) return lyn_holds(a) ? a : ev(e, l, rn);
    if (!strcmp(op, "??")) return is_nul(a) ? ev(e, l, rn) : a;
    const LynVal *b = ev(e, l, rn);
    if (!strcmp(op, "==")) return mk_bool(e, equal(a, b));
    if (!strcmp(op, "!=")) return mk_bool(e, !equal(a, b));
    if (op[0] == '<') return mk_bool(e, op[1] ? compare(a, b) <= 0 : compare(a, b) < 0);
    if (op[0] == '>') return mk_bool(e, op[1] ? compare(a, b) >= 0 : compare(a, b) > 0);
    if (op[0] == '&' || (op[0] == '+' && (is_str(a) || is_str(b)))) {
        char *s = lyn_text_of(a), *t = lyn_text_of(b);
        LynBuf o; lynbuf_init(&o);
        lynbuf_puts(&o, s);
        lynbuf_puts(&o, t);
        free(s); free(t);
        return mk_buf(e, &o);
    }
    double x = lyn_number_of(a), y = lyn_number_of(b);
    if (!strcmp(op, "**")) return mk_num(e, pow(x, y));
    switch (op[0]) {
        case '+': return mk_num(e, x + y);
        case '-': return mk_num(e, x - y);
        case '*': return mk_num(e, x * y);
        case '/': return mk_num(e, y != 0 ? x / y : 0);
        case '%': return mk_num(e, y != 0 ? fmod(x, y) : 0);
        default: return &NONE;
    }
}

LynVal *lyn_eval_markup(const LynVal *node, const LynVal *vars) {
    Ev e = {.vars = vars};
    LynVal *v = lyn_clone(ev(&e, NULL, node));
    ev_end(&e);
    return v;
}

/* ================= Writing HTML ================= */

static bool in_list(const char *const *list, const char *s) { for (int i = 0; list[i]; i++) if (lyn_strcasecmp(list[i], s) == 0) return true; return false; }

char *lyn_safe_attr_url(const char *attr, const char *url) {
    static const char *const IMG[] = {"src", "poster", "srcset", NULL}, *const OK[] = {"http", "https", "mailto", "tel", "sms", "blob", NULL};
    if (lyn_strcasecmp(attr, "srcset") == 0) {
        const char *p = url;
        for (;;) {
            const char *c = p + strcspn(p, ",");
            while (p < c && strchr(" \t\n\f\r", *p)) p++;
            size_t w = 0;
            while (p + w < c && !strchr(" \t\n\f\r", p[w])) w++;
            char *one = lyn_strndup(p, w), *r = lyn_safe_attr_url("src", one);
            bool ok = strcmp(one, r) == 0;
            free(one); free(r);
            if (!ok) return lyn_strdup("about:blank");
            if (!*c) return lyn_strdup(url);
            p = c + 1;
        }
    }
    LynBuf b; lynbuf_init(&b);
    lynbuf_puts(&b, "");
    const unsigned char *p = (const unsigned char *)url;
    while (*p && *p <= 32) p++;
    for (; *p; p++) if (*p != '\t' && *p != '\n' && *p != '\r') lynbuf_putc(&b, (char)*p);
    size_t n = 0;
    while (isalnum((unsigned char)b.data[n]) || (n && b.data[n] && strchr("+.-", b.data[n]))) n++;
    bool ok = true;
    if (b.data[n] == ':' && isalpha((unsigned char)b.data[0])) {
        char *scheme = lyn_strndup(b.data, n);
        ok = in_list(OK, scheme) || (lyn_strcasecmp(scheme, "data") == 0 && in_list(IMG, attr) && lyn_strncasecmp(b.data, "data:image/", 11) == 0);
        free(scheme);
    }
    lynbuf_free(&b);
    return lyn_strdup(ok ? url : "about:blank");
}

static void put_text(const char *s, LynBuf *b) { lyn_html_escape_into(s, strlen(s), b); }

/* c.x() of cobol.js. Gives whether it wrote something that counts as so. */
static bool put_value(const LynVal *v, LynBuf *b) {
    if (is_nul(v) || v->type == LYN_BOOL) return false;
    if (v->type == LYN_ARR) { size_t was = b->len; for (size_t i = 0; i < v->u.a.len; i++) put_value(v->u.a.items[i], b); return b->len > was; }
    char *s = lyn_text_of(v);
    put_text(s, b);
    free(s);
    return lyn_holds(v);
}

typedef enum { D_NOTHING, D_FALSE, D_TRUE } Drawn;
static Drawn draw(Ev *e, Local *l, const LynVal *n, LynBuf *b);

static bool allowed(Ev *e, const LynVal *attrs) {
    for (size_t i = 0; i < LEN(attrs); i++)
        if (!strcmp(STR(AT(attrs, i), "name"), "permission"))
            return e->rc && lyn_req_can(e->rc, lyn_as_str(lyn_obj_get(lyn_obj_get(AT(attrs, i), "val"), "val"), ""));
    return true;
}

static void draw_child(Ev *e, Local *l, const LynVal *c, LynBuf *b) {
    if (IS(c, "jsx_text")) { put_text(STR(c, "text"), b); return; }
    if (!IS(c, "jsx_expr")) { draw(e, l, c, b); return; }
    const LynVal *x = lyn_obj_get(c, "expr");
    if (e->mark && lyn_obj_has(c, "bid")) {
        int id = (int)INT(c, "bid");
        lynbuf_appendf(b, "<!--pe:b:%d-->", id);
        draw(e, l, x, b);
        lynbuf_appendf(b, "<!--/pe:b:%d-->", id);
        return;
    }
    if (e->mark && lyn_obj_has(c, "tid")) lynbuf_appendf(b, "<!--pe:t:%d-->", (int)INT(c, "tid"));
    draw(e, l, x, b);
}

/* The browser writes a text place into the text node after its mark. Text that follows would be a part of that
 * node, and lost with the first change, so a comment ends the place there. */
static void draw_children(Ev *e, Local *l, const LynVal *ch, bool frag, LynBuf *b) {
    for (size_t i = 0; i < LEN(ch); i++) {
        const LynVal *c = AT(ch, i), *next = i + 1 < LEN(ch) ? AT(ch, i + 1) : NULL;
        draw_child(e, l, c, b);
        if (!e->mark || !IS(c, "jsx_expr") || lyn_obj_has(c, "bid") || !lyn_obj_has(c, "tid")) continue;
        bool text = next ? IS(next, "frag") || IS(next, "jsx_text") || (IS(next, "jsx_expr") && !lyn_obj_has(next, "bid") && !lyn_obj_has(next, "tid")) : frag;
        if (text) lynbuf_puts(b, "<!--/pe:t-->");
    }
}

static void draw_component(Ev *e, Local *l, const LynVal *n, LynBuf *b) {
    const LynVal *attrs = lyn_obj_get(n, "attrs"), *ch = lyn_obj_get(n, "children");
    LynVal *props = lyn_obj();
    for (size_t i = 0; i < LEN(attrs); i++) {
        const LynVal *a = AT(attrs, i);
        if (strcmp(STR(a, "name"), "permission") != 0) lyn_obj_set(props, STR(a, "name"), lyn_clone(ev(e, l, lyn_obj_get(a, "val"))));
    }
    LynBuf in; lynbuf_init(&in);
    const char *root = e->root;
    e->root = NULL;
    draw_children(e, l, ch, true, &in);
    e->root = root;
    char *html = lyn_render_component(e->rc, STR(n, "comp"), props, in.data ? in.data : "");
    lynbuf_puts(b, html);
    free(html);
    lynbuf_free(&in);
    lyn_free(props);
}

static void put_attr(Ev *e, const char *tag, const char *an, const LynVal *v, char **inner, bool *is_html, char **selected, LynBuf *b) {
    static const char *const BOOLS[] = {"disabled","checked","selected","readonly","required","multiple","hidden","open","autofocus","novalidate",NULL},
        *const WORDS[] = {"draggable","spellcheck","contenteditable",NULL}, *const URLS[] = {"href","xlink:href","src","action","formaction","poster","cite","srcset","data","ping",NULL};
    char *s = lyn_text_of(v);
    if (!strcmp(an, "html")) { free(*inner); *inner = s; *is_html = true; lynbuf_puts(b, " data-pe-html=\"\""); return; }
    if (!strcmp(an, "value") && !lyn_strcasecmp(tag, "textarea")) { free(*inner); *inner = s; return; }
    if (!strcmp(an, "value") && !lyn_strcasecmp(tag, "select")) { free(*selected); *selected = s; return; }
    if (in_list(BOOLS, an)) { if (v->type == LYN_BOOL ? v->u.b : *s && strcmp(s, "0") != 0) lynbuf_appendf(b, " %s", an); }
    else if (v->type == LYN_BOOL && (in_list(WORDS, an) || !lyn_strncasecmp(an, "aria-", 5))) lynbuf_appendf(b, " %s=\"%s\"", an, v->u.b ? "true" : "false");
    else if (is_nul(v) || (v->type == LYN_BOOL && !v->u.b) || (!strcmp(an, "class") && !*s)) { /* none */ }
    else if (v->type == LYN_BOOL) lynbuf_appendf(b, " %s=\"\"", an);
    else {
        if (in_list(URLS, an)) { char *u = lyn_safe_attr_url(an, s); free(s); s = u; }
        lynbuf_appendf(b, " %s=\"", an);
        put_text(s, b);
        lynbuf_putc(b, '"');
        if (!strcmp(an, "value") && !lyn_strcasecmp(tag, "option") && e->chosen && !strcmp(e->chosen, s)) lynbuf_puts(b, " selected");
    }
    free(s);
}

static Drawn draw(Ev *e, Local *l, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    if (!strcmp(k, "frag") || !strcmp(k, "jsx")) {
        const LynVal *attrs = lyn_obj_get(n, "attrs"), *ch = lyn_obj_get(n, "children");
        if (!allowed(e, attrs)) return D_NOTHING;
        if (!strcmp(k, "frag")) {
            draw_children(e, l, ch, true, b);
            return LEN(ch) ? D_TRUE : D_FALSE;
        }
        if (lyn_obj_has(n, "comp")) { draw_component(e, l, n, b); return D_TRUE; }
        const char *tag = STR(n, "tag");
        lynbuf_appendf(b, "<%s", tag);
        if (e->mark && lyn_obj_has(n, "el")) lynbuf_appendf(b, " data-pe-e=\"%d\"", (int)INT(n, "el"));
        if (e->root) { lynbuf_puts(b, e->root); e->root = NULL; }
        char *inner = NULL, *selected = NULL;
        bool html = false, has_value = false;
        for (size_t i = 0; i < LEN(attrs); i++) {
            const LynVal *a = AT(attrs, i);
            const char *an = STR(a, "name");
            if (!strcmp(an, "permission") || !strcmp(an, "key") || lyn_is_event(an)) continue;
            an = !strcmp(an, "className") ? "class" : !strcmp(an, "htmlFor") ? "for" : an;
            has_value = has_value || !strcmp(an, "value");
            put_attr(e, tag, an, ev(e, l, lyn_obj_get(a, "val")), &inner, &html, &selected, b);
        }
        LynBuf in; lynbuf_init(&in);
        const char *chosen = e->chosen;
        if (selected) e->chosen = selected;
        if (!inner) draw_children(e, l, ch, false, &in);
        e->chosen = chosen;
        if (!lyn_strcasecmp(tag, "option") && !has_value && e->chosen) { /* its text is its value */
            char *want = lyn_html_escape(e->chosen);
            if (in.data && !strcmp(want, in.data)) lynbuf_puts(b, " selected");
            free(want);
        }
        if (lyn_is_void_element(tag)) lynbuf_puts(b, " />");
        else {
            lynbuf_putc(b, '>');
            if (inner && html) lynbuf_puts(b, inner);
            else if (inner) { if (*inner == '\n' || *inner == '\r') lynbuf_putc(b, '\n'); put_text(inner, b); } /* browsers leave out the first line break */
            else if (in.data) lynbuf_append(b, in.data, in.len);
            lynbuf_appendf(b, "</%s>", tag);
        }
        lynbuf_free(&in);
        free(inner);
        free(selected);
        return D_TRUE;
    }
    if (!strcmp(k, "id") && !strcmp(STR(n, "name"), "children") && !BOOL(n, "local") && !lyn_obj_has(e->vars, "children")) {
        if (e->children) lynbuf_puts(b, e->children); /* HTML already */
        return e->children && *e->children ? D_TRUE : D_NOTHING;
    }
    if (!lyn_draws(n)) return put_value(ev(e, l, n), b) ? D_TRUE : D_FALSE;
    if (!strcmp(k, "tern")) {
        const LynVal *c = choice(e, n);
        return draw(e, l, lyn_obj_get(n, (c ? lyn_as_int(c, 0) != 0 : lyn_holds(ev(e, l, lyn_obj_get(n, "cond")))) ? "then" : "else"), b);
    }
    if (!strcmp(k, "arr")) {
        const LynVal *it = lyn_obj_get(n, "items");
        for (size_t i = 0; i < LEN(it); i++) draw(e, l, AT(it, i), b);
        return LEN(it) ? D_TRUE : D_FALSE;
    }
    if (!strcmp(k, "bin")) {
        const char *op = STR(n, "op");
        const LynVal *left = lyn_obj_get(n, "left"), *right = lyn_obj_get(n, "right");
        if (op[0] == '&') {
            if (!lyn_draws(left)) return lyn_holds(ev(e, l, left)) ? draw(e, l, right, b) : D_NOTHING;
            LynBuf t; lynbuf_init(&t);
            Drawn d = draw(e, l, left, &t);
            lynbuf_free(&t);
            return d == D_TRUE ? draw(e, l, right, b) : D_NOTHING;
        }
        LynBuf t; lynbuf_init(&t); /* left || right, left ?? right */
        const char *root = e->root;
        Drawn d = draw(e, l, left, &t);
        if (!lyn_draws(left) && op[0] == '?') d = is_nul(ev(e, l, left)) ? D_NOTHING : D_TRUE;
        else if (!lyn_draws(left)) d = lyn_holds(ev(e, l, left)) ? D_TRUE : D_FALSE;
        bool use = op[0] == '?' ? d != D_NOTHING : d == D_TRUE;
        if (use && t.data) lynbuf_append(b, t.data, t.len);
        lynbuf_free(&t);
        if (use) return d;
        e->root = root;
        return draw(e, l, right, b);
    }
    if (!strcmp(k, "call")) {
        const LynVal *cal = lyn_obj_get(n, "callee");
        if (!strcmp(STR(cal, "prop"), "map") && lyn_draws(lyn_obj_get(AT(lyn_obj_get(n, "args"), 0), "expr"))) {
            const LynVal *o = ev(e, l, lyn_obj_get(cal, "obj")), *fn = AT(lyn_obj_get(n, "args"), 0), *ps = lyn_obj_get(fn, "params");
            for (size_t i = 0; o->type == LYN_ARR && i < o->u.a.len; i++) {
                Local one = {lyn_as_str(AT(ps, 0), ""), o->u.a.items[i], l}, two = {lyn_as_str(AT(ps, 1), ""), mk_num(e, (double)i), &one};
                draw(e, &two, lyn_obj_get(fn, "expr"), b);
            }
            return LEN(o) ? D_TRUE : D_FALSE;
        }
    }
    return D_NOTHING;
}

/* ================= What the browser gets ================= */

/* Only the parts of a value that browser code uses, and never a column that holds a secret */
static LynVal *part(const LynVal *v, const LynVal *use) {
    if (!is_obj(v)) return lyn_clone(v ? v : &NONE);
    bool all = !use || lyn_obj_has(use, "*");
    const LynVal *items = all ? NULL : lyn_obj_get(use, "[]");
    if (v->type == LYN_ARR) {
        LynVal *o = lyn_arr();
        bool any = all || items || (use && lyn_obj_has(use, "length"));
        for (size_t i = 0; any && i < v->u.a.len; i++) lyn_arr_push(o, all || items ? part(v->u.a.items[i], items) : lyn_null());
        return o;
    }
    LynVal *o = lyn_obj();
    for (size_t i = 0; i < v->u.o.len; i++) {
        const char *k = v->u.o.entries[i].key;
        const LynVal *t = all ? NULL : lyn_obj_get(use, k);
        if (!all && !t && !items) continue;
        if (lyn_db_is_secret_column(k)) continue;
        lyn_obj_set(o, k, part(v->u.o.entries[i].val, all ? NULL : t ? t : items));
    }
    return o;
}

static LynVal *choices_for(Ev *e, const LynVal *comp, const LynVal *branches) {
    LynVal *c = lyn_obj();
    const LynVal *conds = lyn_obj_get(comp, "conds"), *perms = lyn_obj_get(comp, "perms");
    char k[300];
    for (size_t i = 0; i < LEN(conds); i++) { snprintf(k, sizeof(k), "c%zu", i + 1); lyn_obj_set_int(c, k, lyn_holds(ev(e, NULL, AT(conds, i)))); }
    for (size_t i = 0; perms && i < perms->u.o.len; i++) {
        snprintf(k, sizeof(k), "p:%s", perms->u.o.entries[i].key);
        lyn_obj_set_int(c, k, lyn_req_can(e->rc, perms->u.o.entries[i].key));
    }
    for (size_t i = 0; branches && i < branches->u.o.len; i++) lyn_obj_set(c, branches->u.o.entries[i].key, lyn_clone(branches->u.o.entries[i].val));
    return c;
}

/* The browser code for these choices; made once for each combination that occurs */
static const LynVal *code_for(LynApp *app, const LynVal *comp, const LynVal *choices, int view) {
    const char *name = STR(comp, "name");
    char *cj = lyn_json_stringify(choices), reg[400];
    LynBuf key; lynbuf_init(&key);
    lynbuf_appendf(&key, "%s|%d|%s", name, view, cj);
    const LynVal *hit = lyn_obj_get(app->code_cache, key.data);
    if (!hit) {
        char hex[65];
        lyn_sha256_hex((const uint8_t *)key.data, key.len, hex);
        if (choices->u.o.len || LEN(lyn_obj_get(comp, "views")) > 1) snprintf(reg, sizeof(reg), "%s~%.10s", name, hex);
        else snprintf(reg, sizeof(reg), "%s", name);
        const LynCompileResult *res = app->files[INT(comp, "file_index")];
        LynVal *code = lyn_browser_code(res, STR(comp, "short"), choices, view, reg);
        if (!code) code = lyn_obj();
        lyn_obj_set_str(code, "reg", reg);
        if (app->code_cache->u.o.len >= 2000) { lyn_free(app->code_cache); app->code_cache = lyn_obj(); }
        lyn_obj_set(app->code_cache, key.data, code);
        hit = code;
    }
    lynbuf_free(&key);
    free(cj);
    return hit;
}

static void state_script(LynReqCtx *rc, const LynVal *comp, const LynVal *code, const LynVal *vars, int cid, LynBuf *b) {
    LynVal *pay = lyn_obj(), *state = lyn_obj(), *props = lyn_obj(), *live = lyn_obj();
    const LynVal *fields = lyn_obj_get(comp, "fields"), *names = lyn_obj_get(code, "state"), *use = lyn_obj_get(code, "props");
    for (size_t i = 0; i < LEN(names); i++) {
        const char *n = lyn_as_str(AT(names, i), "");
        const LynVal *f = lyn_obj_get(fields, n);
        lyn_obj_set(state, STR(f, "js"), part(lyn_obj_get(vars, n), NULL));
        if (strcmp(STR(f, "kind"), "live") != 0) continue;
        LynVal *m = lyn_obj();
        lyn_obj_set_str(m, "channel", STR(f, "key"));
        lyn_obj_set_int(m, "cursor", rc->live_from); /* what is sent while the page reads its values comes after it */
        lyn_obj_set(live, STR(f, "js"), m);
    }
    for (size_t i = 0; use && i < use->u.o.len; i++) {
        const char *n = use->u.o.entries[i].key;
        bool snap = *n == '@';
        char js[200];
        snprintf(js, sizeof(js), "%s%s", snap ? "@" : "", STR(lyn_obj_get(fields, n + snap), "js"));
        const LynVal *v = lyn_obj_get(vars, n);
        lyn_obj_set(props, js, part(v ? v : lyn_obj_get(vars, n + snap), use->u.o.entries[i].val));
    }
    lyn_obj_set(pay, "state", state);
    lyn_obj_set(pay, "props", props);
    if (live->u.o.len) lyn_obj_set(pay, "live", live); else lyn_free(live);
    char *js = lyn_json_stringify_safe(pay);
    lynbuf_appendf(b, "<script type=\"application/json\" data-pe-state=\"c%d\">%s</script>", cid, js);
    free(js);
    lyn_free(pay);
}

char *lyn_render_view(LynReqCtx *rc, const LynVal *comp, const LynVal *given, const LynVal *branches, const char *children, int view) {
    const LynVal *views = lyn_obj_get(comp, "views"), *v = view > 0 ? AT(views, (size_t)view - 1) : NULL, *mk = lyn_obj_get(v, "markup");
    LynBuf b; lynbuf_init(&b);
    lynbuf_puts(&b, "");
    if (!BOOL(comp, "is_reactive")) {
        Ev e = {.rc = rc, .vars = given, .children = children};
        if (mk) draw(&e, NULL, mk, &b);
        ev_end(&e);
        return lynbuf_steal(&b);
    }
    /* IS CONTEXT: the first component of the page that has it says what it is */
    LynVal *vars = lyn_clone(given);
    const LynVal *fields = lyn_obj_get(comp, "fields");
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *f = fields->u.o.entries[i].val;
        if (strcmp(STR(f, "kind"), "context") != 0) continue;
        const LynVal *shared = lyn_ctx_get(&rc->ctx, STR(f, "key"));
        if (shared) lyn_obj_set(vars, STR(f, "name"), lyn_clone(shared));
        else lyn_ctx_set(&rc->ctx, STR(f, "key"), lyn_clone(lyn_obj_get(vars, STR(f, "name"))), LYN_CTX_SAFE);
    }
    Ev e = {.rc = rc, .vars = vars, .children = children};
    LynVal *choices = choices_for(&e, comp, branches);
    e.choices = choices;
    const LynVal *code = code_for(rc->app, comp, choices, view);
    const char *js = STR(code, "js"), *reg = STR(code, "reg");
    if (!*js) { /* in what this visitor sees nothing is interactive */
        if (mk) draw(&e, NULL, mk, &b);
    } else {
        int cid = ++rc->island_seq;
        char root[600];
        snprintf(root, sizeof(root), " data-pe-id=\"c%d\" data-pe-comp=\"%s\"", cid, reg);
        rc->needs_lyn = true;
        if (BOOL(code, "needs_blocks")) rc->needs_blocks = true;
        if (BOOL(code, "needs_context")) rc->needs_context = true;
        if (BOOL(code, "needs_server")) rc->needs_server = true;
        if (BOOL(code, "needs_live")) rc->needs_live = true;
        lyn_obj_set_str(rc->used_comps, reg, js);
        e.mark = true;
        if (!v || BOOL(v, "live")) {
            lynbuf_appendf(&b, "<div%s style=\"display:contents\"><!--pe:b:root-->", root);
            if (mk) draw(&e, NULL, mk, &b);
            lynbuf_puts(&b, "<!--/pe:b:root--></div>");
        } else if (IS(mk, "jsx") && !lyn_obj_has(mk, "comp")) {
            e.root = root;
            draw(&e, NULL, mk, &b);
        } else {
            lynbuf_appendf(&b, "<div%s style=\"display:contents\">", root);
            draw(&e, NULL, mk, &b);
            lynbuf_puts(&b, "</div>");
        }
        state_script(rc, comp, code, vars, cid, &b);
    }
    ev_end(&e);
    lyn_free(choices);
    lyn_free(vars);
    return lynbuf_steal(&b);
}
