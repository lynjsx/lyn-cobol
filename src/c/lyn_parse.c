#define _POSIX_C_SOURCE 200809L
#include "lyn_parse.h"
#include "lyn_html.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ================= Source, COPY and errors ================= */

typedef struct { LynBuf text; int n, cap; size_t *at; int *no; char **file; } Lines;

static void add_line(Lines *l, const char *s, size_t n, const char *file, int no) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->at = realloc(l->at, (size_t)l->cap * sizeof(size_t));
        l->no = realloc(l->no, (size_t)l->cap * sizeof(int));
        l->file = realloc(l->file, (size_t)l->cap * sizeof(char *));
    }
    l->at[l->n] = l->text.len;
    l->no[l->n] = no;
    l->file[l->n++] = lyn_strdup(file);
    lynbuf_append(&l->text, s, n);
    lynbuf_putc(&l->text, '\n');
}

static void push_error(LynVal *errors, const char *file, int line, int col, const char *code, const char *msg) {
    if (lyn_arr_len(errors) >= 50) return;
    for (size_t i = 0; i < lyn_arr_len(errors); i++) { /* the same place can be read twice */
        const LynVal *e = lyn_arr_get(errors, i);
        if (lyn_obj_get_int(e, "line", 0) == line && strcmp(lyn_obj_get_str(e, "message", ""), msg) == 0 &&
            strcmp(lyn_obj_get_str(e, "file", ""), file) == 0) return;
    }
    LynVal *e = lyn_obj();
    lyn_obj_set_int(e, "line", line);
    lyn_obj_set_int(e, "col", col);
    lyn_obj_set_str(e, "code", code);
    lyn_obj_set_str(e, "message", msg);
    lyn_obj_set_str(e, "file", file);
    lyn_arr_push(errors, e);
}

/* COPY "name". or COPY name. : beside the file, or in copybooks/ there or in a folder above it */
static char *find_copybook(const char *from, const char *name) {
    if (name[0] == '/' || strstr(name, "..")) return NULL;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", from);
    for (int up = 0; up < 8; up++) {
        char *sl = strrchr(dir, '/');
        if (!sl) { if (up) return NULL; snprintf(dir, sizeof(dir), "."); }
        else *sl = '\0';
        static const char *const sub[] = {"", "copybooks/"}, *const ext[] = {"", ".cpy", ".cob"};
        for (int i = up ? 1 : 0; i < 2; i++)
            for (int j = 0; j < 3; j++) {
                char path[PATH_MAX];
                struct stat st;
                if (snprintf(path, sizeof(path), "%s/%s%s%s", dir, sub[i], name, ext[j]) < (int)sizeof(path) &&
                    stat(path, &st) == 0 && S_ISREG(st.st_mode)) return lyn_strdup(path);
            }
        char project[PATH_MAX];
        struct stat st;
        if (snprintf(project, sizeof(project), "%s/lyn.json", dir) < (int)sizeof(project) && stat(project, &st) == 0) return NULL;
    }
    return NULL;
}

/* Whether the lines after this one are markup: from RETURN ( or RENDER to the line with its end */
static bool markup_after(const char *q, size_t n, bool in) {
    while (n && isspace((unsigned char)q[n - 1])) n--;
    if (!in) {
        if (n < 6 || (lyn_strncasecmp(q, "RETURN", 6) != 0 && lyn_strncasecmp(q, "RENDER", 6) != 0)) return false;
        size_t i = 6;
        while (i < n && isspace((unsigned char)q[i])) i++;
        if (i < n && q[i] != '(' && q[i] != '<') return false;
    }
    if (n >= 10 && lyn_strncasecmp(q, "END-RENDER", 10) == 0) return false;
    if (n >= 11 && lyn_strncasecmp(q, "END PROGRAM", 11) == 0) return false;
    return !(n && (q[n - 1] == ')' || (n > 1 && q[n - 1] == '.' && q[n - 2] == ')')) && (!in || q[0] == ')' || q[n - 1] == '.'));
}

static void expand(Lines *l, const char *source, const char *file, LynVal *errors, int depth) {
    int no = 0;
    bool markup = false; /* there "COPY" is a word of the page */
    const char *p = source;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        no++;
        const char *q = p;
        while (q < p + n && isspace((unsigned char)*q)) q++;
        size_t left = (size_t)(p + n - q);
        bool copy = !markup;
        markup = markup_after(q, left, markup);
        if (copy && left > 5 && lyn_strncasecmp(q, "COPY", 4) == 0 && isspace((unsigned char)q[4])) {
            char name[256], rest[16];
            char *stmt = lyn_strndup(q + 4, left - 4);
            char *com = strstr(stmt, "*>");
            if (com) *com = '\0';
            char *t = lyn_trim_alloc(stmt);
            size_t tl = strlen(t);
            bool ok = tl > 1 && t[tl - 1] == '.';
            if (ok) t[tl - 1] = '\0';
            ok = ok && (sscanf(t, " \"%255[^\"]\" %15s", name, rest) == 1 || sscanf(t, " '%255[^']' %15s", name, rest) == 1 ||
                        (t[0] != '"' && t[0] != '\'' && sscanf(t, " %255s %15s", name, rest) == 1));
            char *path = ok && depth < 8 ? find_copybook(file, name) : NULL;
            char *text = path ? lyn_read_file_alloc(path, NULL) : NULL;
            char msg[400];
            if (!ok) push_error(errors, file, no, 1, "COPY", "Write COPY on one line with a period, without REPLACING: COPY \"name.cpy\".");
            else if (!text) {
                snprintf(msg, sizeof(msg), "COPY: no file %s beside this one or in a copybooks/ folder of the project", name);
                push_error(errors, file, no, 1, "COPY", msg);
            } else expand(l, text, path, errors, depth + 1);
            free(text); free(path); free(t); free(stmt);
        } else {
            size_t keep = n && p[n - 1] == '\r' ? n - 1 : n;
            add_line(l, p, keep, file, no);
        }
        if (!nl) break;
        p = nl + 1;
    }
}

bool lyn_src_init(LynSrc *s, const char *source, const char *filename, LynVal *errors) {
    Lines l;
    memset(&l, 0, sizeof(l));
    lynbuf_init(&l.text);
    size_t before = lyn_arr_len(errors);
    if (source && strncmp(source, "\xEF\xBB\xBF", 3) == 0) source += 3; /* a byte order mark */
    expand(&l, source ? source : "", filename, errors, 0);
    if (!l.n) add_line(&l, "", 0, filename, 1);
    s->len = l.text.len;
    s->text = lynbuf_steal(&l.text);
    s->filename = filename;
    s->nlines = l.n;
    s->line_at = l.at; s->line_no = l.no; s->line_file = l.file;
    s->errors = errors;
    return lyn_arr_len(errors) == before;
}

void lyn_src_free(LynSrc *s) {
    for (int i = 0; i < s->nlines; i++) free(s->line_file[i]);
    free(s->line_file); free(s->line_at); free(s->line_no); free(s->text);
}

int lyn_src_line(const LynSrc *s, size_t pos) {
    int lo = 0, hi = s->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (s->line_at[mid] <= pos) lo = mid; else hi = mid - 1;
    }
    return lo;
}

void lyn_src_error(const LynSrc *s, size_t pos, const char *code, const char *fmt, ...) {
    char msg[700];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    int i = lyn_src_line(s, pos);
    push_error(s->errors, s->line_file[i], s->line_no[i], (int)(pos - s->line_at[i]) + 1, code, msg);
}

LynVal *lyn_node(const char *kind) {
    LynVal *n = lyn_obj();
    lyn_obj_set_str(n, "kind", kind);
    return n;
}

int lyn_edit_distance(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    if (n > 60 || m > 60) return 99;
    int prev[64], cur[64];
    for (size_t j = 0; j <= m; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= n; i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= m; j++) {
            int c = prev[j - 1] + (tolower((unsigned char)a[i - 1]) != tolower((unsigned char)b[j - 1]));
            if (prev[j] + 1 < c) c = prev[j] + 1;
            if (cur[j - 1] + 1 < c) c = cur[j - 1] + 1;
            cur[j] = c;
        }
        memcpy(prev, cur, sizeof(prev));
    }
    return prev[m];
}

const char *lyn_nearest(const char *word, const LynVal *names) {
    const char *best = NULL;
    int d = (int)strlen(word) / 4 + 2;
    for (size_t i = 0; names && names->type == LYN_OBJ && i < names->u.o.len; i++) {
        int x = lyn_edit_distance(word, names->u.o.entries[i].key);
        if (x < d) { d = x; best = names->u.o.entries[i].key; }
    }
    return best;
}

/* ================= Tokens of plain COBOL ================= */

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_' || c == '$'; }

LynTok lyn_next_token(const LynSrc *s, size_t pos, size_t end, bool comments) {
    const char *t = s->text;
    LynTok k = {LYN_T_EOF, end, end};
    for (;;) {
        while (pos < end && (isspace((unsigned char)t[pos]) || t[pos] == ',' || t[pos] == ';')) pos++;
        if (pos >= end) return k;
        if (t[pos] == '*' && pos + 1 < end && t[pos + 1] == '>') {
            size_t e = pos;
            while (e < end && t[e] != '\n') e++;
            if (comments) { k.type = LYN_T_COMMENT; k.start = pos; k.end = e; return k; }
            pos = e;
            continue;
        }
        break;
    }
    k.start = pos;
    char c = t[pos];
    size_t e = pos;
    /* X"1F" and the like */
    if (isalpha((unsigned char)c)) {
        size_t i = pos;
        while (i < end && i - pos < 3 && isalpha((unsigned char)t[i])) i++;
        if (i < end && i - pos < 3 && (t[i] == '"' || t[i] == '\'')) { e = i; c = t[i]; }
    }
    if (c == '"' || c == '\'') {
        e++;
        while (e < end && t[e] != '\n') {
            if (t[e] == c) { if (e + 1 < end && t[e + 1] == c) { e += 2; continue; } break; }
            e++;
        }
        if (e >= end || t[e] != c) lyn_src_error(s, pos, "STRING", "This string has no closing %c on its line", c);
        else e++;
        k.type = LYN_T_STR; k.end = e;
        return k;
    }
    if (word_char(c) && c != '-') {
        while (e < end && (word_char(t[e]) || (t[e] == '.' && isdigit((unsigned char)c) && e + 1 < end && isdigit((unsigned char)t[e + 1])))) e++;
        while (e > pos + 1 && t[e - 1] == '-') e--;
        k.type = LYN_T_WORD; k.end = e;
        return k;
    }
    k.type = c == '.' ? LYN_T_DOT : LYN_T_PUNCT;
    k.end = pos + 1;
    return k;
}

