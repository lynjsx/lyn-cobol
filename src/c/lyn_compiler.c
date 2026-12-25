#define _POSIX_C_SOURCE 200809L
#include "lyn_compiler.h"
#include "lyn_sandbox.h"
#include "lyn_module.h"
#include "lyn_cron.h"
#include "lyn_crypto.h"
#include "lyn_html.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* A .lyncb file is COBOL with markup in RETURN ( ... ). The COBOL goes to cobc as it stands, with a few
 * changes (edits): program names, the places where Lyn passes lengths, and every RETURN. The markup stays
 * here as a tree: the server fills it in (lyn_eval.c), and lyn_js.c makes the browser code from it.
 *
 * Three steps: parse every file, link them (names, types, what follows the state), write the COBOL. */

char *lyn_upper(const char *s) {
    char *u = lyn_strdup(s);
    for (char *p = u; *p; p++) *p = (char)toupper((unsigned char)*p);
    return u;
}

LynVal *lyn_field(const LynVal *prog, const char *name) {
    char *u = lyn_upper(name);
    LynVal *f = lyn_obj_get(lyn_obj_get(prog, "fields"), u);
    free(u);
    return f;
}

bool lyn_is_event(const char *a) { return a && a[0] == 'o' && a[1] == 'n' && isupper((unsigned char)a[2]); }

static void edit(LynModule *m, size_t s, size_t e, const char *text) {
    if (m->ned == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 32;
        m->ed = realloc(m->ed, (size_t)m->cap * sizeof(LynEdit));
    }
    m->ed[m->ned] = (LynEdit){s, e, lyn_strdup(text), m->ned};
    m->ned++;
}

static LynVal *with_pos_node(const char *kind, size_t pos) { LynVal *n = lyn_node(kind); lyn_obj_set_int(n, "pos", (int64_t)pos); return n; }

#define ERR(m, pos, code, ...) lyn_src_error(&(m)->src, (size_t)(pos), code, __VA_ARGS__)

/* ================= What COBOL can call ================= */

/* One letter for each value after USING:
 *   S text in   O text out   M text in and out (with their lengths)   n a whole number
 *   i/I BINARY-LONG in/out   l/L BINARY-DOUBLE in/out
 *   a-g text of a fixed size for the programs written in COBOL: a 1024 in, b 512 in, c 32 out, d 64 out,
 *   e 128 out, g 256 out */
typedef struct { const char *name, *sig; } HostCall;
static const HostCall HOST[] = {
    {"LYN-PROP-GET","SO"},{"LYN-PROP-INT","SI"},{"LYN-QUERY-GET","SO"},{"LYN-QUERY-INT","SI"},{"LYN-QUERY-DEC","SL"},
    {"LYN-PARAM-GET","SO"},{"LYN-PARAM-INT","SI"},{"LYN-BODY-GET","SO"},{"LYN-RPC-ARG-STR","nO"},{"LYN-RPC-ARG-INT","nI"},
    {"LYN-RPC-ARG-DEC","nL"},{"LYN-RPC-RETURN-JSON","S"},{"LYN-RPC-RETURN-TEXT","S"},{"LYN-RPC-THROW","S"},{"LYN-PAGE-TITLE","S"},{"LYN-PAGE-STYLESHEET","S"},
    {"LYN-PAGE-HEAD","S"},{"LYN-PAGE-PATH","O"},{"LYN-PAGE-REDIRECT","S"},{"LYN-PAGE-NOT-FOUND",""},{"LYN-RES-JSON","S"},
    {"LYN-RES-JSON-STATUS","nS"},{"LYN-RES-CSV","SS"},{"LYN-RES-TEXT","nS"},{"LYN-DB-EXEC-SCRIPT","S"},{"LYN-DB-EXEC","SS"},
    {"LYN-DB-QUERY","SSO"},{"LYN-DB-ONE","SSO"},{"LYN-DB-SCALAR-INT","SSL"},{"LYN-DB-LAST-ID","L"},{"LYN-AUTH-USER","OI"},
    {"LYN-AUTH-LOGIN","S"},{"LYN-AUTH-LOGOUT",""},{"LYN-AUTH-END-SESSIONS","S"},{"LYN-AUTH-CAN","SI"},{"LYN-AUTH-NEEDS-REHASH","SI"},
    {"LYN-AUTH-HASH","SO"},{"LYN-AUTH-VERIFY","SSI"},{"LYN-AUTH-DUMMY-VERIFY","S"},{"LYN-SESSION-GET","SO"},{"LYN-SESSION-SET","SS"},
    {"LYN-SESSION-DEL","S"},{"LYN-PERM-DEFINE-ROLE","SS"},{"LYN-PERM-GRANT-ROLE","SS"},{"LYN-PERM-ASSIGN","SS"},{"LYN-LIVE-ALLOW","SS"},
    {"LYN-LIVE-EMIT","SS"},{"LYN-QUEUE-PUSH","SSL"},{"LYN-QUEUE-STATS","O"},{"LYN-QUEUE-LIST","O"},{"LYN-JOB-PROGRESS","nS"},{"LYN-JOB-ID","L"},
    {"LYN-STORAGE-PUT","SS"},{"LYN-STORAGE-GET","SOI"},{"LYN-STORAGE-URL","SnO"},{"LYN-MAIL-SEND","SSSI"},{"LYN-CACHE-GET","SO"},
    {"LYN-CACHE-SET","SSn"},{"LYN-VALIDATE","SSO"},{"LYN-DATE-TODAY","O"},{"LYN-DATE-MONDAY","O"},{"LYN-DATE-ADD-DAYS","SnO"},
    {"LYN-DATE-NOW","L"},{"LYN-JSON-FIELD","SSO"},{"LYN-JSON-INT","SSL"},{"LYN-JSON-ARR1","SO"},{"LYN-JSON-ARR2","SSO"},
    {"LYN-JSON-ADD","MS"},{"LYN-JSON-ADD-JSON","MS"},{"LYN-JSON-ADD-INT","Ml"},{"LYN-JSON-SET","MSS"},{"LYN-JSON-SET-TEXT","MSS"},{"LYN-JSON-SET-INT","MSl"},{"LYN-CSV-FROM-QUERY","SSO"},
    {"LYN-AMORT-JSON","iliiiiO"},{"LYN-ROSTER-PAYROLL","O"},
    {"LYN-COBOL-VERSION","d"},{"LYN-FMT-MONEY","lc"},{"LYN-HTML-ESCAPE-CHK","aiI"},{"LYN-AMORT-CALC","liiiig"},
    {"LYN-PAYROLL-CALC","iiie"},{"LYN-CHECK-CRLF","aiI"},{"LYN-CHECK-REDIRECT","biiI"},{"LYN-CHECK-DOTFILE","biI"},
    {NULL, NULL}};

static const HostCall *host_call(const char *name) {
    for (int i = 0; HOST[i].name; i++) if (lyn_strcasecmp(HOST[i].name, name) == 0) return &HOST[i];
    return NULL;
}
static int raw_size(char c) { return c == 'a' ? 1024 : c == 'b' ? 512 : c == 'c' ? 32 : c == 'd' ? 64 : c == 'e' ? 128 : c == 'g' ? 256 : 0; }
static bool host_out(char c) { return c != '\0' && strchr("OMILcdeg", c) != NULL; }

/* ================= DATA DIVISION ================= */

/* "Z(8)9" -> "ZZZZZZZZ9"; NULL when it is nonsense */
static char *expand_pic(const char *p) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    while (*p) {
        char c = (char)toupper((unsigned char)*p++);
        long n = 1;
        if (*p == '(') {
            char *e;
            n = strtol(p + 1, &e, 10);
            if (*e != ')' || n < 1 || n > 100000000) { lynbuf_free(&b); return NULL; }
            p = e + 1;
        }
        if (n > 2000) { /* long text: only its size matters */
            if (b.len || *p || (c != 'X' && c != 'A')) { lynbuf_free(&b); return NULL; }
            lynbuf_appendf(&b, "X*%ld", n);
            break;
        }
        while (n-- > 0) lynbuf_putc(&b, c);
    }
    return lynbuf_steal(&b);
}

static void pic_type(LynVal *f, const char *pic) {
    char *x = expand_pic(pic);
    const char *type = "other";
    long size = 0, dec = 0, n9 = 0;
    bool sgn = false;
    if (x && strncmp(x, "X*", 2) == 0) { type = "str"; size = strtol(x + 2, NULL, 10); }
    else if (x && *x) {
        bool v = false, text = false, edited = false, bad = false;
        for (const char *p = x; *p; p++) {
            if (*p == '9') { n9++; size++; if (v) dec++; }
            else if (*p == 'S') { if (p != x) bad = true; sgn = true; }
            else if (*p == 'V') { if (v) bad = true; v = true; }
            else if (*p == 'X' || *p == 'A') { text = true; size++; }
            else if (strchr("ZB0/,.+-*$CRD", *p)) { edited = true; size++; }
            else bad = true;
        }
        if (bad) type = "other";
        else if (edited) type = text ? "other" : "edit";
        else type = text ? "str" : "num";
    }
    lyn_obj_set_str(f, "type", type);
    lyn_obj_set_int(f, "size", size);
    lyn_obj_set_int(f, "digits", n9);
    lyn_obj_set_int(f, "dec", dec);
    lyn_obj_set_bool(f, "sgn", sgn);
    if (x && strcmp(type, "edit") == 0) lyn_obj_set_str(f, "pic", x);
    free(x);
}

static void usage_type(LynVal *f, const char *u) {
    static const struct { const char *u; int size; const char *native; bool sgn; } N[] = {
        {"BINARY-LONG", 4, "i32", true}, {"BINARY-INT", 4, "i32", true}, {"BINARY-DOUBLE", 8, "i64", true}, {"BINARY-LONG-LONG", 8, "i64", true},
        {"BINARY-SHORT", 2, "", true}, {"BINARY-CHAR", 1, "", true}, {"SIGNED-INT", 4, "i32", true}, {"SIGNED-LONG", 8, "i64", true},
        {"INDEX", 4, "", true}, {NULL, 0, NULL, false}};
    for (int i = 0; N[i].u; i++) if (lyn_strcasecmp(u, N[i].u) == 0) {
        lyn_obj_set_str(f, "type", "num");
        lyn_obj_set_int(f, "size", N[i].size);
        lyn_obj_set_int(f, "digits", N[i].size == 8 ? 19 : N[i].size == 4 ? 10 : 5);
        lyn_obj_set_int(f, "dec", 0);
        lyn_obj_set_bool(f, "sgn", N[i].sgn);
        lyn_obj_set_str(f, "bin", "native");
        lyn_obj_set_str(f, "native", N[i].native);
        return;
    }
    char *up = lyn_upper(u);
    if (strncmp(up, "COMPUTATIONAL", 13) == 0) { char *t = malloc(strlen(up)); sprintf(t, "COMP%s", up + 13); free(up); up = t; }
    if (!strcmp(up, "COMP-1") || !strcmp(up, "COMP-2") || !strncmp(up, "FLOAT-", 6)) lyn_obj_set_str(f, "type", "float");
    else if (!strcmp(up, "COMP-5")) lyn_obj_set_str(f, "bin", "comp5");
    else if (!strcmp(up, "COMP") || !strcmp(up, "COMP-4") || !strcmp(up, "COMP-X") || !strcmp(up, "COMP-N") || !strcmp(up, "BINARY")) lyn_obj_set_str(f, "bin", "be");
    else if (!strcmp(up, "COMP-3") || !strcmp(up, "PACKED-DECIMAL") || !strcmp(up, "COMP-6")) lyn_obj_set_str(f, "bin", "packed");
    else if (!strcmp(up, "POINTER") || !strcmp(up, "NATIONAL") || !strncmp(up, "PROGRAM-POINTER", 15)) lyn_obj_set_str(f, "type", "other");
    free(up);
}

static void settle_size(LynVal *f) {
    const char *bin = STR(f, "bin");
    int64_t d = INT(f, "digits");
    if (strcmp(STR(f, "type"), "num") != 0 || strcmp(bin, "native") == 0) return;
    if (!strcmp(bin, "be") || !strcmp(bin, "comp5")) {
        lyn_obj_set_int(f, "size", d <= 4 ? 2 : d <= 9 ? 4 : 8);
        if (!strcmp(bin, "comp5") && BOOL(f, "sgn") && !INT(f, "dec")) lyn_obj_set_str(f, "native", d > 4 && d <= 9 ? "i32" : d > 9 ? "i64" : "");
    } else if (!strcmp(bin, "packed")) lyn_obj_set_int(f, "size", d / 2 + 1);
    else lyn_obj_set_int(f, "size", d + (BOOL(f, "sep") ? 1 : 0));
}

typedef struct {
    LynModule *m;
    LynVal    *p;        /* the program */
    size_t     pos;
    size_t     cs[64], ce[64]; /* comments waiting for what comes next */
    int        nc;
    size_t     end;      /* of the text */
} PS;

static LynTok next(PS *ps) { LynTok t = lyn_next_token(&ps->m->src, ps->pos, ps->m->src.len, false); ps->pos = t.end; return t; }
static LynTok look(PS *ps) { return lyn_next_token(&ps->m->src, ps->pos, ps->m->src.len, false); }
static bool tis(PS *ps, LynTok t, const char *w) { return lyn_tok_is(&ps->m->src, t, w); }
static char *ttext(PS *ps, LynTok t) { return lyn_tok_text(&ps->m->src, t); }

static void comments_to(PS *ps, int where, bool file_level, LynVal *into) {
    for (int i = 0; i < ps->nc; i++) lyn_read_annotations(&ps->m->src, ps->cs[i], ps->ce[i], where, file_level, into);
    ps->nc = 0;
}
static void drop_comments(PS *ps) { LynVal *x = lyn_obj(); comments_to(ps, LYN_AT_NOTHING, false, x); lyn_free(x); }

static bool at_sign(PS *ps, LynTok t) {
    if (ps->m->src.text[t.start] != '@' || t.type != LYN_T_PUNCT) return false;
    size_t e = t.start + 1;
    while (e < ps->m->src.len && isalpha((unsigned char)ps->m->src.text[e])) e++;
    ERR(ps->m, t.start, "ANNOTATION", "%.*s isn't in a comment. Write it as *> %.*s", (int)(e - t.start), ps->m->src.text + t.start,
        (int)(e - t.start), ps->m->src.text + t.start);
    return true;
}

/* The next token, keeping the comments before it */
static LynTok next_c(PS *ps) {
    for (;;) {
        LynTok t = lyn_next_token(&ps->m->src, ps->pos, ps->m->src.len, true);
        ps->pos = t.end;
        if (t.type != LYN_T_COMMENT) return t;
        if (ps->nc == 64) drop_comments(ps);
        ps->cs[ps->nc] = t.start; ps->ce[ps->nc++] = t.end;
    }
}

static LynVal *literal(PS *ps, LynTok t) {
    const char *s = ps->m->src.text;
    if (t.type == LYN_T_STR) { char *x = ttext(ps, t); LynVal *v = lyn_str(x); free(x); return v; }
    if (tis(ps, t, "SPACES") || tis(ps, t, "SPACE") || tis(ps, t, "LOW-VALUES") || tis(ps, t, "LOW-VALUE")) return lyn_str("");
    if (tis(ps, t, "ZERO") || tis(ps, t, "ZEROS") || tis(ps, t, "ZEROES")) return lyn_int(0);
    char *x = ttext(ps, t), *e;
    bool neg = t.start && s[t.start - 1] == '-';
    double d = strtod(x, &e);
    LynVal *v = NULL;
    if (!*e && *x) v = strchr(x, '.') ? lyn_double(neg ? -d : d) : lyn_int((neg ? -1 : 1) * strtoll(x, NULL, 10));
    free(x);
    return v;
}

/* One entry, from its level number to the period */
static void data_entry(PS *ps, LynTok lev, const char *sect, LynVal *parents) {
    LynModule *m = ps->m;
    const LynSrc *s = &m->src;
    char *lt = ttext(ps, lev);
    int level = atoi(lt);
    free(lt);
    LynVal *anns = lyn_obj();
    comments_to(ps, LYN_AT_FIELD, false, anns);
    LynVal *f = lyn_obj();
    lyn_obj_set_int(f, "pos", (int64_t)lev.start);
    lyn_obj_set_int(f, "level", level);
    lyn_obj_set_str(f, "sect", sect);
    LynTok t = look(ps);
    char *name = NULL;
    static const char *const noname[] = {"FILLER","PIC","PICTURE","VALUE","REDEFINES","OCCURS","USAGE",NULL};
    bool filler = t.type != LYN_T_WORD;
    for (int i = 0; noname[i]; i++) if (tis(ps, t, noname[i])) filler = true;
    if (!filler) { next(ps); name = ttext(ps, t); lyn_obj_set_int(f, "pos", (int64_t)t.start); }
    else if (tis(ps, t, "FILLER")) next(ps);
    size_t clauses = ps->pos;
    LynVal *values = lyn_arr();
    const char *kind = "";
    for (;;) {
        t = next_c(ps);
        if (t.type == LYN_T_DOT) break;
        if (t.type == LYN_T_EOF || tis(ps, t, "PROCEDURE")) {
            ERR(m, lev.start, "DATA", "This entry has no period at its end");
            ps->pos = t.start;
            break;
        }
        if (at_sign(ps, t)) continue;
        if (tis(ps, t, "PIC") || tis(ps, t, "PICTURE")) {
            LynTok n = look(ps);
            if (tis(ps, n, "IS")) next(ps);
            size_t a = ps->pos, e;
            while (a < s->len && isspace((unsigned char)s->text[a])) a++;
            for (e = a; e < s->len && !isspace((unsigned char)s->text[e]); e++) {}
            if (e > a && (s->text[e - 1] == '.' || s->text[e - 1] == ',')) e--;
            char *pic = lyn_strndup(s->text + a, e - a);
            pic_type(f, pic);
            free(pic);
            ps->pos = e;
        } else if (tis(ps, t, "VALUE") || tis(ps, t, "VALUES")) {
            LynTok n = look(ps);
            if (tis(ps, n, "IS") || tis(ps, n, "ARE")) next(ps);
            n = look(ps);
            if (tis(ps, n, "ALL")) { next(ps); next(ps); lyn_obj_set_bool(f, "oddvalue", true); continue; }
            for (;;) {
                n = look(ps);
                size_t save = ps->pos;
                if (s->text[n.start] == '-' || s->text[n.start] == '+') { next(ps); n = look(ps); }
                LynVal *v = n.type == LYN_T_STR || n.type == LYN_T_WORD ? literal(ps, n) : NULL;
                if (!v) { ps->pos = save; break; }
                next(ps);
                LynVal *pair = lyn_arr();
                lyn_arr_push(pair, v);
                n = look(ps);
                if (tis(ps, n, "THRU") || tis(ps, n, "THROUGH")) {
                    next(ps);
                    n = next(ps);
                    v = literal(ps, n);
                    if (v) lyn_arr_push(pair, v);
                }
                lyn_arr_push(values, pair);
                if (level != 88) break;
            }
        } else if (tis(ps, t, "OCCURS")) {
            lyn_obj_set_bool(f, "occurs", true);
            LynTok n = next(ps);
            char *x = ttext(ps, n);
            lyn_obj_set_int(f, "times", atoi(x));
            free(x);
        } else if (tis(ps, t, "REDEFINES")) { next(ps); lyn_obj_set_bool(f, "redefines", true); }
        else if (tis(ps, t, "SEPARATE")) lyn_obj_set_bool(f, "sep", true);
        else if (tis(ps, t, "JUSTIFIED") || tis(ps, t, "JUST") || tis(ps, t, "BLANK")) lyn_obj_set_bool(f, "oddpic", true);
        else if (tis(ps, t, "IS") || tis(ps, t, "STATE") || tis(ps, t, "JSON") || tis(ps, t, "CONTEXT") || tis(ps, t, "LIVE")) {
            LynTok n = tis(ps, t, "IS") ? look(ps) : t;
            kind = "";
            static const char *const K[] = {"STATE", "JSON", "CONTEXT", "LIVE", NULL};
            for (int i = 0; K[i]; i++) if (tis(ps, n, K[i])) kind = K[i];
            if (!*kind) { /* IS COMP and the like */ continue; }
            if (n.start == t.start) { ERR(m, t.start, "DATA", "Write IS %s", kind); continue; }
            next(ps);
            size_t e = n.end;
            char *key = NULL;
            LynTok k = look(ps);
            if (k.type == LYN_T_STR && (*kind == 'C' || *kind == 'L')) { next(ps); e = k.end; key = ttext(ps, k); }
            if (*kind == 'J') lyn_obj_set_bool(f, "json", true);
            else {
                if (*STR(f, "kind")) ERR(m, t.start, "DATA", "A field is one of IS STATE, IS CONTEXT and IS LIVE");
                lyn_obj_set_str(f, "kind", *kind == 'S' ? "state" : *kind == 'C' ? "context" : "live");
                lyn_obj_set_str(f, "key", key && *key ? key : name ? name : "");
            }
            edit(m, t.start, e, "");
            free(key);
        } else if (t.type == LYN_T_WORD) {
            char *w = ttext(ps, t);
            bool digits = isdigit((unsigned char)w[0]) && strspn(w, "0123456789") == strlen(w);
            size_t b = t.start;
            while (b && (s->text[b - 1] == ' ' || s->text[b - 1] == '\t')) b--;
            if (digits && (!b || s->text[b - 1] == '\n')) {
                ERR(m, lev.start, "DATA", "This entry has no period at its end");
                ps->pos = t.start;
                free(w);
                break;
            }
            usage_type(f, w);
            free(w);
        }
    }
    /* *> @State above the field is the same as IS STATE behind it */
    static const char *const AK[][2] = {{"State", "state"}, {"Context", "context"}, {"Live", "live"}, {NULL, NULL}};
    if (lyn_obj_has(anns, "Json")) lyn_obj_set_bool(f, "json", true);
    for (int i = 0; AK[i][0]; i++) if (lyn_obj_has(anns, AK[i][0])) {
        if (*STR(f, "kind")) ERR(m, lev.start, "DATA", "A field is one of IS STATE, IS CONTEXT and IS LIVE");
        lyn_obj_set_str(f, "kind", AK[i][1]);
        lyn_obj_set_str(f, "key", lyn_as_str(AT(lyn_obj_get(lyn_obj_get(anns, AK[i][0]), "_args"), 0), ""));
    }
    lyn_free(anns);
    settle_size(f);
    char *cl = lyn_strndup(s->text + clauses, ps->pos > clauses ? ps->pos - clauses : 0);
    lyn_obj_set_str(f, "clauses", cl);
    free(cl);
    LynVal *fields = lyn_obj_get(ps->p, "fields");
    if (level == 88) {
        lyn_obj_set_str(f, "type", "cond");
        size_t n = LEN(parents);
        lyn_obj_set_str(f, "parent", n ? STR(AT(parents, n - 1), "name") : "");
        lyn_obj_set(f, "values", values);
        values = NULL;
    } else {
        if (!*STR(f, "type")) lyn_obj_set_str(f, "type", "group");
        if (LEN(values)) lyn_obj_set(f, "value", lyn_clone(AT(AT(values, 0), 0)));
        while (LEN(parents) && (level == 1 || level == 77 || INT(AT(parents, LEN(parents) - 1), "level") >= level)) {
            parents->u.a.len--;
            lyn_free(parents->u.a.items[parents->u.a.len]);
        }
        if (LEN(parents)) {
            const LynVal *up = AT(parents, LEN(parents) - 1);
            if (BOOL(up, "occurs")) lyn_obj_set_bool(f, "occurs", true);
            lyn_obj_set_str(f, "parent", STR(up, "name"));
            /* the sizes of the groups above */
            int64_t add = BOOL(f, "redefines") ? 0 : INT(f, "size") * (INT(f, "times") ? INT(f, "times") : 1);
            for (size_t i = LEN(parents); add && i-- > 0;) {
                LynVal *g = lyn_field(ps->p, STR(AT(parents, i), "name"));
                if (g) lyn_obj_set_int(g, "size", INT(g, "size") + add);
                add *= INT(AT(parents, i), "times") ? INT(AT(parents, i), "times") : 1;
            }
        }
        LynVal *mine = lyn_obj();
        lyn_obj_set_str(mine, "name", name ? name : "");
        lyn_obj_set_int(mine, "level", level);
        lyn_obj_set_int(mine, "times", INT(f, "times"));
        lyn_obj_set_bool(mine, "occurs", BOOL(f, "occurs"));
        lyn_arr_push(parents, mine);
    }
    lyn_free(values);
    if (!name || level == 66) { lyn_free(f); free(name); return; }
    lyn_obj_set_str(f, "name", name);
    char *js = lyn_strdup(name), *up = lyn_upper(name);
    for (char *q = js; *q; q++) if (*q == '-') *q = '_';
    lyn_obj_set_str(f, "js", js);
    const char *type = STR(f, "type");
    if (*STR(f, "kind")) {
        if (BOOL(f, "occurs") || (strcmp(type, "num") && strcmp(type, "str")) || strcmp(sect, "ws"))
            ERR(m, INT(f, "pos"), "DATA", "IS %s is for a single PIC X or PIC 9 field in WORKING-STORAGE", *STR(f, "kind") == 's' ? "STATE" : *STR(f, "kind") == 'c' ? "CONTEXT" : "LIVE");
        const char *v = lyn_obj_get_str(f, "value", "");
        if (strcmp(type, "str") == 0 && (strcmp(STR(f, "kind"), "live") == 0 || (strcmp(STR(f, "kind"), "context") == 0 && (*v == '{' || *v == '['))))
            lyn_obj_set_bool(f, "json", true);
    }
    if (BOOL(f, "json") && strcmp(type, "str")) ERR(m, INT(f, "pos"), "DATA", "IS JSON is for a PIC X field");
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *o = fields->u.o.entries[i].val;
        if (strcmp(STR(o, "js"), js) == 0 && strcmp(fields->u.o.entries[i].key, up) != 0)
            ERR(m, INT(f, "pos"), "DATA", "%s and %s are the same name in the browser. Rename one", STR(o, "name"), name);
    }
    if (lyn_obj_has(fields, up)) { lyn_obj_set_bool(lyn_obj_get(fields, up), "twice", true); lyn_free(f); }
    else lyn_obj_set(fields, up, f);
    free(up); free(js); free(name);
}

static bool starts(PS *ps, LynTok t, const char *division) {
    if (!tis(ps, t, division)) return false;
    return tis(ps, lyn_next_token(&ps->m->src, t.end, ps->m->src.len, false), "DIVISION");
}

