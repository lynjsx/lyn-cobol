#define _POSIX_C_SOURCE 200809L
#include "lyn_compiler.h"
#include "lyn_module.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Browser code of one component.
 *
 *   $s  its state     $p  its props (what the server worked out)     d  what follows the state, from V()
 *   c   = __cob, runtime/dist/cobol.js: the rules of COBOL for fields, comparing and arithmetic
 *
 * Markup uses the same rules as lyn_eval.c; statements (events, and the PROCEDURE DIVISION where it follows
 * the state) use those of COBOL: fixed sizes, leading zeros, decimals cut off. */

typedef enum { IN_VIEW, IN_EVENT, IN_FLOW, IN_HELPER } Where;

typedef struct {
    LynModule    *m;
    const LynVal *p;         /* the component */
    const LynVal *own;       /* whose fields names mean: p, or a helper program */
    const LynVal *choices;
    LynVal       *state;     /* names used: set */
    LynVal       *props;     /* name -> what of it is used: {"*": true} all, {"[]": {...}} items, {"key": {...}} */
    LynVal       *locals;    /* names of lambdas -> where their usage goes (a pointer, see below) */
    LynVal       *temps;     /* fields an event changes for itself */
    LynVal       *helpers;   /* name -> code */
    LynVal       *stack;
    Where         where;
    bool          d;         /* the code just written uses d */
    bool          v;         /* V is needed */
    bool          server, blocks, context, live;
    int           tmp;
    LynVal       *views;     /* numbers of the views V can give */
} E;

#define ERR(e, pos, ...) lyn_src_error(&(e)->m->src, (size_t)(pos), "REACTIVE", __VA_ARGS__)

static void js_str(LynBuf *b, const char *s) { /* also safe inside <script> */
    lynbuf_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (*p == '"' || *p == '\\') { lynbuf_putc(b, '\\'); lynbuf_putc(b, (char)*p); }
        else if (*p == '\n') lynbuf_puts(b, "\\n");
        else if (*p < 32 || *p == '<' || *p == '>' || *p == '&' || *p == 127) lynbuf_appendf(b, "\\u%04x", *p);
        else if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) { lynbuf_appendf(b, "\\u20%02x", p[2] - 0x80); p += 2; }
        else lynbuf_putc(b, (char)*p);
    }
    lynbuf_putc(b, '"');
}

static void js_lit(LynBuf *b, const LynVal *v) {
    if (!v || v->type == LYN_NULL) lynbuf_puts(b, "null");
    else if (v->type == LYN_STR) js_str(b, v->u.s.ptr);
    else if (v->type == LYN_BOOL) lynbuf_puts(b, v->u.b ? "true" : "false");
    else { char *s = lyn_json_stringify(v); lynbuf_puts(b, s); free(s); }
}

static const LynVal *choice(const E *e, char kind, int64_t n) {
    char k[32];
    snprintf(k, sizeof(k), "%c%lld", kind, (long long)n);
    return lyn_obj_get(e->choices, k);
}

static const char *js_name(const LynVal *f) { return STR(f, "js"); }

/* ---- what of a prop is used ---- */

static LynVal *tree_child(LynVal *t, const char *key) {
    if (!t) return NULL;
    LynVal *c = lyn_obj_get(t, key);
    if (!c) { c = lyn_obj(); lyn_obj_set(t, key, c); }
    return c;
}
static void all_of(LynVal *t) { if (t) lyn_obj_set_bool(t, "*", true); }

/* Lambda names keep the address of their usage tree as a number: the trees live as long as e->props */
static LynVal *local_tree(const E *e, const char *name) { return (LynVal *)(uintptr_t)lyn_obj_get_int(e->locals, name, 0); }

/* ---- names ---- */

static LynVal *field_ref(E *e, const LynVal *f, LynBuf *b) {
    const char *js = js_name(f);
    if (e->where == IN_HELPER) { lynbuf_appendf(b, "h_%s", js); return NULL; }
    if (*STR(f, "kind")) {
        lyn_obj_set_bool(e->state, STR(f, "name"), true);
        if (*STR(f, "kind") == 'c') e->context = true;
        if (*STR(f, "kind") == 'l') e->live = true;
        lynbuf_appendf(b, "$s.%s", js);
        return NULL;
    }
    if (BOOL(f, "derived")) {
        e->v = true;
        if (e->where == IN_EVENT) lynbuf_appendf(b, "V($s,$p).%s", js);
        else { e->d = true; lynbuf_appendf(b, "d.%s", js); }
        return NULL;
    }
    if (e->where == IN_EVENT && lyn_obj_has(e->temps, STR(f, "name"))) { lynbuf_appendf(b, "t_%s", js); return NULL; }
    lynbuf_appendf(b, "$p.%s", js);
    return tree_child(e->props, STR(f, "name"));
}

static void expr(E *e, const LynVal *n, LynBuf *b);
static LynVal *path(E *e, const LynVal *n, LynBuf *b);
static void vnode(E *e, const LynVal *n, LynBuf *b);
static void statements(E *e, const LynVal *list, LynBuf *b);
static bool flow(E *e, const LynVal *list, bool all, LynBuf *b);
static void helper(E *e, const LynVal *h);

/* ================= Markup: lyn_eval.c follows the same rules ================= */

static void lambda(E *e, const LynVal *l, LynVal *item, bool draws, LynBuf *b) {
    const LynVal *ps = lyn_obj_get(l, "params");
    LynVal *saved = lyn_clone(e->locals);
    lynbuf_puts(b, "function(");
    for (size_t i = 0; i < LEN(ps); i++) {
        const char *n = lyn_as_str(AT(ps, i), "");
        lynbuf_appendf(b, "%s_%s", i ? "," : "", n);
        lyn_obj_set_int(e->locals, n, i == 0 ? (int64_t)(uintptr_t)item : 0);
    }
    lynbuf_puts(b, "){return ");
    if (draws) vnode(e, lyn_obj_get(l, "expr"), b);
    else expr(e, lyn_obj_get(l, "expr"), b);
    lynbuf_puts(b, "}");
    lyn_free(e->locals);
    e->locals = saved;
}

static void args(E *e, const LynVal *list, size_t from, LynBuf *b) {
    for (size_t i = from; i < LEN(list); i++) { if (i > from) lynbuf_putc(b, ','); expr(e, AT(list, i), b); }
}

static LynVal *method(E *e, const LynVal *n, LynBuf *b, bool draws) {
    const LynVal *cal = lyn_obj_get(n, "callee"), *a = lyn_obj_get(n, "args");
    const char *meth = STR(cal, "prop");
    static const char *const FN[] = {"map", "filter", "find", "some", "every", "reduce", "sort", NULL};
    bool fn = false;
    for (int i = 0; FN[i]; i++) fn = fn || strcmp(FN[i], meth) == 0;
    lynbuf_appendf(b, "c.%s(", meth);
    LynVal *t = path(e, lyn_obj_get(cal, "obj"), b);
    if (fn && LEN(a)) {
        LynVal *item = tree_child(t, "[]");
        lynbuf_putc(b, ',');
        const LynVal *l = AT(a, 0);
        if (strcmp(meth, "reduce") == 0 || strcmp(meth, "sort") == 0) {
            /* (sum, item) and (a, b): every name can be an item */
            LynVal *saved = lyn_clone(e->locals);
            const LynVal *ps = lyn_obj_get(l, "params");
            for (size_t i = 0; i < LEN(ps); i++) lyn_obj_set_int(e->locals, lyn_as_str(AT(ps, i), ""), (int64_t)(uintptr_t)item);
            lynbuf_puts(b, "function(");
            for (size_t i = 0; i < LEN(ps); i++) lynbuf_appendf(b, "%s_%s", i ? "," : "", lyn_as_str(AT(ps, i), ""));
            lynbuf_puts(b, "){return ");
            expr(e, lyn_obj_get(l, "expr"), b);
            lynbuf_putc(b, '}');
            lyn_free(e->locals);
            e->locals = saved;
        } else lambda(e, l, item, draws && strcmp(meth, "map") == 0, b);
        if (LEN(a) > 1) lynbuf_putc(b, ',');
        args(e, a, 1, b);
        lynbuf_putc(b, ')');
        if (strcmp(meth, "filter") == 0 || strcmp(meth, "sort") == 0) return t;
        if (strcmp(meth, "find") == 0) return item;
        return NULL;
    }
    if (LEN(a)) lynbuf_putc(b, ',');
    args(e, a, 0, b);
    lynbuf_putc(b, ')');
    if (t && (!strcmp(meth, "slice") || !strcmp(meth, "reverse") || !strcmp(meth, "sort"))) return t;
    all_of(t);
    return NULL;
}