bool lyn_tok_is(const LynSrc *s, LynTok t, const char *word) {
    size_t n = strlen(word);
    return t.type != LYN_T_STR && t.type != LYN_T_COMMENT && t.type != LYN_T_EOF && t.end - t.start == n &&
           lyn_strncasecmp(s->text + t.start, word, n) == 0;
}

char *lyn_tok_text(const LynSrc *s, LynTok t) {
    if (t.type != LYN_T_STR) return lyn_strndup(s->text + t.start, t.end - t.start);
    size_t a = t.start;
    while (a < t.end && s->text[a] != '"' && s->text[a] != '\'') a++;
    char q = s->text[a];
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (size_t i = a + 1; i + 1 < t.end; i++) {
        lynbuf_putc(&b, s->text[i]);
        if (s->text[i] == q) i++;
    }
    return lynbuf_steal(&b);
}

bool lyn_is_verb(const char *w, size_t len) {
    static const char *const V[] = {
        "ACCEPT","ADD","ALLOCATE","ALTER","CALL","CANCEL","CLOSE","COMMIT","COMPUTE","CONTINUE","DELETE","DISPLAY",
        "DIVIDE","EVALUATE","EXIT","FREE","GENERATE","GO","GOBACK","IF","INITIALIZE","INITIATE","INSPECT","JSON","MERGE",
        "MOVE","MULTIPLY","NAVIGATE","OPEN","PERFORM","PREVENT-DEFAULT","RAISE","READ","RELEASE","RELOAD","RENDER",
        "RETURN","REWRITE","ROLLBACK","SEARCH","SET","SORT","START","STOP","STRING","SUBTRACT","SUPPRESS","TERMINATE",
        "TOGGLE","TRANSFORM","UNLOCK","UNSTRING","WRITE","XML", NULL};
    for (int i = 0; V[i]; i++)
        if (strlen(V[i]) == len && lyn_strncasecmp(w, V[i], len) == 0) return true;
    return false;
}

/* ================= Annotations ================= */

enum { A_COMP = 1, A_FN = 2, A_EP = 4, A_INIT = 8, A_FILE = 16, A_FIELD = 32 };
typedef struct {
    const char *name;
    int         on;
    int         min, max;     /* values in brackets */
    char        arg;          /* 's' text, 'i' numbers, 'n' a name or text, 't' name:type, 'k' key="text", 'e' GET, "/path" */
    const char *example;
} AnnSpec;

static const AnnSpec ANN[] = {
    {"Namespace", A_FILE, 1, 1, 's', "@Namespace(\"shop.pages\")"},
    {"Use", A_FILE, 1, 1, 's', "@Use(\"shop.components.DeliveryQuote\")"},
    {"Route", A_COMP, 1, 1, 's', "@Route(\"/products/{sku}\")"},
    {"NoLayout", A_COMP, 0, 0, 0, "@NoLayout"},
    {"Public", A_FN | A_EP, 0, 0, 0, "@Public"},
    {"Rpc", A_FN, 0, 1, 'n', "@Rpc(signIn)"},
    {"Auth", A_COMP | A_FN | A_EP, 0, 16, 's', "@Auth or @Auth(\"admin\")"},
    {"Permission", A_COMP | A_FN | A_EP, 1, 1, 's', "@Permission(\"loans.approve\")"},
    {"RateLimit", A_COMP | A_FN | A_EP, 2, 2, 'i', "@RateLimit(10, 60): 10 times in 60 seconds"},
    {"Params", A_FN | A_EP, 1, 32, 't', "@Params(email: string, amount: float)"},
    {"Admin", A_FN | A_EP, 0, 14, 'k', "@Admin(title=\"Members\", type=\"table\", group=\"People\")"},
    {"Scheduled", A_FN, 1, 1, 's', "@Scheduled(\"30 8 * * 1-5\")"},
    {"Job", A_FN, 1, 1, 's', "@Job(\"send_digest\")"},
    {"Service", A_FN, 0, 0, 0, "@Service"},
    {"Endpoint", A_EP, 2, 2, 'e', "@Endpoint(GET, \"/api/health\")"},
    {"Init", A_INIT, 0, 0, 0, "@Init"},
    {"State", A_FIELD, 0, 0, 0, "@State"},
    {"Json", A_FIELD, 0, 0, 0, "@Json"},
    {"Context", A_FIELD, 1, 1, 's', "@Context(\"cart\")"},
    {"Live", A_FIELD, 1, 1, 's', "@Live(\"table:tasks\")"},
    {NULL, 0, 0, 0, 0, NULL}};

static const AnnSpec *ann_spec(const char *name) {
    for (int i = 0; ANN[i].name; i++) if (strcmp(ANN[i].name, name) == 0) return &ANN[i];
    return NULL;
}

static const char *ann_near(const char *name) {
    static const char *const other[][2] = {
        {"Server", "Public, @Auth or @Permission"}, {"Guard", "Auth"}, {"Authenticated", "Auth"}, {"Login", "Auth"},
        {"Role", "Auth"}, {"Roles", "Auth"}, {"Can", "Permission"}, {"Throttle", "RateLimit"}, {"Middleware", "Auth or @Permission"},
        {"Cron", "Scheduled"}, {"Layout", "NoLayout"}, {NULL, NULL}};
    for (int i = 0; other[i][0]; i++) if (lyn_strcasecmp(other[i][0], name) == 0) return other[i][1];
    const char *best = NULL;
    int d = strlen(name) <= 4 ? 2 : 3;
    for (int i = 0; ANN[i].name; i++) {
        int x = lyn_edit_distance(name, ANN[i].name);
        if (x < d) { d = x; best = ANN[i].name; }
    }
    return best;
}

/* "@Auth" in running text: a comment that looks like a guard and would do nothing */
static bool name_at(const char *t, size_t n, size_t i, char *out, size_t cap) {
    if (t[i] != '@' || (i && (isalnum((unsigned char)t[i - 1]) || t[i - 1] == '.' || t[i - 1] == '_'))) return false;
    size_t j = i + 1;
    while (j < n && t[j] == ' ') j++;
    size_t st = j;
    while (j < n && (isalnum((unsigned char)t[j]) || t[j] == '_')) j++;
    if (j == st || j - st >= cap || (j < n && t[j] == '.' && j + 1 < n && isalpha((unsigned char)t[j + 1]))) return false;
    memcpy(out, t + st, j - st);
    out[j - st] = '\0';
    return true;
}

bool lyn_has_annotation_name(const char *t, size_t n) {
    char name[64];
    for (size_t i = 0; i < n; i++) if (name_at(t, n, i, name, sizeof(name)) && ann_near(name)) return true;
    return false;
}

typedef struct { const LynSrc *s; size_t p, e; } Cur;
static void ws(Cur *c) { while (c->p < c->e && isspace((unsigned char)c->s->text[c->p])) c->p++; }
static char at(Cur *c) { return c->p < c->e ? c->s->text[c->p] : '\0'; }

static char *ann_word(Cur *c) {
    size_t st = c->p;
    while (c->p < c->e && (isalnum((unsigned char)at(c)) || at(c) == '_' || at(c) == '-')) c->p++;
    return c->p > st ? lyn_strndup(c->s->text + st, c->p - st) : NULL;
}

static LynVal *ann_value(Cur *c) {
    ws(c);
    char q = at(c);
    if (q == '"' || q == '\'') {
        size_t st = ++c->p;
        while (c->p < c->e && at(c) != q) c->p++;
        if (at(c) != q) return NULL;
        LynVal *v = lyn_strn(c->s->text + st, c->p - st);
        c->p++;
        return v;
    }
    char *w = ann_word(c);
    if (!w) return NULL;
    char *end;
    long long n = strtoll(w, &end, 10);
    LynVal *v = *end ? lyn_str(w) : lyn_int(n);
    free(w);
    return v;
}

static bool is_type_name(const char *t) {
    static const char *const T[] = {"int", "float", "string", "bool", "array", "object", NULL};
    for (int i = 0; T[i]; i++) if (strcmp(T[i], t) == 0) return true;
    return false;
}