static void data_division(PS *ps) {
    const char *sect = "ws";
    LynVal *parents = lyn_arr();
    for (;;) {
        LynTok t = next_c(ps);
        if (t.type == LYN_T_EOF || starts(ps, t, "PROCEDURE") || tis(ps, t, "END")) { ps->pos = t.start; break; }
        if (at_sign(ps, t)) continue;
        LynTok n = look(ps);
        if (t.type == LYN_T_WORD && tis(ps, n, "SECTION")) {
            drop_comments(ps);
            next(ps);
            LynTok d = next(ps);
            bool ws = tis(ps, t, "WORKING-STORAGE") || tis(ps, t, "LOCAL-STORAGE");
            sect = ws ? "ws" : tis(ps, t, "LINKAGE") ? "link" : "file";
            /* New values for every call: WORKING-STORAGE would keep what the last visitor left in it */
            if (ws && !lyn_obj_has(ps->p, "ws_end")) {
                edit(ps->m, t.start, d.end, "LOCAL-STORAGE SECTION.");
                lyn_obj_set_int(ps->p, "ws_end", (int64_t)d.end);
            } else if (ws) edit(ps->m, t.start, d.end, "");
            continue;
        }
        const char *w = ps->m->src.text + t.start;
        if (t.type == LYN_T_WORD && isdigit((unsigned char)*w)) { data_entry(ps, t, sect, parents); continue; }
        while (t.type != LYN_T_DOT && t.type != LYN_T_EOF) t = next(ps); /* FD, SELECT ... */
    }
    drop_comments(ps);
    lyn_free(parents);
}

/* ================= PROCEDURE DIVISION, first pass: calls, markup, paragraphs ================= */

static bool arg_ends(PS *ps, LynTok t) {
    static const char *const W[] = {"ON", "NOT", "RETURNING", "GIVING", "ELSE", "WHEN", "EXCEPTION", "OVERFLOW", NULL};
    if (t.type == LYN_T_EOF || t.type == LYN_T_DOT) return true;
    if (t.type != LYN_T_WORD) return false;
    const char *w = ps->m->src.text + t.start;
    if (t.end - t.start > 4 && lyn_strncasecmp(w, "END-", 4) == 0) return true;
    for (int i = 0; W[i]; i++) if (tis(ps, t, W[i])) return true;
    return lyn_is_verb(w, t.end - t.start);
}

static void read_call(PS *ps, LynTok call) {
    LynModule *m = ps->m;
    LynTok t = next(ps);
    if (t.type != LYN_T_STR) {
        ERR(m, t.start, "CALL", "CALL takes the name of the program in quotes, so that it can be checked");
        return;
    }
    LynVal *c = lyn_obj(), *args = lyn_arr();
    char *name = ttext(ps, t);
    lyn_obj_set_str(c, "name", name);
    free(name);
    lyn_obj_set_int(c, "pos", (int64_t)call.start);
    lyn_obj_set_int(c, "ns", (int64_t)t.start);
    lyn_obj_set_int(c, "ne", (int64_t)t.end);
    lyn_obj_set(c, "args", args);
    t = look(ps);
    if (tis(ps, t, "USING")) {
        next(ps);
        lyn_obj_set_int(c, "us", (int64_t)ps->pos);
        char by[16] = "";
        for (t = look(ps); !arg_ends(ps, t); t = look(ps)) {
            next(ps);
            if (at_sign(ps, t)) continue;
            if (tis(ps, t, "BY")) continue;
            if (tis(ps, t, "REFERENCE") || tis(ps, t, "CONTENT") || tis(ps, t, "VALUE")) { char *b = ttext(ps, t); snprintf(by, sizeof(by), "%s", b); free(b); continue; }
            LynVal *a = lyn_obj();
            const char *k = "other";
            char ch = m->src.text[t.start];
            if (t.type == LYN_T_STR) { k = "text"; char *x = ttext(ps, t); lyn_obj_set_str(a, "text", x); free(x); }
            else if (ch == '-' || ch == '+') { t.end = next(ps).end; k = "number"; }
            else if (isdigit((unsigned char)ch)) k = "number";
            else if (t.type == LYN_T_WORD) {
                char *x = ttext(ps, t);
                lyn_obj_set_str(a, "name", x);
                static const char *const F[] = {"SPACES", "SPACE", "ZERO", "ZEROS", "ZEROES", "LOW-VALUES", "HIGH-VALUES", "QUOTE", "QUOTES", "NULL", "OMITTED", NULL};
                k = "field";
                for (int i = 0; F[i]; i++) if (lyn_strcasecmp(x, F[i]) == 0) k = "figurative";
                if (lyn_strcasecmp(x, "LENGTH") == 0 || lyn_strcasecmp(x, "ADDRESS") == 0 || lyn_strcasecmp(x, "FUNCTION") == 0) {
                    k = "other";
                    LynTok n = next(ps);
                    if (tis(ps, n, "OF")) n = next(ps);
                    t.end = n.end;
                }
                free(x);
                if (m->src.text[t.end] == '(' || (look(ps).type == LYN_T_PUNCT && m->src.text[look(ps).start] == '(')) {
                    int d = 0;
                    bool mod = false;
                    do {
                        LynTok n = next(ps);
                        if (n.type == LYN_T_EOF) break;
                        char q = n.type == LYN_T_PUNCT ? m->src.text[n.start] : 'x';
                        d += q == '(' ? 1 : q == ')' ? -1 : 0;
                        if (q == ':') mod = true;
                        t.end = n.end;
                    } while (d > 0);
                    if (*k == 'f') k = mod ? "part" : "element";
                }
                LynTok n = look(ps);
                if (tis(ps, n, "OF") || tis(ps, n, "IN")) { next(ps); t.end = next(ps).end; if (*k == 'f') k = "part"; }
            }
            lyn_obj_set_str(a, "kind", k);
            lyn_obj_set_str(a, "by", by);
            lyn_obj_set_int(a, "s", (int64_t)t.start);
            lyn_obj_set_int(a, "e", (int64_t)t.end);
            lyn_arr_push(args, a);
        }
        lyn_obj_set_int(c, "ue", (int64_t)(LEN(args) ? INT(AT(args, LEN(args) - 1), "e") : INT(c, "us")));
    }
    lyn_arr_push(lyn_obj_get(ps->p, "calls"), c);
}

/* RETURN ( <markup> ). or RENDER <markup> END-RENDER */
static bool read_markup(PS *ps, LynTok word) {
    LynModule *m = ps->m;
    const LynSrc *s = &m->src;
    bool ret = tis(ps, word, "RETURN");
    LynTok t = look(ps);
    char c = t.type == LYN_T_PUNCT ? s->text[t.start] : '\0';
    if (ret ? c != '(' && c != '<' : c != '<') return false;
    if (c == '(') next(ps);
    LynParser p = {.src = s, .pos = ps->pos, .len = s->len};
    LynVal *v = lyn_obj();
    lyn_obj_set_int(v, "pos", (int64_t)word.start);
    lyn_obj_set(v, "markup", lyn_parse_element(&p));
    lyn_arr_push(lyn_obj_get(ps->p, "views"), v);
    ps->pos = p.pos;
    if (p.bad) { /* go on after the program, instead of reading the rest of the markup as COBOL */
        lyn_obj_set_bool(ps->p, "broken", true);
        size_t q = p.pos;
        while (q < s->len) {
            LynTok w = {LYN_T_WORD, q, q + 11};
            if (q + 11 < s->len && (q == 0 || isspace((unsigned char)s->text[q - 1])) &&
                (lyn_tok_is(s, w, "END PROGRAM") || (w.end = q + 12, lyn_tok_is(s, w, "END FUNCTION")))) break;
            q++;
        }
        ps->pos = q;
        return true;
    }
    t = next(ps);
    if (ret ? (c == '(' && s->text[t.start] != ')') : !tis(ps, t, "END-RENDER"))
        ERR(m, t.start, "MARKUP", ret ? "Expected ) after the markup. Put one element, or <>...</>, around all of it" : "Expected END-RENDER after the markup");
    if (ret && c == '<') { ps->pos = p.pos; t.end = p.pos; }
    LynTok d = look(ps);
    bool dot = d.type == LYN_T_DOT;
    size_t end = t.end;
    if (dot) {
        next(ps);
        LynTok n = look(ps);
        /* "RETURN ( ... )." inside an IF: there a period would end the IF, so it is left out of the COBOL */
        if (tis(ps, n, "END-IF") || tis(ps, n, "ELSE") || tis(ps, n, "WHEN") || tis(ps, n, "END-EVALUATE") || tis(ps, n, "END-PERFORM")) { dot = false; end = d.end; }
        else end = d.start; /* the period stays */
    }
    lyn_obj_set_bool(v, "dot", dot);
    lyn_obj_set_int(v, "end", (int64_t)end);
    return true;
}

static void procedure_division(PS *ps) {
    LynModule *m = ps->m;
    LynVal *p = ps->p, *paras = lyn_obj_get(p, "paras");
    LynTok t = next(ps); /* DIVISION */
    bool returning = false;
    for (t = next(ps); t.type != LYN_T_DOT && t.type != LYN_T_EOF; t = next(ps)) {
        if (tis(ps, t, "USING") || tis(ps, t, "BY") || tis(ps, t, "REFERENCE")) continue;
        if (tis(ps, t, "VALUE")) { lyn_obj_set_bool(p, "byvalue", true); continue; }
        if (tis(ps, t, "RETURNING") || tis(ps, t, "GIVING")) { returning = true; continue; }
        if (t.type != LYN_T_WORD) continue;
        char *n = ttext(ps, t);
        if (returning) lyn_obj_set_str(p, "returning", n);
        else lyn_arr_push(lyn_obj_get(p, "using"), lyn_str(n));
        free(n);
    }
    lyn_obj_set_int(p, "body", (int64_t)t.end);
    bool sentence = true;
    for (;;) {
        t = next_c(ps);
        drop_comments(ps);
        if (t.type == LYN_T_EOF) break;
        if (t.type == LYN_T_DOT) { sentence = true; continue; }
        if (at_sign(ps, t)) continue;
        LynTok n = look(ps);
        if (tis(ps, t, "END") && (tis(ps, n, "PROGRAM") || tis(ps, n, "FUNCTION"))) { ps->pos = t.start; break; }
        if (starts(ps, t, "IDENTIFICATION") || starts(ps, t, "ID") || tis(ps, t, "PROGRAM-ID") || tis(ps, t, "FUNCTION-ID")) {
            ERR(m, t.start, "SYNTAX", "The program above this one has no END PROGRAM %s.", STR(p, "name"));
            ps->pos = t.start;
            break;
        }
        if (t.type != LYN_T_WORD) { sentence = false; continue; }
        const char *w = m->src.text + t.start;
        size_t wl = t.end - t.start;
        if (sentence && !lyn_is_verb(w, wl) && (n.type == LYN_T_DOT || tis(ps, n, "SECTION"))) {
            char *x = ttext(ps, t), *u = lyn_upper(x);
            LynVal *pa = lyn_obj();
            lyn_obj_set_str(pa, "name", x);
            lyn_obj_set_int(pa, "pos", (int64_t)t.start);
            if (lyn_obj_has(paras, u)) { ERR(m, t.start, "SYNTAX", "There are two paragraphs %s", x); lyn_free(pa); }
            else lyn_obj_set(paras, u, pa);
            free(u); free(x);
            if (n.type != LYN_T_DOT) next(ps);
            next(ps);
            continue;
        }
        sentence = false;
        if (tis(ps, t, "CALL")) read_call(ps, t);
        else if (tis(ps, t, "RETURN") || tis(ps, t, "RENDER")) { if (read_markup(ps, t) && LEN(lyn_obj_get(p, "views")) && BOOL(AT(lyn_obj_get(p, "views"), LEN(lyn_obj_get(p, "views")) - 1), "dot")) sentence = true; }
        else if (tis(ps, t, "STOP")) ERR(m, t.start, "SYNTAX", "STOP ends the whole server. Write GOBACK");
        else if (tis(ps, t, "ACCEPT")) {
            LynTok x = next(ps);
            (void)x;
            if (!tis(ps, look(ps), "FROM")) ERR(m, t.start, "SYNTAX", "ACCEPT waits for a keyboard, and a server has none");
        } else if (tis(ps, t, "FUNCTION") && n.type == LYN_T_WORD) {
            char *x = ttext(ps, n);
            lyn_obj_set_int(lyn_obj_get(p, "fnuse"), x, (int64_t)n.start);
            free(x);
        }
    }
    lyn_obj_set_int(p, "body_end", (int64_t)ps->pos);
}

/* ================= PROCEDURE DIVISION, second pass: what happens under which condition ================= */

/* Nodes: {k:"do",s,e} a statement; {k:"if",cs,ce,then,else}; {k:"case",s,e,whens:[{conds:[{s,e}],body}]};
 * {k:"view",v}; {k:"run",name,s,e} PERFORM of a paragraph; {k:"loop",s,e,body}; {k:"call",c}; {k:"end"}; {k:"go"} */
typedef struct { PS *ps; LynVal *p; size_t pos, end; bool dot, odd; int depth; } FL;

static LynTok fnext(FL *f) { LynTok t = lyn_next_token(&f->ps->m->src, f->pos, f->end, false); f->pos = t.end; return t; }
static LynTok flook(FL *f) { return lyn_next_token(&f->ps->m->src, f->pos, f->end, false); }
static LynVal *fnode(const char *k, size_t s) { LynVal *n = lyn_obj(); lyn_obj_set_str(n, "k", k); lyn_obj_set_int(n, "s", (int64_t)s); return n; }
static bool verb(FL *f, LynTok t) { return t.type == LYN_T_WORD && lyn_is_verb(f->ps->m->src.text + t.start, t.end - t.start); }
static bool is_end(FL *f, LynTok t) { return t.type == LYN_T_WORD && t.end - t.start > 4 && lyn_strncasecmp(f->ps->m->src.text + t.start, "END-", 4) == 0; }

static const LynVal *by_pos(const LynVal *arr, size_t pos, int *idx) {
    for (size_t i = 0; i < LEN(arr); i++) if ((size_t)INT(AT(arr, i), "pos") == pos) { if (idx) *idx = (int)i; return AT(arr, i); }
    return NULL;
}

static LynVal *block(FL *f);

static void statement_flow(FL *f, LynVal *out, LynTok t) {
    PS *ps = f->ps;
    LynVal *n;
    int idx;
    const LynVal *v = by_pos(lyn_obj_get(f->p, "views"), t.start, &idx);
    if (v) {
        n = fnode("view", t.start);
        lyn_obj_set_int(n, "v", idx);
        f->pos = (size_t)INT(v, "end");
        lyn_arr_push(out, n);
        return;
    }
    const LynVal *c = by_pos(lyn_obj_get(f->p, "calls"), t.start, &idx);
    if (c) {
        n = fnode("call", t.start);
        lyn_obj_set_int(n, "c", idx);
        lyn_arr_push(out, n);
        f->pos = lyn_obj_has(c, "ue") ? (size_t)INT(c, "ue") : (size_t)INT(c, "ne");
        t = flook(f);
        if (tis(ps, t, "END-CALL")) fnext(f);
        else if (t.type == LYN_T_WORD && !verb(f, t) && !is_end(f, t) && !tis(ps, t, "ELSE") && !tis(ps, t, "WHEN")) {
            /* ON EXCEPTION, RETURNING: up to the next statement, and that one depends on it */
            while (t = flook(f), t.type == LYN_T_WORD && !verb(f, t) && !is_end(f, t)) { if (tis(ps, t, "EXCEPTION") || tis(ps, t, "OVERFLOW")) f->odd = true; fnext(f); }
            lyn_obj_set_bool(n, "odd", true);
        }
        return;
    }
    if (tis(ps, t, "IF")) {
        n = fnode("if", t.start);
        lyn_obj_set_int(n, "cs", (int64_t)f->pos);
        LynTok x;
        size_t ce = f->pos;
        while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && !verb(f, x) && !tis(ps, x, "THEN") && !tis(ps, x, "NEXT") && !tis(ps, x, "ELSE") && !is_end(f, x)) { fnext(f); ce = x.end; }
        lyn_obj_set_int(n, "ce", (int64_t)ce);
        if (tis(ps, x, "THEN")) fnext(f);
        lyn_obj_set_int(n, "ts", (int64_t)flook(f).start);
        lyn_obj_set(n, "then", block(f));
        LynVal *other = NULL;
        if (!f->dot && tis(ps, flook(f), "ELSE")) { fnext(f); other = block(f); }
        lyn_obj_set(n, "else", other ? other : lyn_arr());
        if (!f->dot && tis(ps, flook(f), "END-IF")) fnext(f);
        lyn_arr_push(out, n);
        return;
    }
    if (tis(ps, t, "EVALUATE")) {
        n = fnode("case", t.start);
        lyn_obj_set_int(n, "cs", (int64_t)f->pos);
        LynTok x;
        size_t ce = f->pos;
        while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && !tis(ps, x, "WHEN")) { fnext(f); ce = x.end; }
        lyn_obj_set_int(n, "ce", (int64_t)ce);
        LynVal *whens = lyn_arr();
        lyn_obj_set(n, "whens", whens);
        while (!f->dot && tis(ps, flook(f), "WHEN")) {
            LynVal *w = lyn_obj(), *conds = lyn_arr();
            while (tis(ps, flook(f), "WHEN")) {
                fnext(f);
                LynVal *r = lyn_obj();
                lyn_obj_set_int(r, "s", (int64_t)f->pos);
                size_t e = f->pos;
                while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && !verb(f, x) && !tis(ps, x, "WHEN") && !is_end(f, x)) { fnext(f); e = x.end; }
                lyn_obj_set_int(r, "e", (int64_t)e);
                lyn_arr_push(conds, r);
            }
            lyn_obj_set(w, "conds", conds);
            lyn_obj_set_int(w, "ts", (int64_t)flook(f).start);
            lyn_obj_set(w, "body", block(f));
            lyn_arr_push(whens, w);
        }
        if (!f->dot && tis(ps, flook(f), "END-EVALUATE")) fnext(f);
        lyn_arr_push(out, n);
        return;
    }
    if (tis(ps, t, "PERFORM")) {
        LynTok x = flook(f), y = lyn_next_token(&ps->m->src, x.end, f->end, false);
        char *name = x.type == LYN_T_WORD ? ttext(ps, x) : lyn_strdup("");
        if (lyn_paragraph(f->p, name) && !tis(ps, y, "TIMES")) {
            n = fnode("run", t.start);
            lyn_obj_set_str(n, "name", name);
            fnext(f);
            size_t e = x.end;
            while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && !verb(f, x) && !is_end(f, x) && !tis(ps, x, "ELSE") && !tis(ps, x, "WHEN")) { lyn_obj_set_bool(n, "loop", true); fnext(f); e = x.end; }
            lyn_obj_set_int(n, "e", (int64_t)e);
        } else {
            n = fnode("loop", t.start);
            while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && !verb(f, x) && !is_end(f, x)) fnext(f);
            lyn_obj_set(n, "body", block(f));
            if (!f->dot && tis(ps, flook(f), "END-PERFORM")) fnext(f);
            lyn_obj_set_int(n, "e", (int64_t)f->pos);
        }
        free(name);
        lyn_arr_push(out, n);
        return;
    }
    if (tis(ps, t, "GOBACK") || (tis(ps, t, "EXIT") && (tis(ps, flook(f), "PROGRAM") || tis(ps, flook(f), "FUNCTION")))) {
        if (tis(ps, t, "EXIT")) fnext(f);
        lyn_arr_push(out, fnode("end", t.start));
        return;
    }
    LynTok x = flook(f);
    bool go = tis(ps, t, "GO") || tis(ps, t, "ALTER") || (tis(ps, t, "EXIT") && (tis(ps, x, "PARAGRAPH") || tis(ps, x, "SECTION") || tis(ps, x, "PERFORM")));
    if (!verb(f, t) && tis(ps, t, "NEXT")) go = true; /* NEXT SENTENCE */
    size_t e = t.end;
    bool cond = false;
    if (tis(ps, t, "EXIT") && !go) { return; }
    while (x = flook(f), x.type != LYN_T_EOF && x.type != LYN_T_DOT && (!verb(f, x) || (go && x.start == e + 1 && !verb(f, t))) && !tis(ps, x, "ELSE") && !tis(ps, x, "WHEN")) {
        if (is_end(f, x)) {
            static const char *const mine[] = {"END-IF", "END-EVALUATE", "END-PERFORM", NULL};
            bool outer = false;
            for (int i = 0; mine[i]; i++) outer = outer || tis(ps, x, mine[i]);
            if (outer) break;
        }
        cond = tis(ps, x, "ERROR") || tis(ps, x, "OVERFLOW") || tis(ps, x, "EXCEPTION") || tis(ps, x, "END") || tis(ps, x, "KEY");
        fnext(f);
        e = x.end;
    }
    n = fnode(go ? "go" : "do", t.start);
    lyn_obj_set_int(n, "e", (int64_t)e);
    if (f->odd) lyn_obj_set_bool(n, "odd", true);
    f->odd = cond;
    lyn_arr_push(out, n);
}

static LynVal *block(FL *f) {
    LynVal *out = lyn_arr();
    if (++f->depth > 201) { /* (the paragraph itself is the first) */
        ERR(f->ps->m, f->pos, "SYNTAX", "These statements are nested more than 200 deep: put the inner ones in a paragraph of their own");
        f->pos = f->end;
    }
    while (!f->dot) {
        LynTok t = flook(f);
        if (t.type == LYN_T_EOF) break;
        if (t.type == LYN_T_DOT) { fnext(f); f->dot = true; break; }
        if (tis(f->ps, t, "ELSE") || tis(f->ps, t, "WHEN") || tis(f->ps, t, "END-IF") || tis(f->ps, t, "END-EVALUATE") || tis(f->ps, t, "END-PERFORM")) break;
        fnext(f);
        if (is_end(f, t)) { f->odd = false; continue; }
        if (t.type != LYN_T_WORD) continue;
        statement_flow(f, out, t);
    }
    f->depth--;
    return out;
}

static void read_flow(PS *ps, LynVal *p) {
    FL f = {ps, p, (size_t)INT(p, "body"), (size_t)INT(p, "body_end"), false, false, 0};
    LynVal *paras = lyn_obj_get(p, "paras"), *list = lyn_arr();
    lyn_obj_set(p, "flow", list);
    while (f.pos < f.end) {
        LynTok t = flook(&f);
        if (t.type == LYN_T_EOF) break;
        if (t.type == LYN_T_DOT) { fnext(&f); continue; }
        LynVal *pa = NULL;
        for (size_t i = 0; i < paras->u.o.len; i++) if ((size_t)INT(paras->u.o.entries[i].val, "pos") == t.start) pa = paras->u.o.entries[i].val;
        if (pa) {
            LynVal *body = lyn_arr();
            lyn_obj_set(pa, "body", body);
            LynVal *n = fnode("para", t.start);
            lyn_obj_set_str(n, "name", STR(pa, "name"));
            lyn_arr_push(lyn_obj_get(p, "flow"), n);
            list = body;
            while (t = fnext(&f), t.type != LYN_T_DOT && t.type != LYN_T_EOF) {}
            continue;
        }
        f.dot = false;
        size_t before = f.pos;
        LynVal *b = block(&f);
        for (size_t i = 0; i < LEN(b); i++) lyn_arr_push(list, lyn_clone(AT(b, i)));
        lyn_free(b);
        if (f.pos == before) fnext(&f);
    }
}

const LynVal *lyn_paragraph(const LynVal *prog, const char *name) {
    char *u = lyn_upper(name);
    const LynVal *p = lyn_obj_get(lyn_obj_get(prog, "paras"), u);
    free(u);
    return p;
}

/* ================= Programs and files ================= */

/* GnuCOBOL takes program names of up to 31 characters: a longer one is cut and made unique */
void lyn_program_symbol(const char *prefix, const char *ns, const char *name, char *out, size_t cap) {
    char full[512];
    snprintf(full, sizeof(full), "%s%s%s%s", prefix, ns, *ns ? "-" : "", name);
    for (char *p = full; *p; p++) if (*p == '.') *p = '-';
    if (strlen(full) > 31) {
        char hex[65], head[32];
        lyn_sha256_hex((const uint8_t *)full, strlen(full), hex);
        snprintf(head, sizeof(head), "%.*s", (int)(22 - strlen(prefix)), name);
        while (*head && head[strlen(head) - 1] == '-') head[strlen(head) - 1] = '\0';
        snprintf(full, sizeof(full), "%s%s-%.8s", prefix, head, hex);
    }
    snprintf(out, cap, "%s", full);
}

static bool good_namespace(const char *s) {
    for (;;) {
        if (!isalpha((unsigned char)*s)) return false;
        while (isalnum((unsigned char)*s) || *s == '_') s++;
        if (!*s) return true;
        if (*s++ != '.') return false;
    }
}