/* Writes an expression that may be a part of a prop, and gives where its use is noted */
static LynVal *path(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    if (!strcmp(k, "id")) {
        const char *name = STR(n, "name");
        if (lyn_obj_has(e->locals, name)) { lynbuf_appendf(b, "_%s", name); return local_tree(e, name); }
        const LynVal *f = lyn_field(e->own, name);
        if (f) return field_ref(e, f, b);
        if (!strcmp(name, "EVENT-VALUE")) lynbuf_puts(b, "c.ev($e)");
        else if (!strcmp(name, "EVENT-CHECKED")) lynbuf_puts(b, "c.ec($e)");
        else if (!strcmp(name, "EVENT-KEY")) lynbuf_puts(b, "c.ek($e)");
        else if (!strcmp(name, "EVENT-ERROR")) lynbuf_puts(b, "q.err");
        else lynbuf_puts(b, "null");
        return NULL;
    }
    if (!strcmp(k, "member")) {
        const char *prop = STR(n, "prop");
        lynbuf_puts(b, "c.get(");
        LynVal *t = path(e, lyn_obj_get(n, "obj"), b);
        lynbuf_putc(b, ',');
        js_str(b, prop);
        lynbuf_putc(b, ')');
        return tree_child(t, prop);
    }
    if (!strcmp(k, "index")) {
        const LynVal *i = lyn_obj_get(n, "idx"), *lv = IS(i, "lit") ? lyn_obj_get(i, "val") : NULL;
        lynbuf_puts(b, "c.at(");
        LynVal *t = path(e, lyn_obj_get(n, "obj"), b);
        lynbuf_putc(b, ',');
        expr(e, i, b);
        lynbuf_putc(b, ')');
        return tree_child(t, lv && lv->type == LYN_STR ? lv->u.s.ptr : "[]");
    }
    if (!strcmp(k, "call") && IS(lyn_obj_get(n, "callee"), "member")) return method(e, n, b, false);
    if (!strcmp(k, "nscall") && !strcmp(STR(n, "ns"), "Object")) {
        lynbuf_appendf(b, "c.%s(", STR(n, "name"));
        LynVal *t = path(e, AT(lyn_obj_get(n, "args"), 0), b);
        lynbuf_putc(b, ')');
        tree_child(t, "[]");
        return strcmp(STR(n, "name"), "values") == 0 ? t : NULL;
    }
    expr(e, n, b);
    return NULL;
}

static bool server_choice(const E *e, const LynVal *n, int64_t *taken) {
    if (!lyn_obj_has(n, "cid") || !e->choices) return false;
    const LynVal *c = choice(e, 'c', INT(n, "cid"));
    if (!c) return false;
    *taken = lyn_as_int(c, 0);
    return true;
}

static void user_function(E *e, const LynVal *n, LynBuf *b) {
    const LynVal *fn = lyn_find_prog(e->m, STR(n, "name"), true), *a = lyn_obj_get(n, "args");
    if (!fn) { lynbuf_puts(b, "null"); return; }
    helper(e, fn);
    lynbuf_puts(b, "F_");
    for (const char *q = STR(fn, "name"); *q; q++) lynbuf_putc(b, *q == '-' ? '_' : *q);
    lynbuf_putc(b, '(');
    args(e, a, 0, b);
    lynbuf_putc(b, ')');
}

static char num_expr(E *e, const LynVal *n, LynBuf *b);
static void str_expr(E *e, const LynVal *n, LynBuf *b);
static char type_of(const E *e, const LynVal *n);

static void expr(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    if (!n || !strcmp(k, "lit")) { js_lit(b, lyn_obj_get(n, "val")); return; }
    if (!strcmp(k, "asked")) { lynbuf_appendf(b, "$p[\"k%lld\"]", (long long)INT(n, "b")); return; }
    if (!strcmp(k, "id") || !strcmp(k, "member") || !strcmp(k, "index") || !strcmp(k, "call")) {
        if (!strcmp(k, "call") && IS(lyn_obj_get(n, "callee"), "id")) { /* encodeURIComponent */
            lynbuf_puts(b, "c.uri(");
            args(e, lyn_obj_get(n, "args"), 0, b);
            lynbuf_putc(b, ')');
            return;
        }
        if (!strcmp(k, "call") && !IS(lyn_obj_get(n, "callee"), "member")) { lynbuf_puts(b, "null"); return; } /* path() would ask here again */
        all_of(path(e, n, b));
        return;
    }
    if (!strcmp(k, "nscall")) {
        if (!strcmp(STR(n, "ns"), "Object")) { all_of(path(e, n, b)); return; }
        lynbuf_appendf(b, "c.%s(", STR(n, "name"));
        args(e, lyn_obj_get(n, "args"), 0, b);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(k, "ufn")) { user_function(e, n, b); return; }
    if (!strcmp(k, "func")) { if (type_of(e, n) == 'n') num_expr(e, n, b); else str_expr(e, n, b); return; }
    if (!strcmp(k, "tern")) {
        int64_t t;
        if (server_choice(e, n, &t)) { expr(e, lyn_obj_get(n, t ? "then" : "else"), b); return; }
        lynbuf_puts(b, "(c.t(");
        expr(e, lyn_obj_get(n, "cond"), b);
        lynbuf_puts(b, ")?");
        expr(e, lyn_obj_get(n, "then"), b);
        lynbuf_putc(b, ':');
        expr(e, lyn_obj_get(n, "else"), b);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(k, "arr")) { lynbuf_putc(b, '['); args(e, lyn_obj_get(n, "items"), 0, b); lynbuf_putc(b, ']'); return; }
    if (!strcmp(k, "un")) {
        lynbuf_puts(b, STR(n, "op")[0] == '!' ? "!c.t(" : "c.neg(");
        expr(e, lyn_obj_get(n, "arg"), b);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(k, "isnum")) { lynbuf_puts(b, "c.isnum("); expr(e, lyn_obj_get(n, "arg"), b); lynbuf_putc(b, ')'); return; }
    if (!strcmp(k, "bin")) {
        const char *op = STR(n, "op");
        const LynVal *l = lyn_obj_get(n, "left"), *r = lyn_obj_get(n, "right");
        static const char *const F[][2] = {{"==", "eq"}, {"!=", "ne"}, {"<", "lt"}, {"<=", "le"}, {">", "gt"}, {">=", "ge"}, {"+", "add"}, {"-", "sub"},
            {"*", "mul"}, {"/", "div"}, {"%", "rem"}, {"**", "pow"}, {"&", "cat"}, {"&&", "and"}, {"||", "or"}, {"??", "nn"}, {NULL, NULL}};
        bool lazy = !strcmp(op, "&&") || !strcmp(op, "||") || !strcmp(op, "??");
        int64_t t;
        if (lazy && op[0] != '?' && server_choice(e, n, &t)) { expr(e, (op[0] == '&') == (t != 0) ? r : l, b); return; }
        for (int i = 0; F[i][0]; i++) if (!strcmp(F[i][0], op)) lynbuf_appendf(b, "c.%s(", F[i][1]);
        expr(e, l, b);
        lynbuf_puts(b, lazy ? ",function(){return " : ",");
        expr(e, r, b);
        lynbuf_puts(b, lazy ? "})" : ")");
        return;
    }
    if (!strcmp(k, "jsx") || !strcmp(k, "frag")) { vnode(e, n, b); return; }
    lynbuf_puts(b, "null");
}

/* ---- markup that the browser draws ---- */

static bool allowed(const E *e, const LynVal *attrs) {
    for (size_t i = 0; i < LEN(attrs); i++) {
        const LynVal *a = AT(attrs, i);
        if (strcmp(STR(a, "name"), "permission") != 0) continue;
        if (!e->choices) return true;
        char k[300];
        snprintf(k, sizeof(k), "p:%s", lyn_as_str(lyn_obj_get(lyn_obj_get(a, "val"), "val"), ""));
        return lyn_as_int(lyn_obj_get(e->choices, k), 0) != 0;
    }
    return true;
}

static const char *attr_name(const char *n) { return !strcmp(n, "className") ? "class" : !strcmp(n, "htmlFor") ? "for" : n; }

static void event_fn(E *e, const char *attr, const LynVal *action, LynBuf *b);

