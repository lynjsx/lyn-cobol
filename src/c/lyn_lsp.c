#define _POSIX_C_SOURCE 200809L
#include "lyn_lsp.h"
#include "lyn_compiler.h"
#include "lyn_cobol_abi.h"
#include "lyn_project.h"

#include <ctype.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The app around an open file: names from other files count, so they are read too ---- */

static int hex_of(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }

static char *path_of_uri(const char *uri) {
    if (strncmp(uri, "file://", 7) != 0) return NULL;
    char *out = lyn_strdup(uri + 7), *w = out;
    for (const char *r = out; *r; r++) {
        if (r[0] == '%' && hex_of(r[1]) >= 0 && hex_of(r[2]) >= 0) { *w++ = (char)(hex_of(r[1]) * 16 + hex_of(r[2])); r += 2; }
        else *w++ = *r;
    }
    *w = '\0';
    return out;
}

/* The source folder of the app that the file is in (ui/, or lyn.json's "sources"): the nearest folder above it
 * with a lyn.json */
static char *src_of_app(const char *file) {
    char *dir = lyn_strdup(file), *cut;
    while ((cut = strrchr(dir, '/')) != NULL && cut != dir) {
        *cut = '\0';
        size_t n = strlen(dir) + 12;
        char *p = malloc(n);
        snprintf(p, n, "%s/lyn.json", dir);
        bool here = access(p, F_OK) == 0;
        free(p);
        if (!here) continue;
        LynPaths *pp = malloc(sizeof(LynPaths));
        lyn_paths_resolve(dir, NULL, pp, false);
        char *found = NULL;
        for (size_t i = 0; i < pp->nsources && !found; i++) {
            size_t l = strlen(pp->sources[i]);
            if (strncmp(file, pp->sources[i], l) == 0 && file[l] == '/') found = lyn_strdup(pp->sources[i]);
        }
        free(pp);
        free(dir);
        return found;
    }
    free(dir);
    return NULL;
}

static int64_t utf16_column(const char *text, int64_t line, int64_t col) {
    for (; line > 0 && *text; text++) if (*text == '\n') line--;
    int64_t units = 0;
    for (int64_t i = 0; i < col && text[i] && text[i] != '\n'; i++) {
        unsigned char c = (unsigned char)text[i];
        if ((c & 0xC0) != 0x80) units += c >= 0xF0 ? 2 : 1;
    }
    return units;
}

static LynVal *position(const char *text, int64_t line, int64_t col) {
    LynVal *p = lyn_obj();
    lyn_obj_set_int(p, "line", line);
    lyn_obj_set_int(p, "character", utf16_column(text, line, col));
    return p;
}

static int64_t word_end(const char *text, int64_t line, int64_t col) {
    for (; line > 0 && *text; text++) if (*text == '\n') line--;
    int64_t i = 0;
    while (i < col && text[i] && text[i] != '\n') i++;
    int64_t e = i;
    while (isalnum((unsigned char)text[e]) || (text[e] && strchr("-_@.<", text[e]))) e++;
    return e > i ? e : i + 1;
}

/* The errors, then the warnings, which say of themselves that they are */
static LynVal *said_of(const LynCompileResult *r) {
    LynVal *out = lyn_clone(r->errors);
    for (size_t i = 0; i < lyn_arr_len(r->warnings); i++) {
        LynVal *w = lyn_clone(lyn_arr_get(r->warnings, i));
        lyn_obj_set_int(w, "severity", 2);
        lyn_arr_push(out, w);
    }
    return out;
}