static void read_program(PS *ps, LynTok first) {
    LynModule *m = ps->m;
    LynVal *p = ps->p = lyn_obj(), *anns = lyn_obj();
    bool is_first = LEN(m->progs) == 0;
    comments_to(ps, LYN_AT_PROGRAM, is_first, anns);
    static const char *const empty[] = {"fields", "paras", "fnuse", "rpc", "uses", NULL}, *const lists[] = {"using", "calls", "views", NULL};
    for (int i = 0; empty[i]; i++) lyn_obj_set(p, empty[i], lyn_obj());
    for (int i = 0; lists[i]; i++) lyn_obj_set(p, lists[i], lyn_arr());
    lyn_obj_set(p, "anns", anns);
    LynVal *nsv = lyn_obj_get(anns, "Namespace");
    if (nsv) {
        const char *ns = lyn_as_str(AT(lyn_obj_get(nsv, "_args"), 0), "");
        if (!good_namespace(ns)) ERR(m, INT(nsv, "_pos"), "NAMESPACE", "\"%s\" isn't a namespace. Write names with periods between them: @Namespace(\"shop.pages\")", ns);
        else { free(m->ns); m->ns = lyn_strdup(ns); }
    }
    LynVal *u = lyn_obj_get(anns, "Use");
    for (size_t i = 0; i < LEN(u); i++) lyn_arr_push(m->uses, lyn_clone(AT(u, i)));
    lyn_obj_del(anns, "Use");
    lyn_obj_del(anns, "Namespace");

    LynTok t = first;
    if (!tis(ps, t, "PROGRAM-ID") && !tis(ps, t, "FUNCTION-ID")) { next(ps); next(ps); t = next_c(ps); }
    drop_comments(ps);
    bool fn = tis(ps, t, "FUNCTION-ID");
    if (!fn && !tis(ps, t, "PROGRAM-ID")) { ERR(m, t.start, "SYNTAX", "Expected PROGRAM-ID. and the name of the program"); lyn_free(p); ps->p = NULL; return; }
    size_t hs = t.start;
    t = next(ps);
    if (t.type == LYN_T_DOT) t = next(ps);
    char *name = ttext(ps, t);
    lyn_obj_set_int(p, "pos", (int64_t)t.start);
    bool good = isalpha((unsigned char)name[0]) != 0;
    for (char *q = name; *q; q++) good = good && (isalnum((unsigned char)*q) || *q == '-' || *q == '_');
    if (!good) ERR(m, t.start, "SYNTAX", "\"%s\" isn't a name for a program", name);
    while (t = next(ps), t.type != LYN_T_DOT && t.type != LYN_T_EOF) {}
    lyn_obj_set_str(p, "name", name);
    char sym[128], q[512];
    lyn_program_symbol("APP-", m->ns, name, sym, sizeof(sym));
    snprintf(q, sizeof(q), "%s%s%s", m->ns, *m->ns ? "." : "", name);
    lyn_obj_set_str(p, "qname", q);
    lyn_obj_set_str(p, "sym", fn ? name : sym);
    lyn_obj_set_bool(p, "isfn", fn);
    lyn_obj_set_int(p, "head", (int64_t)hs);
    if (!fn) { snprintf(q, sizeof(q), "PROGRAM-ID. %s IS RECURSIVE.", sym); edit(m, hs, t.end, q); }
    lyn_obj_set_int(p, "env", (int64_t)t.end);

    for (;;) {
        t = next_c(ps);
        if (t.type == LYN_T_EOF) break;
        if (at_sign(ps, t)) continue;
        if (starts(ps, t, "ENVIRONMENT")) lyn_obj_set_int(p, "hasenv", (int64_t)t.start);
        else if (tis(ps, t, "REPOSITORY")) lyn_obj_set_bool(p, "repo", true);
        else if (starts(ps, t, "DATA")) { drop_comments(ps); next(ps); next(ps); data_division(ps); }
        else if (starts(ps, t, "PROCEDURE")) { drop_comments(ps); procedure_division(ps); }
        else if (tis(ps, t, "END") && (tis(ps, look(ps), "PROGRAM") || tis(ps, look(ps), "FUNCTION"))) {
            next(ps);
            LynTok n = next(ps);
            char *en = ttext(ps, n);
            if (lyn_strcasecmp(en, name) != 0) ERR(m, n.start, "SYNTAX", "This is the end of %s", name);
            if (!fn) edit(m, n.start, n.end, sym);
            free(en);
            if (look(ps).type == LYN_T_DOT) next(ps);
            break;
        } else if (tis(ps, t, "IDENTIFICATION") || tis(ps, t, "PROGRAM-ID") || tis(ps, t, "FUNCTION-ID")) { ps->pos = t.start; break; }
    }
    drop_comments(ps);

    size_t nv = LEN(lyn_obj_get(p, "views"));
    static const char *const FN[] = {"Public", "Rpc", "Auth", "Permission", "RateLimit", "Admin", "Scheduled", "Job", "Service", "Params", NULL};
    const char *kind = nv ? "component" : lyn_obj_has(anns, "Endpoint") ? "endpoint" : lyn_obj_has(anns, "Init") ? "init" : "helper";
    if (nv && (lyn_obj_has(anns, "Route") || (strstr(m->path, "/ui/pages/") || strstr(m->path, "/src/pages/")))) kind = "page";
    for (int i = 0; FN[i] && strcmp(kind, "helper") == 0; i++) if (lyn_obj_has(anns, FN[i])) kind = "function";
    if (fn && strcmp(kind, "helper") != 0) ERR(m, INT(p, "pos"), "SYNTAX", "%s is a FUNCTION-ID: for use inside this file, without annotations or markup", name);
    lyn_obj_set_str(p, "kind", kind);
    lyn_check_annotations(&m->src, anns, strcmp(kind, "helper") == 0 ? "function" : kind, name);
    const LynVal *cron = lyn_obj_get(anns, "Scheduled");
    if (cron) {
        const char *when = lyn_as_str(AT(lyn_obj_get(cron, "_args"), 0), "");
        m->src.errors = m->warnings; /* the app starts, and its other tasks run */
        if (!lyn_cron_valid(when)) ERR(m, INT(p, "pos"), "ANNOTATION", "@Scheduled(\"%s\") isn't a time, so it never runs. It takes minute, hour, day, month and day of the week, for example @Scheduled(\"30 8 * * 1-5\")", when);
        m->src.errors = m->errors;
    }
    if (!BOOL(p, "broken")) read_flow(ps, p);
    else lyn_obj_set(p, "flow", lyn_arr());
    lyn_arr_push(m->progs, p);
    ps->p = NULL;
    free(name);
}

static LynModule *module_new(const char *source, const char *path, LynVal *errors, LynVal *warnings) {
    LynModule *m = calloc(1, sizeof(LynModule));
    m->path = lyn_strdup(path);
    m->ns = lyn_strdup("");
    m->uses = lyn_arr();
    m->progs = lyn_arr();
    m->tail = lyn_arr();
    m->errors = errors;
    m->warnings = warnings;
    lyn_src_init(&m->src, source, m->path, errors);
    PS ps = {.m = m};
    bool lost = false;
    for (;;) {
        LynTok t = next_c(&ps);
        if (t.type == LYN_T_EOF) break;
        if (m->src.text[t.start] == '>' && m->src.text[t.start + 1] == '>') { /* directive */
            size_t e = t.start;
            while (m->src.text[e] != '\n') e++;
            char *l = lyn_strndup(m->src.text + t.start, e - t.start), *u = lyn_upper(l);
            if (!strstr(u, "SOURCE") || !strstr(u, "FREE")) ERR(m, t.start, "SYNTAX", "Only >>SOURCE FORMAT FREE can stand here");
            edit(m, t.start, e, "");
            free(u); free(l);
            ps.pos = e;
            continue;
        }
        if (at_sign(&ps, t)) { lost = true; while (m->src.text[ps.pos] != '\n') ps.pos++; continue; }
        if (starts(&ps, t, "IDENTIFICATION") || starts(&ps, t, "ID") || tis(&ps, t, "PROGRAM-ID") || tis(&ps, t, "FUNCTION-ID")) { lost = false; read_program(&ps, t); continue; }
        size_t ls = t.start, e = t.start;
        while (ls && m->src.text[ls - 1] != '\n') ls--;
        while (m->src.text[e] != '\n') e++;
        if (lyn_has_annotation_name(m->src.text + ls, e - ls))
            ERR(m, t.start, "ANNOTATION", "An annotation stands in a comment that starts with *>, for example *> @Auth. This line would do nothing");
        else if (!lost) ERR(m, t.start, "SYNTAX", "Expected IDENTIFICATION DIVISION. here: a file has one program after another, with comments that start with *>");
        lost = true;
        ps.pos = e;
    }
    drop_comments(&ps);
    return m;
}

static void module_free(LynModule *m) {
    if (!m) return;
    lyn_src_free(&m->src);
    for (int i = 0; i < m->ned; i++) free(m->ed[i].text);
    free(m->ed);
    free(m->path); free(m->ns);
    lyn_free(m->uses); lyn_free(m->progs); lyn_free(m->tail);
    free(m);
}

LynVal *lyn_find_prog(const LynModule *m, const char *name, bool function) {
    for (size_t i = 0; i < LEN(m->progs); i++) {
        LynVal *p = AT(m->progs, i);
        if (BOOL(p, "isfn") == function && (lyn_strcasecmp(STR(p, "name"), name) == 0 || lyn_strcasecmp(STR(p, "qname"), name) == 0)) return p;
    }
    return NULL;
}

/* ================= Linking: names ================= */

typedef struct {
    LynModule **mods;
    size_t      n;
    bool        whole;    /* every file of the app is here */
    LynVal     *names;    /* UPPER qualified name -> { m, p } ; also the names of @Rpc */
    LynVal     *perms;    /* permissions that a role can get */
    bool        open_perms; /* some are only known while the app runs */
} Link;

static LynVal *link_name(Link *L, const char *q) {
    char *u = lyn_upper(q);
    LynVal *v = lyn_obj_get(L->names, u);
    free(u);
    return v;
}
static LynVal *prog_of(Link *L, const LynVal *ref) { return AT(L->mods[INT(ref, "m")]->progs, (size_t)INT(ref, "p")); }

/* Own namespace, then @Use of exactly this name, then @Use of a namespace, then names without a namespace */
static LynVal *resolve(Link *L, LynModule *m, const char *name, size_t pos, const char *what) {
    char q[600];
    LynVal *hit;
    if (strchr(name, '.')) hit = link_name(L, name);
    else {
        snprintf(q, sizeof(q), "%s%s%s", m->ns, *m->ns ? "." : "", name);
        hit = link_name(L, q);
        for (size_t i = 0; !hit && i < LEN(m->uses); i++) {
            const char *u = lyn_as_str(AT(m->uses, i), ""), *last = strrchr(u, '.');
            if (lyn_strcasecmp(last ? last + 1 : u, name) == 0) hit = link_name(L, u);
        }
        LynVal *first = NULL;
        for (size_t i = 0; !hit && i < LEN(m->uses); i++) {
            snprintf(q, sizeof(q), "%s.%s", lyn_as_str(AT(m->uses, i), ""), name);
            LynVal *h = link_name(L, q);
            if (h && first && h != first && prog_of(L, h) != prog_of(L, first)) {
                ERR(m, pos, "NAMESPACE", "%s is in two of the namespaces this file uses. Write the whole name", name);
                return first;
            }
            if (h && !first) first = h;
        }
        if (!hit) hit = first;
        if (!hit) hit = link_name(L, name);
    }
    if (hit || !L->whole) return hit;
    /* not found: is it somewhere else, or is it a typing mistake? */
    LynVal *shorts = lyn_obj();
    const char *elsewhere = NULL;
    for (size_t i = 0; i < L->names->u.o.len; i++) {
        const LynVal *p = prog_of(L, L->names->u.o.entries[i].val);
        const char *qn = STR(p, "qname");
        lyn_obj_set_bool(shorts, STR(p, "name"), true);
        if (lyn_strcasecmp(STR(p, "name"), name) == 0) elsewhere = qn;
    }
    const char *near = lyn_nearest(name, shorts);
    if (elsewhere) ERR(m, pos, "NAMESPACE", "%s is in another namespace. Add a line *> @Use(\"%s\") above the first program of this file", name, elsewhere);
    else ERR(m, pos, what, "There is no %s %s%s%s%s", strcmp(what, "COMPONENT") == 0 ? "component" : "program or function", name, near ? ". Did you mean " : "", near ? near : "", near ? "?" : "");
    lyn_free(shorts);
    return NULL;
}

/* ================= Linking: CALL ================= */

static bool text_field(const LynVal *f) {
    const char *t = STR(f, "type");
    return !strcmp(t, "str") || !strcmp(t, "edit") || !strcmp(t, "group") || (!strcmp(t, "num") && !*STR(f, "bin"));
}

static LynVal *field_or_error(LynModule *m, const LynVal *p, const char *name, size_t pos) {
    LynVal *f = lyn_field(p, name);
    if (f) return f;
    if (lyn_strcasecmp(name, "RETURN-CODE") == 0) return NULL;
    const char *near = lyn_nearest(name, lyn_obj_get(p, "fields"));
    ERR(m, pos, "UNDEFINED", "%s isn't declared in the DATA DIVISION of %s%s%s%s", name, STR(p, "name"), near ? ". Did you mean " : "", near ? near : "", near ? "?" : "");
    return NULL;
}

static void link_host_call(LynModule *m, const LynVal *p, const LynVal *c, const HostCall *h) {
    const LynVal *args = lyn_obj_get(c, "args");
    size_t want = strlen(h->sig), got = LEN(args);
    if (want != got) {
        ERR(m, INT(c, "pos"), "CALL", "%s takes %zu value%s, and here are %zu", h->name, want, want == 1 ? "" : "s", got);
        return;
    }
    if (!got) return;
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i < got; i++) {
        const LynVal *a = AT(args, i);
        char s = h->sig[i];
        const char *k = KIND(a), *name = STR(a, "name");
        size_t as = (size_t)INT(a, "s"), ae = (size_t)INT(a, "e");
        char *txt = lyn_strndup(m->src.text + as, ae - as);
        bool is_field = !strcmp(k, "field") || !strcmp(k, "element");
        if (*STR(a, "by")) ERR(m, as, "CALL", "%s: write only the values, without BY %s. Lyn passes the lengths itself", h->name, STR(a, "by"));
        const LynVal *f = is_field ? field_or_error(m, p, name, as) : NULL;
        if (is_field && !f) { free(txt); continue; }
        if (f && !strcmp(k, "field") && BOOL(f, "occurs")) ERR(m, as, "CALL", "%s is in a table (OCCURS): write which one, for example %s(WS-I)", name, name);
        lynbuf_puts(&b, "\n    ");
        if (s == 'S' || s == 'O' || s == 'M') {
            if (s == 'S' && !strcmp(k, "text")) {
                size_t n = strlen(STR(a, "text"));
                if (n) lynbuf_appendf(&b, "BY CONTENT %s BY VALUE %zu", txt, n);
                else lynbuf_puts(&b, "BY CONTENT \" \" BY VALUE 0");
            } else if (s == 'S' && !strcmp(k, "figurative") && lyn_strncasecmp(name, "SPACE", 5) == 0) lynbuf_puts(&b, "BY CONTENT \" \" BY VALUE 0");
            else if (f && (s == 'S' ? text_field(f) : !strcmp(STR(f, "type"), "str") || !strcmp(STR(f, "type"), "group")))
                lynbuf_appendf(&b, "BY REFERENCE %s BY VALUE LENGTH OF %s", txt, name);
            else if (f) ERR(m, as, "CALL", s == 'S' ? "%s: value %zu is text, and %s is a binary number. MOVE it to a PIC X or PIC Z field first"
                                                    : "%s: value %zu gets text, so %s must be a PIC X field", h->name, i + 1, name);
            else ERR(m, as, "CALL", s == 'S' ? "%s: value %zu is text: a string or a PIC X field. Anything else goes into a field first" : "%s: value %zu gets the answer, so it must be a PIC X field", h->name, i + 1);
        } else if (s == 'n') {
            if (!strcmp(k, "number")) lynbuf_appendf(&b, "BY VALUE %s", txt);
            else if (f && !strcmp(STR(f, "native"), "i32")) lynbuf_appendf(&b, "BY VALUE %s", txt);
            else ERR(m, as, "CALL", "%s: value %zu is a whole number or a BINARY-LONG field", h->name, i + 1);
        } else if (strchr("iIlL", s)) {
            const char *want_t = s == 'i' || s == 'I' ? "i32" : "i64";
            if (f && !strcmp(STR(f, "native"), want_t)) lynbuf_appendf(&b, "BY REFERENCE %s", txt);
            else if (!strcmp(k, "number") && (s == 'i' || s == 'l')) ERR(m, as, "CALL", "%s: value %zu is a field, not a number", h->name, i + 1);
            else ERR(m, as, "CALL", "%s: value %zu must be a %s field", h->name, i + 1, *want_t == 'i' && want_t[1] == '3' ? "BINARY-LONG" : "BINARY-DOUBLE");
        } else {
            int size = raw_size(s);
            if (f && !strcmp(STR(f, "type"), "str") && INT(f, "size") >= size) lynbuf_appendf(&b, "BY REFERENCE %s", txt);
            else ERR(m, as, "CALL", "%s: value %zu must be a field of PIC X(%d) or longer", h->name, i + 1, size);
        }
        free(txt);
    }
    edit(m, (size_t)INT(c, "us"), (size_t)INT(c, "ue"), b.data ? b.data : "");
    lynbuf_free(&b);
}

/* CALL of a program of the app: cobc checks nothing here, and a wrong field would overwrite memory */
static void link_app_call(Link *L, LynModule *m, const LynVal *p, LynVal *c) {
    LynVal *ref = resolve(L, m, STR(c, "name"), (size_t)INT(c, "ns"), "CALL");
    if (!ref) return;
    const LynVal *q = prog_of(L, ref);
    const LynVal *args = lyn_obj_get(c, "args"), *using = lyn_obj_get(q, "using");
    if (LEN(lyn_obj_get(q, "views"))) { ERR(m, INT(c, "pos"), "CALL", "%s has markup: use it as <%s /> in markup", STR(q, "name"), STR(q, "name")); return; }
    if (BOOL(q, "isfn")) { ERR(m, INT(c, "pos"), "CALL", "%s is a FUNCTION-ID: write FUNCTION %s(...)", STR(q, "name"), STR(q, "name")); return; }
    lyn_obj_set_bool(c, "same", L->mods[INT(ref, "m")] == m);
    lyn_obj_set_str(c, "target", STR(q, "name"));
    char lit[160];
    snprintf(lit, sizeof(lit), "\"%s\"", STR(q, "sym"));
    edit(m, (size_t)INT(c, "ns"), (size_t)INT(c, "ne"), lit);
    if (LEN(args) != LEN(using)) {
        ERR(m, INT(c, "pos"), "CALL", "%s takes %zu value%s, and here are %zu", STR(q, "name"), LEN(using), LEN(using) == 1 ? "" : "s", LEN(args));
        return;
    }
    for (size_t i = 0; i < LEN(args); i++) {
        const LynVal *a = AT(args, i), *to = lyn_field(q, lyn_as_str(AT(using, i), ""));
        const char *k = KIND(a), *pn = lyn_as_str(AT(using, i), "");
        size_t as = (size_t)INT(a, "s");
        if (!to) continue;
        const char *tt = STR(to, "type");
        bool to_text = !strcmp(tt, "str") || !strcmp(tt, "group");
        if (!strcmp(k, "text")) {
            size_t n = strlen(STR(a, "text"));
            if (!to_text) ERR(m, as, "CALL", "%s: %s is a number, so this must be a field of the same type", STR(q, "name"), pn);
            else if ((int64_t)n < INT(to, "size")) { /* with spaces up to the length the program reads */
                char tmp[2400];
                if (INT(to, "size") > 2000) { ERR(m, as, "CALL", "%s reads %lld characters here. Put the text in a field first", STR(q, "name"), (long long)INT(to, "size")); continue; }
                char *raw = lyn_strndup(m->src.text + as, (size_t)(INT(a, "e") - INT(a, "s")));
                size_t rl = strlen(raw);
                char quote = raw[rl - 1];
                raw[rl - 1] = '\0';
                snprintf(tmp, sizeof(tmp), "%s%*s%c", raw, (int)(INT(to, "size") - (int64_t)n), "", quote);
                if (!*STR(a, "by")) { char t2[2420]; snprintf(t2, sizeof(t2), "BY CONTENT %s BY REFERENCE", tmp); if (i + 1 == LEN(args)) snprintf(t2, sizeof(t2), "BY CONTENT %s", tmp); edit(m, as, (size_t)INT(a, "e"), t2); }
                else edit(m, as, (size_t)INT(a, "e"), tmp);
                free(raw);
            }
            continue;
        }
        if (!strcmp(k, "number")) { ERR(m, as, "CALL", "%s: put this number in a field declared like %s", STR(q, "name"), pn); continue; }
        if (strcmp(k, "field") != 0 && strcmp(k, "element") != 0) continue;
        const LynVal *f = field_or_error(m, p, STR(a, "name"), as);
        if (!f) continue;
        const char *ft = STR(f, "type");
        if (to_text) {
            if (!(text_field(f)) || INT(f, "size") < INT(to, "size"))
                ERR(m, as, "CALL", "%s is shorter than %s in %s, which has room for %lld characters", STR(a, "name"), pn, STR(q, "name"), (long long)INT(to, "size"));
        } else if (strcmp(ft, tt) || INT(f, "size") != INT(to, "size") || INT(f, "dec") != INT(to, "dec") || BOOL(f, "sgn") != BOOL(to, "sgn") || strcmp(STR(f, "bin"), STR(to, "bin")))
            ERR(m, as, "CALL", "%s isn't declared like %s in %s. Give both the same PICTURE and USAGE", STR(a, "name"), pn, STR(q, "name"));
    }
}

static bool outside_program(const char *n) {
    return lyn_strncasecmp(n, "CBL_", 4) == 0 || lyn_strncasecmp(n, "C$", 2) == 0 || lyn_strncasecmp(n, "CEE", 3) == 0 || lyn_strcasecmp(n, "SYSTEM") == 0;
}

static void link_calls(Link *L, LynModule *m, LynVal *p) {
    LynVal *calls = lyn_obj_get(p, "calls");
    const LynVal *params = lyn_obj_get(lyn_obj_get(p, "anns"), "Params");
    size_t np = params ? params->u.o.len : 0; /* with _args and _pos */
    for (size_t i = 0; np && i < params->u.o.len; i++) if (params->u.o.entries[i].key[0] == '_') np--;
    for (size_t i = 0; i < LEN(calls); i++) {
        LynVal *c = AT(calls, i);
        const char *n = STR(c, "name");
        if (lyn_strncasecmp(n, "LYN-", 4) == 0) {
            const HostCall *h = host_call(n);
            if (!h) {
                LynVal *all = lyn_obj();
                for (int j = 0; HOST[j].name; j++) lyn_obj_set_bool(all, HOST[j].name, true);
                const char *near = lyn_nearest(n, all);
                ERR(m, INT(c, "ns"), "CALL", "There is no program %s%s%s%s", n, near ? ". Did you mean " : "", near ? near : "", near ? "?" : "");
                lyn_free(all);
                continue;
            }
            lyn_obj_set_str(c, "sig", h->sig);
            link_host_call(m, p, c, h);
            const LynVal *a0 = AT(lyn_obj_get(c, "args"), 0);
            if (strncmp(h->name, "LYN-RPC-ARG", 11) == 0 && !strcmp(KIND(a0), "number") && strcmp(KIND(p), "helper") != 0 && !lyn_obj_has(lyn_obj_get(p, "anns"), "Job")) {
                long want = strtol(m->src.text + INT(a0, "s"), NULL, 10);
                if (want < 1 || (size_t)want > np)
                    ERR(m, INT(c, "pos"), "CALL", "%s has no value %ld: name its values above it, for example *> @Params(id: int, name: string)", STR(p, "name"), want);
            }
            if ((!strcmp(h->name, "LYN-PERM-GRANT-ROLE")) && LEN(lyn_obj_get(c, "args")) == 2) {
                const LynVal *a1 = AT(lyn_obj_get(c, "args"), 1);
                if (!strcmp(KIND(a1), "text")) lyn_obj_set_bool(L->perms, STR(a1, "text"), true);
                else L->open_perms = true;
            }
        } else if (!outside_program(n)) link_app_call(L, m, p, c);
    }
}

/* ================= Linking: markup and expressions ================= */

typedef struct {
    Link      *L;
    LynModule *m;
    LynVal    *p;
    LynVal    *locals;     /* names of lambdas: name -> true, or "live" when it comes from state */
    bool       event;      /* inside onClick={...} */
    bool       fails;      /* inside ON EXCEPTION: EVENT-ERROR exists */
    int        lambda;
} RX;

static void rx(RX *r, LynVal *n);

static const struct { const char *ns, *name; int min, max; bool server; } NS[] = {
    {"Fmt","money",1,2,false},{"Fmt","fixed",1,2,false},{"Math","round",1,2,false},{"Math","floor",1,1,false},{"Math","ceil",1,1,false},
    {"Math","abs",1,1,false},{"Math","min",2,2,false},{"Math","max",2,2,false},{"Object","keys",1,1,false},{"Object","values",1,1,false},
    {"Cobol","version",0,0,true},{"Cobol","fmtMoney",1,1,true},{"Cobol","amortCalc",2,5,true},{"Cobol","payrollCalc",3,3,true},
    {NULL,NULL,0,0,false}};
static const struct { const char *name; int min, max; bool fn; } METHOD[] = {
    {"map",1,1,true},{"filter",1,1,true},{"find",1,1,true},{"some",1,1,true},{"every",1,1,true},{"reduce",2,2,true},{"sort",0,1,true},
    {"join",0,1,false},{"includes",1,1,false},{"slice",1,2,false},{"reverse",0,0,false},{"toUpperCase",0,0,false},{"toLowerCase",0,0,false},
    {"trim",0,0,false},{"startsWith",1,1,false},{"endsWith",1,1,false},{"split",1,1,false},{"toFixed",1,1,false},{NULL,0,0,false}};

static void replace_node(LynVal *n, LynVal *by) { LynVal t = *n; *n = *by; *by = t; lyn_free(by); }

/* 88 WS-OPEN VALUE "o" "p": WS-OPEN means field = "o" or field = "p" */
static LynVal *condition_name(const LynVal *f, const LynVal *p) {
    LynVal *all = NULL;
    const LynVal *vals = lyn_obj_get(f, "values");
    const LynVal *parent = lyn_field(p, STR(f, "parent"));
    for (size_t i = 0; parent && i < LEN(vals); i++) {
        const LynVal *pair = AT(vals, i);
        LynVal *one = NULL;
        for (size_t j = 0; j < LEN(pair); j++) {
            LynVal *id = lyn_node("id"), *v = lyn_node("lit"), *c = lyn_node("bin");
            lyn_obj_set_str(id, "name", STR(parent, "name"));
            lyn_obj_set(v, "val", lyn_clone(AT(pair, j)));
            lyn_obj_set_str(c, "op", LEN(pair) == 1 ? "==" : j == 0 ? ">=" : "<=");
            lyn_obj_set(c, "left", id);
            lyn_obj_set(c, "right", v);
            if (one) { LynVal *a = lyn_node("bin"); lyn_obj_set_str(a, "op", "&&"); lyn_obj_set(a, "left", one); lyn_obj_set(a, "right", c); one = a; }
            else one = c;
        }
        if (all) { LynVal *a = lyn_node("bin"); lyn_obj_set_str(a, "op", "||"); lyn_obj_set(a, "left", all); lyn_obj_set(a, "right", one); all = a; }
        else all = one;
    }
    return all;
}

