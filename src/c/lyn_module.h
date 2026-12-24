#ifndef LYN_MODULE_H
#define LYN_MODULE_H

/* What the compiler (lyn_compiler.c) knows about one .lyncb file, and the browser code made from it
 * (lyn_js.c). Programs, fields and statements are LynVal objects; positions count in src.text. */

#include "lyn_parse.h"
#include <stdio.h>

typedef struct { size_t s, e; char *text; int seq; } LynEdit;

struct LynModule {
    LynSrc   src;
    char    *path;
    char    *ns;          /* "" without @Namespace */
    LynVal  *uses;        /* array of names */
    LynVal  *errors;
    LynVal  *warnings;
    LynVal  *progs;       /* array of program objects */
    LynEdit *ed;
    int      ned, cap;
    LynVal  *tail;        /* programs to add at the end: FUNCTION-ID names used in markup */
};
typedef struct LynModule LynModule;

#define STR(o, k)  lyn_obj_get_str((o), (k), "")
#define BOOL(o, k) lyn_obj_get_bool((o), (k), false)
#define INT(o, k)  lyn_obj_get_int((o), (k), 0)
#define KIND(o)    lyn_obj_get_str((o), "kind", "")
#define IS(o, k)   (strcmp(KIND(o), (k)) == 0)
#define LEN(a)     lyn_arr_len(a)
#define AT(a, i)   lyn_arr_get((a), (i))

char   *lyn_upper(const char *s);
LynVal *lyn_field(const LynVal *prog, const char *name);            /* any case; NULL when there is none */
LynVal *lyn_find_prog(const LynModule *m, const char *name, bool function);
bool    lyn_is_event(const char *attr);
const LynVal *lyn_paragraph(const LynVal *prog, const char *name);

/* Expressions: does this follow the state of the component? Has it events? */
bool lyn_follows(const LynVal *prog, const LynVal *node);
bool lyn_has_events(const LynVal *node);
bool lyn_draws(const LynVal *node);                                  /* gives markup or a list of it */

/* The statements of src[s, e) as a list, or NULL; errors are reported unless quiet */
LynVal *lyn_statements_at(const LynModule *m, const LynVal *prog, size_t s, size_t e, bool quiet);
LynVal *lyn_condition_at(const LynModule *m, const LynVal *prog, size_t s, size_t e, bool quiet);
LynVal *lyn_when_at(const LynModule *m, const LynVal *prog, const LynVal *node, const LynVal *when, bool quiet);

/* Browser code of one component. choices: what the server decided (see lyn_compiler.h), NULL = all branches.
 * view: the view drawn; -1 = every view that state can lead to. */
LynVal *lyn_emit_component(LynModule *m, const LynVal *prog, const LynVal *choices, int view, const char *reg_name);

/* A FUNCTION of COBOL in the browser: 's' gives text, 'n' a number, 0 = doesn't work there */
char lyn_browser_function(const char *name);

#endif