/* The values between the brackets, checked against what the annotation takes */
static LynVal *ann_args(Cur *c, const AnnSpec *a, char *why, size_t cap) {
    LynVal *val = lyn_obj(), *args = lyn_arr();
    int n = 0;
    lyn_obj_set(val, "_args", args);
    c->p++;
    ws(c);
    while (at(c) && at(c) != ')') {
        if (a->arg == 't' || a->arg == 'k') {
            char *k = ann_word(c);
            ws(c);
            char sep = at(c);
            if (!k || (sep != '=' && !(sep == ':' && a->arg == 't'))) { free(k); snprintf(why, cap, "it can't be read"); goto bad; }
            c->p++;
            LynVal *v = ann_value(c);
            const char *vs = lyn_as_str(v, "");
            static const char *const renderers[] = {"stats","table","cards","chart","timeline","kv","json","markdown","html",NULL};
            static const char *const types[] = {"table","stats","chart","log","detail","form","import","action","custom",NULL};
            /* @Admin's keys: text, but order and groupOrder are numbers and danger and autoLoad true or false */
            static const char *const keys[] = {"label","title","renderer","type","group","description","icon","order",
                                               "groupOrder","confirm","danger","submitLabel","columns","autoLoad",NULL};
            bool number = a->arg == 'k' && k && (strcmp(k, "order") == 0 || strcmp(k, "groupOrder") == 0);
            bool flag = a->arg == 'k' && k && (strcmp(k, "danger") == 0 || strcmp(k, "autoLoad") == 0);
            bool ok = v && (number ? v->type == LYN_INT : v->type == LYN_STR) && !lyn_obj_has(val, k);
            if (ok && flag && strcmp(vs, "true") && strcmp(vs, "false")) { snprintf(why, cap, "%s= is true or false", k); ok = false; }
            if (!ok && number && v && v->type == LYN_STR) snprintf(why, cap, "%s= is a whole number", k);
            if (ok && a->arg == 't' && !is_type_name(vs)) { snprintf(why, cap, "%s isn't a type (int, float, string, bool, array or object)", vs); ok = false; }
            if (ok && a->arg == 'k') {
                bool known = false;
                for (int i = 0; keys[i]; i++) known = known || strcmp(keys[i], k) == 0;
                if (!known) { snprintf(why, cap, "it has no %s=", k); ok = false; }
                else if (strcmp(k, "renderer") == 0) {
                    ok = false;
                    for (int i = 0; renderers[i]; i++) ok = ok || strcmp(renderers[i], vs) == 0;
                    if (!ok) snprintf(why, cap, "there is no renderer \"%s\"", vs);
                } else if (strcmp(k, "type") == 0) {
                    ok = false;
                    for (int i = 0; types[i]; i++) ok = ok || strcmp(types[i], vs) == 0;
                    if (!ok) snprintf(why, cap, "there is no type \"%s\" (table, stats, chart, log, detail, form, import, action or custom)", vs);
                }
            }
            if (!ok) { free(k); lyn_free(v); if (!*why) snprintf(why, cap, "it can't be read"); goto bad; }
            lyn_obj_set(val, k, v);
            free(k);
        } else {
            LynVal *v = ann_value(c);
            bool ok = v != NULL;
            if (ok && a->arg == 'i') ok = v->type == LYN_INT && v->u.i > 0;
            if (ok && a->arg == 's') ok = v->type == LYN_STR && v->u.s.len > 0 && c->s->text[c->p - 1] != ')' &&
                                          (c->s->text[c->p - 1] == '"' || c->s->text[c->p - 1] == '\'');
            if (ok && (a->arg == 'n' || a->arg == 'e')) ok = v->type == LYN_STR && v->u.s.len > 0;
            if (!ok) { lyn_free(v); snprintf(why, cap, a->arg == 'i' ? "it takes whole numbers above 0" : "its value isn't text in quotes"); goto bad; }
            lyn_arr_push(args, v);
        }
        n++;
        ws(c);
        if (at(c) == ',') { c->p++; ws(c); if (at(c) == ')') break; continue; }
        break;
    }
    if (at(c) != ')') { snprintf(why, cap, "the closing bracket is missing on this line"); goto bad; }
    c->p++;
    if (n < a->min || n > a->max) { snprintf(why, cap, "it takes %d value%s", a->min, a->min == 1 ? "" : "s"); goto bad; }
    if (a->arg == 'e') {
        static const char *const M[] = {"GET", "POST", "PUT", "PATCH", "DELETE", NULL};
        bool ok = false;
        for (int i = 0; M[i]; i++) ok = ok || strcmp(M[i], lyn_as_str(lyn_arr_get(args, 0), "")) == 0;
        if (!ok || lyn_as_str(lyn_arr_get(args, 1), "")[0] != '/') { snprintf(why, cap, "it takes a method and a path that starts with /"); goto bad; }
    }
    if (strcmp(a->name, "Route") == 0 && lyn_as_str(lyn_arr_get(args, 0), "")[0] != '/') { snprintf(why, cap, "the path starts with /"); goto bad; }
    return val;
bad:
    lyn_free(val);
    return NULL;
}

void lyn_read_annotations(const LynSrc *s, size_t start, size_t end, int where, bool file_level, LynVal *into) {
    Cur c = {s, start, end};
    while (c.p < c.e && (at(&c) == '*' || at(&c) == '>')) c.p++; /* also *>> and *>* */
    ws(&c);
    if (at(&c) == '@') {
        while (at(&c) == '@') {
            size_t pos = c.p;
            char name[64];
            if (!name_at(s->text + start, end - start, c.p - start, name, sizeof(name))) {
                lyn_src_error(s, pos, "ANNOTATION", "This annotation can't be read. Write it as *> @Name or *> @Name(\"value\")");
                return;
            }
            c.p++;
            if (at(&c) == ' ') {
                lyn_src_error(s, pos, "ANNOTATION", "Write @%s without a space after the @", name);
                return;
            }
            c.p += strlen(name);
            const AnnSpec *a = ann_spec(name);
            if (!a) {
                const char *near = ann_near(name);
                lyn_src_error(s, pos, "ANNOTATION", "There is no annotation @%s.%s%s%s", name, near ? " Did you mean @" : "", near ? near : "", near ? "?" : "");
                return;
            }
            size_t save = c.p;
            ws(&c);
            char why[160] = "";
            LynVal *val = NULL;
            if (at(&c) == '(') val = a->max ? ann_args(&c, a, why, sizeof(why)) : (snprintf(why, sizeof(why), "it takes no values"), NULL);
            else {
                c.p = save;
                if (a->min) snprintf(why, sizeof(why), "it needs a value");
                else val = lyn_bool(true);
            }
            if (!val) { lyn_src_error(s, pos, "ANNOTATION", "@%s: %s. Example: %s", name, why, a->example); return; }
            if (where == LYN_AT_NOTHING) {
                lyn_src_error(s, pos, "ANNOTATION", "@%s does nothing here. It goes in a comment above the program it is for", name);
                lyn_free(val); return;
            }
            if (where == LYN_AT_FIELD ? !(a->on & A_FIELD) : (a->on & A_FIELD) != 0) {
                lyn_src_error(s, pos, "ANNOTATION", where == LYN_AT_FIELD ? "@%s does nothing in the DATA DIVISION. It goes in a comment above the program it is for"
                                                                         : "@%s is for a field: put it in the DATA DIVISION, above the field", name);
                lyn_free(val); return;
            }
            if ((a->on & A_FILE) && !file_level) {
                lyn_src_error(s, pos, "ANNOTATION", "@%s is for the whole file: put it above the first program", name);
                lyn_free(val); return;
            }
            if (strcmp(name, "Use") == 0) {
                LynVal *list = lyn_obj_get(into, "Use");
                if (!list) { lyn_obj_set(into, "Use", lyn_arr()); list = lyn_obj_get(into, "Use"); }
                lyn_arr_push(list, lyn_clone(lyn_arr_get(lyn_obj_get(val, "_args"), 0)));
                lyn_free(val);
            } else if (lyn_obj_has(into, name)) {
                lyn_src_error(s, pos, "ANNOTATION", "@%s is here twice", name);
                lyn_free(val); return;
            } else {
                if (val->type == LYN_BOOL) { lyn_free(val); val = lyn_obj(); }
                lyn_obj_set_int(val, "_pos", (int64_t)pos);
                lyn_obj_set(into, name, val);
            }
            ws(&c);
            if (at(&c) == ',') { c.p++; ws(&c); }
        }
        ws(&c);
        if (at(&c)) lyn_src_error(s, c.p, "ANNOTATION", "Only annotations can be on this line. Put the text in a comment of its own");
        return;
    }
    char name[64];
    for (size_t i = 0; i < end - start; i++)
        if (name_at(s->text + start, end - start, i, name, sizeof(name)) && ann_near(name)) {
            lyn_src_error(s, start + i, "ANNOTATION",
                "@%s in the middle of a comment does nothing. Put it in a comment of its own (*> @%s), or write it without the @", name, ann_near(name));
            return;
        }
}

void lyn_check_annotations(const LynSrc *s, const LynVal *anns, const char *kind, const char *name) {
    bool comp = strcmp(kind, "page") == 0 || strcmp(kind, "component") == 0;
    int is = comp ? A_COMP : strcmp(kind, "endpoint") == 0 ? A_EP : strcmp(kind, "init") == 0 ? A_INIT : A_FN;
    for (size_t i = 0; anns && i < anns->u.o.len; i++) {
        const char *k = anns->u.o.entries[i].key;
        const AnnSpec *a = ann_spec(k);
        size_t pos = (size_t)lyn_obj_get_int(anns->u.o.entries[i].val, "_pos", 0);
        if (!a || !(a->on & (A_COMP | A_FN | A_EP | A_INIT))) continue;
        if (!(a->on & is))
            lyn_src_error(s, pos, "ANNOTATION", "@%s does nothing for %s: that is %s. Example: %s", k, name,
                comp ? "a component with markup" : is == A_EP ? "an endpoint" : is == A_INIT ? "a program that runs at the start" : "a program without markup", a->example);
        else if (strcmp(kind, "component") == 0 && (strcmp(k, "RateLimit") == 0 || strcmp(k, "NoLayout") == 0))
            lyn_src_error(s, pos, "ANNOTATION", "@%s is for a page, and %s is a component inside one", k, name);
    }
}

/* ================= Markup, expressions, statements ================= */

#define TEXT(p) ((p)->src->text)

static char pk(const LynParser *p, size_t off) { return p->pos + off < p->len ? TEXT(p)[p->pos + off] : '\0'; }

static void fail(LynParser *p, size_t pos, const char *code, const char *fmt, ...) {
    if (p->bad) return;
    p->bad = true;
    if (p->quiet) return;
    char msg[500];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    lyn_src_error(p->src, pos, code, "%s", msg);
}

static void skip(LynParser *p) {
    while (p->pos < p->len) {
        char c = pk(p, 0);
        if (isspace((unsigned char)c)) { p->pos++; continue; }
        size_t st = p->pos;
        if (c == '*' && pk(p, 1) == '>') {
            while (p->pos < p->len && pk(p, 0) != '\n') p->pos++;
        } else if (c == '/' && pk(p, 1) == '*') {
            while (p->pos < p->len && !(pk(p, 0) == '*' && pk(p, 1) == '/')) p->pos++;
            if (p->pos >= p->len) { fail(p, st, "COMMENT", "This comment has no closing */"); return; }
            p->pos += 2;
        } else break;
        if (!p->quiet && lyn_has_annotation_name(TEXT(p) + st, p->pos - st))
            fail(p, st, "ANNOTATION", "An annotation does nothing here. It goes in a comment above the program it is for");
    }
}