static void rx_id(RX *r, LynVal *n) {
    const char *name = STR(n, "name");
    size_t pos = (size_t)INT(n, "pos");
    if (lyn_obj_has(r->locals, name)) { lyn_obj_set_bool(n, "local", true); lyn_obj_set_bool(n, "livelocal", BOOL(r->locals, name)); return; }
    LynVal *f = lyn_field(r->p, name);
    if (f) {
        const char *t = STR(f, "type");
        if (!strcmp(t, "cond")) {
            LynVal *c = condition_name(f, r->p);
            if (c) { replace_node(n, c); rx(r, n); }
            return;
        }
        lyn_obj_set_str(n, "name", STR(f, "name"));
        name = STR(n, "name"); /* (the one from before is gone) */
        if (BOOL(f, "occurs") || !strcmp(t, "group")) ERR(r->m, pos, "DATA", "%s is %s: put what you want to show in a field of its own, or as JSON in a PIC X field with IS JSON", name, BOOL(f, "occurs") ? "in a table (OCCURS)" : "a group");
        else if (!strcmp(t, "float") || !strcmp(t, "other") || INT(f, "digits") > 19 || INT(f, "dec") > 9 || BOOL(f, "twice"))
            ERR(r->m, pos, "DATA", "%s can't be shown: %s", name, BOOL(f, "twice") ? "there are two fields with this name" : "MOVE it to a PIC 9 or PIC X field first");
        lyn_obj_set_bool(f, "used", true);
        if (!r->event) lyn_obj_set_bool(f, "shown", true);
        return;
    }
    if (strcmp(name, "children") == 0) return;
    if (lyn_strncasecmp(name, "EVENT-", 6) == 0) {
        static const char *const E[] = {"EVENT-VALUE", "EVENT-CHECKED", "EVENT-KEY", NULL};
        for (int i = 0; E[i]; i++) if (lyn_strcasecmp(name, E[i]) == 0) {
            if (!r->event) ERR(r->m, pos, "UNDEFINED", "%s exists only in an event, for example onInput={MOVE EVENT-VALUE TO WS-NAME}", E[i]);
            lyn_obj_set_str(n, "name", E[i]);
            return;
        }
        if (lyn_strcasecmp(name, "EVENT-ERROR") == 0) {
            if (!r->fails) ERR(r->m, pos, "UNDEFINED", "EVENT-ERROR exists only after ON EXCEPTION of a CALL in an event");
            lyn_obj_set_str(n, "name", "EVENT-ERROR");
            return;
        }
    }
    LynVal *all = lyn_clone(lyn_obj_get(r->p, "fields"));
    for (size_t i = 0; i < r->locals->u.o.len; i++) lyn_obj_set_bool(all, r->locals->u.o.entries[i].key, true);
    const char *near = lyn_nearest(name, all), *minus = NULL;
    for (const char *d = strchr(name, '-'); d; d = strchr(d + 1, '-')) {
        char *left = lyn_strndup(name, (size_t)(d - name));
        if (lyn_field(r->p, left) || lyn_obj_has(r->locals, left)) minus = d;
        free(left);
    }
    if (minus) ERR(r->m, pos, "UNDEFINED", "%s isn't declared. To subtract, put spaces around the minus sign", name);
    else ERR(r->m, pos, "UNDEFINED", "%s isn't declared%s%s%s", name, near ? ". Did you mean " : "", near ? near : "", near ? "?" : "");
    lyn_free(all);
}

static void rx_list(RX *r, LynVal *a) { for (size_t i = 0; i < LEN(a); i++) rx(r, AT(a, i)); }

static void add_tail(RX *r, const LynVal *fn) {
    for (size_t i = 0; i < LEN(r->m->tail); i++) if (strcmp(lyn_as_str(AT(r->m->tail, i), ""), STR(fn, "name")) == 0) return;
    lyn_arr_push(r->m->tail, lyn_str(STR(fn, "name")));
}

/* FUNCTION NAME(...) or NAME(...) of a FUNCTION-ID in this file */
static bool own_function(RX *r, LynVal *n, const char *name, LynVal *args, size_t pos) {
    LynVal *fn = lyn_find_prog(r->m, name, true);
    if (!fn) return false;
    LynVal *using = lyn_obj_get(fn, "using"), *u = with_pos_node("ufn", pos);
    if (LEN(using) != LEN(args)) ERR(r->m, pos, "CALL", "%s takes %zu value%s, and here are %zu", name, LEN(using), LEN(using) == 1 ? "" : "s", LEN(args));
    for (size_t i = 0; i <= LEN(using); i++) {
        const char *pn = i < LEN(using) ? lyn_as_str(AT(using, i), "") : STR(fn, "returning");
        const LynVal *f = lyn_field(fn, pn);
        const char *t = STR(f, "type");
        if (!f || BOOL(f, "occurs") || (strcmp(t, "str") && strcmp(t, "num") && strcmp(t, "edit")) || INT(f, "dec") > 9)
            ERR(r->m, pos, "CALL", "%s can't be used in markup: %s must be a single PIC X or PIC 9 field", name, *pn ? pn : "its RETURNING");
    }
    lyn_obj_set_str(u, "name", STR(fn, "name"));
    lyn_obj_set(u, "args", lyn_clone(args));
    add_tail(r, fn);
    replace_node(n, u);
    return true;
}

static LynVal *mk_member_call(LynVal *obj, const char *prop) {
    LynVal *c = lyn_node("call"), *mb = lyn_node("member");
    lyn_obj_set(mb, "obj", obj);
    lyn_obj_set_str(mb, "prop", prop);
    lyn_obj_set(c, "callee", mb);
    lyn_obj_set(c, "args", lyn_arr());
    return c;
}

static void rx_lambda(RX *r, LynVal *l, bool live_item, int np) {
    if (!IS(l, "lambda")) { ERR(r->m, INT(l, "pos"), "SYNTAX", "Write a function here, for example (p) => p.name"); rx(r, l); return; }
    LynVal *ps = lyn_obj_get(l, "params"), *saved = lyn_clone(r->locals);
    if (LEN(ps) > (size_t)np) ERR(r->m, INT(l, "pos"), "SYNTAX", "This function gets at most %d values", np);
    for (size_t i = 0; i < LEN(ps); i++) lyn_obj_set_bool(r->locals, lyn_as_str(AT(ps, i), ""), live_item);
    r->lambda++;
    rx(r, lyn_obj_get(l, "expr"));
    r->lambda--;
    lyn_free(r->locals);
    r->locals = saved;
}

static void rx_call(RX *r, LynVal *n) {
    LynVal *callee = lyn_obj_get(n, "callee"), *args = lyn_obj_get(n, "args");
    size_t pos = (size_t)INT(n, "pos"), na = LEN(args);
    if (IS(callee, "id")) {
        const char *name = STR(callee, "name");
        if (strcmp(name, "encodeURIComponent") == 0) { if (na != 1) ERR(r->m, pos, "CALL", "encodeURIComponent takes 1 value"); rx_list(r, args); return; }
        rx_list(r, args);
        if (own_function(r, n, name, args, pos)) return;
        if (lyn_field(r->p, name)) ERR(r->m, pos, "DATA", "%s(...): tables don't work in markup. Put the value in a field of its own, or use JSON in a PIC X field with IS JSON", name);
        else ERR(r->m, pos, "UNDEFINED", "There is no function %s in this file", name);
        return;
    }
    if (!IS(callee, "member")) { ERR(r->m, pos, "SYNTAX", "This can't be called"); rx(r, callee); rx_list(r, args); return; }
    LynVal *obj = lyn_obj_get(callee, "obj");
    const char *meth = STR(callee, "prop"), *on = IS(obj, "id") ? STR(obj, "name") : "";
    if (*on && !lyn_obj_has(r->locals, on) && !lyn_field(r->p, on) && isupper((unsigned char)*on) && !strchr(on, '-')) {
        bool known = false;
        for (int i = 0; NS[i].ns; i++) {
            if (strcmp(NS[i].ns, on) != 0) continue;
            known = true;
            if (strcmp(NS[i].name, meth) != 0) continue;
            if ((int)na < NS[i].min || (int)na > NS[i].max) ERR(r->m, pos, "CALL", "%s.%s takes %d value%s", on, meth, NS[i].min, NS[i].min == 1 ? "" : "s");
            rx_list(r, args);
            LynVal *c = lyn_node("nscall");
            lyn_obj_set_int(c, "pos", (int64_t)pos);
            lyn_obj_set_str(c, "ns", on);
            lyn_obj_set_str(c, "name", meth);
            lyn_obj_set_bool(c, "server", NS[i].server);
            lyn_obj_set(c, "args", lyn_clone(args));
            replace_node(n, c);
            return;
        }
        static const char *const SERVER[] = {"Db","Page","Response","Session","Auth","Perms","Queue","Live","Mailer","Cache","Storage","Validator","Crypto","Json","Date","Env","Server",NULL};
        for (int i = 0; !known && SERVER[i]; i++) if (strcmp(SERVER[i], on) == 0) {
            ERR(r->m, pos, "UNDEFINED", "%s.%s doesn't exist in markup. Do that with a CALL \"LYN-...\" in the PROCEDURE DIVISION and show the result", on, meth);
            return;
        }
        ERR(r->m, pos, "UNDEFINED", known ? "There is no %s.%s" : "%s isn't declared (in %s.%s)", on, known ? meth : on, meth);
        return;
    }
    rx(r, obj);
    for (int i = 0; METHOD[i].name; i++) {
        if (strcmp(METHOD[i].name, meth) != 0) continue;
        if ((int)na < METHOD[i].min || (int)na > METHOD[i].max) { ERR(r->m, pos, "CALL", ".%s takes %d value%s", meth, METHOD[i].min, METHOD[i].min == 1 ? "" : "s"); return; }
        if (METHOD[i].fn && na) {
            rx_lambda(r, AT(args, 0), lyn_follows(r->p, obj), 2);
            if (na > 1) rx(r, AT(args, 1));
        } else rx_list(r, args);
        return;
    }
    LynVal *all = lyn_obj();
    for (int i = 0; METHOD[i].name; i++) lyn_obj_set_bool(all, METHOD[i].name, true);
    const char *near = lyn_nearest(meth, all);
    ERR(r->m, INT(callee, "pos"), "UNDEFINED", "There is no .%s()%s%s%s", meth, near ? ". Did you mean ." : "", near ? near : "", near ? "()?" : "");
    lyn_free(all);
}

static void rx_func(RX *r, LynVal *n) {
    char name[80];
    snprintf(name, sizeof(name), "%s", STR(n, "name"));
    LynVal *args = lyn_obj_get(n, "args");
    size_t pos = (size_t)INT(n, "pos");
    if (own_function(r, n, name, args, pos)) { rx_list(r, lyn_obj_get(n, "args")); return; }
    if (r->event) {
        rx_list(r, args);
        if (!lyn_browser_function(name)) ERR(r->m, pos, "UNDEFINED", "FUNCTION %s doesn't work in the browser", name);
        return;
    }
    LynVal *by = NULL;
    if (LEN(args) == 1 && strcmp(name, "TRIM") == 0) by = mk_member_call(lyn_clone(AT(args, 0)), "trim");
    else if (LEN(args) == 1 && strcmp(name, "UPPER-CASE") == 0) by = mk_member_call(lyn_clone(AT(args, 0)), "toUpperCase");
    else if (LEN(args) == 1 && strcmp(name, "LOWER-CASE") == 0) by = mk_member_call(lyn_clone(AT(args, 0)), "toLowerCase");
    if (!by) { ERR(r->m, pos, "UNDEFINED", "FUNCTION %s doesn't work in markup. Use it in the PROCEDURE DIVISION, or in a FUNCTION-ID in this file", name); return; }
    replace_node(n, by);
    rx(r, n);
}

static void rx_server_call(RX *r, LynVal *n) {
    const char *name = STR(n, "fn");
    size_t pos = (size_t)INT(n, "pos");
    LynVal *args = lyn_obj_get(n, "args");
    rx_list(r, args);
    if (lyn_obj_has(n, "giving")) rx(r, lyn_obj_get(n, "giving"));
    rx_list(r, lyn_obj_get(n, "ok"));
    bool f = r->fails;
    r->fails = true;
    rx_list(r, lyn_obj_get(n, "fail"));
    r->fails = f;
    if (lyn_strncasecmp(name, "LYN-", 4) == 0 || outside_program(name)) { ERR(r->m, pos, "CALL", "%s runs on the server. Put it in a program with *> @Public or *> @Auth, and CALL that one here", name); return; }
    LynVal *ref = resolve(r->L, r->m, name, pos, "CALL");
    if (!ref) { lyn_obj_set_str(n, "wire", name); return; }
    const LynVal *q = prog_of(r->L, ref), *anns = lyn_obj_get(q, "anns");
    const char *kind = KIND(q);
    if (strcmp(kind, "helper") == 0 && r->L->mods[INT(ref, "m")] == r->m && !BOOL(q, "isfn")) {
        /* a program in this file without annotations: it runs in the browser itself */
        if (LEN(lyn_obj_get(q, "using")) != LEN(args)) ERR(r->m, pos, "CALL", "%s takes %zu values, and here are %zu", name, LEN(lyn_obj_get(q, "using")), LEN(args));
        if (lyn_obj_has(n, "giving") || lyn_obj_has(n, "ok") || lyn_obj_has(n, "fail")) ERR(r->m, pos, "CALL", "%s runs in the browser: it changes the fields after USING, without RETURNING or ON EXCEPTION", name);
        lyn_obj_set_str(n, "local", STR(q, "name"));
        return;
    }
    if (strcmp(kind, "function") != 0 || (!lyn_obj_has(anns, "Public") && !lyn_obj_has(anns, "Auth") && !lyn_obj_has(anns, "Permission"))) {
        ERR(r->m, pos, "CALL", strcmp(kind, "component") == 0 || strcmp(kind, "page") == 0 ? "%s is a component, not a function"
            : "%s can't be called from the browser. Above it, say who may: *> @Public (everybody), *> @Auth (who is signed in) or *> @Permission(\"...\")", name);
        return;
    }
    const LynVal *rpc = lyn_obj_get(anns, "Rpc");
    const char *wire = lyn_as_str(AT(lyn_obj_get(rpc, "_args"), 0), STR(q, "name"));
    lyn_obj_set_str(n, "wire", wire);
    LynVal *types = lyn_arr();
    const LynVal *params = lyn_obj_get(anns, "Params");
    for (size_t i = 0; params && i < params->u.o.len; i++) if (params->u.o.entries[i].key[0] != '_') lyn_arr_push(types, lyn_clone(params->u.o.entries[i].val));
    if (LEN(types) != LEN(args)) ERR(r->m, pos, "CALL", "%s takes %zu value%s (its @Params), and here are %zu", name, LEN(types), LEN(types) == 1 ? "" : "s", LEN(args));
    lyn_obj_set(n, "types", types);
    LynVal *calls = lyn_obj_get(r->p, "rpc");
    lyn_obj_set_str(calls, wire, STR(q, "qname"));
}

static bool known_permission(const Link *L, const char *want) {
    if (L->open_perms || !L->whole) return true;
    char one[200];
    for (const char *p = want; ; ) { /* "a.b|c.d": one of them is enough */
        size_t n = strcspn(p, "|");
        snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) ? n : sizeof(one) - 1), p);
        for (size_t i = 0; i < L->perms->u.o.len; i++) {
            const char *g = L->perms->u.o.entries[i].key;
            size_t gl = strlen(g);
            if (strcmp(g, "*") == 0 || strcmp(g, one) == 0 || (gl > 1 && g[gl - 1] == '*' && strncmp(g, one, gl - 1) == 0)) return true;
        }
        if (!p[n]) return false;
        p += n + 1;
    }
}

static void check_permission(Link *L, LynModule *m, const char *perm, size_t pos) {
    if (known_permission(L, perm)) return;
    const char *near = lyn_nearest(perm, L->perms);
    ERR(m, pos, "GUARD", "No role has the permission \"%s\", so nobody gets past this. Give it with CALL \"LYN-PERM-GRANT-ROLE\"%s%s%s", perm, near ? ", or did you mean \"" : "", near ? near : "", near ? "\"?" : "");
}

static void rx_jsx(RX *r, LynVal *n) {
    const char *tag = STR(n, "tag");
    size_t pos = (size_t)INT(n, "pos");
    bool comp = isupper((unsigned char)tag[0]) || strchr(tag, '.') != NULL;
    LynVal *attrs = lyn_obj_get(n, "attrs");
    if (comp) {
        LynVal *ref = resolve(r->L, r->m, tag, pos, "COMPONENT");
        if (ref) {
            const LynVal *q = prog_of(r->L, ref);
            if (!LEN(lyn_obj_get(q, "views"))) ERR(r->m, pos, "COMPONENT", "%s has no markup, so it isn't a component", tag);
            lyn_obj_set_str(n, "comp", STR(q, "qname"));
            lyn_obj_set_bool(lyn_obj_get(r->p, "uses"), STR(q, "qname"), true);
        } else lyn_obj_set_str(n, "comp", tag);
    }
    for (size_t i = 0; i < LEN(attrs); i++) {
        LynVal *a = AT(attrs, i), *v = lyn_obj_get(a, "val");
        const char *an = STR(a, "name");
        size_t ap = (size_t)INT(a, "pos");
        if (strcmp(an, "permission") == 0) {
            const char *perm = IS(v, "lit") ? lyn_as_str(lyn_obj_get(v, "val"), "") : "";
            if (!*perm) ERR(r->m, ap, "GUARD", "permission takes a name in quotes, for example permission=\"loans.approve\"");
            else check_permission(r->L, r->m, perm, ap);
            continue;
        }
        if (lyn_is_event(an)) {
            if (comp) { ERR(r->m, ap, "COMPONENT", "<%s> is drawn on the server and can't get %s. Put the event in %s itself", tag, an, tag); continue; }
            bool e = r->event;
            r->event = true;
            rx_list(r, lyn_obj_get(v, "stmts"));
            r->event = e;
            continue;
        }
        if (lyn_draws(v)) ERR(r->m, ap, "MARKUP", "%s can't have markup as its value", an);
        rx(r, v);
        if (comp && lyn_follows(r->p, v)) ERR(r->m, ap, "REACTIVE", "<%s> is drawn on the server, so %s would stay as it was when the state changes. Keep that state in %s itself", tag, an, tag);
    }
    rx_list(r, lyn_obj_get(n, "children"));
}

static void rx(RX *r, LynVal *n) {
    if (!n || n->type != LYN_OBJ) return;
    const char *k = KIND(n);
    if (IS(n, "paren")) { LynVal *e = lyn_clone(lyn_obj_get(n, "expr")); replace_node(n, e); rx(r, n); return; }
    if (!strcmp(k, "id")) { rx_id(r, n); return; }
    if (!strcmp(k, "call")) { rx_call(r, n); return; }
    if (!strcmp(k, "func")) { rx_func(r, n); return; }
    if (!strcmp(k, "cob_rpc")) { rx_server_call(r, n); return; }
    if (!strcmp(k, "jsx")) { rx_jsx(r, n); return; }
    if (!strcmp(k, "lambda")) { ERR(r->m, INT(n, "pos"), "SYNTAX", "A function can only be given to .map(), .filter(), .find(), .some(), .every(), .reduce() and .sort()"); return; }
    if (!strcmp(k, "cob_settrue")) {
        LynVal *f = lyn_field(r->p, STR(lyn_obj_get(n, "target"), "name")), *up = f ? lyn_field(r->p, STR(f, "parent")) : NULL;
        if (!f || strcmp(STR(f, "type"), "cond") || !up) ERR(r->m, INT(n, "pos"), "UNDEFINED", "SET ... TO TRUE is for a condition name (level 88)");
        else lyn_obj_set_bool(up, "used", true);
        return;
    }
    if (!strcmp(k, "cob_perform") && lyn_obj_has(n, "name")) {
        if (!lyn_paragraph(r->p, STR(n, "name"))) ERR(r->m, INT(n, "pos"), "UNDEFINED", "%s has no paragraph %s", STR(r->p, "name"), STR(n, "name"));
    }
    for (size_t i = 0; i < n->u.o.len; i++) {
        LynVal *v = n->u.o.entries[i].val;
        if (v->type == LYN_OBJ && strcmp(n->u.o.entries[i].key, "val") == 0 && !strcmp(k, "lit")) continue;
        if (v->type == LYN_OBJ) rx(r, v);
        else if (v->type == LYN_ARR && strcmp(n->u.o.entries[i].key, "params") != 0) rx_list(r, v);
    }
}

/* ---- questions about resolved expressions ---- */

bool lyn_draws(const LynVal *n) {
    if (!n || n->type != LYN_OBJ) return false;
    if (IS(n, "jsx") || IS(n, "frag")) return true;
    if (IS(n, "id")) return !BOOL(n, "local") && !strcmp(STR(n, "name"), "children");
    if (IS(n, "tern")) return lyn_draws(lyn_obj_get(n, "then")) || lyn_draws(lyn_obj_get(n, "else"));
    if (IS(n, "bin")) return STR(n, "op")[0] != '=' && (lyn_draws(lyn_obj_get(n, "left")) || lyn_draws(lyn_obj_get(n, "right")));
    if (IS(n, "arr")) { for (size_t i = 0; i < LEN(lyn_obj_get(n, "items")); i++) if (lyn_draws(AT(lyn_obj_get(n, "items"), i))) return true; return false; }
    if (IS(n, "call")) {
        const LynVal *c = lyn_obj_get(n, "callee"), *a = AT(lyn_obj_get(n, "args"), 0);
        if (strcmp(STR(c, "prop"), "map") == 0) return lyn_draws(lyn_obj_get(a, "expr"));
        return lyn_draws(lyn_obj_get(c, "obj"));
    }
    return false;
}

bool lyn_follows(const LynVal *p, const LynVal *n) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (lyn_follows(p, AT(n, i))) return true; return false; }
    if (n->type != LYN_OBJ) return false;
    if (IS(n, "lit")) return false;
    if (IS(n, "cob_action")) return false;
    if (IS(n, "id")) {
        if (BOOL(n, "local")) return BOOL(n, "livelocal");
        const LynVal *f = lyn_field(p, STR(n, "name"));
        return f && (*STR(f, "kind") || BOOL(f, "derived"));
    }
    for (size_t i = 0; i < n->u.o.len; i++) if (lyn_follows(p, n->u.o.entries[i].val)) return true;
    return false;
}

bool lyn_has_events(const LynVal *n) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (lyn_has_events(AT(n, i))) return true; return false; }
    if (n->type != LYN_OBJ) return false;
    if (IS(n, "cob_action")) return true;
    for (size_t i = 0; i < n->u.o.len; i++) if (lyn_has_events(n->u.o.entries[i].val)) return true;
    return false;
}

/* ================= What follows the state: fields that the PROCEDURE DIVISION works out from it ================= */

static bool is_live_field(const LynVal *f) { return f && (*STR(f, "kind") || BOOL(f, "derived")); }

/* Turns names of fields in COBOL text into nodes the rest understands */
static void settle(const LynModule *m, const LynVal *p, LynVal *n, bool quiet, bool *bad) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) settle(m, p, AT(n, i), quiet, bad); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    if (IS(n, "paren")) { replace_node(n, lyn_clone(lyn_obj_get(n, "expr"))); settle(m, p, n, quiet, bad); return; }
    if (IS(n, "cob_settrue")) return;
    if (IS(n, "id")) {
        const LynVal *f = lyn_field(p, STR(n, "name"));
        int64_t s = INT(n, "s"), e = INT(n, "e");
        if (!f) { *bad = true; if (!quiet) ERR(m, INT(n, "pos"), "UNDEFINED", "%s isn't declared in %s", STR(n, "name"), STR(p, "name")); return; }
        if (!strcmp(STR(f, "type"), "cond")) { LynVal *c = condition_name(f, p); if (c) replace_node(n, c); if (e) { lyn_obj_set_int(n, "s", s); lyn_obj_set_int(n, "e", e); } return; }
        lyn_obj_set_str(n, "name", STR(f, "name"));
        return;
    }
    if (IS(n, "func")) {
        const LynVal *fn = lyn_find_prog(m, STR(n, "name"), true);
        if (fn) lyn_obj_set_str(n, "kind", "ufn");
    }
    if (IS(n, "call")) { /* WS-TABLE(WS-I), or a function without the word FUNCTION */
        *bad = true;
        if (!quiet) ERR(m, INT(n, "pos"), "REACTIVE", "This follows the state, so it also runs in the browser, and tables (OCCURS) don't work there");
        return;
    }
    for (size_t i = 0; i < n->u.o.len; i++) settle(m, p, n->u.o.entries[i].val, quiet, bad);
}

LynVal *lyn_statements_at(const LynModule *m, const LynVal *p, size_t s, size_t e, bool quiet) {
    LynParser q = {.src = &m->src, .pos = s, .len = e, .cobol = true, .quiet = quiet};
    LynVal *v = lyn_parse_statements(&q);
    bool bad = false;
    if (!q.bad) settle(m, p, v, quiet, &bad);
    if (q.bad || bad) { lyn_free(v); return NULL; }
    return v;
}

LynVal *lyn_condition_at(const LynModule *m, const LynVal *p, size_t s, size_t e, bool quiet) {
    LynParser q = {.src = &m->src, .pos = s, .len = e, .cobol = true, .quiet = quiet, .places = true};
    LynVal *v = lyn_parse_expr(&q);
    LynTok t = lyn_next_token(&m->src, q.pos, e, false);
    bool bad = false;
    if (!q.bad && t.type != LYN_T_EOF) { bad = true; if (!quiet) ERR(m, t.start, "REACTIVE", "This condition follows the state, so it also runs in the browser, and this part of it can't"); }
    if (!q.bad && !bad) settle(m, p, v, quiet, &bad);
    if (q.bad || bad) { lyn_free(v); return NULL; }
    return v;
}

/* One WHEN of an EVALUATE as a condition; NULL also for WHEN OTHER (then *node of when has "other") */
LynVal *lyn_when_at(const LynModule *m, const LynVal *p, const LynVal *node, const LynVal *when, bool quiet) {
    LynParser q = {.src = &m->src, .pos = (size_t)INT(node, "cs"), .len = (size_t)INT(node, "ce"), .cobol = true, .quiet = quiet, .places = true};
    LynVal *subject = lyn_parse_operands(&q), *all = NULL;
    const LynVal *conds = lyn_obj_get(when, "conds");
    bool bad = q.bad || lyn_next_token(&m->src, q.pos, q.len, false).type != LYN_T_EOF;
    if (bad && !q.bad && !quiet) ERR(m, q.pos, "REACTIVE", "This EVALUATE follows the state, so it also runs in the browser, and there it takes one value. Use IF");
    for (size_t i = 0; !bad && i < LEN(conds); i++) {
        const LynVal *c = AT(conds, i);
        LynTok o = lyn_next_token(&m->src, (size_t)INT(c, "s"), (size_t)INT(c, "e"), false);
        LynVal *one;
        if (lyn_tok_is(&m->src, o, "OTHER")) { one = lyn_node("lit"); lyn_obj_set(one, "val", lyn_bool(true)); }
        else {
            q.pos = (size_t)INT(c, "s");
            q.len = (size_t)INT(c, "e");
            one = lyn_parse_when(&q, subject);
            bad = q.bad || lyn_next_token(&m->src, q.pos, q.len, false).type != LYN_T_EOF;
            if (bad && !q.bad && !quiet) ERR(m, q.pos, "REACTIVE", "This WHEN follows the state, so it also runs in the browser, and it can't be read there");
        }
        if (all) { LynVal *b = lyn_node("bin"); lyn_obj_set_str(b, "op", "||"); lyn_obj_set(b, "left", all); lyn_obj_set(b, "right", one); all = b; }
        else all = one;
    }
    lyn_free(subject);
    if (!bad && all) settle(m, p, all, quiet, &bad);
    if (bad) { lyn_free(all); return NULL; }
    return all;
}