static void vnode(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    if (!strcmp(k, "jsx") || !strcmp(k, "frag")) {
        const LynVal *attrs = lyn_obj_get(n, "attrs"), *ch = lyn_obj_get(n, "children");
        if (!allowed(e, attrs)) { lynbuf_puts(b, "null"); return; }
        bool frag = !strcmp(k, "frag"), any = false;
        if (frag) lynbuf_puts(b, "__pe.frag(");
        else {
            lynbuf_puts(b, "__pe.h(");
            js_str(b, STR(n, "tag"));
            lynbuf_puts(b, ",{");
            for (size_t i = 0; i < LEN(attrs); i++) {
                const LynVal *a = AT(attrs, i), *v = lyn_obj_get(a, "val");
                const char *an = STR(a, "name");
                if (!strcmp(an, "permission")) continue;
                if (any) lynbuf_putc(b, ',');
                any = true;
                js_str(b, attr_name(an));
                lynbuf_putc(b, ':');
                if (lyn_is_event(an)) { event_fn(e, an, v, b); continue; }
                lynbuf_puts(b, "c.a(");
                expr(e, v, b);
                lynbuf_putc(b, ')');
            }
            lynbuf_putc(b, '}');
        }
        for (size_t i = 0; i < LEN(ch); i++) {
            const LynVal *c = AT(ch, i);
            if (i || !frag) lynbuf_putc(b, ',');
            if (IS(c, "jsx_text")) js_str(b, STR(c, "text"));
            else if (IS(c, "jsx_expr")) vnode(e, lyn_obj_get(c, "expr"), b);
            else vnode(e, c, b);
        }
        lynbuf_putc(b, ')');
        return;
    }
    if (!lyn_draws(n)) { lynbuf_puts(b, "c.x("); expr(e, n, b); lynbuf_putc(b, ')'); return; }
    if (!strcmp(k, "tern")) {
        int64_t t;
        if (server_choice(e, n, &t)) { vnode(e, lyn_obj_get(n, t ? "then" : "else"), b); return; }
        lynbuf_puts(b, "(c.t(");
        expr(e, lyn_obj_get(n, "cond"), b);
        lynbuf_puts(b, ")?");
        vnode(e, lyn_obj_get(n, "then"), b);
        lynbuf_putc(b, ':');
        vnode(e, lyn_obj_get(n, "else"), b);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(k, "arr")) {
        const LynVal *it = lyn_obj_get(n, "items");
        lynbuf_putc(b, '[');
        for (size_t i = 0; i < LEN(it); i++) { if (i) lynbuf_putc(b, ','); vnode(e, AT(it, i), b); }
        lynbuf_putc(b, ']');
        return;
    }
    if (!strcmp(k, "bin")) { /* condition && <markup>: nothing when it isn't so, also for 0 */
        const char *op = STR(n, "op");
        const LynVal *l = lyn_obj_get(n, "left"), *r = lyn_obj_get(n, "right");
        int64_t t;
        if (op[0] != '?' && server_choice(e, n, &t)) {
            if (op[0] == '&') { if (t) vnode(e, r, b); else lynbuf_puts(b, "null"); }
            else vnode(e, t ? l : r, b);
            return;
        }
        if (op[0] == '&') {
            lynbuf_puts(b, "(c.t(");
            expr(e, l, b);
            lynbuf_puts(b, ")?");
            vnode(e, r, b);
            lynbuf_puts(b, ":null)");
        } else {
            lynbuf_appendf(b, "c.%s(", op[0] == '?' ? "nn" : "or");
            if (lyn_draws(l)) vnode(e, l, b); else expr(e, l, b);
            lynbuf_puts(b, ",function(){return ");
            vnode(e, r, b);
            lynbuf_puts(b, "})");
        }
        return;
    }
    if (!strcmp(k, "call")) { method(e, n, b, true); return; }
    lynbuf_puts(b, "null");
}

/* ================= Statements: the rules of COBOL ================= */

static const struct { const char *name; char type; int min, max; } FN[] = {
    {"TRIM", 's', 1, 1}, {"UPPER-CASE", 's', 1, 1}, {"LOWER-CASE", 's', 1, 1}, {"REVERSE", 's', 1, 1}, {"LENGTH", 'n', 1, 1}, {"MOD", 'n', 2, 2}, {"REM", 'n', 2, 2},
    {"INTEGER", 'n', 1, 1}, {"INTEGER-PART", 'n', 1, 1}, {"ABS", 'n', 1, 1}, {"MAX", 'n', 1, 20}, {"MIN", 'n', 1, 20}, {"NUMVAL", 'n', 1, 1}, {"SQRT", 'n', 1, 1},
    {NULL, 0, 0, 0}};

char lyn_browser_function(const char *name) {
    for (int i = 0; FN[i].name; i++) if (strcmp(FN[i].name, name) == 0) return FN[i].type;
    return 0;
}

/* n number, s text, e edited text, j a value of JSON or of an event */
static char type_of(const E *e, const LynVal *n) {
    const char *k = KIND(n);
    if (!strcmp(k, "lit")) {
        const LynVal *v = lyn_obj_get(n, "val");
        return v && (v->type == LYN_INT || v->type == LYN_DOUBLE) ? 'n' : v && v->type == LYN_STR ? 's' : 'j';
    }
    if (!strcmp(k, "id")) {
        if (lyn_obj_has(e->locals, STR(n, "name"))) return 'j';
        const LynVal *f = lyn_field(e->own, STR(n, "name"));
        const char *t = STR(f, "type");
        if (!f || BOOL(f, "json")) return !strcmp(STR(n, "name"), "EVENT-ERROR") || !strcmp(STR(n, "name"), "EVENT-VALUE") ? 's' : 'j';
        return !strcmp(t, "num") ? 'n' : !strcmp(t, "str") ? 's' : !strcmp(t, "edit") ? 'e' : 'j';
    }
    if (!strcmp(k, "func")) { char t = lyn_browser_function(STR(n, "name")); return t ? t : 'j'; }
    if (!strcmp(k, "ufn")) { const LynVal *fn = lyn_find_prog(e->m, STR(n, "name"), true); return !strcmp(STR(lyn_field(fn, STR(fn, "returning")), "type"), "num") ? 'n' : 's'; }
    if (!strcmp(k, "un") && STR(n, "op")[0] == '-') return 'n';
    if (!strcmp(k, "bin")) {
        const char *op = STR(n, "op");
        if (strchr("-*/%", op[0])) return 'n';
        if (op[0] == '+') { char l = type_of(e, lyn_obj_get(n, "left")), r = type_of(e, lyn_obj_get(n, "right")); return l == 'n' && r == 'n' ? 'n' : 'j'; }
    }
    return 'j';
}

/* a number */
static char num_expr(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    char t = type_of(e, n);
    if (t == 'n' && !strcmp(k, "bin")) {
        const char *op = STR(n, "op");
        bool fn = op[0] == '/' || op[0] == '%' || !strcmp(op, "**");
        lynbuf_puts(b, op[0] == '/' ? "c.dv(" : op[0] == '%' ? "c.rem(" : fn ? "Math.pow(" : "(");
        num_expr(e, lyn_obj_get(n, "left"), b);
        lynbuf_puts(b, fn ? "," : op);
        num_expr(e, lyn_obj_get(n, "right"), b);
        lynbuf_putc(b, ')');
    } else if (t == 'n' && !strcmp(k, "un")) { lynbuf_puts(b, "(-"); num_expr(e, lyn_obj_get(n, "arg"), b); lynbuf_putc(b, ')'); }
    else if (t == 'n' && !strcmp(k, "func")) {
        const char *name = STR(n, "name");
        const LynVal *a = lyn_obj_get(n, "args");
        if (!strcmp(name, "LENGTH")) {
            const LynVal *x = AT(a, 0), *f = IS(x, "id") ? lyn_field(e->own, STR(x, "name")) : NULL;
            if (f) lynbuf_appendf(b, "%lld", (long long)INT(f, "size"));
            else { lynbuf_puts(b, "c.len("); str_expr(e, x, b); lynbuf_putc(b, ')'); }
            return 'n';
        }
        if (!strcmp(name, "NUMVAL")) { lynbuf_puts(b, "c.nv("); str_expr(e, AT(a, 0), b); lynbuf_putc(b, ')'); return 'n'; }
        lynbuf_puts(b, !strcmp(name, "MOD") ? "c.mod(" : !strcmp(name, "REM") ? "c.rem(" : !strcmp(name, "INTEGER") ? "Math.floor(" : !strcmp(name, "INTEGER-PART") ? "Math.trunc("
                     : !strcmp(name, "ABS") ? "Math.abs(" : !strcmp(name, "MAX") ? "Math.max(" : !strcmp(name, "MIN") ? "Math.min(" : "Math.sqrt(");
        for (size_t i = 0; i < LEN(a); i++) { if (i) lynbuf_putc(b, ','); num_expr(e, AT(a, i), b); }
        lynbuf_putc(b, ')');
    } else if (t == 'n') expr(e, n, b);
    else { lynbuf_puts(b, "c.nv("); expr(e, n, b); lynbuf_putc(b, ')'); }
    return 'n';
}

/* The characters of a value as COBOL has them, without the spaces at the end */
static void str_expr(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    char t = type_of(e, n);
    if (!strcmp(k, "lit")) {
        const LynVal *v = lyn_obj_get(n, "val");
        if (t == 'n') { char *s = lyn_to_cstr_alloc(v); js_str(b, s); free(s); }
        else if (t == 's') js_lit(b, v);
        else { lynbuf_puts(b, "c.s("); js_lit(b, v); lynbuf_putc(b, ')'); }
        return;
    }
    if (t == 'n' && !strcmp(k, "id")) {
        const LynVal *f = lyn_field(e->own, STR(n, "name"));
        lynbuf_puts(b, "c.dg(");
        expr(e, n, b);
        lynbuf_appendf(b, ",%lld,%lld)", (long long)INT(f, "digits"), (long long)INT(f, "dec"));
        return;
    }
    if (!strcmp(k, "func") && t == 's') {
        const char *name = STR(n, "name"), *side = STR(n, "side");
        const LynVal *a = AT(lyn_obj_get(n, "args"), 0);
        lynbuf_puts(b, !strcmp(name, "TRIM") ? "c.tr(" : !strcmp(name, "UPPER-CASE") ? "c.up(" : !strcmp(name, "LOWER-CASE") ? "c.lo(" : "c.rv(");
        const LynVal *f = IS(a, "id") ? lyn_field(e->own, STR(a, "name")) : NULL;
        if (!strcmp(name, "REVERSE") && f && !strcmp(STR(f, "type"), "str")) { lynbuf_puts(b, "c.pad("); str_expr(e, a, b); lynbuf_appendf(b, ",%lld)", (long long)INT(f, "size")); }
        else str_expr(e, a, b);
        if (*side) lynbuf_appendf(b, ",\"%s\"", side);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(k, "id") && (t == 's' || t == 'e')) { expr(e, n, b); return; }
    lynbuf_puts(b, "c.s(");
    expr(e, n, b);
    lynbuf_putc(b, ')');
}