static bool id_start(char c) { return isalpha((unsigned char)c) || c == '_' || c == '$'; }
static bool id_char(const LynParser *p, size_t off) {
    char c = pk(p, off);
    return isalnum((unsigned char)c) || c == '_' || c == '$' || (c == '-' && isalnum((unsigned char)pk(p, off + 1)));
}

static bool see(LynParser *p, const char *kw) {
    skip(p);
    size_t n = strlen(kw);
    if (p->pos + n > p->len || lyn_strncasecmp(TEXT(p) + p->pos, kw, n) != 0) return false;
    if (isalnum((unsigned char)kw[n - 1]) && id_char(p, n)) return false;
    return true;
}
static bool take(LynParser *p, const char *kw) {
    if (!see(p, kw)) return false;
    p->pos += strlen(kw);
    return true;
}
static void want(LynParser *p, const char *kw, const char *after) {
    if (!p->bad && !take(p, kw)) fail(p, p->pos, "SYNTAX", "Expected %s %s", kw, after);
}

static char *ident(LynParser *p) {
    skip(p);
    if (!id_start(pk(p, 0))) return NULL;
    size_t st = p->pos;
    while (id_char(p, 0)) p->pos++;
    return lyn_strndup(TEXT(p) + st, p->pos - st);
}

/* A word of any kind is next: is it the start of another statement, or an END-…? */
static bool at_boundary(LynParser *p) {
    skip(p);
    char c = pk(p, 0);
    if (!c || c == '}' || c == ';') return true;
    if (c == '.' && (p->pos + 1 >= p->len || isspace((unsigned char)pk(p, 1)))) return true;
    if (!isalpha((unsigned char)c)) return false;
    size_t n = 0;
    while (id_char(p, n)) n++;
    const char *w = TEXT(p) + p->pos;
    static const char *const also[] = {"ELSE", "WHEN", "NOT", "ON", "THEN", NULL};
    if (n > 4 && lyn_strncasecmp(w, "END-", 4) == 0) return true;
    for (int i = 0; also[i]; i++) if (strlen(also[i]) == n && lyn_strncasecmp(w, also[i], n) == 0) return true;
    return lyn_is_verb(w, n);
}

static LynVal *with_pos(LynVal *n, size_t pos) { lyn_obj_set_int(n, "pos", (int64_t)pos); return n; }

static LynVal *lit(LynVal *v) { LynVal *n = lyn_node("lit"); lyn_obj_set(n, "val", v); return n; }

/* attr: the text of an attribute, where a backslash that begins nothing stays: pattern="\d+" */
static char *string_in(LynParser *p, bool attr) {
    skip(p);
    char q = pk(p, 0);
    size_t st = p->pos;
    if (q != '"' && q != '\'') return NULL;
    p->pos++;
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (;;) {
        if (p->pos >= p->len) { fail(p, st, "STRING", "This string has no closing %c", q); break; }
        char c = TEXT(p)[p->pos++];
        if (c == q) {
            if (pk(p, 0) == q) { p->pos++; lynbuf_putc(&b, q); continue; }
            break;
        }
        if (c == '\\' && !p->cobol && p->pos < p->len) {
            char e = TEXT(p)[p->pos++];
            if (attr && !strchr("nrt\\\"'", e)) lynbuf_putc(&b, c);
            lynbuf_putc(&b, e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e);
        } else lynbuf_putc(&b, c);
    }
    return lynbuf_steal(&b);
}
static char *string_lit(LynParser *p) { return string_in(p, false); }

/* ---- entities in markup: the browser's own code gets characters, not names ---- */

static void put_utf8(LynBuf *b, unsigned cp) {
    if (cp < 0x80) lynbuf_putc(b, (char)cp);
    else if (cp < 0x800) { lynbuf_putc(b, (char)(0xC0 | cp >> 6)); lynbuf_putc(b, (char)(0x80 | (cp & 63))); }
    else if (cp < 0x10000) { lynbuf_putc(b, (char)(0xE0 | cp >> 12)); lynbuf_putc(b, (char)(0x80 | (cp >> 6 & 63))); lynbuf_putc(b, (char)(0x80 | (cp & 63))); }
    else { lynbuf_putc(b, (char)(0xF0 | cp >> 18)); lynbuf_putc(b, (char)(0x80 | (cp >> 12 & 63))); lynbuf_putc(b, (char)(0x80 | (cp >> 6 & 63))); lynbuf_putc(b, (char)(0x80 | (cp & 63))); }
}

static const struct { const char *n; unsigned cp; } ENT[] = {
    {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},{"nbsp",160},{"copy",169},{"reg",174},{"trade",8482},{"hellip",8230},
    {"mdash",8212},{"ndash",8211},{"lsquo",8216},{"rsquo",8217},{"ldquo",8220},{"rdquo",8221},{"sbquo",8218},{"bdquo",8222},{"bull",8226},
    {"middot",183},{"times",215},{"divide",247},{"plusmn",177},{"minus",8722},{"laquo",171},{"raquo",187},{"lsaquo",8249},{"rsaquo",8250},
    {"larr",8592},{"uarr",8593},{"rarr",8594},{"darr",8595},{"harr",8596},{"euro",8364},{"pound",163},{"yen",165},{"cent",162},{"curren",164},
    {"sect",167},{"para",182},{"deg",176},{"micro",181},{"frac12",189},{"frac14",188},{"frac34",190},{"sup1",185},{"sup2",178},{"sup3",179},
    {"check",10003},{"cross",10007},{"star",9734},{"starf",9733},{"hearts",9829},{"iexcl",161},{"iquest",191},{"shy",173},{"ensp",8194},
    {"emsp",8195},{"thinsp",8201},{"zwj",8205},{"zwnj",8204},{"le",8804},{"ge",8805},{"ne",8800},{"infin",8734},{"asymp",8776},{"lcub",123},
    {"rcub",125},{"num",35},{"dollar",36},{"percnt",37},{"commat",64},{"lbrace",123},{"rbrace",125},{"eacute",233},{"egrave",232},{"agrave",224},
    {"aacute",225},{"iacute",237},{"oacute",243},{"uacute",250},{"ntilde",241},{"Ntilde",209},{"ccedil",231},{"uuml",252},{"ouml",246},{"auml",228},
    {"szlig",223},{"aring",229},{"aelig",230},{"oslash",248},{NULL, 0}};

static char *decode_entities(LynParser *p, const char *s, size_t n, size_t pos) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '&') { lynbuf_putc(&b, s[i]); continue; }
        size_t j = i + 1;
        while (j < n && (isalnum((unsigned char)s[j]) || s[j] == '#')) j++;
        if (j >= n || s[j] != ';' || j == i + 1) { lynbuf_putc(&b, '&'); continue; }
        char name[32];
        snprintf(name, sizeof(name), "%.*s", (int)(j - i - 1), s + i + 1);
        unsigned cp = 0;
        if (name[0] == '#') {
            char *e;
            unsigned long v = name[1] == 'x' || name[1] == 'X' ? strtoul(name + 2, &e, 16) : strtoul(name + 1, &e, 10);
            if (!*e && v && v <= 0x10FFFF && !(v >= 0xD800 && v < 0xE000)) cp = (unsigned)v;
        } else for (int k = 0; ENT[k].n; k++) if (strcmp(ENT[k].n, name) == 0) cp = ENT[k].cp;
        if (!cp) { fail(p, pos + i, "MARKUP", "&%s; isn't known here. Write the character itself", name); break; }
        put_utf8(&b, cp);
        i = j;
    }
    return lynbuf_steal(&b);
}

/* ---- markup ---- */

static char *tag_name(LynParser *p) {
    size_t st = p->pos;
    while (isalnum((unsigned char)pk(p, 0)) || strchr("-_:.", pk(p, 0) ? pk(p, 0) : ' ')) p->pos++;
    return p->pos > st ? lyn_strndup(TEXT(p) + st, p->pos - st) : NULL;
}

static LynVal *children(LynParser *p, const char *tag, size_t open_pos) {
    LynVal *out = lyn_arr();
    while (!p->bad) {
        if (p->pos >= p->len) { fail(p, open_pos, "MARKUP", "<%s> is never closed", tag); break; }
        size_t st = p->pos;
        if (pk(p, 0) == '<' && pk(p, 1) == '/') {
            p->pos += 2;
            char *name = tag_name(p);
            while (isspace((unsigned char)pk(p, 0))) p->pos++;
            if (strcmp(name ? name : "", tag) != 0) fail(p, st, "MARKUP", "</%s> closes <%s>", name ? name : "", tag);
            else if (pk(p, 0) != '>') fail(p, p->pos, "MARKUP", "Expected > after </%s", tag);
            else p->pos++;
            free(name);
            break;
        }
        if (pk(p, 0) == '<' && pk(p, 1) == '!') {
            const char *e = p->pos + 4 <= p->len && strncmp(TEXT(p) + p->pos, "<!--", 4) == 0 ? strstr(TEXT(p) + p->pos + 4, "-->") : NULL;
            if (!e || (size_t)(e - TEXT(p)) >= p->len) { fail(p, st, "MARKUP", "This comment has no closing -->"); break; }
            p->pos = (size_t)(e - TEXT(p)) + 3;
            if (lyn_has_annotation_name(TEXT(p) + st, p->pos - st))
                fail(p, st, "ANNOTATION", "An annotation does nothing in markup. It goes in a comment above the program it is for");
            continue;
        }
        if (pk(p, 0) == '<') { lyn_arr_push(out, lyn_parse_element(p)); continue; }
        if (pk(p, 0) == '{') {
            p->pos++;
            skip(p);
            if (pk(p, 0) == '}') { p->pos++; continue; }
            LynVal *w = with_pos(lyn_node("jsx_expr"), p->pos);
            lyn_obj_set(w, "expr", lyn_parse_expr(p));
            lyn_arr_push(out, w);
            skip(p);
            if (pk(p, 0) != '}') fail(p, p->pos, "MARKUP", "Expected } here");
            else p->pos++;
            continue;
        }
        while (p->pos < p->len && pk(p, 0) != '<' && pk(p, 0) != '{') p->pos++;
        bool blank = true, nl = false;
        for (size_t i = st; i < p->pos; i++) {
            if (TEXT(p)[i] == '\n') nl = true;
            if (!isspace((unsigned char)TEXT(p)[i])) blank = false;
        }
        if (!(blank && nl)) {
            char *t = decode_entities(p, TEXT(p) + st, p->pos - st, st);
            LynVal *n = lyn_node("jsx_text");
            lyn_obj_set_str(n, "text", t);
            lyn_arr_push(out, n);
            free(t);
        }
    }
    return out;
}

