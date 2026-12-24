#ifndef LYN_COMPILER_H
#define LYN_COMPILER_H

#include "lyn_val.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynModule LynModule;

/* One compiled .lyncb file.
 *   ast.components[]  { name, program, annotations, fields, views[], is_reactive, send_state[], send_props[], needs_*, calls{} }
 *   ast.functions[]   { name, wire, program, annotations, params[], kind }
 *   ast.endpoints[]   { method, path, program, annotations }
 *   ast.inits[]       names of the programs that run at the start */
typedef struct {
    LynVal    *ast;
    char      *cobol_src;  /* free-format GnuCOBOL 3.2 */
    LynVal    *line_map;   /* for every line of cobol_src: { file, line } */
    char      *js_src;     /* browser code; "" for a page without interactive parts */
    const char *source;    /* the file itself, with what its COPY statements bring in (mod's) */
    bool       ok;
    LynVal    *errors;     /* array of { file, line, col, code, message } */
    LynVal    *warnings;   /* the same, of what doesn't stop the app: a task whose time can't be read. lyncb check fails on them */
    size_t     parse_errors; /* the first errors[] that came from reading the file, before linking */
    LynModule *mod;
} LynCompileResult;

/* One file alone (tests, editor). Names it doesn't know are no mistake: they can be in another file. */
LynCompileResult *lyn_compile_source(const char *source, const char *filename);
LynCompileResult *lyn_compile_file(const char *filepath);
void              lyn_compile_free(LynCompileResult *res);

/* The files of one app, linked: here an unknown component, function, program or permission is an error.
 * sources[i] may be NULL: then the file is read. */
LynCompileResult **lyn_compile_files(const char *const *paths, const char *const *sources, size_t n);

/* For Studio's component graph: every component (program with markup) of one compiled file, as the compiler
 * parsed and linked it. Gives [{ name (qualified), short, line, kind ("page" or "component"), annotations,
 *   props: [{ name, type, required, default }]  (CALL "LYN-PROP-GET"/"LYN-PROP-INT" USING "name" field),
 *   renders: [{ comp (qualified name, "" when it didn't resolve), tag, props[], line }],
 *   contexts: [{ key, variable, access ("read" or "write"), default }] (IS CONTEXT "key") }] */
LynVal *lyn_component_outline(const LynCompileResult *res);

/* The browser code for what the server drew. choices: { "c3": 1, "p:board.edit": 0, "k1": 2 }, the server's
 * answers to conditions the browser doesn't decide; a branch it didn't take isn't sent. view: which of the
 * component's RETURNs. Gives { js, state[], props{}, needs_blocks, needs_context, needs_server, needs_live }. */
LynVal *lyn_browser_code(const LynCompileResult *res, const char *component, const LynVal *choices, int view, const char *reg_name);

/* The name under which a program is in the compiled app: prefix-namespace-name, at most 31 characters */
void lyn_program_symbol(const char *prefix, const char *ns, const char *name, char *out, size_t cap);

/* cobc: where it is, and running it (argv[0] = lyn_cobc()) without a shell. What it says goes to out. */
const char *lyn_cobc(void);
bool        lyn_run_cobc(char *const argv[], LynBuf *out);
void        lyn_cobc_reads_only(const char *dir); /* cobc and its C compiler read dir, the system's folders and their own (NULL: as this process) */

/* cobc -fsyntax-only on generated source */
bool lyn_verify_cobol_syntax(const char *cobol_src, const char *tmp_dir, char *err_buf, size_t err_cap);

/* Turns "path.cob:12: error: ..." of cobc into errors at the line the programmer wrote */
void lyn_cobc_errors(const char *output, LynCompileResult *const *mods, const char *const *cob_paths, size_t n, LynVal *errors);

#ifdef __cplusplus
}
#endif

#endif /* LYN_COMPILER_H */