static void cond(E *e, const LynVal *n, LynBuf *b) {
    const char *k = KIND(n);
    if (!strcmp(k, "bin")) {
        const char *op = STR(n, "op");
        const LynVal *l = lyn_obj_get(n, "left"), *r = lyn_obj_get(n, "right");
        if (!strcmp(op, "&&") || !strcmp(op, "||")) {
            lynbuf_putc(b, '(');
            cond(e, l, b);
            lynbuf_puts(b, op);
            cond(e, r, b);
            lynbuf_putc(b, ')');
            return;
        }
        if (!strcmp(op, "==") || !strcmp(op, "!=") || op[0] == '<' || op[0] == '>') {
            char tl = type_of(e, l), tr = type_of(e, r);
            if (tl != 'j' && tr != 'j') {
                const char *js = !strcmp(op, "==") ? "===" : !strcmp(op, "!=") ? "!==" : op;
                bool zl = !strcmp(STR(l, "fig"), "zero"), zr = !strcmp(STR(r, "fig"), "zero");
                if (tl == 'n' && tr == 'n') {
                    lynbuf_puts(b, "(c.q(");
                    num_expr(e, l, b);
                    lynbuf_puts(b, ",");
                    num_expr(e, r, b);
                    lynbuf_appendf(b, ")%s0)", js);
                } else if (zl || zr) { /* text = ZERO: are all its characters 0? */
                    lynbuf_puts(b, "(c.cz(");
                    str_expr(e, zl ? r : l, b);
                    lynbuf_appendf(b, ")%s0)", js);
                } else {
                    lynbuf_puts(b, "(c.cs(");
                    str_expr(e, l, b);
                    lynbuf_putc(b, ',');
                    str_expr(e, r, b);
                    lynbuf_appendf(b, ")%s0)", js);
                }
                return;
            }
        }
    }
    if (!strcmp(k, "un") && STR(n, "op")[0] == '!') { lynbuf_puts(b, "!"); cond(e, lyn_obj_get(n, "arg"), b); return; }
    if (!strcmp(k, "isnum")) {
        const LynVal *a = lyn_obj_get(n, "arg"), *f = IS(a, "id") ? lyn_field(e->own, STR(a, "name")) : NULL;
        if (type_of(e, a) == 'n') { lynbuf_puts(b, "true"); return; }
        lynbuf_puts(b, "c.isnum(");
        str_expr(e, a, b);
        if (f && !strcmp(STR(f, "type"), "str")) lynbuf_appendf(b, ",%lld", (long long)INT(f, "size"));
        lynbuf_putc(b, ')');
        return;
    }
    lynbuf_puts(b, "c.t(");
    expr(e, n, b);
    lynbuf_putc(b, ')');
}

static void convert(E *e, const LynVal *f, const LynVal *val, bool move, bool rounded, LynBuf *b) {
    const char *t = STR(f, "type");
    char vt = type_of(e, val);
    if (!strcmp(t, "num")) {
        const char *native = STR(f, "native");
        if (!strcmp(STR(f, "bin"), "native")) lynbuf_appendf(b, "c.%s(", !strcmp(native, "i32") ? "i32" : "i64");
        else lynbuf_puts(b, "c.num(");
        num_expr(e, val, b);
        if (strcmp(STR(f, "bin"), "native")) lynbuf_appendf(b, ",%lld,%lld,%d,", (long long)INT(f, "digits"), (long long)INT(f, "dec"), BOOL(f, "sgn") ? 1 : 0);
        else lynbuf_putc(b, ',');
        lynbuf_appendf(b, "%d,", rounded && !move ? 1 : 0);
        field_ref(e, f, b);
        lynbuf_putc(b, ')');
        return;
    }
    if (!strcmp(t, "edit")) { lynbuf_puts(b, "c.ed("); num_expr(e, val, b); lynbuf_putc(b, ','); js_str(b, STR(f, "pic")); lynbuf_putc(b, ')'); return; }
    if (BOOL(f, "json")) {
        lynbuf_puts(b, vt == 's' && !IS(val, "id") ? "c.json(" : "c.copy(");
        expr(e, val, b);
        lynbuf_putc(b, ')');
        return;
    }
    lynbuf_puts(b, "c.str(");
    str_expr(e, val, b);
    lynbuf_appendf(b, ",%lld)", (long long)INT(f, "size"));
}

static bool usable(E *e, const LynVal *f, size_t pos) {
    const char *t = STR(f, "type");
    if (!f) return false;
    if (BOOL(f, "occurs") || (strcmp(t, "num") && strcmp(t, "str") && strcmp(t, "edit")) || BOOL(f, "oddpic") || BOOL(f, "oddvalue") || BOOL(f, "redefines") ||
        (!strcmp(t, "num") && INT(f, "digits") > 15 && strcmp(STR(f, "bin"), "native"))) {
        ERR(e, pos, "%s can't be used in the browser: there, fields are a single PIC X, a PIC 9 of at most 15 digits or an edited number", STR(f, "name"));
        return false;
    }
    return true;
}

static void assign(E *e, const LynVal *n, LynBuf *b) {
    const LynVal *t = lyn_obj_get(n, "target"), *val = lyn_obj_get(n, "val");
    if (IS(t, "id")) {
        const LynVal *f = lyn_field(e->own, STR(t, "name"));
        if (!usable(e, f, (size_t)INT(t, "pos"))) return;
        if (e->where == IN_FLOW && *STR(f, "kind")) return; /* the server set it before drawing */
        field_ref(e, f, b);
        lynbuf_putc(b, '=');
        convert(e, f, val, BOOL(n, "move"), BOOL(n, "rounded"), b);
        lynbuf_puts(b, ";");
        return;
    }
    /* WS-CART["tea"] = 2 : the keys from the outside in */
    const LynVal *keys[16], *x = t;
    int nk = 0;
    while ((IS(x, "member") || IS(x, "index")) && nk < 16) { keys[nk++] = x; x = lyn_obj_get(x, "obj"); }
    const LynVal *f = IS(x, "id") ? lyn_field(e->own, STR(x, "name")) : NULL;
    if (!f || !BOOL(f, "json")) { ERR(e, INT(t, "pos"), "Only a field with JSON in it has keys: IS JSON, IS LIVE, or IS CONTEXT with VALUE \"{}\""); return; }
    field_ref(e, f, b);
    lynbuf_puts(b, "=c.put(");
    field_ref(e, f, b);
    lynbuf_puts(b, ",[");
    while (nk--) {
        if (IS(keys[nk], "member")) js_str(b, STR(keys[nk], "prop"));
        else { lynbuf_puts(b, "c.key("); expr(e, lyn_obj_get(keys[nk], "idx"), b); lynbuf_putc(b, ')'); }
        if (nk) lynbuf_putc(b, ',');
    }
    lynbuf_puts(b, "],");
    expr(e, val, b);
    lynbuf_puts(b, ");");
}

/* true: nothing after it runs */
static bool perform(E *e, const LynVal *n, LynBuf *b) {
    const char *name = STR(n, "name");
    size_t pos = (size_t)INT(n, "pos");
    bool ends = false;
    LynBuf in;
    lynbuf_init(&in);
    lynbuf_puts(&in, "");
    if (*name) {
        const LynVal *pa = lyn_paragraph(e->own, name);
        if (!pa) { ERR(e, pos, "There is no paragraph %s", name); return false; }
        if (lyn_obj_has(e->stack, name)) { ERR(e, pos, "%s performs itself, and that doesn't work in the browser", name); return false; }
        lyn_obj_set_bool(e->stack, name, true);
        ends = flow(e, lyn_obj_get(pa, "body"), e->where != IN_FLOW, &in);
        lyn_obj_del(e->stack, name);
    } else if (lyn_obj_has(n, "flow")) flow(e, lyn_obj_get(n, "flow"), true, &in);
    else statements(e, lyn_obj_get(n, "body"), &in);
    int i = ++e->tmp;
    if (lyn_obj_has(n, "times")) {
        lynbuf_appendf(b, "for(var n%d=", i);
        num_expr(e, lyn_obj_get(n, "times"), b);
        lynbuf_appendf(b, ";n%d>=1;n%d--){%s}", i, i, in.data);
    } else if (lyn_obj_has(n, "until")) {
        LynVal *a = lyn_node("cob_set");
        lyn_obj_set_bool(a, "move", true);
        if (lyn_obj_has(n, "var")) {
            lyn_obj_set(a, "target", lyn_clone(lyn_obj_get(n, "var")));
            lyn_obj_set(a, "val", lyn_clone(lyn_obj_get(n, "from")));
            assign(e, a, b);
        }
        lynbuf_appendf(b, "for(var n%d=0;!", i);
        cond(e, lyn_obj_get(n, "until"), b);
        lynbuf_appendf(b, ";){c.loop(++n%d);%s", i, in.data);
        if (lyn_obj_has(n, "var")) {
            LynVal *sum = lyn_node("bin");
            lyn_obj_set_str(sum, "op", "+");
            lyn_obj_set(sum, "left", lyn_clone(lyn_obj_get(n, "var")));
            lyn_obj_set(sum, "right", lyn_clone(lyn_obj_get(n, "by")));
            lyn_obj_set(a, "val", sum);
            assign(e, a, b);
        }
        lynbuf_putc(b, '}');
        lyn_free(a);
    } else lynbuf_puts(b, in.data);
    lynbuf_free(&in);
    return ends && !lyn_obj_has(n, "times") && !lyn_obj_has(n, "until");
}

