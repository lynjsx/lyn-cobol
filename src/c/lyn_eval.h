#ifndef LYN_EVAL_H
#define LYN_EVAL_H

#include "lyn_val.h"
#include "lyn_html.h"
#include "lyn_db.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_compiler.h"
#include <limits.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char *name;
    void *fn;
} LynCobSym;

/* Where the parts of a project are (docs/project-structure.md): every path is absolute. From lyn.json's keys,
 * with the standard defaults (ui/pages, ui/components, public, .lyn-cache, database/migrations) and the old
 * layout (src/, data/) still read. */
#define LYN_MAX_SOURCES 8
typedef struct {
    char   root[4096];
    char   sources[LYN_MAX_SOURCES][4096];
    size_t nsources;
    char   pages[4096];        /* "" when lyn.json says "pages": false */
    char   components[4096];
    char   public_dir[4096];
    char   cache[4096];
    char   migrations[4096];
    char   database[4096];     /* "" for an in-memory database */
    char   ext[16];            /* of the source files that generators write: ".lyncb" or ".lcob" */
    char   storage[4096];      /* uploaded files (lyn_disk) */
    char   file_cache[4096];   /* CACHE_DRIVER=file */
    char   mail_log[4096];     /* MAIL_DRIVER=log */
    char   navigation[8];
    int    port;
} LynPaths;

/* Fills p for the project in root (config: its lyn.json, or NULL to read it). notices: print, once, a line for
 * each old key or folder that is still in use. */
void    lyn_paths_resolve(const char *root, const LynVal *config, LynPaths *p, bool notices);
/* What is wrong in lyn.json, key by key: [{key, message: "\"pages\" is a folder path, or false for none"}]. Such a key is
 * as if it weren't there; the rest of the file counts */
LynVal *lyn_config_problems(const LynVal *config);
bool    lyn_cookie_name_ok(const char *name); /* letters, digits, - _ . */
/* A path below the project as the project shows it: "ui/pages/Index.lyncb" */
const char *lyn_paths_rel(const LynPaths *p, const char *abs_path);

/* Shared application runtime (lives across requests for a loaded project) */
typedef struct {
    char           *root_dir;
    LynVal         *config;       /* parsed lyn.json */
    LynPaths       *paths;        /* where pages, components, public files, migrations ... are */
    LynVal         *last_compile; /* {durationMs, compiledFiles, totalFiles, time, timestamp} for Studio */
    LynEnv          env;
    LynDb          *db;
    bool            db_ready;     /* it could be read, and has Lyn's tables */
    bool            setting_up;
    unsigned        db_seen;      /* the connection, and the file, that it was got ready for */
    int64_t         db_ino;
    LynPermissions *perms;
    LynRateLimiter  rl;
    LynCache        cache;
    LynDisk         disk;
    LynMailer       mailer;
    LynLive         live;
    LynQueue        queue;
    LynSchedule     schedule;
    LynLife        *life;         /* what the worker of `serve` tells its parent, or NULL */
    LynReplayCache  replay;
    bool            keeps_activity; /* lyn_activity_keep: this process is one of lyncb's own commands */

    /* Compiled native GnuCOBOL shared library bundle */
    void           *cobol_dl;
    LynCobSym      *cobol_syms;
    size_t          cobol_sym_count;

    /* Compiled registries */
    LynVal         *components;   /* CompName -> component AST node */
    LynVal         *comp_js;      /* CompName -> its browser code with every branch (only interactive ones) */
    LynCompileResult **files;     /* what the compiler knows, for the code of one visitor's page */
    size_t          file_count;
    LynVal         *code_cache;   /* component, RETURN and answers of the server -> browser code (under the COBOL lock) */
    LynVal         *functions;    /* fnName -> function AST node */
    LynVal         *rpc;          /* name on the wire -> fnName: what browser code calls, nothing else */
    LynVal         *jobs;         /* type of a job -> fnName, from @Job */
    LynVal         *routes;       /* array of { path, component, file } */
    LynVal         *endpoints;    /* array of { method, path, ast, file } */
    LynVal         *admin_items;  /* auto-discovered @Admin functions/endpoints */
    LynVal         *services;     /* auto-discovered @Service mesh endpoints */
    char           *layout_comp;  /* e.g. "Layout" if present */
    char           *notfound_comp;/* e.g. "NotFound" if present */
    char           *error_page;   /* development: the app doesn't compile, every page says why to the developer */
    char           *error_text;   /* the same for who asks for JSON */
    LynVal         *build_errors; /* the same for Studio's Diagnostics, else NULL */
    char            code_version[17]; /* hash of the sources, lyn.json and .env: another one tells open pages to load again */
    LynVal         *profiler_reqs;/* recent request timings for Studio */
    pthread_mutex_t mu;
} LynApp;

void *lyn_app_find_cobol_fn(const LynApp *app, const char *prog_id);
/* Where a line of a generated .cob file comes from: { file, line } of the app; NULL for a file that isn't generated */
const LynVal *lyn_app_source_line(const LynApp *app, const char *cob, int64_t line);