static bool event_name(const char *a) { return a[0] == 'o' && a[1] == 'n' && isupper((unsigned char)a[2]); }

LynVal *lyn_parse_element(LynParser *p) {
    skip(p);
    size_t st = p->pos;
    if (pk(p, 0) != '<') { fail(p, p->pos, "MARKUP", "Expected markup here: <tag>"); return lyn_node("frag"); }
    if (++p->depth > 200) { fail(p, st, "MARKUP", "This markup is nested more than 200 deep"); return lyn_node("frag"); }
    p->pos++;
    if (pk(p, 0) == '>') {
        p->pos++;
        LynVal *f = lyn_node("frag");
        lyn_obj_set(f, "children", children(p, "", st));
        p->depth--;
        return f;
    }
    char *tag = tag_name(p);
    if (!tag) { fail(p, p->pos, "MARKUP", "Expected a tag name after <"); p->depth--; return lyn_node("frag"); }
    LynVal *attrs = lyn_arr();
    bool has_html = false, closed = false;
    while (!p->bad) {
        skip(p);
        if (p->pos >= p->len) { fail(p, st, "MARKUP", "The tag <%s has no closing >", tag); break; }
        if (pk(p, 0) == '/' && pk(p, 1) == '>') { p->pos += 2; closed = true; break; }
        if (pk(p, 0) == '>') { p->pos++; break; }
        size_t apos = p->pos;
        char *name = tag_name(p);
        if (!name) { fail(p, p->pos, "MARKUP", "Expected the name of an attribute in <%s>", tag); break; }
        bool handler = event_name(name);
        /* H-03: these two don't stop the reading, so a file shows them all */
        if (lyn_strcasecmp(name, "srcdoc") == 0)
            lyn_src_error(p->src, apos, "H-03", "srcdoc isn't allowed: it runs a page of its own inside this one");
        else if (lyn_strncasecmp(name, "on", 2) == 0 && name[2] && !handler)
            lyn_src_error(p->src, apos, "H-03", "%s isn't allowed. Write it as onClick={ADD 1 TO WS-N}, with a capital letter", name);
        for (size_t i = 0; i < lyn_arr_len(attrs); i++)
            if (strcmp(lyn_obj_get_str(lyn_arr_get(attrs, i), "name", ""), name) == 0) fail(p, apos, "MARKUP", "%s is here twice", name);
        if (strcmp(name, "html") == 0) has_html = true;
        LynVal *val = NULL;
        skip(p);
        if (pk(p, 0) == '=') {
            p->pos++;
            skip(p);
            size_t vpos = p->pos;
            if (pk(p, 0) == '"' || pk(p, 0) == '\'') {
                char *s = string_in(p, true);
                char *d = decode_entities(p, s, strlen(s), vpos);
                val = lit(lyn_str(d));
                if (handler) fail(p, vpos, "MARKUP", "Write %s={...} with statements between the braces", name);
                free(d); free(s);
            } else if (pk(p, 0) == '{') {
                p->pos++;
                if (handler) { val = lyn_node("cob_action"); lyn_obj_set(val, "stmts", lyn_parse_statements(p)); }
                else if (lyn_strncasecmp(name, "on", 2) == 0) {
                    /* already reported: pass over the code */
                    for (int d = 1; p->pos < p->len && d; p->pos++) d += pk(p, 0) == '{' ? 1 : pk(p, 0) == '}' ? -1 : 0;
                    p->pos--;
                } else val = lyn_parse_expr(p);
                skip(p);
                if (pk(p, 0) != '}') fail(p, p->pos, "MARKUP", "Expected } after the value of %s", name);
                else p->pos++;
            } else fail(p, p->pos, "MARKUP", "The value of %s goes in \"quotes\" or {braces}", name);
        } else val = lit(lyn_bool(true));
        LynVal *a = with_pos(lyn_obj(), apos);
        lyn_obj_set_str(a, "name", name);
        lyn_obj_set(a, "val", val ? val : lit(lyn_null()));
        lyn_arr_push(attrs, a);
        free(name);
    }
    LynVal *el = with_pos(lyn_node("jsx"), st), *ch = NULL;
    if (!closed && !lyn_is_void_element(tag) && !p->bad) ch = children(p, tag, st);
    if (!ch) ch = lyn_arr();
    if (has_html && lyn_arr_len(ch)) lyn_src_error(p->src, st, "H-03", "<%s html={...}> can't also have content", tag);
    lyn_obj_set_str(el, "tag", tag);
    lyn_obj_set(el, "attrs", attrs);
    lyn_obj_set(el, "children", ch);
    free(tag);
    p->depth--;
    return el;
}

/* ---- expressions ---- */

static LynVal *bin(const char *op, LynVal *l, LynVal *r) {
    LynVal *n = lyn_node("bin");
    lyn_obj_set_str(n, "op", op);
    lyn_obj_set(n, "left", l);
    lyn_obj_set(n, "right", r);
    return n;
}

/* a + b + c is read in a loop, but as a tree it is as deep as it is long, and whoever goes through it later goes down to
 * its end. One in another adds up, one beside another doesn't: chain() before the first part, link_() after each
 * operator, chained() at the end. */
static int chain(LynParser *p) { int before = p->high; p->high = 0; return before; }
static LynVal *link_(LynParser *p, LynVal *n) {
    if (++p->high > 500) fail(p, p->pos, "SYNTAX", "This is too long: put a part of it in a field of its own");
    return n;
}
static LynVal *chained(LynParser *p, int before, LynVal *n) { if (before > p->high) p->high = before; return n; }

static bool is_lambda(LynParser *p) {
    size_t i = p->pos + 1;
    while (i < p->len && (isalnum((unsigned char)TEXT(p)[i]) || strchr(" \t\r\n,_$", TEXT(p)[i]))) i++;
    if (i >= p->len || TEXT(p)[i++] != ')') return false;
    while (i < p->len && isspace((unsigned char)TEXT(p)[i])) i++;
    return i + 1 < p->len && TEXT(p)[i] == '=' && TEXT(p)[i + 1] == '>';
}

static LynVal *lambda(LynParser *p, LynVal *params, size_t pos) {
    LynVal *l = with_pos(lyn_node("lambda"), pos);
    lyn_obj_set(l, "params", params);
    lyn_obj_set(l, "expr", lyn_parse_expr(p));
    return l;
}

static LynVal *primary(LynParser *p) {
    skip(p);
    size_t st = p->pos;
    char c = pk(p, 0);
    if (c == '<' && (pk(p, 1) == '>' || isalpha((unsigned char)pk(p, 1)))) return lyn_parse_element(p);
    if (c == '"' || c == '\'') { char *s = string_lit(p); LynVal *n = lit(lyn_str(s)); free(s); return n; }
    if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)pk(p, 1)))) {
        bool f = false;
        while (isdigit((unsigned char)pk(p, 0)) || (pk(p, 0) == '.' && !f && isdigit((unsigned char)pk(p, 1)))) { if (pk(p, 0) == '.') f = true; p->pos++; }
        char *t = lyn_strndup(TEXT(p) + st, p->pos - st);
        LynVal *n = lit(f || strlen(t) > 15 ? lyn_double(strtod(t, NULL)) : lyn_int(strtoll(t, NULL, 10)));
        free(t);
        return n;
    }
    if (c == '[') {
        LynVal *n = lyn_node("arr"), *items = lyn_arr();
        p->pos++;
        skip(p);
        while (!p->bad && pk(p, 0) != ']') {
            lyn_arr_push(items, lyn_parse_expr(p));
            skip(p);
            if (pk(p, 0) == ',') { p->pos++; skip(p); } else break;
        }
        lyn_obj_set(n, "items", items);
        want(p, "]", "at the end of the list");
        return n;
    }
    if (c == '(') {
        if (!p->cobol && is_lambda(p)) {
            LynVal *ps = lyn_arr();
            p->pos++;
            for (char *n; (n = ident(p));) { lyn_arr_push(ps, lyn_str(n)); free(n); skip(p); if (pk(p, 0) == ',') p->pos++; }
            take(p, ")");
            take(p, "=>");
            return lambda(p, ps, st);
        }
        p->pos++;
        LynVal *e = lyn_parse_expr(p);
        want(p, ")", "here");
        LynVal *n = lyn_node("paren"); /* so that "A = 1 OR (B)" isn't read as the short form */
        lyn_obj_set(n, "expr", e);
        return n;
    }
    if (id_start(c)) {
        char *id = ident(p);
        LynVal *n = NULL;
        struct { const char *w; LynVal *v; } K[] = {{"TRUE", NULL}, {"FALSE", NULL}, {"NULL", NULL}, {"SPACES", NULL}, {"SPACE", NULL}, {"ZERO", NULL}, {"ZEROS", NULL}, {"ZEROES", NULL}, {"QUOTE", NULL}, {"QUOTES", NULL}};
        for (size_t i = 0; i < sizeof(K) / sizeof(K[0]) && !n; i++)
            if (lyn_strcasecmp(id, K[i].w) == 0) {
                n = lit(i == 0 ? lyn_bool(true) : i == 1 ? lyn_bool(false) : i == 2 ? lyn_null() : i < 5 ? lyn_str("") : i < 8 ? lyn_int(0) : lyn_str("\""));
                if (i >= 3 && i < 8) lyn_obj_set_str(n, "fig", i < 5 ? "space" : "zero");
            }
        if (!n && lyn_strcasecmp(id, "FUNCTION") == 0 && id_start((skip(p), pk(p, 0)))) {
            char *fn = ident(p);
            for (char *q = fn; *q; q++) *q = (char)toupper((unsigned char)*q);
            n = with_pos(lyn_node("func"), st);
            lyn_obj_set_str(n, "name", fn);
            LynVal *args = lyn_arr();
            lyn_obj_set(n, "args", args);
            if (pk(p, 0) == '(') {
                p->pos++;
                skip(p);
                while (!p->bad && pk(p, 0) != ')') {
                    if (strcmp(fn, "TRIM") == 0 && (see(p, "LEADING") || see(p, "TRAILING"))) {
                        lyn_obj_set_str(n, "side", take(p, "LEADING") ? "l" : (take(p, "TRAILING"), "r"));
                    } else lyn_arr_push(args, lyn_parse_expr(p));
                    skip(p);
                    if (pk(p, 0) == ',') { p->pos++; skip(p); }
                }
                want(p, ")", "after the values of the function");
            }
            free(fn);
        }
        skip(p);
        if (!n && !p->cobol && pk(p, 0) == '=' && pk(p, 1) == '>') {
            p->pos += 2;
            LynVal *ps = lyn_arr();
            lyn_arr_push(ps, lyn_str(id));
            n = lambda(p, ps, st);
        }
        if (!n) { n = with_pos(lyn_node("id"), st); lyn_obj_set_str(n, "name", id); }
        free(id);
        return n;
    }
    if (!c) fail(p, p->pos, "SYNTAX", "Something is missing at the end");
    else fail(p, p->pos, "SYNTAX", "Didn't expect %c here", c);
    return lit(lyn_null());
}