/* CALL of a program in this file that runs in the browser: gives back the fields after USING */
static void call_helper(E *e, const LynVal *h, const LynVal *const *names, size_t n, size_t pos, LynBuf *b) {
    helper(e, h);
    char fn[160];
    snprintf(fn, sizeof(fn), "%s", STR(h, "name"));
    for (char *q = fn; *q; q++) if (*q == '-') *q = '_';
    int i = ++e->tmp;
    lynbuf_appendf(b, "var r%d=P_%s(", i, fn);
    for (size_t j = 0; j < n; j++) { if (j) lynbuf_putc(b, ','); expr(e, names[j], b); }
    lynbuf_puts(b, ");");
    const LynVal *using = lyn_obj_get(h, "using"), *w = lyn_obj_get(h, "writes");
    for (size_t j = 0; j < n; j++) {
        if (!BOOL(w, lyn_as_str(AT(using, j), "")) || !IS(names[j], "id")) continue;
        const LynVal *f = lyn_field(e->own, STR(names[j], "name"));
        if (!f) continue;
        if (e->where == IN_FLOW && *STR(f, "kind")) { ERR(e, pos, "%s changes %s here, and the browser would work from the changed value again. Give it a field of its own", STR(h, "name"), STR(f, "name")); continue; }
        field_ref(e, f, b);
        lynbuf_appendf(b, "=r%d[%zu];", i, j);
    }
}

static void statements(E *e, const LynVal *list, LynBuf *b) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i);
        const char *k = KIND(n);
        size_t pos = (size_t)INT(n, "pos");
        if (!strcmp(k, "cob_set")) assign(e, n, b);
        else if (!strcmp(k, "cob_block")) statements(e, lyn_obj_get(n, "stmts"), b);
        else if (!strcmp(k, "cob_if")) {
            lynbuf_puts(b, "if(");
            cond(e, lyn_obj_get(n, "cond"), b);
            lynbuf_puts(b, "){");
            statements(e, lyn_obj_get(n, "then"), b);
            lynbuf_putc(b, '}');
            if (LEN(lyn_obj_get(n, "else"))) { lynbuf_puts(b, "else{"); statements(e, lyn_obj_get(n, "else"), b); lynbuf_putc(b, '}'); }
        } else if (!strcmp(k, "cob_settrue")) {
            const LynVal *c = lyn_field(e->own, STR(lyn_obj_get(n, "target"), "name")), *f = c ? lyn_field(e->own, STR(c, "parent")) : NULL;
            if (!usable(e, f, pos)) continue;
            if (e->where == IN_FLOW && *STR(f, "kind")) continue;
            field_ref(e, f, b);
            lynbuf_putc(b, '=');
            js_lit(b, AT(AT(lyn_obj_get(c, "values"), 0), 0));
            lynbuf_putc(b, ';');
        } else if (!strcmp(k, "cob_toggle")) {
            const LynVal *t = lyn_obj_get(n, "target"), *f = IS(t, "id") ? lyn_field(e->own, STR(t, "name")) : NULL;
            if (!f || strcmp(STR(f, "type"), "num")) { ERR(e, pos, "TOGGLE is for a PIC 9 field: it turns 0 into 1 and back"); continue; }
            field_ref(e, f, b);
            lynbuf_puts(b, "=");
            field_ref(e, f, b);
            lynbuf_puts(b, "?0:1;");
        } else if (!strcmp(k, "cob_string")) {
            const LynVal *t = lyn_obj_get(n, "target"), *f = IS(t, "id") ? lyn_field(e->own, STR(t, "name")) : NULL, *parts = lyn_obj_get(n, "parts");
            if (!f || strcmp(STR(f, "type"), "str")) { ERR(e, pos, "STRING puts its text INTO a PIC X field"); continue; }
            if (e->where == IN_FLOW && *STR(f, "kind")) continue;
            field_ref(e, f, b);
            lynbuf_puts(b, "=c.stg(");
            field_ref(e, f, b);
            lynbuf_putc(b, ',');
            for (size_t j = 0; j < LEN(parts); j++) {
                const LynVal *x = AT(parts, j), *v = lyn_obj_get(x, "val"), *d = lyn_obj_get(x, "delim");
                const LynVal *vf = IS(v, "id") ? lyn_field(e->own, STR(v, "name")) : NULL;
                bool pad = vf && (!strcmp(STR(vf, "type"), "str") || !strcmp(STR(vf, "type"), "edit")) && !BOOL(vf, "json") && !lyn_obj_has(e->locals, STR(v, "name"));
                if (j) lynbuf_putc(b, '+');
                if (d) lynbuf_puts(b, "c.upto(");
                if (pad) lynbuf_puts(b, "c.pad(");
                str_expr(e, v, b);
                if (pad) lynbuf_appendf(b, ",%lld)", (long long)INT(vf, "size"));
                if (d) { lynbuf_putc(b, ','); str_expr(e, d, b); lynbuf_putc(b, ')'); }
            }
            lynbuf_appendf(b, ",%lld);", (long long)INT(f, "size"));
        } else if (!strcmp(k, "cob_perform")) perform(e, n, b);
        else if (!strcmp(k, "cob_goback")) lynbuf_puts(b, e->where == IN_FLOW ? "return d;" : e->where == IN_HELPER ? "return R();" : "return;");
        else if (e->where == IN_FLOW || e->where == IN_HELPER) ERR(e, pos, "This works only in an event, for example in onClick={...}");
        else if (!strcmp(k, "cob_prevent")) lynbuf_puts(b, "$e.preventDefault();");
        else if (!strcmp(k, "cob_reload")) lynbuf_puts(b, "location.reload();");
        else if (!strcmp(k, "cob_nav")) { lynbuf_puts(b, "__lyn.navigate(c.s("); expr(e, lyn_obj_get(n, "url"), b); lynbuf_puts(b, "));"); }
        else if (!strcmp(k, "cob_rpc") && *STR(n, "local")) {
            const LynVal *h = lyn_find_prog(e->m, STR(n, "local"), false), *a = lyn_obj_get(n, "args"), *names[32];
            size_t na = LEN(a) < 32 ? LEN(a) : 32;
            bool good = true;
            for (size_t j = 0; j < na; j++) { names[j] = AT(a, j); if (!IS(names[j], "id") && !IS(names[j], "lit")) good = false; }
            if (!good) { ERR(e, pos, "%s runs in the browser and takes fields after USING", STR(n, "local")); continue; }
            call_helper(e, h, names, na, pos, b);
        } else if (!strcmp(k, "cob_rpc")) {
            const LynVal *a = lyn_obj_get(n, "args"), *ty = lyn_obj_get(n, "types"), *g = lyn_obj_get(n, "giving"), *bad = lyn_obj_get(n, "fail");
            e->server = true;
            lynbuf_puts(b, "q=await c.call(");
            js_str(b, STR(n, "wire"));
            lynbuf_puts(b, ",[");
            for (size_t j = 0; j < LEN(a); j++) {
                if (j) lynbuf_putc(b, ',');
                lynbuf_puts(b, "c.arg(");
                expr(e, AT(a, j), b);
                lynbuf_putc(b, ',');
                js_str(b, lyn_as_str(AT(ty, j), ""));
                lynbuf_putc(b, ')');
            }
            lynbuf_appendf(b, "],%d);", bad ? 1 : 0);
            if (bad) lynbuf_puts(b, "if(q.ok){");
            if (g) {
                const LynVal *f = IS(g, "id") ? lyn_field(e->own, STR(g, "name")) : NULL;
                if (!usable(e, f, pos)) continue;
                field_ref(e, f, b);
                if (BOOL(f, "json")) lynbuf_puts(b, "=q.val;");
                else if (!strcmp(STR(f, "type"), "num")) {
                    if (!strcmp(STR(f, "bin"), "native")) lynbuf_appendf(b, "=c.%s(c.nv(q.val),0,0);", !strcmp(STR(f, "native"), "i32") ? "i32" : "i64");
                    else lynbuf_appendf(b, "=c.num(c.nv(q.val),%lld,%lld,%d,0,0);", (long long)INT(f, "digits"), (long long)INT(f, "dec"), BOOL(f, "sgn") ? 1 : 0);
                } else lynbuf_appendf(b, "=c.str(c.s(q.val),%lld);", (long long)INT(f, "size"));
            }
            statements(e, lyn_obj_get(n, "ok"), b);
            if (bad) { lynbuf_puts(b, "}else{"); statements(e, bad, b); lynbuf_putc(b, '}'); }
        }
    }
}

/* ---- the PROCEDURE DIVISION, as far as it follows the state ---- */

static bool branch_taken(const E *e, const LynVal *n, int64_t *which) {
    if (!e->choices || !lyn_obj_has(n, "branch") || BOOL(n, "live")) return false;
    const LynVal *c = choice(e, 'k', INT(n, "branch"));
    *which = c ? lyn_as_int(c, 0) : 0;
    return true;
}