/* Per-request execution context */
typedef struct {
    LynApp     *app;
    LynPage     page;
    LynSession  session;
    LynContext  ctx;
    LynVal     *req;          /* { method, path, query, params, headers, cookies, body, raw_body, files, ip } */
    LynVal     *user;         /* current authenticated user object or NULL */
    int         island_seq;
    bool        needs_lyn;
    bool        needs_blocks;
    bool        needs_context;
    bool        needs_server;
    bool        needs_live;
    LynVal     *used_comps;   /* name -> browser code, of the interactive parts in this response */
    int64_t     live_from;    /* the number of the last live event before any program of this request read a value */
    int         depth;        /* components in components */
    bool        too_deep;
    bool        dev;          /* this page reloads itself when the source changes */
    bool        inline_js;    /* the runtime's scripts stand in the page itself (Studio's demos: a frame without an address) */
    bool        unknown;      /* there is a session, and the database that knows whose can't be read */
    bool        no_db;        /* a program needed the database, and it can't be read: the answer is an error, whatever the program made of it */
    bool        threw;        /* a component stopped with CALL "LYN-RPC-THROW": the page is without it */
    char        threw_at[4096 + 32]; /* "ui/Card.lyncb:12: ", where a program said so last, for the terminal */
    int         retry_after;  /* seconds, after lyn_guard said 429 */
    LynVal     *route_info;   /* for Studio's profiler: {kind, pattern, handler, params} of what answered */
} LynReqCtx;

void    lyn_app_database(LynApp *app);
void    lyn_req_init(LynReqCtx *rc, LynApp *app, LynVal *req_obj);
void    lyn_req_free(LynReqCtx *rc);
/* What everybody is told then; the reason is in the server's log and in Studio */
#define LYN_NO_DATABASE "The database can't be read"

/* Evaluate a registered function (supports RPC arg type checking H-24) */
LynVal *lyn_eval_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          bool is_rpc, int *http_status_out, char *err_buf, size_t err_cap);

/* Who calls a function: a browser (/_lyn/rpc), the admin console, or the app's own server code */
enum { LYN_CALL_BROWSER = 1, LYN_CALL_ADMIN, LYN_CALL_SERVER };
LynVal *lyn_call_function(LynReqCtx *rc, const char *fn_name, const LynVal *args,
                          int from, int *http_status_out, char *err_buf, size_t err_cap);

/* The arguments in @Params order (params: [{name, type}]) from {name: value}; form text becomes the declared type,
 * a missing value the type's empty one. NULL with the name of the value that can't be made that type. */
LynVal *lyn_args_from_object(const LynVal *params, const LynVal *args, char *bad, size_t cap);

/* Evaluate an endpoint; NULL with *status and err when its program threw */
LynVal *lyn_eval_endpoint(LynReqCtx *rc, const LynVal *ep_ast, int *status, char *err, size_t cap);

/* Runs the program of a claimed job; NULL with err when it threw */
LynVal *lyn_run_job(LynReqCtx *rc, const LynVal *job, int *status, char *err, size_t cap);

/* @RateLimit, @Auth and @Permission of a page, endpoint or function: 0 or the status to answer */
int     lyn_guard(LynReqCtx *rc, const LynVal *annotations, const char *what, char *err, size_t cap);
bool    lyn_req_can(LynReqCtx *rc, const char *perm);

/* user needs an "id"; false when there is none or the account isn't in the users table */
bool    lyn_req_login(LynReqCtx *rc, const LynVal *user);
void    lyn_req_logout(LynReqCtx *rc);

/* The Admin Console's quick sign-in, which asks for no password: is it there at all? In development, while nothing else
 * decides who gets in (no LYN_ADMIN_PASSWORD or its hash, no LYN_ADMIN_TOKEN, no ability in lyn.json). lyn_req_login_quick
 * signs in as an account without asking; the session works only for the developer at this computer, and only as long as
 * this is so. */
bool    lyn_quick_possible(const LynApp *app);
bool    lyn_req_login_quick(LynReqCtx *rc, const LynVal *account);

/* Changes when a file of public/ does (free it) */
char   *lyn_app_css_version(const LynApp *app);

/* Render a component to HTML string (also populates rc->page, rc->needs_*, rc->used_comps). One whose @Auth,
 * @Permission or @RateLimit says no gives "". lyn_render_page: the caller has asked the guards already. */
char   *lyn_render_component(LynReqCtx *rc, const char *comp_name, const LynVal *props, const char *children_html);
char   *lyn_render_page(LynReqCtx *rc, const char *comp_name, const LynVal *props, const char *children_html);

/* Wrap inner HTML in full <!DOCTYPE html> document with 0-byte JS on static pages! */
char   *lyn_render_document(LynReqCtx *rc, const char *body_html);
/* The browser runtime's files that the page uses, or with rc->dev all of them */
void    lyn_render_scripts(const LynReqCtx *rc, LynBuf *b);

#ifdef __cplusplus
}
#endif

#endif /* LYN_EVAL_H */