typedef struct {
    LynModule *m;
    LynVal    *p;
    bool       changed;
    LynVal    *stack;    /* paragraphs being followed */
    size_t     first;    /* position of the first statement the browser repeats */
    int        branches;
    int inside;       /* number_branches is in a branch of an IF or EVALUATE */
    bool over;        /* and past a RETURN that always comes: the paragraphs from here on are for events */
} TA;

/* Any field of the program named in src[s, e) that follows the state? */
static bool text_follows(TA *t, size_t s, size_t e) {
    while (s < e) {
        LynTok k = lyn_next_token(&t->m->src, s, e, false);
        if (k.type == LYN_T_EOF) break;
        s = k.end;
        if (k.type != LYN_T_WORD) continue;
        char *w = lyn_tok_text(&t->m->src, k);
        const LynVal *f = lyn_field(t->p, w);
        if (f && !strcmp(STR(f, "type"), "cond")) f = lyn_field(t->p, STR(f, "parent"));
        free(w);
        if (is_live_field(f)) return true;
    }
    return false;
}

static void derive(TA *t, LynVal *f, size_t pos) {
    if (!f || *STR(f, "kind") || BOOL(f, "derived")) return;
    lyn_obj_set_bool(f, "derived", true);
    lyn_obj_set_int(f, "derived_at", (int64_t)pos);
    t->changed = true;
}

static LynVal *target_field(TA *t, const LynVal *target) {
    const LynVal *x = target;
    while (x && !IS(x, "id")) x = lyn_obj_get(x, "obj") ? lyn_obj_get(x, "obj") : lyn_obj_get(x, "callee");
    LynVal *f = x ? lyn_field(t->p, STR(x, "name")) : NULL;
    if (f && !strcmp(STR(f, "type"), "cond")) f = lyn_field(t->p, STR(f, "parent"));
    return f;
}

static void taint_stmts(TA *t, const LynVal *list, bool live, size_t pos) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *s = AT(list, i);
        bool l = live;
        static const char *const reads[] = {"val", "cond", "until", "times", "from", "by", "parts", "args", NULL};
        for (int j = 0; reads[j]; j++) l = l || lyn_follows(t->p, lyn_obj_get(s, reads[j]));
        static const char *const writes[] = {"target", "var", NULL};
        for (int j = 0; l && writes[j]; j++) if (lyn_obj_has(s, writes[j])) derive(t, target_field(t, lyn_obj_get(s, writes[j])), pos);
        static const char *const in[] = {"then", "else", "stmts", "body", NULL};
        for (int j = 0; in[j]; j++) taint_stmts(t, lyn_obj_get(s, in[j]), l, pos);
    }
}

static void note_first(TA *t, size_t pos) { if (!t->first || pos < t->first) t->first = pos; }

static bool has_exit(const TA *t, const LynVal *list, int depth) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i);
        const char *k = STR(n, "k");
        if (!strcmp(k, "view") || !strcmp(k, "end")) return true;
        if (has_exit(t, lyn_obj_get(n, "then"), depth) || has_exit(t, lyn_obj_get(n, "else"), depth) || has_exit(t, lyn_obj_get(n, "body"), depth)) return true;
        const LynVal *w = lyn_obj_get(n, "whens");
        for (size_t j = 0; j < LEN(w); j++) if (has_exit(t, lyn_obj_get(AT(w, j), "body"), depth)) return true;
        if (!strcmp(k, "run") && depth < 8 && has_exit(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), depth + 1)) return true;
    }
    return false;
}

/* Whether nothing behind this statement of the program is reached */
static bool always_ends(const TA *t, const LynVal *n, int depth);
static bool list_ends(const TA *t, const LynVal *list, int depth) {
    for (size_t i = 0; i < LEN(list); i++) if (always_ends(t, AT(list, i), depth)) return true;
    return false;
}
static bool always_ends(const TA *t, const LynVal *n, int depth) {
    const char *k = STR(n, "k");
    if (!strcmp(k, "view") || !strcmp(k, "end")) return true;
    if (!strcmp(k, "if")) return list_ends(t, lyn_obj_get(n, "then"), depth) && list_ends(t, lyn_obj_get(n, "else"), depth);
    if (!strcmp(k, "case")) {
        const LynVal *w = lyn_obj_get(n, "whens"), *c = AT(lyn_obj_get(AT(w, LEN(w) - 1), "conds"), 0);
        if (!c || !lyn_tok_is(&t->m->src, lyn_next_token(&t->m->src, (size_t)INT(c, "s"), (size_t)INT(c, "e"), false), "OTHER")) return false;
        for (size_t j = 0; j < LEN(w); j++) if (!list_ends(t, lyn_obj_get(AT(w, j), "body"), depth)) return false;
        return true;
    }
    return (!strcmp(k, "para") || (!strcmp(k, "run") && !BOOL(n, "loop"))) && depth < 8 && list_ends(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), depth + 1);
}

static bool writes_derived(TA *t, const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *s = AT(list, i);
        const LynVal *f = lyn_obj_has(s, "target") ? target_field(t, lyn_obj_get(s, "target")) : lyn_obj_has(s, "var") ? target_field(t, lyn_obj_get(s, "var")) : NULL;
        if (f && BOOL(f, "derived")) return true;
        static const char *const in[] = {"then", "else", "stmts", "body", NULL};
        for (int j = 0; in[j]; j++) if (writes_derived(t, lyn_obj_get(s, in[j]))) return true;
    }
    return false;
}

/* ---- What only the server knows: which markup or statements have a value of it in them ---- */
static bool chain(const LynVal *n, LynBuf *b) { /* WS-TEA.price */
    if (IS(n, "id")) { lynbuf_puts(b, STR(n, "name")); return true; }
    if (!IS(n, "member") || !chain(lyn_obj_get(n, "obj"), b)) return false;
    lynbuf_appendf(b, ".%s", STR(n, "prop"));
    return true;
}
/* Whether n shows this value, or what it is a part of, in any case */
static bool shows(const LynVal *n, const char *value) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (shows(AT(n, i), value)) return true; return false; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return false;
    LynBuf b;
    lynbuf_init(&b);
    bool is = chain(n, &b), same = is && !strncmp(value, b.data, b.len) && (!value[b.len] || value[b.len] == '.');
    lynbuf_free(&b);
    if (is) return same;
    if (IS(n, "tern")) return shows(lyn_obj_get(n, "cond"), value) || (shows(lyn_obj_get(n, "then"), value) && shows(lyn_obj_get(n, "else"), value));
    const char *op = IS(n, "bin") ? STR(n, "op") : "";
    if (!strcmp(op, "&&") || !strcmp(op, "||") || !strcmp(op, "??")) return shows(lyn_obj_get(n, "left"), value);
    for (size_t i = 0; i < n->u.o.len; i++) if (shows(n->u.o.entries[i].val, value)) return true;
    return false;
}
/* Whether n has a value that only the server knows, and other doesn't. skip: a field that is changed here */
static bool tells(const LynVal *p, const LynVal *n, const LynVal *other, const char *skip) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (tells(p, AT(n, i), other, skip)) return true; return false; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return false;
    if ((IS(n, "jsx") && lyn_obj_has(n, "comp")) || (IS(n, "nscall") && BOOL(n, "server"))) return true;
    LynBuf b;
    lynbuf_init(&b);
    if (chain(n, &b)) {
        const LynVal *top = n;
        while (IS(top, "member")) top = lyn_obj_get(top, "obj");
        const char *name = STR(top, "name");
        const LynVal *f = BOOL(top, "local") ? NULL : lyn_field(p, name);
        if (f && !strcmp(STR(f, "type"), "cond")) f = lyn_field(p, STR(f, "parent"));
        bool server = BOOL(top, "local") ? !BOOL(top, "livelocal") : f ? !is_live_field(f) : !strcmp(name, "children");
        bool is = server && lyn_strcasecmp(name, skip) != 0 && !shows(other, b.data);
        lynbuf_free(&b);
        return is;
    }
    lynbuf_free(&b);
    static const char *const changes[] = {"target", "var", "giving", "loading", "progress", "error", NULL};
    for (size_t i = 0; i < n->u.o.len; i++) {
        bool set = false;
        for (int j = 0; changes[j]; j++) set = set || strcmp(n->u.o.entries[i].key, changes[j]) == 0;
        if (!set && tells(p, n->u.o.entries[i].val, other, skip)) return true;
    }
    return false;
}

static bool stmts_tell(TA *t, const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *s = AT(list, i), *f = lyn_obj_has(s, "target") ? target_field(t, lyn_obj_get(s, "target")) : NULL;
        static const char *const reads[] = {"val", "times", "from", "by", "parts", "args", NULL}, *const in[] = {"then", "else", "stmts", "body", NULL};
        for (int j = 0; reads[j]; j++) if (tells(t->p, lyn_obj_get(s, reads[j]), NULL, f ? STR(f, "name") : "")) return true;
        for (int j = 0; in[j]; j++) if (stmts_tell(t, lyn_obj_get(s, in[j]))) return true;
    }
    return false;
}
/* Whether these statements take a value of the server along, or ask it for something */
static bool branch_tells(TA *t, const LynVal *list, int depth) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *w = lyn_obj_get(n, "whens");
        const char *k = STR(n, "k");
        if (!strcmp(k, "do")) {
            size_t s = (size_t)INT(n, "s"), e = (size_t)INT(n, "e");
            LynTok verb = lyn_next_token(&t->m->src, s, e, false);
            if (lyn_tok_is(&t->m->src, verb, "DISPLAY") || lyn_tok_is(&t->m->src, verb, "CONTINUE")) continue;
            LynVal *st = lyn_statements_at(t->m, t->p, s, e, true);
            bool is = !st || stmts_tell(t, st);
            lyn_free(st);
            if (is) return true;
        } else if (!strcmp(k, "call")) {
            const LynVal *c = AT(lyn_obj_get(t->p, "calls"), (size_t)INT(n, "c")), *args = lyn_obj_get(c, "args");
            const char *sig = STR(c, "sig"), *name = STR(c, "name");
            if (lyn_strcasecmp(name, "LYN-PAGE-TITLE") != 0 && lyn_strcasecmp(name, "LYN-FMT-MONEY") != 0) return true;
            for (size_t j = 0; j < LEN(args) && j < strlen(sig); j++) {
                const LynVal *f = lyn_field(t->p, STR(AT(args, j), "name"));
                if (f && !host_out(sig[j]) && !is_live_field(f)) return true;
            }
        } else if (!strcmp(k, "view")) { if (tells(t->p, lyn_obj_get(AT(lyn_obj_get(t->p, "views"), (size_t)INT(n, "v")), "markup"), NULL, "")) return true; }
        if (branch_tells(t, lyn_obj_get(n, "then"), depth) || branch_tells(t, lyn_obj_get(n, "else"), depth) || branch_tells(t, lyn_obj_get(n, "body"), depth)) return true;
        for (size_t j = 0; j < LEN(w); j++) if (branch_tells(t, lyn_obj_get(AT(w, j), "body"), depth)) return true;
        if ((!strcmp(k, "run") || !strcmp(k, "para")) && *STR(n, "name") && depth < 8 && branch_tells(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), depth + 1)) return true;
    }
    return false;
}
/* ---- WS-OPEN = "Y" && WS-ADMIN = "Y" ? <b>{WS-PHONE}</b> : null: a part of the condition is the server's. It asks that part first,
 * and what can't be shown isn't sent: WS-ADMIN = "Y" ? (WS-OPEN = "Y" ? <b>{WS-PHONE}</b> : null) : null ---- */
static bool is_lazy(const LynVal *n) { const char *op = IS(n, "bin") ? STR(n, "op") : ""; return !strcmp(op, "&&") || !strcmp(op, "||"); }
static LynVal *bin_of(const char *op, LynVal *l, LynVal *r) { LynVal *n = lyn_node("bin"); lyn_obj_set_str(n, "op", op); lyn_obj_set(n, "left", l); lyn_obj_set(n, "right", r); return n; }
static bool is_not(const LynVal *n) { return IS(n, "un") && STR(n, "op")[0] == '!'; }
/* true or false, and no text that would be shown */
static bool is_yes_or_no(const LynVal *c) {
    if (is_lazy(c)) return is_yes_or_no(lyn_obj_get(c, "left")) && is_yes_or_no(lyn_obj_get(c, "right"));
    const char *op = IS(c, "bin") ? STR(c, "op") : "";
    return is_not(c) || (*op && strchr("=<>!", *op));
}
#define IS_IF(n) (strcmp(STR(n, "k"), "if") == 0)
/* A part of the condition that only the server knows */
static const LynVal *server_part(const LynVal *p, const LynVal *c) {
    if (is_lazy(c)) { const LynVal *l = server_part(p, lyn_obj_get(c, "left")); return l ? l : server_part(p, lyn_obj_get(c, "right")); }
    if (is_not(c)) return server_part(p, lyn_obj_get(c, "arg"));
    return IS(c, "lit") || lyn_draws(c) || lyn_follows(p, c) ? NULL : c;
}
/* The condition with part = v; NULL: then it is known, *is */
static LynVal *known(const LynVal *c, const LynVal *part, bool v, bool *is) {
    if (c == part) { *is = v; return NULL; }
    if (is_not(c)) {
        LynVal *x = known(lyn_obj_get(c, "arg"), part, v, is);
        if (!x) { *is = !*is; return NULL; }
        LynVal *n = lyn_clone(c);
        lyn_obj_set(n, "arg", x);
        return n;
    }
    if (!is_lazy(c)) return lyn_clone(c);
    bool and = STR(c, "op")[0] == '&', a = false, b = false;
    LynVal *l = known(lyn_obj_get(c, "left"), part, v, &a), *r = known(lyn_obj_get(c, "right"), part, v, &b);
    if ((!l && a != and) || (!r && b != and)) { *is = !and; lyn_free(l); lyn_free(r); return NULL; }
    if (!l && !r) { *is = and; return NULL; }
    if (!l) return r;
    if (!r) return l;
    LynVal *n = lyn_clone(c);
    lyn_obj_set(n, "left", l);
    lyn_obj_set(n, "right", r);
    return n;
}
static void ask_first(const LynVal *p, LynVal *n, int depth) {
    bool tern = IS(n, "tern");
    const LynVal *c = lyn_obj_get(n, tern ? "cond" : "left"), *part = lyn_follows(p, c) && depth < 5 ? server_part(p, c) : NULL;
    if (!part || (!tern && !is_yes_or_no(c))) return;
    LynVal *by = lyn_node("tern");
    lyn_obj_set_int(by, "pos", INT(n, "pos"));
    lyn_obj_set(by, "cond", lyn_clone(part));
    for (int v = 1; v >= 0; v--) {
        bool is = false;
        LynVal *rest = known(c, part, v, &is), *side;
        if (rest) {
            side = lyn_clone(n);
            lyn_obj_set(side, tern ? "cond" : "left", rest);
            ask_first(p, side, depth + 1);
        } else if (tern) side = lyn_clone(lyn_obj_get(n, is ? "then" : "else"));
        else if (is == (STR(n, "op")[0] == '&')) side = lyn_clone(lyn_obj_get(n, "right"));
        else { side = lyn_node("lit"); lyn_obj_set(side, "val", lyn_null()); }
        lyn_obj_set(by, v ? "then" : "else", side);
    }
    replace_node(n, by);
}

/* A list draws each row with values of its own: there the server's part is asked in the browser, as before */
static void ask_in_markup(const LynVal *p, LynVal *n) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) ask_in_markup(p, AT(n, i)); return; }
    if (n->type != LYN_OBJ || IS(n, "lit") || IS(n, "cob_action") || IS(n, "lambda")) return;
    if (IS(n, "tern")) {
        const LynVal *a = lyn_obj_get(n, "then"), *b = lyn_obj_get(n, "else");
        if (tells(p, a, b, "") || tells(p, b, a, "")) ask_first(p, n, 0);
    } else if (is_lazy(n) && tells(p, lyn_obj_get(n, "right"), NULL, "")) ask_first(p, n, 0);
    for (size_t i = 0; i < n->u.o.len; i++) ask_in_markup(p, n->u.o.entries[i].val);
}

/* Marks nodes: live = its condition follows the state; need = the browser repeats it. Gives need. */
static bool taint(TA *t, LynVal *list, bool live) {
    bool any = false;
    for (size_t i = 0; i < LEN(list); i++) {
        LynVal *n = AT(list, i);
        const char *k = STR(n, "k");
        size_t s = (size_t)INT(n, "s"), e = (size_t)INT(n, "e");
        bool need = false;
        if (!strcmp(k, "if") || !strcmp(k, "case")) {
            bool l = text_follows(t, (size_t)INT(n, "cs"), (size_t)INT(n, "ce"));
            LynVal *w = lyn_obj_get(n, "whens");
            for (size_t j = 0; j < LEN(w); j++) {
                const LynVal *c = lyn_obj_get(AT(w, j), "conds");
                for (size_t q = 0; q < LEN(c); q++) l = l || text_follows(t, (size_t)INT(AT(c, q), "s"), (size_t)INT(AT(c, q), "e"));
            }
            lyn_obj_set_bool(n, "live", l);
            need = taint(t, lyn_obj_get(n, "then"), live || l);
            need = taint(t, lyn_obj_get(n, "else"), live || l) || need;
            for (size_t j = 0; j < LEN(w); j++) need = taint(t, lyn_obj_get(AT(w, j), "body"), live || l) || need;
            if (l && has_exit(t, list, 0)) {
                LynVal *one = lyn_arr();
                lyn_arr_push(one, lyn_clone(n));
                if (has_exit(t, one, 0)) need = true;
                lyn_free(one);
            }
        } else if (!strcmp(k, "view")) lyn_obj_set_bool(n, "live", live);
        else if (!strcmp(k, "run") || !strcmp(k, "loop")) {
            bool l = live || text_follows(t, s, !strcmp(k, "loop") ? (size_t)(LEN(lyn_obj_get(n, "body")) ? INT(AT(lyn_obj_get(n, "body"), 0), "s") : (int64_t)s) : e);
            const char *name = STR(n, "name");
            if (!*name) need = taint(t, lyn_obj_get(n, "body"), l);
            else if (!lyn_obj_has(t->stack, name)) {
                lyn_obj_set_bool(t->stack, name, true);
                LynVal *pa = (LynVal *)lyn_paragraph(t->p, name);
                need = taint(t, lyn_obj_get(pa, "body"), l);
                lyn_obj_del(t->stack, name);
            }
        } else if (!strcmp(k, "do")) {
            LynVal *st = lyn_statements_at(t->m, t->p, s, e, true);
            if (st) { taint_stmts(t, st, live, s); need = writes_derived(t, st); }
            else if (live || text_follows(t, s, e)) {
                /* can't be repeated in the browser: every field it names but doesn't follow may be changed by it */
                size_t q = s;
                LynTok verbt = lyn_next_token(&t->m->src, s, e, false);
                bool harmless = lyn_tok_is(&t->m->src, verbt, "DISPLAY") || lyn_tok_is(&t->m->src, verbt, "CONTINUE");
                while (!harmless && q < e) {
                    LynTok w = lyn_next_token(&t->m->src, q, e, false);
                    if (w.type == LYN_T_EOF) break;
                    q = w.end;
                    if (w.type != LYN_T_WORD) continue;
                    char *x = lyn_tok_text(&t->m->src, w);
                    LynVal *f = lyn_field(t->p, x);
                    if (f && !*STR(f, "kind")) { derive(t, f, s); need = true; }
                    free(x);
                }
            }
            if (BOOL(n, "odd") && need) lyn_obj_set_bool(n, "bad", true);
            lyn_free(st);
        } else if (!strcmp(k, "call")) {
            const LynVal *c = AT(lyn_obj_get(t->p, "calls"), (size_t)INT(n, "c")), *args = lyn_obj_get(c, "args");
            const char *sig = STR(c, "sig"), *name = STR(c, "name");
            bool money = lyn_strcasecmp(name, "LYN-FMT-MONEY") == 0, l = live;
            static const char *const pure[] = {"LYN-FMT-MONEY", "LYN-JSON-FIELD", "LYN-JSON-INT", "LYN-JSON-ARR1", "LYN-JSON-ARR2", "LYN-JSON-ADD", "LYN-JSON-ADD-JSON", "LYN-JSON-SET", "LYN-JSON-SET-TEXT",
                "LYN-JSON-ADD-INT", "LYN-JSON-SET-INT", "LYN-AMORT-JSON", "LYN-AMORT-CALC", "LYN-PAYROLL-CALC", "LYN-DATE-ADD-DAYS", NULL};
            bool is_pure = false;
            for (int j = 0; pure[j]; j++) is_pure = is_pure || lyn_strcasecmp(name, pure[j]) == 0;
            const LynVal *callee = BOOL(c, "same") ? lyn_find_prog(t->m, STR(c, "target"), false) : NULL;
            bool own = callee && !strcmp(KIND(callee), "helper") && !LEN(lyn_obj_get(callee, "calls"));
            bool in_live = false;
            for (size_t j = 0; j < LEN(args); j++) {
                const LynVal *f = lyn_field(t->p, STR(AT(args, j), "name"));
                if (f && is_live_field(f) && (!*sig || (j < strlen(sig) && !host_out(sig[j])))) in_live = true;
            }
            /* A CALL that asks the server something gives the value of when the page was drawn. One that only
             * works something out follows the state like any other statement. */
            if (live || (in_live && (is_pure || own))) {
                for (size_t j = 0; j < LEN(args); j++) {
                    LynVal *f = lyn_field(t->p, STR(AT(args, j), "name"));
                    bool out = *sig ? j < strlen(sig) && host_out(sig[j]) : true;
                    if (own) out = out && BOOL(lyn_obj_get(callee, "writes"), lyn_as_str(AT(lyn_obj_get(callee, "using"), j), ""));
                    if (!f || !out || *STR(f, "kind")) continue;
                    derive(t, f, s);
                    need = true;
                }
                if (need && !money && !own) lyn_obj_set_bool(n, "bad", true);
            }
            (void)l;
            for (size_t j = 0; !need && j < LEN(args); j++) { /* a server value that other live code also sets */
                const LynVal *f = lyn_field(t->p, STR(AT(args, j), "name"));
                if (f && BOOL(f, "derived") && *sig && j < strlen(sig) && host_out(sig[j]) && t->first && s > t->first) { lyn_obj_set_bool(n, "bad", true); need = true; }
            }
        } else if (!strcmp(k, "go") && live) { lyn_obj_set_bool(n, "bad", true); need = true; }
        else if (!strcmp(k, "para")) {
            LynVal *pa = (LynVal *)lyn_paragraph(t->p, STR(n, "name"));
            need = taint(t, lyn_obj_get(pa, "body"), live);
        } else if (!strcmp(k, "end")) need = live;
        if (need) { lyn_obj_set_bool(n, "need", true); if (strcmp(k, "para") != 0) note_first(t, s); }
        any = any || need;
    }
    return any;
}

/* Where to read on after a token: behind the markup, when it begins some. Markup isn't COBOL: the apostrophe of
 * "don't" begins no string */
static size_t after(const LynVal *views, LynTok t) {
    for (size_t i = 0; i < LEN(views); i++)
        if (t.start == (size_t)INT(AT(views, i), "pos") && lyn_obj_has(AT(views, i), "end")) return (size_t)INT(AT(views, i), "end");
    return t.end;
}

/* Which fields does a helper program change? */
static void helper_writes(LynModule *m, LynVal *p) {
    if (lyn_obj_has(p, "writes")) return;
    LynVal *w = lyn_obj();
    lyn_obj_set(p, "writes", w);
    for (size_t s = (size_t)INT(p, "body"), e = (size_t)INT(p, "body_end"); s < e;) {
        LynTok k = lyn_next_token(&m->src, s, e, false);
        if (k.type == LYN_T_EOF) break;
        s = after(lyn_obj_get(p, "views"), k);
        if (k.type != LYN_T_WORD) continue;
        char *x = lyn_tok_text(&m->src, k);
        for (size_t i = 0; i < LEN(lyn_obj_get(p, "using")); i++) {
            const char *u = lyn_as_str(AT(lyn_obj_get(p, "using"), i), "");
            /* only read when it is on the left of everything: keep it simple and take "named after TO, INTO, GIVING,
             * COMPUTE, FROM, BY or USING" as changed */
            if (lyn_strcasecmp(u, x) != 0) continue;
            size_t b = k.start;
            while (b && isspace((unsigned char)m->src.text[b - 1])) b--;
            size_t a = b;
            while (a && (isalnum((unsigned char)m->src.text[a - 1]) || m->src.text[a - 1] == '-')) a--;
            char *prev = lyn_strndup(m->src.text + a, b - a);
            static const char *const C[] = {"TO", "INTO", "GIVING", "COMPUTE", "FROM", "BY", "USING", "SET", "ROUNDED", "INITIALIZE", "INSPECT", "VARYING", NULL};
            bool hit = false;
            for (int j = 0; C[j]; j++) hit = hit || lyn_strcasecmp(prev, C[j]) == 0;
            if (!hit && *prev && lyn_field(p, prev)) hit = true; /* MOVE 1 TO A B */
            if (hit) lyn_obj_set_bool(w, u, true);
            free(prev);
        }
        free(x);
    }
}

/* ---- IF WS-MAY = 1 AND WS-N < 5 / MOVE WS-PHONE TO WS-SAID: before such an IF (or EVALUATE) the made program asks the server's part,
 * WS-MAY = 1, and gives the answer to LYN-BRANCH. The browser code for "no" is then made without what can't happen, so WS-PHONE isn't
 * in it. In the condition an "asked" node stands for that part: was = the part, b = its number. ---- */