static LynVal *postfix(LynParser *p) {
    int before = chain(p);
    LynVal *n = primary(p);
    while (!p->bad) {
        size_t st = p->pos;
        /* no space before . [ ( in COBOL text; in markup a line may start with .map( */
        if (!p->cobol) skip(p);
        char c = pk(p, 0);
        if (c == '.' && id_start(pk(p, 1))) {
            p->pos++;
            size_t mp = p->pos;
            size_t e = p->pos;
            while (e < p->len && (isalnum((unsigned char)TEXT(p)[e]) || TEXT(p)[e] == '_' || TEXT(p)[e] == '$')) e++;
            char *prop = lyn_strndup(TEXT(p) + p->pos, e - p->pos);
            p->pos = e;
            LynVal *m = with_pos(lyn_node("member"), mp);
            lyn_obj_set(m, "obj", n);
            lyn_obj_set_str(m, "prop", prop);
            free(prop);
            n = link_(p, m);
        } else if (c == '[') {
            p->pos++;
            LynVal *m = with_pos(lyn_node("index"), st);
            lyn_obj_set(m, "obj", n);
            lyn_obj_set(m, "idx", lyn_parse_expr(p));
            want(p, "]", "after the key");
            n = link_(p, m);
        } else if (c == '(') {
            p->pos++;
            LynVal *m = with_pos(lyn_node("call"), (size_t)lyn_obj_get_int(n, "pos", (int64_t)st)), *args = lyn_arr();
            lyn_obj_set(m, "callee", n);
            lyn_obj_set(m, "args", args);
            skip(p);
            while (!p->bad && pk(p, 0) != ')') {
                lyn_arr_push(args, lyn_parse_expr(p));
                skip(p);
                if (pk(p, 0) == ',') { p->pos++; skip(p); }
                else if (pk(p, 0) != ')' && !p->cobol) break;
            }
            want(p, ")", "after the values");
            n = link_(p, m);
        } else break;
    }
    return chained(p, before, n);
}

static LynVal *unary(LynParser *p) {
    skip(p);
    if (++p->depth > 400) { fail(p, p->pos, "SYNTAX", "This is nested too deep"); return lit(lyn_null()); }
    LynVal *u = NULL;
    if ((pk(p, 0) == '!' && pk(p, 1) != '=') || see(p, "NOT")) {
        p->pos += pk(p, 0) == '!' ? 1 : 3;
        u = lyn_node("un");
        lyn_obj_set_str(u, "op", "!");
        lyn_obj_set(u, "arg", unary(p));
    } else if (pk(p, 0) == '-' || (pk(p, 0) == '+' && p->cobol)) {
        bool neg = pk(p, 0) == '-';
        p->pos++;
        u = unary(p);
        if (neg) { LynVal *m = lyn_node("un"); lyn_obj_set_str(m, "op", "-"); lyn_obj_set(m, "arg", u); u = m; }
    } else {
        u = postfix(p);
        skip(p);
        if (pk(p, 0) == '*' && pk(p, 1) == '*') { p->pos += 2; u = bin("**", u, unary(p)); }
    }
    p->depth--;
    return u;
}

static LynVal *mul(LynParser *p) {
    int before = chain(p);
    LynVal *l = unary(p);
    for (skip(p); !p->bad && ((pk(p, 0) == '*' && pk(p, 1) != '*') || (pk(p, 0) == '/' && pk(p, 1) != '>') || pk(p, 0) == '%'); skip(p)) {
        char op[2] = {TEXT(p)[p->pos++], 0};
        l = link_(p, bin(op, l, unary(p)));
    }
    return chained(p, before, l);
}

static LynVal *add(LynParser *p) {
    int before = chain(p);
    LynVal *l = mul(p);
    for (skip(p); !p->bad; skip(p)) {
        char c = pk(p, 0);
        if (c != '+' && c != '-' && !(c == '&' && pk(p, 1) != '&')) break;
        p->pos++;
        char op[2] = {c, 0};
        l = link_(p, bin(op, l, mul(p)));
    }
    return chained(p, before, l);
}

/* = == != <> < > <= >= and the words: IS [NOT] EQUAL TO, GREATER THAN OR EQUAL TO, LESS THAN */
static const char *relop(LynParser *p) {
    skip(p);
    size_t st = p->pos;
    bool is = take(p, "IS"), no = take(p, "NOT");
    const char *op = NULL;
    skip(p);
    char c = pk(p, 0), d = pk(p, 1);
    if (c == '<' && d == '=') { p->pos += 2; op = "<="; }
    else if (c == '>' && d == '=') { p->pos += 2; op = ">="; }
    else if (c == '<' && d == '>') { p->pos += 2; op = "!="; }
    else if (c == '<' && d != '/' && (p->cobol || !isalpha((unsigned char)d))) { p->pos++; op = "<"; }
    else if (c == '>') { p->pos++; op = ">"; }
    else if (c == '=' && d != '>') { p->pos++; while (pk(p, 0) == '=') p->pos++; op = "=="; }
    else if (c == '!' && d == '=') { p->pos += 2; if (pk(p, 0) == '=') p->pos++; op = "!="; }
    else if (take(p, "EQUALS") || take(p, "EQUAL")) { take(p, "TO"); op = "=="; }
    else if (take(p, "GREATER") || take(p, "LESS")) {
        bool gt = toupper((unsigned char)TEXT(p)[p->pos - 1]) == 'R';
        take(p, "THAN");
        bool eq = take(p, "OR");
        if (eq) { if (!take(p, "EQUALS")) take(p, "EQUAL"); take(p, "TO"); }
        op = gt ? (eq ? ">=" : ">") : eq ? "<=" : "<";
    }
    if (!op) {
        if (is) fail(p, st, "SYNTAX", "This condition can't be read here. Use =, NOT =, <, >, <= or >=");
        p->pos = st;
        return NULL;
    }
    if (no) op = strcmp(op, "==") == 0 ? "!=" : strcmp(op, "!=") == 0 ? "==" : strcmp(op, "<") == 0 ? ">=" : strcmp(op, ">") == 0 ? "<=" : strcmp(op, "<=") == 0 ? ">" : "<";
    return op;
}

static bool is_comparison(const LynVal *n) {
    const char *op = strcmp(lyn_obj_get_str(n, "kind", ""), "bin") == 0 ? lyn_obj_get_str(n, "op", "") : "";
    return op[0] == '=' || op[0] == '!' || op[0] == '<' || op[0] == '>';
}

/* X IS [NOT] NUMERIC, POSITIVE, NEGATIVE or ZERO */
static LynVal *class_test(LynParser *p, LynVal *l) {
    size_t st = p->pos;
    take(p, "IS");
    bool no = take(p, "NOT");
    LynVal *n = NULL;
    if (take(p, "NUMERIC")) { n = lyn_node("isnum"); lyn_obj_set(n, "arg", l); }
    else if (take(p, "POSITIVE")) n = bin(">", l, lit(lyn_int(0)));
    else if (take(p, "NEGATIVE")) n = bin("<", l, lit(lyn_int(0)));
    else if (see(p, "ZERO")) { take(p, "ZERO"); n = bin("==", l, lit(lyn_int(0))); }
    else { p->pos = st; return l; }
    if (!no) return n;
    LynVal *u = lyn_node("un");
    lyn_obj_set_str(u, "op", "!");
    lyn_obj_set(u, "arg", n);
    return u;
}

static LynVal *stands(const LynParser *p, LynVal *n, const char *from, size_t s, const char *to, size_t e) {
    if (p->places && n && n->type == LYN_OBJ) { lyn_obj_set_int(n, from, (int64_t)s); lyn_obj_set_int(n, to, (int64_t)e); }
    return n;
}
static LynVal *right_side(LynParser *p, LynVal *b) {
    skip(p);
    size_t st = p->pos;
    lyn_obj_set(b, "right", add(p));
    return stands(p, b, "rs", st, "re", p->pos);
}

static LynVal *rel(LynParser *p) {
    int before = chain(p);
    skip(p);
    size_t st = p->pos;
    LynVal *l = add(p);
    const char *op;
    size_t le = p->pos;
    if (!p->bad) l = class_test(p, l);
    if (!p->bad) l = stands(p, l, "s", st, "e", p->pos); /* (not in one call: which argument C works out first is open) */
    while (!p->bad && (op = relop(p))) l = link_(p, stands(p, right_side(p, bin(op, l, NULL)), "ls", st, "le", le));
    return chained(p, before, l);
}