static LynVal *mk_diagnostics_notification(const char *uri, const char *text) {
    char *file = path_of_uri(uri), *src = file ? src_of_app(file) : NULL;
    LynVal *paths = lyn_arr(), *errors = NULL;
    if (src) lyn_source_files(src, paths);
    size_t n = lyn_arr_len(paths), mine = n;
    for (size_t i = 0; i < n; i++) if (strcmp(lyn_as_str(lyn_arr_get(paths, i), ""), file) == 0) mine = i;
    if (src && mine == n) { lyn_arr_push(paths, lyn_str(file)); n++; } /* not saved yet */
    if (src) {
        const char **names = calloc(n, sizeof(char *)), **texts = calloc(n, sizeof(char *));
        for (size_t i = 0; i < n; i++) names[i] = lyn_as_str(lyn_arr_get(paths, i), "");
        texts[mine] = text;
        LynCompileResult **all = lyn_compile_files(names, texts, n);
        errors = said_of(all[mine]);
        for (size_t i = 0; i < n; i++) lyn_compile_free(all[i]);
        free(all); free(names); free(texts);
    } else {
        LynCompileResult *cr = lyn_compile_source(text, file ? file : uri);
        errors = said_of(cr);
        lyn_compile_free(cr);
    }
    LynVal *diags = lyn_arr();
    for (size_t i = 0; i < lyn_arr_len(errors); i++) {
        LynVal *e = lyn_arr_get(errors, i);
        int64_t ln = lyn_obj_get_int(e, "line", 1) - 1, col = lyn_obj_get_int(e, "col", 1) - 1;
        if (ln < 0) ln = 0;
        if (col < 0) col = 0;
        LynVal *d = lyn_obj(), *rng = lyn_obj();
        lyn_obj_set(rng, "start", position(text, ln, col));
        lyn_obj_set(rng, "end", position(text, ln, word_end(text, ln, col)));
        lyn_obj_set(d, "range", rng);
        lyn_obj_set_int(d, "severity", lyn_obj_get_int(e, "severity", 1));
        lyn_obj_set_str(d, "source", "lyn-cobol");
        lyn_obj_set_str(d, "code", lyn_obj_get_str(e, "code", "LYNCB"));
        lyn_obj_set_str(d, "message", lyn_obj_get_str(e, "message", "Syntax error"));
        lyn_arr_push(diags, d);
    }
    lyn_free(errors);
    lyn_free(paths);
    free(src);
    free(file);

    LynVal *notif = lyn_obj();
    lyn_obj_set_str(notif, "jsonrpc", "2.0");
    lyn_obj_set_str(notif, "method", "textDocument/publishDiagnostics");
    LynVal *params = lyn_obj();
    lyn_obj_set_str(params, "uri", uri ? uri : "");
    lyn_obj_set(params, "diagnostics", diags);
    lyn_obj_set(notif, "params", params);
    return notif;
}