static void cut(const LynModule *m, size_t s, size_t e, LynBuf *b) { /* the words, without comments between them */
    for (LynTok k; s < e && (k = lyn_next_token(&m->src, s, e, false)).type != LYN_T_EOF; s = k.end) lynbuf_appendf(b, "%.*s ", (int)(k.end - k.start), m->src.text + k.start);
}
static bool ask_text(const LynModule *m, const LynVal *c, LynBuf *b) {
    if (lyn_obj_has(c, "ls") && lyn_obj_has(c, "rs")) {
        const char *op = STR(c, "op");
        cut(m, (size_t)INT(c, "ls"), (size_t)INT(c, "le"), b);
        lynbuf_appendf(b, "%s ", !strcmp(op, "==") ? "=" : !strcmp(op, "!=") ? "NOT =" : op);
        cut(m, (size_t)INT(c, "rs"), (size_t)INT(c, "re"), b);
        lynbuf_putc(b, '\n');
        return true;
    }
    if (lyn_obj_has(c, "s")) { cut(m, (size_t)INT(c, "s"), (size_t)INT(c, "e"), b); lynbuf_putc(b, '\n'); return true; }
    bool ok = false;
    lynbuf_puts(b, is_not(c) ? "NOT (" : "(");
    if (is_not(c)) ok = ask_text(m, lyn_obj_get(c, "arg"), b);
    else if (is_lazy(c)) {
        ok = ask_text(m, lyn_obj_get(c, "left"), b);
        lynbuf_puts(b, STR(c, "op")[0] == '&' ? ") AND (" : ") OR (");
        ok = ask_text(m, lyn_obj_get(c, "right"), b) && ok;
    }
    lynbuf_puts(b, ") ");
    return ok;
}
static LynVal *asked(LynVal *was) { LynVal *n = lyn_node("asked"); lyn_obj_set(n, "was", was); return n; }
static bool servers(const LynVal *p, const LynVal *c) { return !IS(c, "lit") && !lyn_follows(p, c); }
/* A AND WS-N < 5 AND B: the parts of the server become one, A AND B; the rest is added to n */
static void ask_chain(const LynVal *p, const LynVal *c, const char *op, LynVal **mine, LynVal **rest);
static LynVal *ask_parts(const LynVal *p, const LynVal *c) {
    if (servers(p, c)) return asked(lyn_clone(c));
    if (is_not(c)) { LynVal *n = lyn_clone(c); lyn_obj_set(n, "arg", ask_parts(p, lyn_obj_get(c, "arg"))); return n; }
    if (!is_lazy(c)) return lyn_clone(c);
    LynVal *mine = NULL, *rest = NULL;
    ask_chain(p, c, STR(c, "op"), &mine, &rest);
    return mine ? bin_of(STR(c, "op"), asked(mine), rest) : rest;
}
static void ask_chain(const LynVal *p, const LynVal *c, const char *op, LynVal **mine, LynVal **rest) {
    if (is_lazy(c) && !strcmp(STR(c, "op"), op)) { ask_chain(p, lyn_obj_get(c, "left"), op, mine, rest); ask_chain(p, lyn_obj_get(c, "right"), op, mine, rest); return; }
    LynVal **to = servers(p, c) ? mine : rest, *x = to == mine ? lyn_clone(c) : ask_parts(p, c);
    *to = *to ? bin_of(op, *to, x) : x;
}
static bool has_asked(const LynVal *c) { return IS(c, "asked") || (is_not(c) && has_asked(lyn_obj_get(c, "arg"))) || (is_lazy(c) && (has_asked(lyn_obj_get(c, "left")) || has_asked(lyn_obj_get(c, "right")))); }

/* What an IF or EVALUATE that follows the state asks the server first: the conditions with "asked" in them, one for an IF and one for
 * each WHEN; NULL when there is nothing to ask, or nothing behind it that only the server knows */
static LynVal *flow_asks(TA *t, const LynVal *n) {
    if (!BOOL(n, "live")) return NULL;
    LynVal *one = lyn_arr();
    lyn_arr_push(one, lyn_clone(n));
    bool tell = branch_tells(t, one, 0) || (has_exit(t, one, 0) && branch_tells(t, lyn_obj_get(t->p, "flow"), 0));
    lyn_free(one);
    if (!tell) return NULL;
    const LynVal *w = lyn_obj_get(n, "whens");
    LynVal *all = lyn_arr();
    bool any = false, ok = true;
    for (size_t j = 0; ok && j < (IS_IF(n) ? 1 : LEN(w)); j++) {
        LynVal *c = IS_IF(n) ? lyn_condition_at(t->m, t->p, (size_t)INT(n, "cs"), (size_t)INT(n, "ce"), true) : lyn_when_at(t->m, t->p, n, AT(w, j), true);
        if (!(ok = c != NULL)) break; /* (it can't run in the browser at all: lyn_js.c says so) */
        lyn_arr_push(all, ask_parts(t->p, c));
        any = any || has_asked(AT(all, j));
        lyn_free(c);
    }
    if (ok && any) return all;
    lyn_free(all);
    return NULL;
}

/* Whether one of these statements may change f, or the group it is in */
static bool same_field(const TA *t, const LynVal *f, const char *name) {
    const LynVal *g = lyn_field(t->p, name);
    for (const LynVal *x = f; x; x = *STR(x, "parent") ? lyn_field(t->p, STR(x, "parent")) : NULL) if (x == g) return true;
    for (const LynVal *x = g; x; x = *STR(x, "parent") ? lyn_field(t->p, STR(x, "parent")) : NULL) if (x == f) return true;
    return false;
}
static bool stmts_change(TA *t, const LynVal *n, const LynVal *f) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (stmts_change(t, AT(n, i), f)) return true; return false; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return false;
    static const char *const to[] = {"target", "var", "giving", "loading", "progress", "error", NULL};
    for (int j = 0; to[j]; j++) { const LynVal *x = lyn_obj_has(n, to[j]) ? target_field(t, lyn_obj_get(n, to[j])) : NULL; if (x && same_field(t, f, STR(x, "name"))) return true; }
    for (size_t i = 0; i < n->u.o.len; i++) if (stmts_change(t, n->u.o.entries[i].val, f)) return true;
    return false;
}
static bool words_name(TA *t, size_t s, size_t e, const LynVal *f, bool varying) {
    bool here = !varying;
    for (LynTok k; s < e && (k = lyn_next_token(&t->m->src, s, e, false)).type != LYN_T_EOF; s = k.end) {
        if (k.type != LYN_T_WORD) continue;
        char *w = lyn_tok_text(&t->m->src, k);
        const LynVal *g = lyn_field(t->p, w);
        if (g && !strcmp(STR(g, "type"), "cond")) g = lyn_field(t->p, STR(g, "parent"));
        bool is = here && g && same_field(t, f, STR(g, "name"));
        if (varying) here = lyn_strcasecmp(w, "VARYING") == 0 || lyn_strcasecmp(w, "AFTER") == 0;
        free(w);
        if (is) return true;
    }
    return false;
}
static bool flow_changes(TA *t, const LynVal *list, const LynVal *f, int depth) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *w = lyn_obj_get(n, "whens"), *body = lyn_obj_get(n, "body");
        const char *k = STR(n, "k");
        size_t s = (size_t)INT(n, "s"), e = (size_t)INT(n, "e");
        if (!strcmp(k, "do")) {
            LynTok verb = lyn_next_token(&t->m->src, s, e, false);
            LynVal *st = lyn_tok_is(&t->m->src, verb, "DISPLAY") ? lyn_arr() : lyn_statements_at(t->m, t->p, s, e, true);
            bool is = st ? stmts_change(t, st, f) : words_name(t, s, e, f, false);
            lyn_free(st);
            if (is) return true;
        } else if (!strcmp(k, "call")) {
            const LynVal *c = AT(lyn_obj_get(t->p, "calls"), (size_t)INT(n, "c")), *args = lyn_obj_get(c, "args");
            const char *sig = STR(c, "sig");
            for (size_t j = 0; j < LEN(args); j++) if ((!*sig || j >= strlen(sig) || host_out(sig[j])) && same_field(t, f, STR(AT(args, j), "name"))) return true;
        } else if (!strcmp(k, "loop")) { if (words_name(t, s, LEN(body) ? (size_t)INT(AT(body, 0), "s") : e, f, true)) return true; }
        else if (!strcmp(k, "run") && words_name(t, s, e, f, true)) return true;
        if (flow_changes(t, lyn_obj_get(n, "then"), f, depth) || flow_changes(t, lyn_obj_get(n, "else"), f, depth) || flow_changes(t, body, f, depth)) return true;
        for (size_t j = 0; j < LEN(w); j++) if (flow_changes(t, lyn_obj_get(AT(w, j), "body"), f, depth)) return true;
        if ((!strcmp(k, "run") || !strcmp(k, "para")) && *STR(n, "name") && depth < 8 && flow_changes(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), f, depth + 1)) return true;
    }
    return false;
}
/* A field in what is asked that may have another value when it is asked for the second time, or in the next round */
static const LynVal *changed_in(TA *t, const LynVal *n, const LynVal *list) {
    if (!n || (n->type != LYN_OBJ && n->type != LYN_ARR) || IS(n, "lit")) return NULL;
    const LynVal *f = IS(n, "id") ? lyn_field(t->p, STR(n, "name")) : NULL;
    if (f) return flow_changes(t, list, f, 0) ? f : NULL;
    for (size_t i = 0; !f && i < (n->type == LYN_ARR ? LEN(n) : n->u.o.len); i++) f = changed_in(t, n->type == LYN_ARR ? AT(n, i) : n->u.o.entries[i].val, list);
    return f;
}

/* Text of fields that the browser's statements read: if such a field changes after the first of them, the
 * browser has to make that change too */
static void promote(TA *t, LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        LynVal *n = AT(list, i);
        const char *k = STR(n, "k");
        size_t s = (size_t)INT(n, "s"), e = (size_t)INT(n, "e");
        if (!strcmp(k, "do") && t->first && s > t->first && !BOOL(n, "need")) {
            LynVal *st = lyn_statements_at(t->m, t->p, s, e, true);
            for (size_t j = 0; j < LEN(st); j++) {
                LynVal *f = lyn_obj_has(AT(st, j), "target") ? target_field(t, lyn_obj_get(AT(st, j), "target")) : NULL;
                if (f && *STR(f, "kind")) ERR(t->m, s, "REACTIVE", "%s changes here after something was worked out from it, and the browser would show something else. Set it before that", STR(f, "name"));
                else if (f && BOOL(f, "readlive")) derive(t, f, s);
            }
            lyn_free(st);
        }
        if (!strcmp(k, "call") && t->first && s > t->first && !BOOL(n, "need")) {
            const LynVal *c = AT(lyn_obj_get(t->p, "calls"), (size_t)INT(n, "c")), *args = lyn_obj_get(c, "args");
            const char *sig = STR(c, "sig");
            for (size_t j = 0; j < LEN(args); j++) {
                const LynVal *f = lyn_field(t->p, STR(AT(args, j), "name"));
                if (f && (!*sig || (j < strlen(sig) && host_out(sig[j]))) && BOOL(f, "readlive") && (size_t)INT(f, "readat") < s)
                    ERR(t->m, s, "REACTIVE", "%s changes here after something that follows the state was worked out from it. Do this CALL first", STR(f, "name"));
            }
        }
        promote(t, lyn_obj_get(n, "then"));
        promote(t, lyn_obj_get(n, "else"));
        promote(t, lyn_obj_get(n, "body"));
        for (size_t j = 0; j < LEN(lyn_obj_get(n, "whens")); j++) promote(t, lyn_obj_get(AT(lyn_obj_get(n, "whens"), j), "body"));
        if (!strcmp(k, "para")) promote(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"));
    }
}

static void mark_reads(TA *t, size_t s, size_t e) {
    while (s < e) {
        LynTok k = lyn_next_token(&t->m->src, s, e, false);
        if (k.type == LYN_T_EOF) break;
        s = k.end;
        if (k.type != LYN_T_WORD) continue;
        char *w = lyn_tok_text(&t->m->src, k);
        LynVal *f = lyn_field(t->p, w);
        if (f && !strcmp(STR(f, "type"), "cond")) f = lyn_field(t->p, STR(f, "parent"));
        if (f && (!BOOL(f, "readlive") || INT(f, "readat") > (int64_t)k.start)) lyn_obj_set_int(f, "readat", (int64_t)k.start);
        if (f) lyn_obj_set_bool(f, "readlive", true);
        free(w);
    }
}
/* Without what the server is asked first: the browser gets the answer, not the fields in it */
static void mark_asks(TA *t, const LynVal *n, size_t pos) {
    if (!n || (n->type != LYN_OBJ && n->type != LYN_ARR) || IS(n, "lit") || IS(n, "asked")) return;
    LynVal *f = IS(n, "id") ? lyn_field(t->p, STR(n, "name")) : NULL;
    if (f && (!BOOL(f, "readlive") || INT(f, "readat") > (int64_t)pos)) lyn_obj_set_int(f, "readat", (int64_t)pos);
    if (f) lyn_obj_set_bool(f, "readlive", true);
    for (size_t i = 0; i < (n->type == LYN_ARR ? LEN(n) : n->u.o.len); i++) mark_asks(t, n->type == LYN_ARR ? AT(n, i) : n->u.o.entries[i].val, pos);
}
static void mark_need_reads(TA *t, const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i);
        if (!BOOL(n, "need")) continue;
        const char *k = STR(n, "k");
        if (!strcmp(k, "if") || !strcmp(k, "case")) {
            LynVal *asks = flow_asks(t, n);
            if (asks) mark_asks(t, asks, (size_t)INT(n, "cs"));
            else mark_reads(t, (size_t)INT(n, "cs"), (size_t)INT(n, "ce"));
            mark_need_reads(t, lyn_obj_get(n, "then"));
            mark_need_reads(t, lyn_obj_get(n, "else"));
            const LynVal *w = lyn_obj_get(n, "whens");
            for (size_t j = 0; j < LEN(w); j++) {
                const LynVal *c = lyn_obj_get(AT(w, j), "conds");
                for (size_t q = 0; !asks && q < LEN(c); q++) mark_reads(t, (size_t)INT(AT(c, q), "s"), (size_t)INT(AT(c, q), "e"));
                mark_need_reads(t, lyn_obj_get(AT(w, j), "body"));
            }
            lyn_free(asks);
        } else if (!strcmp(k, "do") || !strcmp(k, "loop")) mark_reads(t, (size_t)INT(n, "s"), (size_t)INT(n, "e"));
        else if (!strcmp(k, "call")) { const LynVal *c = AT(lyn_obj_get(t->p, "calls"), (size_t)INT(n, "c")); mark_reads(t, (size_t)INT(c, "us"), (size_t)INT(c, "ue")); }
        else if (!strcmp(k, "run") || !strcmp(k, "para")) mark_need_reads(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"));
    }
}

/* What the made program asks before a statement: at = where, run = the PERFORM it is in */
typedef struct { size_t at; const LynVal *run; LynBuf code; } Before;
static void asked_first(TA *t, Before *b) { if (b->code.len) edit(t->m, b->at, b->at, b->code.data); lynbuf_free(&b->code); }

/* The statements of the program itself from the one at a to the one at b */
static void between(TA *t, const LynVal *list, size_t a, size_t b, LynVal *out) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *next = AT(list, i + 1);
        if (!strcmp(STR(n, "k"), "para")) between(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), a, b, out);
        else if ((size_t)INT(n, "s") <= b && (!next || (size_t)INT(next, "s") > a)) lyn_arr_push(out, lyn_clone(n));
    }
}

static void ask_all(TA *t, const LynVal *n, LynVal *c, Before *b, const LynVal *again) {
    if (IS(c, "asked")) {
        const LynVal *was = lyn_obj_get(c, "was"), *one = b->run, *f;
        LynVal *in = again ? lyn_clone(again) : lyn_arr();
        if (one) lyn_arr_push(in, lyn_clone(one));
        if ((f = changed_in(t, was, in))) ERR(t->m, INT(n, "s"), "REACTIVE", "The browser repeats this, but only the server knows a part of its condition, and %s changes: that part would have more than one answer. Ask it once, in an IF of its own around the PERFORM or the loop", STR(f, "name"));
        lyn_free(in);
        if (!lyn_obj_has(c, "b")) lyn_obj_set_int(c, "b", ++t->branches);
        LynBuf q;
        lynbuf_init(&q);
        if (ask_text(t->m, was, &q)) lynbuf_appendf(&b->code, "IF %s\nCALL \"LYN-BRANCH\" USING BY VALUE %d BY VALUE 1\nEND-IF\n", q.data, (int)INT(c, "b"));
        else ERR(t->m, INT(n, "s"), "REACTIVE", "The browser repeats this, but only the server knows a part of its condition. Ask that part in an IF of its own, around this one");
        lynbuf_free(&q);
        return;
    }
    if (is_not(c)) ask_all(t, n, (LynVal *)lyn_obj_get(c, "arg"), b, again);
    else if (is_lazy(c)) { ask_all(t, n, (LynVal *)lyn_obj_get(c, "left"), b, again); ask_all(t, n, (LynVal *)lyn_obj_get(c, "right"), b, again); }
}

/* Numbers the conditions only the server decides ("k"), and finds which views state can lead to */
static void number_branches(TA *t, LynVal *list, bool *after_live, bool in_run, Before *h) {
    LynModule *m = t->m;
    for (size_t i = 0; i < LEN(list); i++) {
        LynVal *n = AT(list, i);
        const char *k = STR(n, "k");
        if (i && !h && !in_run && !t->inside && always_ends(t, AT(list, i - 1), 0)) t->over = true;
        if (!strcmp(k, "view")) {
            LynVal *v = AT(lyn_obj_get(t->p, "views"), (size_t)INT(n, "v"));
            if (BOOL(n, "live") || *after_live) lyn_obj_set_bool(v, "live", true);
            continue;
        }
        if (!strcmp(k, "para")) { number_branches(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), after_live, in_run, h); continue; }
        Before own = {.at = (size_t)INT(n, "s")}, *in = h ? h : &own;
        const LynVal *run = in->run;
        if (!strcmp(k, "run")) {
            if (!lyn_obj_has(t->stack, STR(n, "name"))) {
                lyn_obj_set_bool(t->stack, STR(n, "name"), true);
                if (!run) in->run = n;
                number_branches(t, lyn_obj_get(lyn_paragraph(t->p, STR(n, "name")), "body"), after_live, true, in);
                in->run = run;
                asked_first(t, &own);
                lyn_obj_del(t->stack, STR(n, "name"));
            }
            continue;
        }
        if (!strcmp(k, "loop")) {
            if (!run) in->run = n;
            number_branches(t, lyn_obj_get(n, "body"), after_live, true, in);
            in->run = run;
            asked_first(t, &own);
            continue;
        }
        if (strcmp(k, "if") && strcmp(k, "case")) continue;
        LynVal *one = lyn_arr();
        lyn_arr_push(one, lyn_clone(n));
        bool leaves = has_exit(t, one, 0);
        lyn_free(one);
        LynVal *w = lyn_obj_get(n, "whens");
        if (!BOOL(n, "live") && (BOOL(n, "need") || leaves) && !lyn_obj_has(n, "branch")) {
            int b = ++t->branches;
            char txt[64];
            lyn_obj_set_int(n, "branch", b);
            if (in_run && BOOL(n, "need")) ERR(m, INT(n, "s"), "REACTIVE", "The browser repeats part of this IF, but only the server knows its condition. Move it out of the paragraph or loop that is performed");
            if (!strcmp(k, "if")) {
                snprintf(txt, sizeof(txt), "CALL \"LYN-BRANCH\" USING BY VALUE %d BY VALUE 1\n", b);
                edit(m, (size_t)INT(n, "ts"), (size_t)INT(n, "ts"), txt);
            } else for (size_t j = 0; j < LEN(w); j++) {
                snprintf(txt, sizeof(txt), "CALL \"LYN-BRANCH\" USING BY VALUE %d BY VALUE %zu\n", b, j + 1);
                edit(m, (size_t)INT(AT(w, j), "ts"), (size_t)INT(AT(w, j), "ts"), txt);
            }
        }
        LynVal *asks = lyn_obj_get(n, "asks"), *again = asks ? lyn_arr() : NULL;
        if (again) between(t, lyn_obj_get(t->p, "flow"), (size_t)INT(n, "asked_at"), in->at, again); /* performed a second time */
        else if (!t->over && (asks = flow_asks(t, n))) { lyn_obj_set(n, "asks", asks); lyn_obj_set_int(n, "asked_at", (int64_t)in->at); asks = lyn_obj_get(n, "asks"); }
        for (size_t j = 0; j < LEN(asks); j++) ask_all(t, n, AT(asks, j), in, again);
        lyn_free(again);
        bool a = *after_live, o = *after_live;
        Before *inside = BOOL(n, "live") ? in : h;
        t->inside++;
        number_branches(t, lyn_obj_get(n, "then"), &a, in_run, inside);
        bool r = a;
        a = o;
        number_branches(t, lyn_obj_get(n, "else"), &a, in_run, inside);
        r = r || a;
        for (size_t j = 0; j < LEN(w); j++) { a = o; number_branches(t, lyn_obj_get(AT(w, j), "body"), &a, in_run, inside); r = r || a; }
        t->inside--;
        asked_first(t, &own);
        *after_live = *after_live || r || (BOOL(n, "live") && leaves);
    }
}

/* Gives every condition in markup that only the server decides a number: the server sends its answers, and
 * the browser code holds only the branch that was taken */
static void number_conditions(RX *r, LynVal *n, LynVal *conds, int lambda) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) number_conditions(r, AT(n, i), conds, lambda); return; }
    if (n->type != LYN_OBJ || IS(n, "lit") || IS(n, "cob_action")) return;
    const char *op = IS(n, "bin") ? STR(n, "op") : "";
    if ((IS(n, "tern") || !strcmp(op, "&&") || !strcmp(op, "||")) && !lambda) {
        const LynVal *c = lyn_obj_get(n, IS(n, "tern") ? "cond" : "left");
        if (!lyn_follows(r->p, c) && !lyn_draws(c) && !IS(c, "lit")) {
            lyn_obj_set_int(n, "cid", (int64_t)LEN(conds) + 1);
            lyn_arr_push(conds, lyn_clone(c));
        }
    }
    for (size_t i = 0; i < n->u.o.len; i++) number_conditions(r, n->u.o.entries[i].val, conds, lambda + (IS(n, "lambda") ? 1 : 0));
}

/* ---- A paragraph that asked the server while the page was drawn, and that an event performs again: the answer has to be the same ---- */
typedef struct { TA *t; LynVal *actions, *paras; } EV;

static void event_code(EV *v, const LynVal *n) { /* every event, and the names of the paragraphs that they perform */
    if (!n || (n->type != LYN_OBJ && n->type != LYN_ARR) || IS(n, "lit")) return;
    if (IS(n, "cob_action")) lyn_arr_push(v->actions, lyn_clone(n));
    if (IS(n, "cob_perform") && *STR(n, "name")) lyn_obj_set_bool(v->paras, STR(n, "name"), true);
    for (size_t i = 0; i < (n->type == LYN_ARR ? LEN(n) : n->u.o.len); i++) event_code(v, n->type == LYN_ARR ? AT(n, i) : n->u.o.entries[i].val);
}
static void performed(EV *v, const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *w = lyn_obj_get(n, "whens");
        const char *name = !strcmp(STR(n, "k"), "run") ? STR(n, "name") : "";
        if (*name && !lyn_obj_has(v->paras, name)) lyn_obj_set_bool(v->paras, name, true); /* (event_asks goes on to it: the list grows) */
        performed(v, lyn_obj_get(n, "then")); performed(v, lyn_obj_get(n, "else")); performed(v, lyn_obj_get(n, "body"));
        for (size_t j = 0; j < LEN(w); j++) performed(v, lyn_obj_get(AT(w, j), "body"));
    }
}
/* Only fields of the program that nothing here changes, and no value of an event or of a list */
static bool stays(EV *v, const LynVal *n) {
    if (!n || (n->type != LYN_OBJ && n->type != LYN_ARR) || IS(n, "lit")) return true;
    if (IS(n, "id")) {
        const LynVal *f = BOOL(n, "local") ? NULL : lyn_field(v->t->p, STR(n, "name"));
        if (!f || stmts_change(v->t, v->actions, f)) return false;
        for (size_t i = 0; i < v->paras->u.o.len; i++) if (flow_changes(v->t, lyn_obj_get(lyn_paragraph(v->t->p, v->paras->u.o.entries[i].key), "body"), f, 0)) return false;
        return true;
    }
    for (size_t i = 0; i < (n->type == LYN_ARR ? LEN(n) : n->u.o.len); i++) if (!stays(v, n->type == LYN_ARR ? AT(n, i) : n->u.o.entries[i].val)) return false;
    return true;
}
static bool settled(EV *v, const LynVal *c) {
    if (IS(c, "asked")) return stays(v, lyn_obj_get(c, "was"));
    if (is_not(c)) return settled(v, lyn_obj_get(c, "arg"));
    return !is_lazy(c) || (settled(v, lyn_obj_get(c, "left")) && settled(v, lyn_obj_get(c, "right")));
}
static void event_flow(EV *v, const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *w = lyn_obj_get(n, "whens"), *asks = lyn_obj_get(n, "asks");
        for (size_t j = 0; j < LEN(asks); j++) if (!settled(v, AT(asks, j)))
            ERR(v->t->m, INT(n, "s"), "REACTIVE", "The page is drawn with this IF, and an event performs it again after it has changed what only the server knows here: there would be more than one answer. Give the event a paragraph of its own");
        event_flow(v, lyn_obj_get(n, "then")); event_flow(v, lyn_obj_get(n, "else")); event_flow(v, lyn_obj_get(n, "body"));
        for (size_t j = 0; j < LEN(w); j++) event_flow(v, lyn_obj_get(AT(w, j), "body"));
    }
}
static void event_asks(TA *t, const LynVal *views) {
    EV v = {t, lyn_arr(), lyn_obj()};
    for (size_t i = 0; i < LEN(views); i++) event_code(&v, lyn_obj_get(AT(views, i), "markup"));
    for (size_t i = 0; i < v.paras->u.o.len; i++) performed(&v, lyn_obj_get(lyn_paragraph(t->p, v.paras->u.o.entries[i].key), "body"));
    for (size_t i = 0; i < v.paras->u.o.len; i++) event_flow(&v, lyn_obj_get(lyn_paragraph(t->p, v.paras->u.o.entries[i].key), "body"));
    lyn_free(v.actions); lyn_free(v.paras);
}

static void find_permissions(const LynVal *n, LynVal *into) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) find_permissions(AT(n, i), into); return; }
    if (n->type != LYN_OBJ) return;
    if (strcmp(STR(n, "name"), "permission") == 0 && IS(lyn_obj_get(n, "val"), "lit")) lyn_obj_set_bool(into, lyn_as_str(lyn_obj_get(lyn_obj_get(n, "val"), "val"), ""), true);
    for (size_t i = 0; i < n->u.o.len; i++) find_permissions(n->u.o.entries[i].val, into);
}