/* COBOL's short form: A = 1 OR 2, A > 1 AND < 5 */
static LynVal *short_form(LynParser *p, const LynVal *prev) {
    while (prev && !is_comparison(prev) && strcmp(lyn_obj_get_str(prev, "kind", ""), "bin") == 0) prev = lyn_obj_get(prev, "right");
    if (!prev || !is_comparison(prev)) return rel(p);
    const char *op = relop(p);
    size_t ls = (size_t)lyn_obj_get_int(prev, "ls", 0), le = (size_t)lyn_obj_get_int(prev, "le", 0);
    if (op) return stands(p, right_side(p, bin(op, lyn_clone(lyn_obj_get(prev, "left")), NULL)), "ls", ls, "le", le);
    skip(p);
    size_t st = p->pos;
    LynVal *r = rel(p);
    const char *k = lyn_obj_get_str(r, "kind", "");
    if (strcmp(k, "lit") == 0 && lyn_obj_get(r, "val")->type != LYN_BOOL) return stands(p, stands(p, bin(lyn_obj_get_str(prev, "op", "=="), lyn_clone(lyn_obj_get(prev, "left")), r), "ls", ls, "le", le), "rs", st, "re", p->pos);
    return r;
}

static LynVal *and_(LynParser *p, const LynVal *left) {
    int before = chain(p);
    LynVal *l = left ? short_form(p, left) : rel(p);
    while (!p->bad && ((skip(p), pk(p, 0) == '&' && pk(p, 1) == '&') || see(p, "AND"))) {
        p->pos += pk(p, 0) == '&' ? 2 : 3;
        l = link_(p, bin("&&", l, short_form(p, l)));
    }
    return chained(p, before, l);
}

static LynVal *or_(LynParser *p) {
    int before = chain(p);
    LynVal *l = and_(p, NULL);
    while (!p->bad) {
        skip(p);
        const char *op = pk(p, 0) == '|' && pk(p, 1) == '|' ? "||" : pk(p, 0) == '?' && pk(p, 1) == '?' ? "??" : see(p, "OR") ? "||" : NULL;
        if (!op) break;
        p->pos += 2;
        l = link_(p, bin(op, l, and_(p, strcmp(op, "||") == 0 ? l : NULL)));
    }
    return chained(p, before, l);
}

LynVal *lyn_parse_expr(LynParser *p) {
    LynVal *c = or_(p);
    skip(p);
    if (p->bad || p->cobol || pk(p, 0) != '?') return c;
    p->depth++; /* how deep is too deep: unary() says */
    p->pos++;
    LynVal *n = lyn_node("tern");
    lyn_obj_set(n, "cond", c);
    lyn_obj_set(n, "then", lyn_parse_expr(p));
    want(p, ":", "between the two values of ?");
    lyn_obj_set(n, "else", lyn_parse_expr(p));
    p->depth--;
    return n;
}

/* ---- statements: what can run in the browser ---- */

static LynVal *assign(LynVal *target, LynVal *val, bool move, bool rounded) {
    LynVal *n = lyn_node("cob_set");
    lyn_obj_set(n, "target", target);
    lyn_obj_set(n, "val", val);
    lyn_obj_set_bool(n, "move", move);
    lyn_obj_set_bool(n, "rounded", rounded);
    return n;
}

static LynVal *target(LynParser *p) {
    skip(p);
    size_t st = p->pos;
    LynVal *t = postfix(p);
    const char *k = lyn_obj_get_str(t, "kind", "");
    if (strcmp(k, "id") && strcmp(k, "index") && strcmp(k, "member")) fail(p, st, "SYNTAX", "Expected the name of a field here");
    return t;
}

static bool more_operands(LynParser *p) {
    return !p->bad && !at_boundary(p) && !see(p, "TO") && !see(p, "FROM") && !see(p, "GIVING") && !see(p, "RETURNING") && !see(p, "BY") && !see(p, "INTO") && !see(p, "REMAINDER");
}

static LynVal *sum(LynParser *p) {
    LynVal *s = add(p);
    while (skip(p), more_operands(p)) { if (pk(p, 0) == ',') p->pos++; s = bin("+", s, add(p)); }
    return s;
}

static void statement_list(LynParser *p, LynVal *out);

/* ADD/SUBTRACT/MULTIPLY/DIVIDE: x op= a, or x = a op b with GIVING */
static void arithmetic(LynParser *p, LynVal *out, const char *op, const char *word) {
    LynVal *a = strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ? sum(p) : add(p);
    bool by = strcmp(word, "INTO") == 0 && take(p, "BY");
    if (!by && strcmp(op, "+") == 0 && see(p, "GIVING")) { /* ADD a b GIVING c */
        take(p, "GIVING");
        do { LynVal *t = target(p); bool r = take(p, "ROUNDED"); lyn_arr_push(out, assign(t, lyn_clone(a), false, r)); skip(p); if (pk(p, 0) == ',') p->pos++; } while (more_operands(p));
        lyn_free(a);
        return;
    }
    if (!by) want(p, word, "here");
    size_t n0 = lyn_arr_len(out);
    LynVal *first = NULL;
    do {
        skip(p);
        LynVal *t = add(p);
        bool r = take(p, "ROUNDED");
        LynVal *v = by ? bin(op, lyn_clone(a), lyn_clone(t)) : bin(op, lyn_clone(t), lyn_clone(a));
        if (!first) first = lyn_clone(v);
        lyn_arr_push(out, assign(t, v, false, r));
        skip(p);
        if (pk(p, 0) == ',') p->pos++;
    } while (more_operands(p));
    if (take(p, "GIVING")) {
        while (lyn_arr_len(out) > n0) { out->u.a.len--; lyn_free(out->u.a.items[out->u.a.len]); }
        do { LynVal *t = target(p); bool r = take(p, "ROUNDED"); lyn_arr_push(out, assign(t, lyn_clone(first), false, r)); skip(p); if (pk(p, 0) == ',') p->pos++; } while (more_operands(p));
    } else {
        for (size_t i = n0; i < lyn_arr_len(out) && !p->bad; i++) {
            const char *k = lyn_obj_get_str(lyn_obj_get(lyn_arr_get(out, i), "target"), "kind", "");
            if (by || (strcmp(k, "id") && strcmp(k, "index") && strcmp(k, "member"))) fail(p, p->pos, "SYNTAX", "Expected GIVING and a field, or a field after %s", word);
        }
    }
    if (see(p, "REMAINDER")) fail(p, p->pos, "SYNTAX", "REMAINDER doesn't work in the browser; use FUNCTION MOD");
    lyn_free(first);
    lyn_free(a);
}

static LynVal *body(LynParser *p) { LynVal *b = lyn_arr(); statement_list(p, b); return b; }

static LynVal *if_(LynVal *cond, LynVal *then, LynVal *other) {
    LynVal *n = lyn_node("cob_if");
    lyn_obj_set(n, "cond", cond);
    lyn_obj_set(n, "then", then);
    lyn_obj_set(n, "else", other ? other : lyn_arr());
    return n;
}

/* The values after WHEN as one condition on the subject */
static LynVal *compared(LynParser *p, const char *op, const LynVal *subject) {
    return stands(p, right_side(p, bin(op, lyn_clone(subject), NULL)), "ls", (size_t)lyn_obj_get_int(subject, "s", 0), "le", (size_t)lyn_obj_get_int(subject, "e", 0));
}
LynVal *lyn_parse_when(LynParser *p, const LynVal *subject) {
    const LynVal *sv = lyn_obj_get(subject, "val");
    if (sv && sv->type == LYN_BOOL) {
        LynVal *c = lyn_parse_expr(p);
        if (sv->u.b) return c;
        LynVal *n = lyn_node("un");
        lyn_obj_set_str(n, "op", "!");
        lyn_obj_set(n, "arg", c);
        return n;
    }
    bool no = take(p, "NOT");
    LynVal *c = compared(p, "==", subject);
    if (take(p, "THRU") || take(p, "THROUGH")) { lyn_obj_set_str(c, "op", ">="); c = bin("&&", c, compared(p, "<=", subject)); }
    if (!no) return c;
    LynVal *n = lyn_node("un");
    lyn_obj_set_str(n, "op", "!");
    lyn_obj_set(n, "arg", c);
    return n;
}

LynVal *lyn_parse_operands(LynParser *p) {
    skip(p);
    size_t st = p->pos;
    LynVal *n = add(p);
    return stands(p, n, "s", st, "e", p->pos);
}

static LynVal *evaluate(LynParser *p) {
    LynVal *subject = add(p), *conds = lyn_arr(), *bodies = lyn_arr(), *other = NULL;
    if (see(p, "ALSO")) fail(p, p->pos, "SYNTAX", "EVALUATE ... ALSO doesn't work in the browser; use IF");
    while (!p->bad && take(p, "WHEN")) {
        LynVal *c = NULL;
        bool is_other = false;
        do {
            if (take(p, "OTHER")) is_other = true;
            else { LynVal *w = lyn_parse_when(p, subject); c = c ? bin("||", c, w) : w; }
        } while (!p->bad && take(p, "WHEN"));
        LynVal *b = body(p);
        if (is_other) { lyn_free(c); lyn_free(other); other = b; }
        else { lyn_arr_push(conds, c); lyn_arr_push(bodies, b); }
    }
    if (!take(p, "END-EVALUATE") && p->pos < p->len && pk(p, 0) != '}') fail(p, p->pos, "SYNTAX", "Expected WHEN or END-EVALUATE");
    LynVal *tail = other ? other : lyn_arr();
    for (size_t i = lyn_arr_len(conds); i-- > 0;) {
        LynVal *l = lyn_arr();
        lyn_arr_push(l, if_(lyn_clone(lyn_arr_get(conds, i)), lyn_clone(lyn_arr_get(bodies, i)), tail));
        tail = l;
    }
    LynVal *n = lyn_node("cob_block");
    lyn_obj_set(n, "stmts", tail);
    lyn_free(conds); lyn_free(bodies); lyn_free(subject);
    return n;
}