static void flow_cond(E *e, const LynVal *n, size_t s, size_t t, LynBuf *b) {
    if (e->where == IN_FLOW && lyn_obj_has(n, "branch") && !BOOL(n, "live")) { lynbuf_appendf(b, "$p[\"k%lld\"]", (long long)INT(n, "branch")); return; }
    LynVal *c = lyn_condition_at(e->m, e->own, s, t, false);
    if (c) cond(e, c, b); else lynbuf_puts(b, "false");
    lyn_free(c);
}

/* A condition of which the server was asked a part ("asked", see flow_asks in lyn_compiler.c), as far as its answers leave something
 * open; NULL: then it is known, *is. Without answers (all branches) it stays as it is */
static LynVal *decided(const E *e, const LynVal *c, bool *is) {
    const char *op = IS(c, "bin") ? STR(c, "op") : "";
    if (IS(c, "asked") && e->choices) { const LynVal *a = choice(e, 'k', INT(c, "b")); *is = a && lyn_as_int(a, 0); return NULL; }
    if (IS(c, "lit") && lyn_obj_get(c, "val") && lyn_obj_get(c, "val")->type == LYN_BOOL) { *is = lyn_obj_get(c, "val")->u.b; return NULL; }
    if (IS(c, "un") && STR(c, "op")[0] == '!') {
        LynVal *x = decided(e, lyn_obj_get(c, "arg"), is), *n = x ? lyn_clone(c) : NULL;
        if (x) lyn_obj_set(n, "arg", x); else *is = !*is;
        return n;
    }
    if (strcmp(op, "&&") && strcmp(op, "||")) return lyn_clone(c);
    bool and = op[0] == '&', a = false, b = false;
    LynVal *l = decided(e, lyn_obj_get(c, "left"), &a), *r = decided(e, lyn_obj_get(c, "right"), &b);
    if ((!l && a != and) || (!r && b != and)) { *is = !and; lyn_free(l); lyn_free(r); return NULL; }
    if (!l && !r) { *is = and; return NULL; }
    if (!l || !r) return l ? l : r;
    LynVal *n = lyn_clone(c);
    lyn_obj_set(n, "left", l);
    lyn_obj_set(n, "right", r);
    return n;
}

static bool any_asks(const LynVal *list) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *w = lyn_obj_get(n, "whens");
        if (lyn_obj_has(n, "asks") || any_asks(lyn_obj_get(n, "then")) || any_asks(lyn_obj_get(n, "else")) || any_asks(lyn_obj_get(n, "body"))) return true;
        for (size_t j = 0; j < LEN(w); j++) if (any_asks(lyn_obj_get(AT(w, j), "body"))) return true;
    }
    return false;
}

/* true: nothing after it runs. So what stands behind a RETURN that the server takes isn't written, either */
static bool flow(E *e, const LynVal *list, bool all, LynBuf *b) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i);
        const char *k = STR(n, "k");
        size_t s = (size_t)INT(n, "s"), t = (size_t)INT(n, "e");
        bool leaves = lyn_obj_has(n, "branch") || !strcmp(k, "view") || !strcmp(k, "end");
        if (!all && !BOOL(n, "need") && !leaves) continue;
        if (BOOL(n, "bad")) {
            ERR(e, s, !strcmp(k, "call") ? "This CALL follows the state, and the browser can't repeat it. CALL it in an event, for example onClick={CALL \"name\" USING ... RETURNING ...}"
                : "This follows the state, and the browser can't repeat it. Use MOVE, COMPUTE, ADD, STRING, IF, EVALUATE or PERFORM");
            continue;
        }
        int64_t which;
        if (!strcmp(k, "if")) {
            const LynVal *asks = lyn_obj_get(n, "asks");
            bool is = false, known = branch_taken(e, n, &which);
            LynVal *open = asks ? decided(e, AT(asks, 0), &is) : NULL;
            if (known || (asks && !open)) { if (flow(e, lyn_obj_get(n, (known ? which != 0 : is) ? "then" : "else"), all, b)) return true; continue; }
            lynbuf_puts(b, "if(");
            if (open) cond(e, open, b); else flow_cond(e, n, (size_t)INT(n, "cs"), (size_t)INT(n, "ce"), b);
            lyn_free(open);
            lynbuf_puts(b, "){");
            bool ends = flow(e, lyn_obj_get(n, "then"), all, b);
            lynbuf_puts(b, "}else{");
            ends = flow(e, lyn_obj_get(n, "else"), all, b) && ends;
            lynbuf_putc(b, '}');
            if (ends) return true;
        } else if (!strcmp(k, "case")) {
            const LynVal *w = lyn_obj_get(n, "whens");
            if (branch_taken(e, n, &which)) { if (which && flow(e, lyn_obj_get(AT(w, (size_t)which - 1), "body"), all, b)) return true; continue; }
            const LynVal *asks = lyn_obj_get(n, "asks");
            bool first = true, ends = false;
            for (size_t j = 0; j < LEN(w); j++) {
                bool is = false;
                LynVal *open = asks ? decided(e, AT(asks, j), &is) : NULL;
                if (asks && !open && !is) continue;
                if (asks && !open && first) { ends = flow(e, lyn_obj_get(AT(w, j), "body"), all, b); break; }
                lynbuf_puts(b, asks && !open ? "else " : first ? "if(" : "else if(");
                first = false;
                if (asks && !open) { lynbuf_putc(b, '{'); flow(e, lyn_obj_get(AT(w, j), "body"), all, b); lynbuf_putc(b, '}'); break; }
                if (open) { cond(e, open, b); lyn_free(open); }
                else if (e->where == IN_FLOW && lyn_obj_has(n, "branch") && !BOOL(n, "live")) lynbuf_appendf(b, "$p[\"k%lld\"]===%zu", (long long)INT(n, "branch"), j + 1);
                else {
                    LynVal *c = lyn_when_at(e->m, e->own, n, AT(w, j), false);
                    if (c) cond(e, c, b); else lynbuf_puts(b, "false");
                    lyn_free(c);
                }
                lynbuf_puts(b, "){");
                flow(e, lyn_obj_get(AT(w, j), "body"), all, b);
                lynbuf_putc(b, '}');
            }
            if (ends) return true;
        } else if (!strcmp(k, "view")) {
            if (e->where != IN_FLOW) { ERR(e, s, "Markup can't come from here"); continue; }
            char v[16];
            snprintf(v, sizeof(v), "%d", (int)INT(n, "v"));
            lyn_obj_set_bool(e->views, v, true);
            lynbuf_appendf(b, "d.v=%lld;return d;", (long long)INT(n, "v") + 1);
            return true;
        } else if (!strcmp(k, "end")) { lynbuf_puts(b, e->where == IN_HELPER ? "return R();" : e->where == IN_EVENT ? "return;" : "return d;"); return true; }
        else if (!strcmp(k, "run") && !BOOL(n, "loop")) {
            LynVal *q = lyn_node("cob_perform");
            lyn_obj_set_str(q, "name", STR(n, "name"));
            lyn_obj_set_int(q, "pos", (int64_t)s);
            bool ends = perform(e, q, b);
            lyn_free(q);
            if (ends) return true;
        } else if (!strcmp(k, "para")) { if (flow(e, lyn_obj_get(lyn_paragraph(e->own, STR(n, "name")), "body"), all, b)) return true; }
        else if (!strcmp(k, "call")) {
            const LynVal *c = AT(lyn_obj_get(e->own, "calls"), (size_t)INT(n, "c")), *a = lyn_obj_get(c, "args");
            const LynVal *h = BOOL(c, "same") ? lyn_find_prog(e->m, STR(c, "target"), false) : NULL;
            LynVal *ids = lyn_arr();
            const LynVal *names[32];
            size_t na = LEN(a) < 32 ? LEN(a) : 32;
            for (size_t j = 0; j < na; j++) {
                LynVal *id;
                if (strcmp(KIND(AT(a, j)), "text") == 0) { id = lyn_node("lit"); lyn_obj_set_str(id, "val", STR(AT(a, j), "text")); }
                else { id = lyn_node("id"); lyn_obj_set_str(id, "name", STR(AT(a, j), "name")); usable(e, lyn_field(e->own, STR(AT(a, j), "name")), (size_t)INT(AT(a, j), "s")); }
                lyn_arr_push(ids, id);
                names[j] = AT(ids, j);
            }
            if (h && !strcmp(KIND(h), "helper")) call_helper(e, h, names, na, s, b);
            else if (lyn_strcasecmp(STR(c, "name"), "LYN-FMT-MONEY") == 0 && na == 2) {
                const LynVal *f = lyn_field(e->own, STR(names[1], "name"));
                field_ref(e, f, b);
                lynbuf_puts(b, "=c.cents(");
                expr(e, names[0], b);
                lynbuf_puts(b, ");");
            } else ERR(e, s, "CALL \"%s\" works only on the server, and this also runs in the browser", STR(c, "name"));
            lyn_free(ids);
        } else if (!strcmp(k, "go")) ERR(e, s, "GO TO, EXIT PARAGRAPH and NEXT SENTENCE don't work in the browser. Use IF");
        else {
            LynVal *st = lyn_statements_at(e->m, e->own, s, t, false), *loop = AT(st, 0);
            if (!strcmp(k, "loop") && IS(loop, "cob_perform") && any_asks(lyn_obj_get(n, "body"))) lyn_obj_set(loop, "flow", lyn_clone(lyn_obj_get(n, "body")));
            statements(e, st, b);
            lyn_free(st);
        }
    }
    return false;
}