LynVal *lyn_lsp_handle_message(const LynVal *msg, LynVal **notification_out) {
    if (notification_out) *notification_out = NULL;
    if (!msg || msg->type != LYN_OBJ) return NULL;
    const char *method = lyn_obj_get_str(msg, "method", "");
    LynVal *id = lyn_obj_get(msg, "id");
    LynVal *params = lyn_obj_get(msg, "params");

    if (strcmp(method, "initialize") == 0) {
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        LynVal *res = lyn_obj();
        LynVal *caps = lyn_obj();
        lyn_obj_set_int(caps, "textDocumentSync", 1);
        lyn_obj_set_bool(caps, "hoverProvider", true);
        LynVal *comp = lyn_obj();
        LynVal *trigs = lyn_arr(); lyn_arr_push(trigs, lyn_str("@")); lyn_arr_push(trigs, lyn_str("."));
        lyn_obj_set(comp, "triggerCharacters", trigs);
        lyn_obj_set(caps, "completionProvider", comp);
        lyn_obj_set(res, "capabilities", caps);
        LynVal *info = lyn_obj();
        lyn_obj_set_str(info, "name", "lyn-cobol-lsp");
        char ver[80];
        lyn_cob_version(ver, sizeof(ver));
        lyn_obj_set_str(info, "version", ver);
        lyn_obj_set(res, "serverInfo", info);
        lyn_obj_set(resp, "result", res);
        return resp;
    }

    if (strcmp(method, "textDocument/didOpen") == 0) {
        LynVal *td = lyn_obj_get(params, "textDocument");
        if (td && notification_out) {
            *notification_out = mk_diagnostics_notification(
                lyn_obj_get_str(td, "uri", ""), lyn_obj_get_str(td, "text", ""));
        }
        return NULL;
    }

    if (strcmp(method, "textDocument/didChange") == 0) {
        LynVal *td = lyn_obj_get(params, "textDocument");
        LynVal *changes = lyn_obj_get(params, "contentChanges");
        if (td && lyn_arr_len(changes) > 0 && notification_out) {
            *notification_out = mk_diagnostics_notification(
                lyn_obj_get_str(td, "uri", ""),
                lyn_obj_get_str(lyn_arr_get(changes, 0), "text", ""));
        }
        return NULL;
    }

    if (strcmp(method, "textDocument/completion") == 0) {
        static const char *const KW[][2] = {
            {"IS STATE", "The browser keeps this field and redraws what follows it"},
            {"IS JSON", "The field holds JSON: WS-ROW.name, WS-ROWS.map(...)"},
            {"IS CONTEXT", "State that components share: IS CONTEXT \"cart\""},
            {"RETURN (", "The markup of a component"},
            {"TOGGLE", "In an event: 0 becomes 1 and 1 becomes 0"},
            {"NAVIGATE", "In an event: go to another page"},
            {"RELOAD", "In an event: get this page from the server again"},
            {"PREVENT-DEFAULT", "In an event: the browser doesn't do what it would do, such as sending the form"},
            {"EVENT-VALUE", "In an event: the value of the field"},
            {"EVENT-ERROR", "After ON EXCEPTION: what the server said"},
            {"@Namespace", "The namespace of this file"},
            {"@Use", "Names from another namespace"},
            {"@Route", "The address of a page"},
            {"@NoLayout", "A page without the layout around it"},
            {"@Public", "Everybody may call this function"},
            {"@Auth", "Only for signed-in users"},
            {"@Permission", "Only for users with this permission"},
            {"@RateLimit", "So many times in so many seconds"},
            {"@Params", "The arguments of a server function and their types"},
            {"@Rpc", "The name under which the browser calls the function"},
            {"@Endpoint", "Answers at an address of its own"},
            {"@Job", "Runs jobs of this type from the queue"},
            {"@Scheduled", "Runs at set times: minute hour day month weekday"},
            {"@Admin", "Shown in the admin console"},
            {"@Init", "Runs once, before the server starts"},
            {"Cobol.amortCalc", "A loan's payment, worked out by LYN-AMORT-CALC"},
            {"Cobol.payrollCalc", "Pay with overtime, worked out by LYN-PAYROLL-CALC"},
            {"Fmt.money", "An amount as text: Fmt.money(WS-PRICE, \"$\")"},
            {NULL, NULL}
        };
        LynVal *items = lyn_arr();
        for (int i = 0; KW[i][0]; i++) {
            LynVal *it = lyn_obj();
            lyn_obj_set_str(it, "label", KW[i][0]);
            lyn_obj_set_int(it, "kind", 14);
            lyn_obj_set_str(it, "detail", KW[i][1]);
            lyn_arr_push(items, it);
        }
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        lyn_obj_set(resp, "result", items);
        return resp;
    }

    if (strcmp(method, "textDocument/hover") == 0) {
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        LynVal *res = lyn_obj();
        LynVal *cnt = lyn_obj();
        lyn_obj_set_str(cnt, "kind", "markdown");
        lyn_obj_set_str(cnt, "value", "**Lyn COBOL (`.lyncb`, `.lcob`)** — Real GnuCOBOL 3.2 + Fine-Grained Reactive Full-Stack Framework");
        lyn_obj_set(res, "contents", cnt);
        lyn_obj_set(resp, "result", res);
        return resp;
    }

    if (strcmp(method, "shutdown") == 0) {
        LynVal *resp = lyn_obj();
        lyn_obj_set_str(resp, "jsonrpc", "2.0");
        lyn_obj_set(resp, "id", lyn_clone(id));
        lyn_obj_set(resp, "result", lyn_null());
        return resp;
    }
    if (!id || !*method) return NULL; /* a notification, or an answer of the editor's */
    LynVal *resp = lyn_obj(), *error = lyn_obj(); /* every question gets an answer: the editor waits for one */
    lyn_obj_set_str(resp, "jsonrpc", "2.0");
    lyn_obj_set(resp, "id", lyn_clone(id));
    lyn_obj_set_int(error, "code", -32601);
    lyn_obj_set_str(error, "message", "lyncb lsp doesn't do this");
    lyn_obj_set(resp, "error", error);
    return resp;
}

static void lsp_send(const LynVal *obj) {
    if (!obj) return;
    char *js = lyn_json_stringify(obj);
    fprintf(stdout, "Content-Length: %zu\r\n\r\n%s", strlen(js), js);
    fflush(stdout);
    free(js);
}

int lyn_lsp_run_stdio(void) {
    char line[512];
    for (;;) {
        size_t content_len = 0;
        while (fgets(line, sizeof(line), stdin)) {
            if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
            if (lyn_strncasecmp(line, "Content-Length:", 15) == 0) {
                content_len = (size_t)strtoull(line + 15, NULL, 10);
            }
        }
        if (feof(stdin) || content_len == 0 || content_len > 10 * 1024 * 1024) break;
        char *body = (char *)malloc(content_len + 1);
        if (fread(body, 1, content_len, stdin) != content_len) { free(body); break; }
        body[content_len] = '\0';
        LynVal *msg = lyn_json_parse(body, NULL, 0);
        free(body);
        if (!msg) continue;
        bool is_exit = strcmp(lyn_obj_get_str(msg, "method", ""), "exit") == 0;
        LynVal *notif = NULL;
        LynVal *resp = lyn_lsp_handle_message(msg, &notif);
        if (resp) { lsp_send(resp); lyn_free(resp); }
        if (notif) { lsp_send(notif); lyn_free(notif); }
        lyn_free(msg);
        if (is_exit) break;
    }
    return 0;
}
