#ifndef LYN_PROJECT_H
#define LYN_PROJECT_H

#include "lyn_http.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* No more lines about old names in this process (a worker that starts again) */
void    lyn_paths_quiet(void);

/* What happens when an app is compiled and before any of its code runs; false (with why): it isn't loaded */
extern bool (*lyn_app_before_load)(const char *root_dir, char *why, size_t cap);
/* Compiles the app in root_dir, opens its database and runs its @Init programs. NULL when something is wrong;
 * *errors_out (free it) says what: array of { code, file, line, message }. */
LynApp *lyn_app_load(const char *root_dir, LynVal **errors_out);
LynApp *lyn_app_broken(const char *root_dir, const LynVal *errors);
/* The page that tells the developer about an error; it reloads when a file changes. Free it */
char *lyn_error_page(const char *title, const char *text);
void    lyn_app_free(LynApp *app);
/* Compiles only, down to the shared library: touches no data of the app */
bool    lyn_app_build(const char *root_dir, LynVal **errors_out);
void    lyn_source_files(const char *dir, LynVal *out_paths); /* every source file below dir, in order */
/* How long the extension of a source file is, with its dot; 0 for another file, and for a name that is only an extension */
size_t  lyn_ext_len(const char *path);
/* LYN_EXT or LYN_EXT_2 for "lyncb" or "lcob", else NULL */
const char *lyn_ext_named(const char *name);
/* Where a generator writes the component name: the file in dir that has it already, with either extension, else a new one
 * with ext. True: it is there. A path that is too long is cut (then it isn't there): compare its length */
bool    lyn_source_target(const char *dir, const char *name, const char *ext, char *out, size_t cap, bool *fits);
/* Studio's component graph of the app in root_dir, from a fresh compile of its sources (cobc doesn't run):
 * { components: [{ id, name, file, line, kind, route, layouts, props, renders, contexts }],
 *   contexts: [{ id, key, kind, default, readers, writers }], problems: [{ file, line, message }] } */
LynVal *lyn_project_graph(const char *root_dir);
/* `lyncb check` without cobc, for Studio's Diagnostics: {files, problems: [{message, file, line, column}],
 * checked: [{file, errors, warnings}]}. build_errors: those of the last start, of which cobc's are added; or NULL */
LynVal *lyn_project_check(const char *root_dir, const LynVal *build_errors);
/* Every source file of the project (absolute paths, sorted) */
LynVal *lyn_project_files(const char *root_dir);
bool    lyn_delete_tree(const char *path);            /* a file, or a folder with what is in it; links aren't followed */
/* Deletes the cache folder, when it is the .lyn-cache in the app. One that lyn.json names elsewhere may hold files of the
 * app: false, and why */
bool    lyn_app_clear(const char *root_dir, char *why, size_t cap);
/* A new app in a folder that is new or empty (but for what a repository starts with). preset: "default", "minimal", "api",
 * "saas", or NULL for the first; ext: "lyncb", "lcob", or NULL for the usual one */
bool    lyn_app_scaffold_new(const char *target_dir, const char *preset, const char *ext, char *err, size_t cap);

/* Main CLI bridge invoked directly by GnuCOBOL cobol/lyn-cli.cob */
int32_t lyn_c_cli_main(int32_t *argc_ptr, char *cmdline, int32_t *cmdlen_ptr);

#ifdef __cplusplus
}
#endif

#endif /* LYN_PROJECT_H */