static void helper(E *e, const LynVal *h) {
    const char *name = STR(h, "name");
    if (lyn_obj_has(e->helpers, name)) return;
    lyn_obj_set_str(e->helpers, name, "");
    E in = *e;
    in.own = h;
    in.where = IN_HELPER;
    in.locals = lyn_obj();
    in.stack = lyn_obj();
    const LynVal *using = lyn_obj_get(h, "using"), *fields = lyn_obj_get(h, "fields");
    bool fn = BOOL(h, "isfn");
    LynBuf b, body;
    lynbuf_init(&b);
    lynbuf_init(&body);
    lynbuf_puts(&body, "");
    char js[160];
    snprintf(js, sizeof(js), "%s", name);
    for (char *q = js; *q; q++) if (*q == '-') *q = '_';
    lynbuf_appendf(&b, "function %s_%s(", fn ? "F" : "P", js);
    for (size_t i = 0; i < LEN(using); i++) lynbuf_appendf(&b, "%sa%zu", i ? "," : "", i);
    lynbuf_puts(&b, "){var h_=0");
    for (size_t i = 0; i < fields->u.o.len; i++) {
        const LynVal *f = fields->u.o.entries[i].val;
        const char *t = STR(f, "type");
        int at = -1;
        for (size_t j = 0; j < LEN(using); j++) if (lyn_strcasecmp(lyn_as_str(AT(using, j), ""), STR(f, "name")) == 0) at = (int)j;
        if (!strcmp(t, "cond") || !strcmp(t, "group") || BOOL(f, "occurs")) continue; /* an error where it is used */
        lynbuf_appendf(&b, ",h_%s=", js_name(f));
        if (at >= 0 && !strcmp(t, "num")) {
            if (!strcmp(STR(f, "bin"), "native")) lynbuf_appendf(&b, "c.%s(c.nv(a%d),0,0)", !strcmp(STR(f, "native"), "i32") ? "i32" : "i64", at);
            else lynbuf_appendf(&b, "c.num(c.nv(a%d),%lld,%lld,%d,0,0)", at, (long long)INT(f, "digits"), (long long)INT(f, "dec"), BOOL(f, "sgn") ? 1 : 0);
        } else if (at >= 0) lynbuf_appendf(&b, "c.str(c.s(a%d),%lld)", at, (long long)INT(f, "size"));
        else if (!strcmp(t, "num")) { const LynVal *v = lyn_obj_get(f, "value"); if (v && v->type != LYN_STR) js_lit(&b, v); else lynbuf_puts(&b, "0"); }
        else { const LynVal *v = lyn_obj_get(f, "value"); if (v && v->type == LYN_STR) js_lit(&b, v); else lynbuf_puts(&b, "\"\""); }
    }
    lynbuf_puts(&b, ";function R(){return ");
    if (fn) { const LynVal *r = lyn_field(h, STR(h, "returning")); lynbuf_appendf(&b, "h_%s", r ? js_name(r) : ""); }
    else {
        lynbuf_putc(&b, '[');
        for (size_t i = 0; i < LEN(using); i++) { const LynVal *f = lyn_field(h, lyn_as_str(AT(using, i), "")); lynbuf_appendf(&b, "%sh_%s", i ? "," : "", f ? js_name(f) : ""); }
        lynbuf_putc(&b, ']');
    }
    lynbuf_puts(&b, "}");
    if (LEN(lyn_obj_get(h, "views"))) ERR(e, INT(h, "pos"), "%s has markup, so it can't run inside an event", name);
    flow(&in, lyn_obj_get(h, "flow"), true, &body);
    lynbuf_appendf(&b, "%sreturn R()}\n", body.data);
    e->tmp = in.tmp;
    lyn_obj_set_str(e->helpers, name, b.data);
    lynbuf_free(&b);
    lynbuf_free(&body);
    lyn_free(in.locals);
    lyn_free(in.stack);
}

/* ---- events ---- */

static bool reads(const LynVal *n, const char *name) {
    if (!n) return false;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) if (reads(AT(n, i), name)) return true; return false; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return false;
    if (IS(n, "id")) return lyn_strcasecmp(STR(n, "name"), name) == 0;
    for (size_t i = 0; i < n->u.o.len; i++) if (reads(n->u.o.entries[i].val, name)) return true;
    return false;
}

/* Is the value it had on the server needed, or does the event always set it first? */
static bool starts_with_old(const LynVal *list, const char *name) {
    for (size_t i = 0; i < LEN(list); i++) {
        const LynVal *n = AT(list, i), *t = lyn_obj_get(n, "target");
        if (IS(n, "cob_set") && IS(t, "id") && lyn_strcasecmp(STR(t, "name"), name) == 0) return reads(lyn_obj_get(n, "val"), name);
        if (reads(n, name)) return true;
    }
    return false;
}

static void find_temps(E *e, const LynVal *n) {
    if (!n) return;
    if (n->type == LYN_ARR) { for (size_t i = 0; i < LEN(n); i++) find_temps(e, AT(n, i)); return; }
    if (n->type != LYN_OBJ || IS(n, "lit")) return;
    if (IS(n, "cob_settrue")) {
        const LynVal *f = lyn_field(e->own, STR(lyn_field(e->own, STR(lyn_obj_get(n, "target"), "name")), "parent"));
        if (f && !*STR(f, "kind") && !BOOL(f, "derived")) lyn_obj_set_bool(e->temps, STR(f, "name"), true);
        return;
    }
    static const char *const T[] = {"target", "var", "giving", NULL};
    for (int i = 0; T[i]; i++) {
        const LynVal *x = lyn_obj_get(n, T[i]);
        while (x && (IS(x, "member") || IS(x, "index"))) x = lyn_obj_get(x, "obj");
        const LynVal *f = x && IS(x, "id") ? lyn_field(e->own, STR(x, "name")) : NULL;
        if (f && !*STR(f, "kind") && !BOOL(f, "derived")) lyn_obj_set_bool(e->temps, STR(f, "name"), true);
    }
    if (IS(n, "cob_rpc") && *STR(n, "local")) {
        const LynVal *a = lyn_obj_get(n, "args"), *h = lyn_find_prog(e->m, STR(n, "local"), false);
        for (size_t i = 0; i < LEN(a); i++) {
            const LynVal *f = IS(AT(a, i), "id") ? lyn_field(e->own, STR(AT(a, i), "name")) : NULL;
            if (f && !*STR(f, "kind") && !BOOL(f, "derived") && BOOL(lyn_obj_get(h, "writes"), lyn_as_str(AT(lyn_obj_get(h, "using"), i), ""))) lyn_obj_set_bool(e->temps, STR(f, "name"), true);
        }
    }
    if (IS(n, "cob_perform") && *STR(n, "name") && !lyn_obj_has(e->stack, STR(n, "name"))) {
        const LynVal *body = lyn_obj_get(lyn_paragraph(e->own, STR(n, "name")), "body");
        lyn_obj_set_bool(e->stack, STR(n, "name"), true);
        for (size_t i = 0; i < LEN(body); i++) {
            const LynVal *q = AT(body, i);
            size_t end = (size_t)INT(q, "e");
            if (lyn_obj_has(q, "ce")) end = i + 1 < LEN(body) ? (size_t)INT(AT(body, i + 1), "s") : (size_t)INT(e->own, "body_end");
            if (!end) continue;
            LynVal *st = lyn_statements_at(e->m, e->own, (size_t)INT(q, "s"), end, true);
            find_temps(e, st);
            lyn_free(st);
        }
        lyn_obj_del(e->stack, STR(n, "name"));
    }
    for (size_t i = 0; i < n->u.o.len; i++) find_temps(e, n->u.o.entries[i].val);
}

static void event_fn(E *e, const char *attr, const LynVal *action, LynBuf *b) {
    const LynVal *list = lyn_obj_get(action, "stmts");
    Where was = e->where;
    LynVal *temps = e->temps;
    bool server = e->server, d = e->d;
    e->server = false;
    e->temps = lyn_obj();
    find_temps(e, list);
    e->where = IN_EVENT;
    LynBuf in;
    lynbuf_init(&in);
    lynbuf_puts(&in, "");
    /* Some browsers start a drag only when it carries something */
    if (!strcmp(attr, "onDragStart")) lynbuf_puts(&in, "if($e.dataTransfer&&!$e.dataTransfer.types.length)$e.dataTransfer.setData(\"text/plain\",\" \");");
    for (size_t i = 0; i < e->temps->u.o.len; i++) {
        const LynVal *f = lyn_field(e->own, e->temps->u.o.entries[i].key);
        if (!usable(e, f, (size_t)INT(action, "pos"))) continue;
        lynbuf_appendf(&in, "var t_%s=", js_name(f));
        if (starts_with_old(list, STR(f, "name"))) { all_of(tree_child(e->props, STR(f, "name"))); lynbuf_appendf(&in, "$p.%s;", js_name(f)); }
        else lynbuf_puts(&in, !strcmp(STR(f, "type"), "num") ? "0;" : BOOL(f, "json") ? "null;" : "\"\";");
    }
    statements(e, list, &in);
    lynbuf_appendf(b, "%sfunction($s,$p,$e){%s%s}", e->server ? "async " : "", e->server ? "var q;" : "", in.data);
    lynbuf_free(&in);
    lyn_free(e->temps);
    e->temps = temps;
    e->server = server || e->server;
    e->d = d;
    e->where = was;
}