/* What can't be inside a part that the browser draws */
static void check_block(RX *r, const LynVal *n, const char *why) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) check_block(r, AT(n, i), why); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    if (IS(n, "jsx") && lyn_obj_has(n, "comp"))
        ERR(r->m, INT(n, "pos"), "REACTIVE", "<%s> is drawn on the server, and %s. Put <%s> outside it, or hide it with a class or style", STR(n, "tag"), why, STR(n, "tag"));
    if (IS(n, "id") && strcmp(STR(n, "name"), "children") == 0 && !BOOL(n, "local"))
        ERR(r->m, INT(n, "pos"), "REACTIVE", "{children} is drawn on the server, and %s. Put it outside, or hide it with a class or style", why);
    if (IS(n, "nscall") && BOOL(n, "server"))
        ERR(r->m, INT(n, "pos"), "REACTIVE", "%s.%s runs on the server, and %s. Work it out in the PROCEDURE DIVISION", STR(n, "ns"), STR(n, "name"), why);
    for (size_t i = 0; i < n->u.o.len; i++) check_block(r, n->u.o.entries[i].val, why);
}

/* Numbers the places of a view that change by themselves: el (attributes, events), tid (text), bid (block) */
static void number_places(RX *r, LynVal *n, int *el, int *tid, int *bid) {
    if (!n || n->type != LYN_OBJ) return;
    if (IS(n, "frag") || IS(n, "jsx")) {
        LynVal *attrs = lyn_obj_get(n, "attrs"), *ch = lyn_obj_get(n, "children");
        bool need = false;
        for (size_t i = 0; i < LEN(attrs); i++) {
            const LynVal *a = AT(attrs, i);
            if (lyn_obj_has(n, "comp")) continue;
            if (lyn_is_event(STR(a, "name"))) need = true;
            else if (lyn_follows(r->p, lyn_obj_get(a, "val"))) { need = true; check_block(r, lyn_obj_get(a, "val"), "this changes in the browser"); }
        }
        if (need) lyn_obj_set_int(n, "el", (*el)++);
        static const char *const RAW[] = {"textarea", "title", "style", "script", NULL};
        for (int k = 0; RAW[k]; k++) {
            if (strcmp(STR(n, "tag"), RAW[k]) != 0) continue;
            /* only text can stand in these, so there is no place to mark for the browser */
            if (lyn_follows(r->p, ch) || lyn_has_events(ch))
                ERR(r->m, INT(n, "pos"), "REACTIVE", k == 0 ? "What is inside <%s> can't follow the state. Use value={...}" : "What is inside <%s> can't follow the state", RAW[k]);
            return;
        }
        for (size_t i = 0; i < LEN(ch); i++) {
            LynVal *c = AT(ch, i);
            if (!IS(c, "jsx_expr")) { number_places(r, c, el, tid, bid); continue; }
            LynVal *e = lyn_obj_get(c, "expr");
            bool follows = lyn_follows(r->p, e);
            if (lyn_draws(e) && (follows || lyn_has_events(e))) {
                lyn_obj_set_int(c, "bid", (*bid)++);
                check_block(r, e, "this part is drawn in the browser");
            } else if (follows) { lyn_obj_set_int(c, "tid", (*tid)++); check_block(r, e, "this changes in the browser"); }
            else if (IS(e, "id") && !BOOL(e, "local") && strcmp(STR(e, "name"), "children") != 0) {
                const LynVal *f = lyn_field(r->p, STR(e, "name"));
                if (f && !BOOL(f, "json")) lyn_obj_set_int(c, "tid", (*tid)++);
            }
        }
    }
}

/* Which names of lambdas hold something that follows the state, now that the derived fields are known */
static void relive(const LynVal *p, LynVal *n, const LynVal *live) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) relive(p, AT(n, i), live); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    if (IS(n, "id")) { if (BOOL(n, "local")) lyn_obj_set_bool(n, "livelocal", BOOL(live, STR(n, "name"))); return; }
    if (IS(n, "call") && IS(lyn_obj_get(n, "callee"), "member")) {
        LynVal *obj = lyn_obj_get(lyn_obj_get(n, "callee"), "obj"), *args = lyn_obj_get(n, "args");
        relive(p, obj, live);
        bool l = lyn_follows(p, obj);
        for (size_t i = 0; i < LEN(args); i++) {
            LynVal *a = AT(args, i);
            if (!IS(a, "lambda")) { relive(p, a, live); continue; }
            LynVal *in = lyn_clone(live);
            const LynVal *ps = lyn_obj_get(a, "params");
            for (size_t j = 0; j < LEN(ps); j++) lyn_obj_set_bool(in, lyn_as_str(AT(ps, j), ""), l);
            relive(p, lyn_obj_get(a, "expr"), in);
            lyn_free(in);
        }
        return;
    }
    for (size_t i = 0; i < n->u.o.len; i++) relive(p, n->u.o.entries[i].val, live);
}

/* A field without IS STATE that an event changes lives only as long as the event */
static void check_targets(RX *r, const LynVal *n, bool event) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) check_targets(r, AT(n, i), event); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    event = event || IS(n, "cob_action");
    static const char *const T[] = {"target", "var", "giving", NULL};
    for (int i = 0; event && T[i]; i++) {
        const LynVal *x = lyn_obj_get(n, T[i]);
        if (!x) continue;
        while (IS(x, "member") || IS(x, "index")) x = lyn_obj_get(x, "obj");
        const LynVal *f = IS(x, "id") ? lyn_field(r->p, STR(x, "name")) : NULL;
        if (!f) { if (!IS(n, "cob_settrue")) ERR(r->m, INT(x, "pos") ? INT(x, "pos") : INT(n, "pos"), "SYNTAX", "This can't be changed"); continue; }
        if (*STR(f, "kind") || !strcmp(STR(f, "type"), "cond")) continue;
        if (BOOL(f, "derived")) ERR(r->m, INT(x, "pos"), "REACTIVE", "%s is worked out from the state, so an event can't set it. Change the state it follows", STR(f, "name"));
        else if (BOOL(f, "shown")) ERR(r->m, INT(x, "pos"), "REACTIVE", "%s is on the page, but it isn't state, so the page would stay as it is. Add IS STATE to it", STR(f, "name"));
    }
    for (size_t i = 0; i < n->u.o.len; i++) check_targets(r, n->u.o.entries[i].val, event);
}

static void link_component(Link *L, LynModule *m, LynVal *p) {
    RX r = {.L = L, .m = m, .p = p, .locals = lyn_obj()};
    LynVal *views = lyn_obj_get(p, "views"), *fields = lyn_obj_get(p, "fields");
    for (size_t i = 0; i < LEN(views); i++) rx(&r, lyn_obj_get(AT(views, i), "markup"));
    for (size_t i = 0; i < LEN(lyn_obj_get(p, "using")); i++) { ERR(m, INT(p, "pos"), "COMPONENT", "A component gets its values from its attributes: CALL \"LYN-PROP-GET\" USING \"name\" WS-NAME, without USING"); break; }
    TA t = {.m = m, .p = p, .stack = lyn_obj()};
    bool any_live = false;
    for (size_t i = 0; i < fields->u.o.len; i++) any_live = any_live || *STR(fields->u.o.entries[i].val, "kind");
    for (int round = 0; any_live && round < 60; round++) {
        t.changed = false;
        taint(&t, lyn_obj_get(p, "flow"), false);
        mark_need_reads(&t, lyn_obj_get(p, "flow"));
        promote(&t, lyn_obj_get(p, "flow"));
        if (!t.changed) break;
    }
    bool after = false;
    if (any_live) number_branches(&t, lyn_obj_get(p, "flow"), &after, false, NULL);
    lyn_obj_set_int(p, "first", (int64_t)t.first);
    lyn_free(t.stack);

    /* names of lambdas were settled before it was known what follows the state: look again */
    LynVal *conds = lyn_arr(), *perms = lyn_obj(), *none = lyn_obj();
    int el = 0, tid = 0, bid = 0;
    bool events = false;
    for (size_t i = 0; i < LEN(views); i++) {
        LynVal *v = AT(views, i), *mk = lyn_obj_get(v, "markup");
        relive(p, mk, none);
        ask_in_markup(p, mk);
        check_targets(&r, mk, false);
        events = events || lyn_has_events(mk);
    }
    lyn_free(none);
    bool reactive = any_live || events;
    for (size_t i = 0; reactive && i < LEN(views); i++) {
        LynVal *v = AT(views, i), *mk = lyn_obj_get(v, "markup");
        number_conditions(&r, mk, conds, 0);
        find_permissions(mk, perms);
        if (BOOL(v, "live")) check_block(&r, mk, "this RETURN depends on the state, so the browser draws it");
        else number_places(&r, mk, &el, &tid, &bid);
    }
    if (events) event_asks(&t, views);
    lyn_obj_set(p, "conds", conds);
    lyn_obj_set(p, "perms", perms);
    lyn_obj_set_bool(p, "reactive", reactive);
    lyn_free(r.locals);
}

/* `<Panel><button onClick=...></Panel>`: the browser gives what is inside Panel to Panel, when Panel has
 * interactive parts of its own */
static void check_slots(Link *L, LynModule *m, const LynVal *n, const LynVal *inside) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) check_slots(L, m, AT(n, i), inside); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    if (inside && (lyn_obj_has(n, "el") || lyn_obj_has(n, "tid") || lyn_obj_has(n, "bid"))) {
        ERR(m, INT(n, "pos"), "REACTIVE", "<%s> has interactive parts of its own, so this part inside it wouldn't work. Put this in a component, and that one inside <%s>", STR(inside, "name"), STR(inside, "name"));
        return;
    }
    if (IS(n, "jsx") && lyn_obj_has(n, "comp")) {
        const LynVal *ref = link_name(L, STR(n, "comp"));
        const LynVal *q = ref ? prog_of(L, ref) : NULL;
        if (q && BOOL(q, "reactive")) inside = q;
    }
    for (size_t i = 0; i < n->u.o.len; i++) check_slots(L, m, n->u.o.entries[i].val, inside);
}

/* ================= Writing the COBOL ================= */

static void bind_code(LynBuf *b, const LynVal *f, const char *mark) {
    const char *n = STR(f, "name"), *t = STR(f, "type");
    size_t nl = strlen(n) + strlen(mark);
    if (!strcmp(t, "num"))
        lynbuf_appendf(b, "\nMOVE %s TO LYN-TMP-N\nCALL \"LYN-BIND-DEC\" USING BY CONTENT \"%s%s\" BY VALUE %zu\n    BY REFERENCE LYN-TMP-N", n, mark, n, nl);
    else if (!strcmp(t, "str") || !strcmp(t, "edit"))
        lynbuf_appendf(b, "\nCALL \"LYN-BIND-STR\" USING BY CONTENT \"%s%s\" BY VALUE %zu\n    BY REFERENCE %s BY VALUE LENGTH OF %s\n    BY VALUE %d",
                       mark, n, nl, n, n, BOOL(f, "json") ? 1 : 0);
}

static void view_code(LynBuf *b, const LynVal *p, int view) {
    const LynVal *fields = lyn_obj_get(p, "fields");
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *f = fields->u.o.entries[i].val;
        if (BOOL(f, "used") || *STR(f, "kind") || BOOL(f, "derived") || BOOL(f, "readlive")) if (!BOOL(f, "occurs")) bind_code(b, f, "");
    }
    lynbuf_appendf(b, "\nCALL \"LYN-RENDER-VIEW\" USING BY VALUE %d\nGOBACK", view);
}

static size_t first_need(const LynVal *p, const LynVal *flow) {
    for (size_t i = 0; i < LEN(flow); i++) {
        const LynVal *n = AT(flow, i);
        if (strcmp(STR(n, "k"), "para") == 0) {
            size_t s = first_need(p, lyn_obj_get(lyn_paragraph(p, STR(n, "name")), "body"));
            if (s) return s;
        } else if (BOOL(n, "need")) return (size_t)INT(n, "s");
    }
    return 0;
}

static void every_end(LynModule *m, const LynVal *p, const LynVal *flow, const char *code) {
    for (size_t i = 0; i < LEN(flow); i++) {
        const LynVal *n = AT(flow, i);
        if (strcmp(STR(n, "k"), "end") == 0) edit(m, (size_t)INT(n, "s"), (size_t)INT(n, "s"), code);
        every_end(m, p, lyn_obj_get(n, "then"), code);
        every_end(m, p, lyn_obj_get(n, "else"), code);
        every_end(m, p, lyn_obj_get(n, "body"), code);
        for (size_t j = 0; j < LEN(lyn_obj_get(n, "whens")); j++) every_end(m, p, lyn_obj_get(AT(lyn_obj_get(n, "whens"), j), "body"), code);
    }
}

static void edit_program(LynModule *m, LynVal *p) {
    const LynVal *fields = lyn_obj_get(p, "fields"), *views = lyn_obj_get(p, "views"), *fnuse = lyn_obj_get(p, "fnuse");
    /* functions of this file have to be named before they are used */
    LynBuf b;
    lynbuf_init(&b);
    for (size_t i = 0; i < fnuse->u.o.len; i++) {
        const LynVal *fn = lyn_find_prog(m, fnuse->u.o.entries[i].key, true);
        if (fn && fn != p && !strstr(b.data ? b.data : "", STR(fn, "name"))) lynbuf_appendf(&b, "\n    FUNCTION %s", STR(fn, "name"));
    }
    if (b.len && !BOOL(p, "repo") && !lyn_obj_has(p, "hasenv")) {
        char *l = lynbuf_steal(&b);
        lynbuf_appendf(&b, "\nENVIRONMENT DIVISION.\nCONFIGURATION SECTION.\nREPOSITORY.%s.\n", l);
        edit(m, (size_t)INT(p, "env"), (size_t)INT(p, "env"), b.data);
        free(l);
    }
    lynbuf_free(&b);
    if (!LEN(views)) return;
    bool num = false, live = false;
    for (size_t i = 0; i < fields->u.o.len; i++) num = num || strcmp(STR(fields->u.o.entries[i].val, "type"), "num") == 0;
    if (num && lyn_obj_has(p, "ws_end"))
        edit(m, (size_t)INT(p, "ws_end"), (size_t)INT(p, "ws_end"), "\n01 LYN-TMP-N PIC S9(19)V9(9) SIGN LEADING SEPARATE.");
    for (size_t i = 0; i < LEN(views); i++) {
        const LynVal *v = AT(views, i);
        live = live || BOOL(v, "live");
        lynbuf_init(&b);
        view_code(&b, p, (int)i + 1);
        edit(m, (size_t)INT(v, "pos"), (size_t)INT(v, "end"), b.data + 1);
        lynbuf_free(&b);
    }
    if (live) { /* drawing nothing is also a state: the browser must find the place where a view can appear */
        lynbuf_init(&b);
        view_code(&b, p, 0);
        char *code = lynbuf_steal(&b);
        code[strlen(code) - 6] = '\0'; /* without its GOBACK */
        lynbuf_appendf(&b, "%s\n", code);
        every_end(m, p, lyn_obj_get(p, "flow"), b.data);
        for (size_t i = 0; i < lyn_obj_get(p, "paras")->u.o.len; i++) every_end(m, p, lyn_obj_get(lyn_obj_get(p, "paras")->u.o.entries[i].val, "body"), b.data);
        size_t e = (size_t)INT(p, "body_end"), q = (size_t)INT(p, "body");
        bool dot = true;
        for (;;) {
            LynTok t = lyn_next_token(&m->src, q, e, false);
            if (t.type == LYN_T_EOF) break;
            dot = t.type == LYN_T_DOT;
            q = after(views, t);
        }
        lynbuf_clear(&b);
        lynbuf_appendf(&b, "%s\nLYN-NOTHING-DRAWN.%s\nGOBACK.\n", dot ? "" : ".", code);
        edit(m, e, e, b.data);
        lynbuf_free(&b);
        free(code);
    }
    /* IS CONTEXT: the value an other component of this page set */
    lynbuf_init(&b);
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *f = fields->u.o.entries[i].val;
        const char *n = STR(f, "name"), *key = STR(f, "key");
        if (strcmp(STR(f, "kind"), "context") != 0) continue;
        if (!strcmp(STR(f, "type"), "num"))
            lynbuf_appendf(&b, "\nMOVE %s TO LYN-TMP-N\nCALL \"LYN-CTX-NUM\" USING BY CONTENT \"%s\" BY VALUE %zu BY REFERENCE LYN-TMP-N\nMOVE LYN-TMP-N TO %s", n, key, strlen(key), n);
        else lynbuf_appendf(&b, "\nCALL \"LYN-CTX-STR\" USING BY CONTENT \"%s\" BY VALUE %zu\n    BY REFERENCE %s BY VALUE LENGTH OF %s", key, strlen(key), n, n);
    }
    if (b.len) {
        /* before the first paragraph's name there may be no statement without a period */
        lynbuf_puts(&b, "\n.\n");
        edit(m, (size_t)INT(p, "body"), (size_t)INT(p, "body"), b.data);
    }
    lynbuf_free(&b);
    /* Values that the browser starts from when it works out the rest again */
    size_t at = first_need(p, lyn_obj_get(p, "flow"));
    if (at) {
        lynbuf_init(&b);
        for (size_t i = 0; i < fields->u.o.len; i++) if (BOOL(fields->u.o.entries[i].val, "derived") && !BOOL(fields->u.o.entries[i].val, "occurs")) bind_code(&b, fields->u.o.entries[i].val, "@");
        if (b.len) { lynbuf_putc(&b, '\n'); edit(m, at, at, b.data + 1); }
        lynbuf_free(&b);
    }
}

/* Markup calls a FUNCTION-ID through a program, which the server can find by its name */
static void function_wrapper(LynModule *m, const char *name, LynBuf *out) {
    const LynVal *fn = lyn_find_prog(m, name, true), *using = lyn_obj_get(fn, "using");
    const LynVal *ret = lyn_field(fn, STR(fn, "returning"));
    if (!ret) return;
    char sym[64];
    lyn_program_symbol("LYN-F-", "", STR(fn, "name"), sym, sizeof(sym));
    lynbuf_appendf(out, "\nIDENTIFICATION DIVISION.\nPROGRAM-ID. %s IS RECURSIVE.\nENVIRONMENT DIVISION.\nCONFIGURATION SECTION.\nREPOSITORY.\n    FUNCTION %s.\n"
                   "DATA DIVISION.\nLOCAL-STORAGE SECTION.\n01 LYN-TMP-N PIC S9(19)V9(9) SIGN LEADING SEPARATE.\n01 LYN-R %s\n", sym, STR(fn, "name"), STR(ret, "clauses"));
    for (size_t i = 0; i < LEN(using); i++) {
        const LynVal *f = lyn_field(fn, lyn_as_str(AT(using, i), ""));
        if (f) lynbuf_appendf(out, "01 LYN-A%zu %s\n", i + 1, STR(f, "clauses"));
    }
    lynbuf_puts(out, "PROCEDURE DIVISION.\n");
    for (size_t i = 0; i < LEN(using); i++) {
        const LynVal *f = lyn_field(fn, lyn_as_str(AT(using, i), ""));
        if (f && !strcmp(STR(f, "type"), "num")) lynbuf_appendf(out, "CALL \"LYN-ARG-NUM\" USING BY VALUE %zu BY REFERENCE LYN-TMP-N\nMOVE LYN-TMP-N TO LYN-A%zu\n", i + 1, i + 1);
        else lynbuf_appendf(out, "CALL \"LYN-ARG-STR\" USING BY VALUE %zu BY REFERENCE LYN-A%zu BY VALUE LENGTH OF LYN-A%zu\n", i + 1, i + 1, i + 1);
    }
    lynbuf_appendf(out, "MOVE FUNCTION %s(", STR(fn, "name"));
    for (size_t i = 0; i < LEN(using); i++) lynbuf_appendf(out, "%sLYN-A%zu", i ? " " : "", i + 1);
    lynbuf_puts(out, ") TO LYN-R\n");
    if (!strcmp(STR(ret, "type"), "num")) lynbuf_appendf(out, "MOVE LYN-R TO LYN-TMP-N\nCALL \"LYN-RET-NUM\" USING BY REFERENCE LYN-TMP-N BY VALUE %d\n", (int)INT(ret, "dec"));
    else lynbuf_puts(out, "CALL \"LYN-RET-STR\" USING BY REFERENCE LYN-R BY VALUE LENGTH OF LYN-R\n");
    lynbuf_appendf(out, "GOBACK.\nEND PROGRAM %s.\n", sym);
}

static int edit_order(const void *a, const void *b) {
    const LynEdit *x = a, *y = b;
    if (x->s != y->s) return x->s < y->s ? -1 : 1;
    bool xi = x->s == x->e, yi = y->s == y->e;
    if (xi != yi) return xi ? -1 : 1;
    return x->seq - y->seq;
}

static void put_line(LynVal *map, const LynSrc *s, size_t pos) {
    int l = lyn_src_line(s, pos);
    LynVal *o = lyn_obj();
    lyn_obj_set_str(o, "file", s->line_file[l]);
    lyn_obj_set_int(o, "line", s->line_no[l]);
    lyn_arr_push(map, o);
}

static char *write_cobol(LynModule *m, LynVal *map) {
    qsort(m->ed, (size_t)m->ned, sizeof(LynEdit), edit_order);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    size_t pos = 0;
    put_line(map, &m->src, 0);
    for (int i = 0; i <= m->ned; i++) {
        size_t to = i < m->ned ? m->ed[i].s : m->src.len;
        for (; pos < to; pos++) {
            lynbuf_putc(&b, m->src.text[pos]);
            if (m->src.text[pos] == '\n') put_line(map, &m->src, pos + 1 < m->src.len ? pos + 1 : pos);
        }
        if (i == m->ned) break;
        for (const char *t = m->ed[i].text; *t; t++) { lynbuf_putc(&b, *t); if (*t == '\n') put_line(map, &m->src, m->ed[i].s); }
        if (m->ed[i].e > pos) pos = m->ed[i].e;
    }
    for (size_t i = 0; i < LEN(m->tail); i++) function_wrapper(m, lyn_as_str(AT(m->tail, i), ""), &b);
    return lynbuf_steal(&b);
}

/* ================= The result ================= */

static LynVal *params_of(const LynVal *anns) {
    LynVal *out = lyn_arr();
    const LynVal *ps = lyn_obj_get(anns, "Params");
    for (size_t i = 0; ps && i < ps->u.o.len; i++) {
        if (ps->u.o.entries[i].key[0] == '_') continue;
        LynVal *p = lyn_obj();
        lyn_obj_set_str(p, "name", ps->u.o.entries[i].key);
        lyn_obj_set_str(p, "type", lyn_as_str(ps->u.o.entries[i].val, ""));
        lyn_arr_push(out, p);
    }
    return out;
}

static void copy_keys(LynVal *to, const LynVal *from, const char *const *keys) {
    for (int i = 0; keys[i]; i++) if (lyn_obj_has(from, keys[i])) lyn_obj_set(to, keys[i], lyn_clone(lyn_obj_get(from, keys[i])));
}

static void describe(LynCompileResult *res) {
    LynModule *m = res->mod;
    LynVal *comps = lyn_arr(), *fns = lyn_arr(), *eps = lyn_arr(), *inits = lyn_arr();
    LynBuf js;
    lynbuf_init(&js);
    lynbuf_puts(&js, "");
    for (size_t i = 0; i < LEN(m->progs); i++) {
        LynVal *p = AT(m->progs, i);
        const char *kind = KIND(p);
        const LynVal *anns = lyn_obj_get(p, "anns");
        if (BOOL(p, "isfn")) continue;
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "name", STR(p, "qname"));
        lyn_obj_set_str(o, "short", STR(p, "name"));
        lyn_obj_set_str(o, "program", STR(p, "sym"));
        lyn_obj_set_str(o, "kind", kind);
        lyn_obj_set(o, "annotations", lyn_clone(anns));
        if (LEN(lyn_obj_get(p, "views"))) {
            static const char *const K[] = {"fields", "views", "conds", "perms", "uses", NULL};
            copy_keys(o, p, K);
            lyn_obj_set(o, "calls", lyn_clone(lyn_obj_get(p, "rpc")));
            lyn_obj_set_bool(o, "is_reactive", BOOL(p, "reactive"));
            LynVal *send = lyn_arr(), *st = lyn_arr();
            if (BOOL(p, "reactive") && !LEN(res->errors)) { /* (what was refused can't be written as browser code) */
                LynVal *code = lyn_emit_component(m, p, NULL, -1, STR(p, "qname"));
                static const char *const N[] = {"needs_blocks", "needs_context", "needs_server", "needs_live", NULL};
                copy_keys(o, code, N);
                lynbuf_puts(&js, STR(code, "js"));
                const LynVal *pr = lyn_obj_get(code, "props"), *ss = lyn_obj_get(code, "state");
                for (size_t j = 0; pr && j < pr->u.o.len; j++) lyn_arr_push(send, lyn_str(pr->u.o.entries[j].key));
                for (size_t j = 0; j < LEN(ss); j++) lyn_arr_push(st, lyn_clone(AT(ss, j)));
                lyn_free(code);
            }
            lyn_obj_set(o, "send_state", st);
            lyn_obj_set(o, "send_props", send);
            lyn_arr_push(comps, o);
        } else if (!strcmp(kind, "endpoint")) {
            const LynVal *a = lyn_obj_get(lyn_obj_get(anns, "Endpoint"), "_args");
            lyn_obj_set_str(o, "method", lyn_as_str(AT(a, 0), "GET"));
            lyn_obj_set_str(o, "path", lyn_as_str(AT(a, 1), "/"));
            lyn_arr_push(eps, o);
        } else if (!strcmp(kind, "init")) { lyn_arr_push(inits, lyn_str(STR(p, "sym"))); lyn_free(o); }
        else if (!strcmp(kind, "function")) {
            lyn_obj_set_str(o, "wire", lyn_as_str(AT(lyn_obj_get(lyn_obj_get(anns, "Rpc"), "_args"), 0), STR(p, "name")));
            lyn_obj_set(o, "params", params_of(anns));
            lyn_arr_push(fns, o);
        } else lyn_free(o);
    }
    res->js_src = lynbuf_steal(&js);
    res->ast = lyn_obj();
    lyn_obj_set_str(res->ast, "file", m->path);
    lyn_obj_set_str(res->ast, "namespace", m->ns);
    lyn_obj_set(res->ast, "components", comps);
    lyn_obj_set(res->ast, "functions", fns);
    lyn_obj_set(res->ast, "endpoints", eps);
    lyn_obj_set(res->ast, "inits", inits);
}

