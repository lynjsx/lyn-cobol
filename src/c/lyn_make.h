#ifndef LYN_MAKE_H
#define LYN_MAKE_H

#include "lyn_http.h"
#include "lyn_project.h"

#ifdef __cplusplus
extern "C" {
#endif

/* This program as a command that works from any folder: its plain name when that one on the PATH is this program, else its
 * absolute path, quoted for the shell. Free it. */
char *lyn_command_name(void);
/* Quoted for the shell where it needs that. Free it. */
char *lyn_shell_quote(const char *s);

/* The folder with lyn.json: dir, or the nearest one above it. false with why: there is none */
bool lyn_find_app(const char *dir, char *out, size_t cap, char *why, size_t why_cap);

/* The path of a new migration, <dir>/YYYY_MM_DD_HHMMSS_<what>.sql in UTC: always later than those that are there, so
 * they run in the order in which they were made. false: too long */
bool lyn_migration_path(const char *dir, const char *what, char *out, size_t cap);

/* A new file from runtime/make/; its path in out, or false with why. name: "about", "shop/price-list", "teas/[id]" for a
 * page, "Card" for a component, "create_notes" for a migration. */
bool lyn_make_page(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap);
bool lyn_make_component(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap);
bool lyn_make_migration(const LynPaths *p, const char *name, char *out, size_t cap, char *why, size_t why_cap);

/* A page for a table (lyn_studio_ui.c): what Studio's generator does. b: {model, fields, virtual, auth, public, force};
 * {ok, path, table, route, access: "public"|"auth"|"admin", migration}, or {ok: false, error} */
LynVal *lyn_make_crud(LynApp *app, const LynVal *b);

#ifdef __cplusplus
}
#endif

#endif