static void statement(LynParser *p, LynVal *out) {
    skip(p);
    size_t st = p->pos;
    LynVal *n = NULL;
    if (take(p, "PREVENT-DEFAULT")) n = lyn_node("cob_prevent");
    else if (take(p, "RELOAD")) n = lyn_node("cob_reload");
    else if (take(p, "CONTINUE")) return;
    else if (take(p, "GOBACK") || (see(p, "EXIT") && take(p, "EXIT"))) {
        if (TEXT(p)[st] == 'E' || TEXT(p)[st] == 'e') {
            if (take(p, "PARAGRAPH") || take(p, "SECTION") || take(p, "PERFORM")) fail(p, st, "SYNTAX", "EXIT PARAGRAPH and EXIT PERFORM don't work in the browser; use IF");
            else if (!take(p, "PROGRAM") && !take(p, "FUNCTION")) return; /* plain EXIT does nothing */
        }
        n = lyn_node("cob_goback");
    } else if (take(p, "TOGGLE")) { n = lyn_node("cob_toggle"); lyn_obj_set(n, "target", target(p)); }
    else if (take(p, "ADD")) { arithmetic(p, out, "+", "TO"); take(p, "END-ADD"); }
    else if (take(p, "SUBTRACT")) { arithmetic(p, out, "-", "FROM"); take(p, "END-SUBTRACT"); }
    else if (take(p, "MULTIPLY")) { arithmetic(p, out, "*", "BY"); take(p, "END-MULTIPLY"); }
    else if (take(p, "DIVIDE")) { arithmetic(p, out, "/", "INTO"); take(p, "END-DIVIDE"); }
    else if (take(p, "MOVE")) {
        LynVal *v = lyn_parse_expr(p);
        want(p, "TO", "after the value of MOVE");
        do { lyn_arr_push(out, assign(target(p), lyn_clone(v), true, false)); skip(p); if (pk(p, 0) == ',') p->pos++; } while (more_operands(p));
        lyn_free(v);
    } else if (take(p, "COMPUTE")) {
        LynVal *ts = lyn_arr();
        do { LynVal *t = target(p); LynVal *w = lyn_node("t"); lyn_obj_set(w, "t", t); lyn_obj_set_bool(w, "r", take(p, "ROUNDED")); lyn_arr_push(ts, w); skip(p); if (pk(p, 0) == ',') p->pos++; skip(p); } while (!p->bad && pk(p, 0) != '=' && more_operands(p));
        want(p, "=", "after the field of COMPUTE");
        LynVal *v = lyn_parse_expr(p);
        for (size_t i = 0; i < lyn_arr_len(ts); i++) { LynVal *w = lyn_arr_get(ts, i); lyn_arr_push(out, assign(lyn_clone(lyn_obj_get(w, "t")), lyn_clone(v), false, lyn_obj_get_bool(w, "r", false))); }
        lyn_free(v); lyn_free(ts);
        take(p, "END-COMPUTE");
    } else if (take(p, "SET")) {
        LynVal *t = target(p);
        want(p, "TO", "after the name");
        if (take(p, "TRUE")) { n = lyn_node("cob_settrue"); lyn_obj_set(n, "target", t); }
        else lyn_arr_push(out, assign(t, lyn_parse_expr(p), true, false));
    } else if (take(p, "NAVIGATE")) { take(p, "TO"); n = lyn_node("cob_nav"); lyn_obj_set(n, "url", lyn_parse_expr(p)); }
    else if (take(p, "STRING")) {
        n = lyn_node("cob_string");
        LynVal *parts = lyn_arr();
        lyn_obj_set(n, "parts", parts);
        while (!p->bad && !see(p, "INTO")) {
            size_t from = lyn_arr_len(parts);
            do { LynVal *x = lyn_node("part"); lyn_obj_set(x, "val", add(p)); lyn_arr_push(parts, x); skip(p); if (pk(p, 0) == ',') p->pos++; } while (!p->bad && !see(p, "DELIMITED") && !see(p, "INTO"));
            if (take(p, "DELIMITED")) {
                take(p, "BY");
                if (!take(p, "SIZE")) { LynVal *d = add(p); for (size_t i = from; i < lyn_arr_len(parts); i++) lyn_obj_set(lyn_arr_get(parts, i), "delim", lyn_clone(d)); lyn_free(d); }
            }
        }
        want(p, "INTO", "in STRING");
        lyn_obj_set(n, "target", target(p));
        if (see(p, "WITH") || see(p, "POINTER") || see(p, "ON") || see(p, "NOT")) fail(p, p->pos, "SYNTAX", "STRING with POINTER or ON OVERFLOW doesn't work in the browser");
        take(p, "END-STRING");
    } else if (take(p, "CALL")) {
        skip(p);
        char *fn = string_lit(p);
        n = lyn_node("cob_rpc");
        if (!fn) { fail(p, p->pos, "CALL", "CALL takes the name of a program in quotes"); fn = lyn_strdup(""); }
        lyn_obj_set_str(n, "fn", fn);
        free(fn);
        LynVal *args = lyn_arr(), *ok = NULL, *bad = NULL;
        if (take(p, "USING"))
            do { take(p, "BY"); if (!take(p, "REFERENCE")) take(p, "CONTENT"); lyn_arr_push(args, add(p)); skip(p); if (pk(p, 0) == ',') p->pos++; } while (more_operands(p));
        lyn_obj_set(n, "args", args);
        if (take(p, "GIVING") || take(p, "RETURNING")) lyn_obj_set(n, "giving", target(p));
        for (;;) {
            size_t save = p->pos;
            bool no = take(p, "NOT");
            take(p, "ON");
            if (!take(p, "EXCEPTION")) { p->pos = save; break; }
            LynVal *b = body(p);
            if (no) { lyn_free(ok); ok = b; } else { lyn_free(bad); bad = b; }
        }
        if (ok) lyn_obj_set(n, "ok", ok);
        if (bad) lyn_obj_set(n, "fail", bad);
        if (!take(p, "END-CALL") && (ok || bad) && !p->bad) fail(p, p->pos, "SYNTAX", "Expected END-CALL after ON EXCEPTION");
    } else if (take(p, "IF")) {
        LynVal *c = lyn_parse_expr(p), *a, *b = NULL;
        take(p, "THEN");
        a = body(p);
        if (take(p, "ELSE")) b = body(p);
        if (!take(p, "END-IF") && p->pos < p->len && pk(p, 0) != '}') fail(p, p->pos, "SYNTAX", "Expected END-IF here");
        n = if_(c, a, b);
    } else if (take(p, "EVALUATE")) n = evaluate(p);
    else if (take(p, "PERFORM")) {
        n = lyn_node("cob_perform");
        take(p, "WITH"); if (take(p, "TEST")) { if (take(p, "AFTER")) fail(p, st, "SYNTAX", "PERFORM WITH TEST AFTER doesn't work in the browser"); take(p, "BEFORE"); }
        if (!see(p, "VARYING") && !see(p, "UNTIL")) {
            size_t save = p->pos;
            LynVal *x = add(p);
            if (take(p, "TIMES")) lyn_obj_set(n, "times", x);
            else {
                lyn_free(x);
                p->pos = save;
                char *name = ident(p);
                if (!name) fail(p, save, "SYNTAX", "Expected the name of a paragraph after PERFORM");
                else lyn_obj_set_str(n, "name", name);
                free(name);
                if (see(p, "THRU") || see(p, "THROUGH")) fail(p, p->pos, "SYNTAX", "PERFORM ... THRU doesn't work in the browser");
                if (!see(p, "VARYING") && !see(p, "UNTIL") && !at_boundary(p)) { lyn_obj_set(n, "times", add(p)); want(p, "TIMES", "after the number"); }
            }
        }
        if (take(p, "VARYING")) {
            lyn_obj_set(n, "var", target(p));
            want(p, "FROM", "in PERFORM VARYING");
            lyn_obj_set(n, "from", add(p));
            if (take(p, "BY")) lyn_obj_set(n, "by", add(p)); else lyn_obj_set(n, "by", lit(lyn_int(1)));
            if (!see(p, "UNTIL")) fail(p, p->pos, "SYNTAX", "Expected UNTIL in PERFORM VARYING");
        }
        if (take(p, "UNTIL")) lyn_obj_set(n, "until", lyn_parse_expr(p));
        if (!lyn_obj_has(n, "name") && !p->bad) { lyn_obj_set(n, "body", body(p)); want(p, "END-PERFORM", "here"); }
    } else {
        size_t k = 0;
        while (id_char(p, k)) k++;
        if (k) fail(p, st, "SYNTAX", "%.*s doesn't work in the browser. There: MOVE, SET, ADD, SUBTRACT, MULTIPLY, DIVIDE, COMPUTE, STRING, IF, EVALUATE, PERFORM, TOGGLE, CALL, NAVIGATE, RELOAD and PREVENT-DEFAULT", (int)(k > 40 ? 40 : k), TEXT(p) + st);
        else fail(p, st, "SYNTAX", "Expected a statement here, for example ADD 1 TO WS-N");
    }
    if (n) { with_pos(n, st); lyn_arr_push(out, n); }
}

static void statement_list(LynParser *p, LynVal *out) {
    if (++p->depth > 60) fail(p, p->pos, "SYNTAX", "These statements are nested too deep");
    while (!p->bad) {
        skip(p);
        while (pk(p, 0) == ';' || pk(p, 0) == '.') { p->pos++; skip(p); }
        if (p->pos >= p->len || pk(p, 0) == '}') break;
        size_t k = 0;
        while (id_char(p, k)) k++;
        const char *w = TEXT(p) + p->pos;
        if ((k > 4 && lyn_strncasecmp(w, "END-", 4) == 0) || see(p, "ELSE") || see(p, "WHEN") || see(p, "NOT") || see(p, "ON")) break;
        statement(p, out);
    }
    p->depth--;
}

LynVal *lyn_parse_statements(LynParser *p) {
    LynVal *out = lyn_arr();
    size_t st = p->pos;
    statement_list(p, out);
    skip(p);
    if (!p->bad && p->pos < p->len && pk(p, 0) != '}') fail(p, p->pos, "SYNTAX", "Didn't expect this here");
    if (!p->bad && !lyn_arr_len(out)) fail(p, st, "SYNTAX", "Expected a statement here, for example ADD 1 TO WS-N");
    return out;
}