/* ================= One component ================= */

static const char *event_type(const char *attr, char *out, size_t cap) {
    snprintf(out, cap, "%s", attr + 2);
    for (char *p = out; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    if (!strcmp(out, "doubleclick")) snprintf(out, cap, "dblclick");
    return out;
}

static void value_fn(E *e, const LynVal *n, const char *how, LynBuf *b) {
    LynBuf in;
    lynbuf_init(&in);
    e->d = false;
    if (!strcmp(how, "x") && IS(n, "id") && type_of(e, n) == 'n' && !INT(lyn_field(e->own, STR(n, "name")), "dec")) expr(e, n, &in);
    else if (!strcmp(how, "v")) vnode(e, n, &in);
    else { lynbuf_appendf(&in, "c.%s(", how); expr(e, n, &in); lynbuf_putc(&in, ')'); }
    lynbuf_appendf(b, "function($s,$p){%sreturn %s}", e->d ? "var d=V($s,$p);" : "", in.data);
    lynbuf_free(&in);
}

static void places(E *e, const LynVal *n, LynBuf *texts, LynBuf *attrs, LynBuf *events, LynBuf *blocks) {
    if (!IS(n, "jsx") && !IS(n, "frag")) return;
    const LynVal *as = lyn_obj_get(n, "attrs"), *ch = lyn_obj_get(n, "children");
    if (!allowed(e, as)) return;
    for (size_t i = 0; lyn_obj_has(n, "el") && i < LEN(as); i++) {
        const LynVal *a = AT(as, i), *v = lyn_obj_get(a, "val");
        const char *an = STR(a, "name");
        char ev[64];
        if (!strcmp(an, "permission")) continue;
        if (lyn_is_event(an)) {
            lynbuf_appendf(events, "%s{el:%lld,event:\"%s\",fn:", events->len ? ",\n" : "", (long long)INT(n, "el"), event_type(an, ev, sizeof(ev)));
            event_fn(e, an, v, events);
            lynbuf_putc(events, '}');
        } else if (lyn_follows(e->p, v)) {
            lynbuf_appendf(attrs, "%s{el:%lld,attr:", attrs->len ? ",\n" : "", (long long)INT(n, "el"));
            js_str(attrs, attr_name(an));
            lynbuf_puts(attrs, ",fn:");
            value_fn(e, v, "a", attrs);
            lynbuf_putc(attrs, '}');
        }
    }
    for (size_t i = 0; i < LEN(ch); i++) {
        const LynVal *c = AT(ch, i);
        if (!IS(c, "jsx_expr")) { places(e, c, texts, attrs, events, blocks); continue; }
        if (lyn_obj_has(c, "bid")) {
            lynbuf_appendf(blocks, "%s\"%lld\":", blocks->len ? ",\n" : "", (long long)INT(c, "bid"));
            value_fn(e, lyn_obj_get(c, "expr"), "v", blocks);
            e->blocks = true;
        } else if (lyn_obj_has(c, "tid")) {
            const LynVal *x = lyn_obj_get(c, "expr");
            if (!lyn_follows(e->p, x) && e->choices) continue; /* never changes: the page already has it */
            lynbuf_appendf(texts, "%s\"%lld\":", texts->len ? ",\n" : "", (long long)INT(c, "tid"));
            value_fn(e, x, "x", texts);
        }
    }
}

LynVal *lyn_emit_component(LynModule *m, const LynVal *p, const LynVal *choices, int view, const char *reg_name) {
    E e = {.m = m, .p = p, .own = p, .choices = choices, .state = lyn_obj(), .props = lyn_obj(), .locals = lyn_obj(), .temps = lyn_obj(),
           .helpers = lyn_obj(), .stack = lyn_obj(), .views = lyn_obj(), .where = IN_VIEW};
    const LynVal *views = lyn_obj_get(p, "views"), *fields = lyn_obj_get(p, "fields");
    LynBuf texts, attrs, events, blocks, v, out;
    lynbuf_init(&texts); lynbuf_init(&attrs); lynbuf_init(&events); lynbuf_init(&blocks); lynbuf_init(&v); lynbuf_init(&out);

    bool root = false;
    for (size_t i = 0; i < LEN(views); i++) {
        bool live = BOOL(AT(views, i), "live");
        if (view < 0 ? live : view == 0 || (view == (int)i + 1 && live)) root = true;
        if (!live && (view < 0 || view == (int)i + 1)) places(&e, lyn_obj_get(AT(views, i), "markup"), &texts, &attrs, &events, &blocks);
    }
    /* V($s, $p): what the PROCEDURE DIVISION works out from the state, and which RETURN it comes to */
    LynBuf fl;
    lynbuf_init(&fl);
    lynbuf_puts(&fl, "");
    if (root || e.v) {
        e.where = IN_FLOW;
        flow(&e, lyn_obj_get(p, "flow"), false, &fl);
        e.where = IN_VIEW;
    }
    if (root) {
        e.blocks = true;
        LynBuf rb;
        lynbuf_init(&rb);
        lynbuf_puts(&rb, "\"root\":function($s,$p){var d=V($s,$p);return ");
        for (size_t i = 0; i < LEN(views); i++) {
            char k[16];
            snprintf(k, sizeof(k), "%zu", i);
            if (!lyn_obj_has(e.views, k)) continue;
            lynbuf_appendf(&rb, "d.v===%zu?", i + 1);
            vnode(&e, lyn_obj_get(AT(views, i), "markup"), &rb);
            lynbuf_putc(&rb, ':');
        }
        lynbuf_puts(&rb, "null}");
        lynbuf_appendf(&blocks, "%s%s", blocks.len ? ",\n" : "", rb.data);
        lynbuf_free(&rb);
    }
    if (root || e.v) {
        lynbuf_puts(&v, "function V($s,$p){var d={v:0");
        for (size_t i = 0; i < fields->u.o.len; i++) {
            const LynVal *f = fields->u.o.entries[i].val;
            if (!BOOL(f, "derived")) continue;
            if (!usable(&e, f, (size_t)INT(f, "derived_at"))) continue;
            lynbuf_appendf(&v, ",%s:%s$p[\"@%s\"]%s", js_name(f), BOOL(f, "json") ? "c.copy(" : "", js_name(f), BOOL(f, "json") ? ")" : "");
            char k[200];
            snprintf(k, sizeof(k), "@%s", STR(f, "name"));
            all_of(tree_child(e.props, k));
        }
        lynbuf_appendf(&v, "};%sreturn d}\n", fl.data);
    }
    lynbuf_free(&fl);

    for (size_t i = 0; i < e.state->u.o.len; i++) usable(&e, lyn_field(p, e.state->u.o.entries[i].key), (size_t)INT(lyn_field(p, e.state->u.o.entries[i].key), "pos"));

    LynVal *res = lyn_obj(), *st = lyn_arr();
    bool any = texts.len || attrs.len || events.len || blocks.len;
    if (any) {
        lynbuf_puts(&out, "__lyn.guard("); /* an error in it is told with this name, and doesn't stop the components after it */
        js_str(&out, reg_name);
        lynbuf_puts(&out, ",function(){var c=__cob;\n");
        for (size_t i = 0; i < e.helpers->u.o.len; i++) lynbuf_puts(&out, lyn_as_str(e.helpers->u.o.entries[i].val, ""));
        if (v.data) lynbuf_puts(&out, v.data);
        lynbuf_puts(&out, "__lyn.register(");
        js_str(&out, reg_name);
        lynbuf_appendf(&out, ",{texts:{%s},\nattrs:[%s],\nevents:[%s],\nblocks:{%s}", texts.data ? texts.data : "", attrs.data ? attrs.data : "",
                       events.data ? events.data : "", blocks.data ? blocks.data : "");
        bool first = true;
        for (size_t i = 0; i < e.state->u.o.len; i++) {
            const LynVal *f = lyn_field(p, e.state->u.o.entries[i].key);
            if (strcmp(STR(f, "kind"), "context") != 0) continue;
            lynbuf_puts(&out, first ? ",\ncontext:{" : ",");
            first = false;
            js_str(&out, js_name(f));
            lynbuf_putc(&out, ':');
            js_str(&out, STR(f, "key"));
        }
        if (!first) lynbuf_putc(&out, '}');
        lynbuf_puts(&out, "});});\n");
        for (size_t i = 0; i < e.state->u.o.len; i++) lyn_arr_push(st, lyn_str(e.state->u.o.entries[i].key));
    }
    lyn_obj_set_str(res, "js", out.data ? out.data : "");
    lyn_obj_set(res, "state", st);
    lyn_obj_set(res, "props", any ? lyn_clone(e.props) : lyn_obj());
    lyn_obj_set_bool(res, "needs_blocks", e.blocks);
    lyn_obj_set_bool(res, "needs_context", e.context);
    lyn_obj_set_bool(res, "needs_server", e.server);
    lyn_obj_set_bool(res, "needs_live", e.live);
    lynbuf_free(&texts); lynbuf_free(&attrs); lynbuf_free(&events); lynbuf_free(&blocks); lynbuf_free(&v); lynbuf_free(&out);
    lyn_free(e.state); lyn_free(e.props); lyn_free(e.locals); lyn_free(e.temps); lyn_free(e.helpers); lyn_free(e.stack); lyn_free(e.views);
    return res;
}