static void add_name(Link *L, size_t mi, size_t pi) {
    LynModule *m = L->mods[mi];
    const LynVal *p = AT(m->progs, pi);
    if (BOOL(p, "isfn")) { /* cobc knows these by their bare name */
        for (size_t i = 0; i <= mi; i++) for (size_t j = 0; j < LEN(L->mods[i]->progs) && (i < mi || j < pi); j++) {
            const LynVal *q = AT(L->mods[i]->progs, j);
            if (BOOL(q, "isfn") && lyn_strcasecmp(STR(q, "name"), STR(p, "name")) == 0)
                ERR(m, INT(p, "pos"), "NAME", "There is already a FUNCTION-ID %s in %s. Give this one another name", STR(p, "name"), L->mods[i]->path);
        }
        return;
    }
    LynVal *old = link_name(L, STR(p, "qname"));
    if (old) {
        ERR(m, INT(p, "pos"), "NAME", "There is already a program %s in %s. Rename one, or give this file its own *> @Namespace(\"...\")", STR(p, "qname"), L->mods[INT(old, "m")]->path);
        return;
    }
    LynVal *o = lyn_obj();
    lyn_obj_set_int(o, "m", (int64_t)mi);
    lyn_obj_set_int(o, "p", (int64_t)pi);
    char *u = lyn_upper(STR(p, "qname"));
    lyn_obj_set(L->names, u, o);
    free(u);
}

/* *> @Rpc(signIn): markup may CALL it by that name too */
static void add_alias(Link *L, size_t mi, size_t pi) {
    LynModule *m = L->mods[mi];
    const LynVal *p = AT(m->progs, pi), *rpc = lyn_obj_get(lyn_obj_get(p, "anns"), "Rpc");
    const char *alias = lyn_as_str(AT(lyn_obj_get(rpc, "_args"), 0), "");
    if (!*alias || lyn_strcasecmp(alias, STR(p, "name")) == 0) return;
    char q[600];
    snprintf(q, sizeof(q), "%s%s%s", m->ns, *m->ns ? "." : "", alias);
    if (link_name(L, q)) { ERR(m, (size_t)INT(rpc, "_pos"), "NAME", "There is already a program %s. Give this one another name", q); return; }
    LynVal *o = lyn_obj();
    lyn_obj_set_int(o, "m", (int64_t)mi);
    lyn_obj_set_int(o, "p", (int64_t)pi);
    char *u = lyn_upper(q);
    lyn_obj_set(L->names, u, o);
    free(u);
}

static void check_program(Link *L, LynModule *m, LynVal *p, LynVal *wires, LynVal *routes) {
    const LynVal *anns = lyn_obj_get(p, "anns");
    const char *kind = KIND(p);
    size_t pos = (size_t)INT(p, "pos");
    const char *perm = lyn_as_str(AT(lyn_obj_get(lyn_obj_get(anns, "Permission"), "_args"), 0), "");
    if (*perm) check_permission(L, m, perm, (size_t)INT(lyn_obj_get(anns, "Permission"), "_pos"));
    if (!strcmp(kind, "function") || !strcmp(kind, "endpoint") || !strcmp(kind, "init")) {
        if (LEN(lyn_obj_get(p, "using"))) ERR(m, pos, "SYNTAX", "%s gets no values after USING when Lyn starts it. Read them with CALL \"%s\"", STR(p, "name"), !strcmp(kind, "endpoint") ? "LYN-PARAM-GET" : "LYN-RPC-ARG-STR");
    }
    if (!strcmp(kind, "function") && (lyn_obj_has(anns, "Public") || lyn_obj_has(anns, "Auth") || lyn_obj_has(anns, "Permission"))) {
        const char *w = lyn_as_str(AT(lyn_obj_get(lyn_obj_get(anns, "Rpc"), "_args"), 0), STR(p, "name"));
        if (lyn_obj_has(wires, w)) ERR(m, pos, "NAME", "The browser already calls %s by the name %s. Give one of the two another name: *> @Rpc(\"...\")", STR(wires, w), w);
        else lyn_obj_set_str(wires, w, STR(p, "qname"));
    }
    const LynVal *ep = lyn_obj_get(lyn_obj_get(anns, "Endpoint"), "_args"), *rt = lyn_obj_get(lyn_obj_get(anns, "Route"), "_args");
    if (ep || rt) {
        char key[600];
        snprintf(key, sizeof(key), "%s %s", ep ? lyn_as_str(AT(ep, 0), "") : "page", lyn_as_str(AT(ep ? ep : rt, ep ? 1 : 0), ""));
        if (lyn_obj_has(routes, key)) ERR(m, pos, "NAME", "%s already answers at this address", STR(routes, key));
        else lyn_obj_set_str(routes, key, STR(p, "qname"));
    }
}

static void check_uses(Link *L, LynModule *m) {
    for (size_t i = 0; L->whole && i < LEN(m->uses); i++) {
        const char *u = lyn_as_str(AT(m->uses, i), "");
        bool hit = link_name(L, u) != NULL;
        LynVal *all = lyn_obj();
        for (size_t j = 0; !hit && j < L->n; j++) {
            hit = lyn_strcasecmp(L->mods[j]->ns, u) == 0;
            if (*L->mods[j]->ns) lyn_obj_set_bool(all, L->mods[j]->ns, true);
        }
        const char *near = hit ? NULL : lyn_nearest(u, all);
        size_t pos = 0; /* the line it is on */
        const char *at = strstr(m->src.text, u);
        if (at) pos = (size_t)(at - m->src.text);
        if (!hit) ERR(m, pos, "NAMESPACE", "No file has the namespace %s%s%s%s", u, near ? ". Did you mean " : "", near ? near : "", near ? "?" : "");
        lyn_free(all);
    }
}

static LynCompileResult **compile_all(const char *const *paths, const char *const *sources, size_t n, bool whole) {
    LynCompileResult **out = calloc(n + 1, sizeof(*out));
    Link L = {.mods = calloc(n + 1, sizeof(LynModule *)), .n = n, .whole = whole, .names = lyn_obj(), .perms = lyn_obj()};
    for (size_t i = 0; i < n; i++) {
        out[i] = calloc(1, sizeof(LynCompileResult));
        out[i]->errors = lyn_arr();
        out[i]->warnings = lyn_arr();
        char *file = sources && sources[i] ? NULL : lyn_read_file_alloc(paths[i], NULL);
        const char *text = sources && sources[i] ? sources[i] : file;
        out[i]->mod = L.mods[i] = module_new(text ? text : "", paths[i], out[i]->errors, out[i]->warnings);
        if (!text) ERR(L.mods[i], 0, "FILE", "This file can't be read");
        out[i]->parse_errors = LEN(out[i]->errors);
        free(file);
    }
    for (size_t i = 0; i < n; i++) for (size_t j = 0; j < LEN(L.mods[i]->progs); j++) add_name(&L, i, j);
    for (size_t i = 0; i < n; i++) for (size_t j = 0; j < LEN(L.mods[i]->progs); j++) add_alias(&L, i, j);
    for (size_t i = 0; i < n; i++) {
        check_uses(&L, L.mods[i]);
        for (size_t j = 0; j < LEN(L.mods[i]->progs); j++) {
            LynVal *p = AT(L.mods[i]->progs, j);
            helper_writes(L.mods[i], p);
            link_calls(&L, L.mods[i], p);
        }
    }
    LynVal *wires = lyn_obj(), *routes = lyn_obj();
    for (size_t i = 0; i < n; i++) for (size_t j = 0; j < LEN(L.mods[i]->progs); j++) {
        LynVal *p = AT(L.mods[i]->progs, j);
        check_program(&L, L.mods[i], p, wires, routes);
        if (LEN(lyn_obj_get(p, "views"))) link_component(&L, L.mods[i], p);
    }
    lyn_free(wires);
    lyn_free(routes);
    for (size_t i = 0; i < n; i++) {
        LynModule *m = L.mods[i];
        for (size_t j = 0; j < LEN(m->progs); j++) {
            const LynVal *views = lyn_obj_get(AT(m->progs, j), "views");
            for (size_t k = 0; k < LEN(views); k++) check_slots(&L, m, lyn_obj_get(AT(views, k), "markup"), NULL);
        }
        if (!LEN(out[i]->errors)) for (size_t j = 0; j < LEN(m->progs); j++) edit_program(m, AT(m->progs, j));
        out[i]->line_map = lyn_arr();
        out[i]->cobol_src = write_cobol(m, out[i]->line_map);
        out[i]->source = m->src.text;
        describe(out[i]);
        out[i]->ok = LEN(out[i]->errors) == 0;
    }
    lyn_free(L.names);
    lyn_free(L.perms);
    free(L.mods);
    return out;
}

LynCompileResult **lyn_compile_files(const char *const *paths, const char *const *sources, size_t n) { return compile_all(paths, sources, n, true); }

LynCompileResult *lyn_compile_source(const char *source, const char *filename) {
    const char *f = filename ? filename : "App.lyncb", *s = source ? source : "";
    LynCompileResult **all = compile_all(&f, &s, 1, false), *one = all[0];
    free(all);
    return one;
}

LynCompileResult *lyn_compile_file(const char *filepath) {
    LynCompileResult **all = compile_all(&filepath, NULL, 1, false), *one = all[0];
    free(all);
    return one;
}

void lyn_compile_free(LynCompileResult *res) {
    if (!res) return;
    lyn_free(res->ast);
    free(res->cobol_src);
    lyn_free(res->line_map);
    free(res->js_src);
    module_free(res->mod);
    lyn_free(res->errors);
    lyn_free(res->warnings);
    free(res);
}

LynVal *lyn_browser_code(const LynCompileResult *res, const char *component, const LynVal *choices, int view, const char *reg_name) {
    const LynVal *p = res && res->mod ? lyn_find_prog(res->mod, component, false) : NULL;
    return p ? lyn_emit_component(res->mod, p, choices, view, reg_name) : NULL;
}

/* ================= Studio's component graph ================= */

static int line_no_at(const LynModule *m, size_t pos) { return m->src.nlines ? m->src.line_no[lyn_src_line(&m->src, pos)] : 1; }

/* The clauses of a data entry as written, `PIC X(60)  VALUE "Untitled" IS STATE.`, as its type (`PIC X(60)`)
 * and its VALUE (`"Untitled"`; NULL without one) */
static void clause_parts(const char *cl, char **type, char **def) {
    char *tok[64];
    int n = 0;
    for (const char *s = cl ? cl : ""; *s && n < 64;) {
        while (*s && isspace((unsigned char)*s)) s++;
        if (!*s) break;
        if (s[0] == '*' && s[1] == '>') { while (*s && *s != '\n') s++; continue; }
        const char *b = s;
        if (*s == '"' || *s == '\'') {
            char q = *s++;
            while (*s) { if (*s == q) { if (s[1] == q) { s += 2; continue; } s++; break; } s++; }
        } else while (*s && !isspace((unsigned char)*s)) s++;
        tok[n++] = lyn_strndup(b, (size_t)(s - b));
    }
    if (n) { /* the period of the entry */
        size_t l = strlen(tok[n - 1]);
        if (l && tok[n - 1][l - 1] == '.') tok[n - 1][l - 1] = '\0';
        if (!*tok[n - 1]) free(tok[--n]);
    }
    LynBuf t;
    lynbuf_init(&t);
    lynbuf_puts(&t, "");
    *def = NULL;
    for (int i = 0; i < n; i++) {
        const char *w = tok[i];
        if (!lyn_strcasecmp(w, "VALUE") || !lyn_strcasecmp(w, "VALUES")) {
            int j = i + 1;
            if (j < n && (!lyn_strcasecmp(tok[j], "IS") || !lyn_strcasecmp(tok[j], "ARE"))) j++;
            if (j + 1 < n && !lyn_strcasecmp(tok[j], "ALL")) {
                LynBuf d;
                lynbuf_init(&d);
                lynbuf_appendf(&d, "%s %s", tok[j], tok[j + 1]);
                free(*def);
                *def = lynbuf_steal(&d);
                j++;
            } else if (j < n) { free(*def); *def = lyn_strdup(tok[j]); }
            i = j;
            continue;
        }
        int j = !lyn_strcasecmp(w, "IS") ? i + 1 : i;
        if (j < n && (!lyn_strcasecmp(tok[j], "STATE") || !lyn_strcasecmp(tok[j], "JSON") || !lyn_strcasecmp(tok[j], "CONTEXT") || !lyn_strcasecmp(tok[j], "LIVE"))) {
            if ((!lyn_strcasecmp(tok[j], "CONTEXT") || !lyn_strcasecmp(tok[j], "LIVE")) && j + 1 < n && (tok[j + 1][0] == '"' || tok[j + 1][0] == '\'')) j++;
            i = j;
            continue;
        }
        lynbuf_appendf(&t, "%s%s", t.len ? " " : "", w);
    }
    for (int i = 0; i < n; i++) free(tok[i]);
    *type = lynbuf_steal(&t);
}

static LynVal *opt_str(char *s) { LynVal *v = s ? lyn_str(s) : lyn_null(); free(s); return v; }

/* CALL "LYN-PROP-GET" USING "title" WS-TITLE: the tag's attribute title goes into WS-TITLE */
static LynVal *outline_props(const LynVal *p) {
    LynVal *out = lyn_arr(), *seen = lyn_obj();
    const LynVal *calls = lyn_obj_get(p, "calls");
    for (size_t i = 0; i < LEN(calls); i++) {
        const LynVal *c = AT(calls, i), *args = lyn_obj_get(c, "args");
        if (lyn_strcasecmp(STR(c, "name"), "LYN-PROP-GET") && lyn_strcasecmp(STR(c, "name"), "LYN-PROP-INT")) continue;
        if (!LEN(args) || strcmp(KIND(AT(args, 0)), "text")) continue;
        const char *name = STR(AT(args, 0), "text");
        if (!*name || lyn_obj_has(seen, name)) continue;
        lyn_obj_set_bool(seen, name, true);
        const LynVal *f = LEN(args) > 1 ? lyn_field(p, STR(AT(args, 1), "name")) : NULL;
        char *type = NULL, *def = NULL;
        clause_parts(f ? STR(f, "clauses") : "", &type, &def);
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "name", name);
        lyn_obj_set_str(o, "type", type);
        lyn_obj_set_bool(o, "required", false); /* what the tag doesn't give stays at the field's VALUE */
        lyn_obj_set(o, "default", opt_str(def));
        free(type);
        lyn_arr_push(out, o);
    }
    lyn_free(seen);
    return out;
}

static bool has_content(const LynVal *children) {
    for (size_t i = 0; i < LEN(children); i++) {
        const LynVal *c = AT(children, i);
        if (!IS(c, "jsx_text")) return true;
        for (const char *t = STR(c, "text"); *t; t++) if (!isspace((unsigned char)*t)) return true;
    }
    return false;
}

/* Every component tag in markup, also in {...}, in attribute values and in .map((r) => (...)) */
static void outline_renders(const LynModule *m, const LynVal *n, LynVal *out) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) outline_renders(m, AT(n, i), out); return; }
    if (n->type != LYN_OBJ) return;
    const char *tag = STR(n, "tag");
    if (IS(n, "jsx") && (isupper((unsigned char)tag[0]) || strchr(tag, '.'))) {
        LynVal *o = lyn_obj(), *props = lyn_arr();
        const LynVal *attrs = lyn_obj_get(n, "attrs");
        for (size_t i = 0; i < LEN(attrs); i++) lyn_arr_push(props, lyn_str(STR(AT(attrs, i), "name")));
        if (has_content(lyn_obj_get(n, "children"))) lyn_arr_push(props, lyn_str("children"));
        lyn_obj_set_str(o, "comp", STR(n, "comp")); /* the linker's answer: the qualified name, or the tag when it found nothing */
        lyn_obj_set_str(o, "tag", tag);
        lyn_obj_set(o, "props", props);
        lyn_obj_set_int(o, "line", line_no_at(m, (size_t)INT(n, "pos")));
        lyn_arr_push(out, o);
    }
    for (size_t i = 0; i < n->u.o.len; i++) outline_renders(m, n->u.o.entries[i].val, out);
}

static void context_write(const LynVal *p, const char *name, LynVal *writes) {
    const LynVal *f = lyn_field(p, name);
    if (!f || strcmp(STR(f, "kind"), "context")) return;
    char *u = lyn_upper(name);
    lyn_obj_set_bool(writes, u, true);
    free(u);
}

/* onClick={ADD 1 TO WS-PACKS}: what the statements of an event change */
static void event_writes(const LynVal *p, const LynVal *n, bool event, LynVal *writes) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) event_writes(p, AT(n, i), event, writes); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    event = event || IS(n, "cob_action");
    static const char *const T[] = {"target", "var", "giving", NULL};
    for (int i = 0; event && T[i]; i++) {
        const LynVal *x = lyn_obj_get(n, T[i]);
        while (x && (IS(x, "member") || IS(x, "index"))) x = lyn_obj_get(x, "obj");
        if (x && IS(x, "id")) context_write(p, STR(x, "name"), writes);
    }
    for (size_t i = 0; i < n->u.o.len; i++) event_writes(p, n->u.o.entries[i].val, event, writes);
}

/* The COBOL of the PROCEDURE DIVISION outside the markup and the CALLs: as helper_writes, a field named after
 * TO, INTO, GIVING, COMPUTE, FROM, BY, SET, ... is taken as changed. The values of a CALL count as changed when
 * the call can write them: an answer of LYN-..., or any value of a program of the app (BY REFERENCE). */
static void code_writes(const LynModule *m, const LynVal *p, LynVal *writes) {
    const LynVal *views = lyn_obj_get(p, "views"), *calls = lyn_obj_get(p, "calls");
    size_t end = (size_t)INT(p, "body_end");
    for (size_t s = (size_t)INT(p, "body"); s < end;) {
        LynTok k = lyn_next_token(&m->src, s, end, false);
        if (k.type == LYN_T_EOF) break;
        s = k.end;
        bool skip = false;
        for (size_t i = 0; !skip && i < LEN(views); i++) {
            const LynVal *v = AT(views, i);
            size_t a = (size_t)INT(v, "pos"), b = lyn_obj_has(v, "end") ? (size_t)INT(v, "end") : end;
            if (k.start >= a && k.start < b) { skip = true; if (b > s) s = b; }
        }
        for (size_t i = 0; !skip && i < LEN(calls); i++) {
            const LynVal *c = AT(calls, i);
            if (lyn_obj_has(c, "us") && k.start >= (size_t)INT(c, "us") && k.start < (size_t)INT(c, "ue")) skip = true;
        }
        if (skip || k.type != LYN_T_WORD) continue;
        char *x = lyn_tok_text(&m->src, k);
        const LynVal *f = lyn_field(p, x);
        if (f && !strcmp(STR(f, "kind"), "context")) {
            size_t b = k.start;
            while (b && isspace((unsigned char)m->src.text[b - 1])) b--;
            size_t a = b;
            while (a && (isalnum((unsigned char)m->src.text[a - 1]) || m->src.text[a - 1] == '-')) a--;
            char *prev = lyn_strndup(m->src.text + a, b - a);
            static const char *const C[] = {"TO", "INTO", "GIVING", "COMPUTE", "FROM", "BY", "SET", "ROUNDED", "INITIALIZE", "INSPECT", "VARYING", "ACCEPT", NULL};
            bool hit = false;
            for (int j = 0; C[j]; j++) hit = hit || lyn_strcasecmp(prev, C[j]) == 0;
            if (!hit && *prev && lyn_field(p, prev)) hit = true; /* MOVE 1 TO A B */
            if (hit) context_write(p, x, writes);
            free(prev);
        }
        free(x);
    }
    for (size_t i = 0; i < LEN(calls); i++) {
        const LynVal *c = AT(calls, i), *args = lyn_obj_get(c, "args");
        const HostCall *h = host_call(STR(c, "name"));
        if (!h && (lyn_strncasecmp(STR(c, "name"), "LYN-", 4) == 0 || outside_program(STR(c, "name")))) continue;
        for (size_t j = 0; j < LEN(args); j++) {
            const LynVal *a = AT(args, j);
            const char *k = KIND(a);
            if (strcmp(k, "field") && strcmp(k, "element") && strcmp(k, "part")) continue;
            if (h && !(j < strlen(h->sig) && host_out(h->sig[j]))) continue;
            context_write(p, STR(a, "name"), writes);
        }
    }
}

static LynVal *outline_contexts(const LynModule *m, const LynVal *p) {
    LynVal *out = lyn_arr(), *writes = lyn_obj();
    const LynVal *views = lyn_obj_get(p, "views"), *fields = lyn_obj_get(p, "fields");
    for (size_t i = 0; i < LEN(views); i++) event_writes(p, lyn_obj_get(AT(views, i), "markup"), false, writes);
    code_writes(m, p, writes);
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *f = fields->u.o.entries[i].val;
        if (strcmp(STR(f, "kind"), "context")) continue;
        char *type = NULL, *def = NULL;
        clause_parts(STR(f, "clauses"), &type, &def);
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "key", STR(f, "key"));
        lyn_obj_set_str(o, "variable", STR(f, "name"));
        lyn_obj_set_str(o, "access", lyn_obj_has(writes, fields->u.o.entries[i].key) ? "write" : "read");
        lyn_obj_set(o, "default", opt_str(def));
        free(type);
        lyn_arr_push(out, o);
    }
    lyn_free(writes);
    return out;
}

LynVal *lyn_component_outline(const LynCompileResult *res) {
    LynVal *out = lyn_arr();
    const LynModule *m = res ? res->mod : NULL;
    for (size_t i = 0; m && i < LEN(m->progs); i++) {
        const LynVal *p = AT(m->progs, i), *views = lyn_obj_get(p, "views");
        if (BOOL(p, "isfn") || !LEN(views)) continue;
        LynVal *o = lyn_obj(), *renders = lyn_arr();
        lyn_obj_set_str(o, "name", STR(p, "qname"));
        lyn_obj_set_str(o, "short", STR(p, "name"));
        lyn_obj_set_int(o, "line", line_no_at(m, (size_t)INT(p, "pos")));
        lyn_obj_set_str(o, "kind", KIND(p));
        lyn_obj_set(o, "annotations", lyn_clone(lyn_obj_get(p, "anns")));
        lyn_obj_set(o, "props", outline_props(p));
        for (size_t j = 0; j < LEN(views); j++) outline_renders(m, lyn_obj_get(AT(views, j), "markup"), renders);
        lyn_obj_set(o, "renders", renders);
        lyn_obj_set(o, "contexts", outline_contexts(m, p));
        lyn_arr_push(out, o);
    }
    return out;
}

/* ================= cobc ================= */

static const char *g_reads_only;
void lyn_cobc_reads_only(const char *dir) { g_reads_only = dir; }

/* Runs cobc without a shell in between; everything it says goes to out */
bool lyn_run_cobc(char *const argv[], LynBuf *out) {
    int fd[2];
    if (pipe(fd) != 0) return false;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return false; }
    if (pid == 0) {
        dup2(fd[1], 1);
        dup2(fd[1], 2);
        close(fd[0]);
        close(fd[1]);
        char why[300] = "";
        if (g_reads_only && !lyn_sandbox_compiler(g_reads_only, argv[0], why, sizeof(why))) {
            fprintf(stderr, "%s isn't started, because nothing confines it: %s\n", argv[0], why);
            _exit(127);
        }
        execvp(argv[0], argv);
        fprintf(stderr, "%s can't be started. Install GnuCOBOL 3.1.2 or later\n", argv[0]);
        _exit(127);
    }
    close(fd[1]);
    char buf[4096];
    ssize_t n;
    while ((n = read(fd[0], buf, sizeof(buf))) > 0) lynbuf_append(out, buf, (size_t)n);
    close(fd[0]);
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return false;
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

const char *lyn_cobc(void) {
    const char *e = getenv("COBC");
    if (e && *e) return e;
    return access("/opt/homebrew/bin/cobc", X_OK) == 0 ? "/opt/homebrew/bin/cobc" : "cobc";
}

bool lyn_verify_cobol_syntax(const char *cobol_src, const char *tmp_dir, char *err_buf, size_t err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    char path[1024];
    if (!tmp_dir || !*tmp_dir) tmp_dir = "build/tmp";
    lyn_mkdir_p(tmp_dir);
    static unsigned nth;
    snprintf(path, sizeof(path), "%s/check-%d-%u.cob", tmp_dir, (int)getpid(), __atomic_add_fetch(&nth, 1, __ATOMIC_RELAXED));
    if (!lyn_write_file_atomic(path, cobol_src, strlen(cobol_src), 0600)) {
        if (err_buf) snprintf(err_buf, err_cap, "Can't write to %s", tmp_dir);
        return false;
    }
    char *argv[] = {(char *)lyn_cobc(), "-fsyntax-only", "-free", path, NULL};
    LynBuf b;
    lynbuf_init(&b);
    bool ok = lyn_run_cobc(argv, &b);
    if (err_buf && b.data) snprintf(err_buf, err_cap, "%s", b.data);
    lynbuf_free(&b);
    unlink(path);
    return ok;
}

void lyn_cobc_errors(const char *output, LynCompileResult *const *mods, const char *const *cob_paths, size_t n, LynVal *errors) {
    size_t before = LEN(errors);
    for (const char *l = output ? output : ""; *l;) {
        const char *e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        char *line = lyn_strndup(l, len), *msg = strstr(line, ": error: ");
        for (size_t i = 0; msg && i < n; i++) {
            size_t pl = strlen(cob_paths[i]);
            if (strncmp(line, cob_paths[i], pl) != 0 || line[pl] != ':') continue;
            long ln = strtol(line + pl + 1, NULL, 10);
            const LynVal *at = AT(mods[i]->line_map, ln > 0 ? (size_t)ln - 1 : 0);
            LynVal *o = lyn_obj();
            lyn_obj_set_str(o, "code", "COBC");
            lyn_obj_set_str(o, "file", at ? STR(at, "file") : mods[i]->mod->path);
            lyn_obj_set_int(o, "line", at ? INT(at, "line") : 1);
            lyn_obj_set_int(o, "col", 1);
            lyn_obj_set_str(o, "message", msg + 9);
            lyn_arr_push(errors, o);
            break;
        }
        free(line);
        l += len + (e ? 1 : 0);
    }
    if (LEN(errors) == before) {
        LynVal *o = lyn_obj();
        lyn_obj_set_str(o, "code", "COBC");
        lyn_obj_set_str(o, "file", n ? cob_paths[0] : "");
        lyn_obj_set_int(o, "line", 1);
        lyn_obj_set_str(o, "message", output && *output ? output : "cobc failed");
        lyn_arr_push(errors, o);
    }
}
