#ifndef LYN_DEVTOOLS_H
#define LYN_DEVTOOLS_H

/* What Lyn Studio and the Admin Console share: the pages every Lyn port serves (runtime/ui/, copied from lyn-php,
 * never edited here), what differs in this port (name, version, texts and samples in COBOL), and the checks of
 * Host and Origin (who is at this computer: lyn_visitor.h). docs/studio-api.md in lyn-php is the contract. */

#include "lyn_http.h"
#include "lyn_visitor.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* {name, id, lang, version, fileExt, runtime, runtimeVersion, componentsRepo, keywords} */
LynVal *lyn_port_framework(void);
LynVal *lyn_port_studio_features(void);
LynVal *lyn_port_studio_text(void);
LynVal *lyn_port_admin_features(void);
LynVal *lyn_port_admin_text(void);
/* {sections:[{id, label, icon, keywords, html}]}: the Admin Console's Docs tab */
LynVal *lyn_port_admin_docs(void);

#define LYN_COMPONENTS_REPO "lynjsx/cobol-components"
#define LYN_COMPONENTS_NAMESPACE "App.Components"

/* A shared page (runtime/ui/<file>) with its placeholders filled in one pass: keys[i] becomes vals[i] */
char *lyn_ui_page(const char *file, const char *const *keys, const char *const *vals, size_t n, size_t *len_out);
/* JSON that is safe inside <script>: < > & ' " as \u003C \u003E \u0026 \u0027 \u0022 */
char *lyn_script_json(const LynVal *v);

/* localhost, *.localhost or an IP address */
bool lyn_host_is_local_name(const char *name);
/* Is name in the comma-separated list of env_key (.env or the process environment)? */
bool lyn_host_in_env_list(const LynApp *app, const char *env_key, const char *name);
/* An Origin (other than "null") whose host:port isn't the Host's */
bool lyn_origin_mismatch(const LynVal *req);
/* Annotations as the source writes them: ["@Auth(\"admin\")", "@RateLimit(10, 60)"] */
LynVal *lyn_describe_annotations(const LynVal *anns);

/* Studio's UI & Generator actions (lyn_studio_ui.c), after Studio's guards: ui/catalog, ui/remote, ui/remote/preview,
 * ui/remote/demo, ui/remote/install, ui/add, ui/crud, ui/export, ui/install */
void lyn_studio_ui(LynApp *app, LynReqCtx *rc, const char *action, LynHttpResponse *resp);

/* How the Online Explorer GETs a URL (curl by default; tests set their own): the HTTP status, 0 without an answer */
typedef int (*LynFetcher)(const char *url, LynBuf *out);
void lyn_remote_set_fetcher(LynFetcher f);   /* NULL: curl again */
LynFetcher lyn_remote_fetcher(void);
/* lyncb studio:demo <dir>: the page / of a remote demo, printed by a process of its own; 0, or 3 when it doesn't compile */
int lyn_studio_print_demo(const char *dir);

/* What Studio's profiler keeps of a request, without its secrets (lyn_profiler.c). secrets is a list of the values
 * hidden so far in this request, to hide them again where they come back (the path, SQL, the response). */
bool    lyn_sensitive_key(const char *key);                         /* password, api_key, X-Auth-Token, user_ssn ... */
void    lyn_secrets_remember(LynVal *secrets, const LynVal *value);
void    lyn_secrets_collect(LynVal *secrets, const LynVal *v, const char *key, int depth); /* under sensitive keys */
char   *lyn_secrets_forget(const LynVal *secrets, const char *text);
char   *lyn_redact_text(const LynVal *secrets, const char *text);    /* text that isn't parsed: forms, URLs, cut JSON */
LynVal *lyn_sanitize(const LynVal *v, int depth);                   /* sensitive keys hidden, long values cut */
LynVal *lyn_profile_body(LynVal *secrets, const LynApp *app, const LynVal *req); /* server function arguments by name */
LynVal *lyn_profile_preview(const LynVal *secrets, const char *body, size_t len, const char *ctype);
LynVal *lyn_profile_headers(const LynVal *secrets, const LynVal *headers);
LynVal *lyn_profile_query(const LynVal *secrets, const LynVal *query); /* {sql, bindings} */

/* The table of the app's accounts: lyn.json's auth.table, else "users" when there is one; false when none */
bool lyn_accounts_table(const LynApp *app, char out[97]);
/* Up to limit accounts, without secrets; [] without a table */
LynVal *lyn_accounts_list(const LynApp *app, int limit);

/* The Admin Console's Access Control (lyn_admin_rbac.c) */
LynVal *lyn_rbac_permissions(LynApp *app);                      /* [{key, label, category, description, sources, isCustom}] */
LynVal *lyn_rbac_save_permission(LynDb *db, const LynVal *body, char *err, size_t cap);
bool    lyn_rbac_delete_permission(LynDb *db, const char *key);
LynVal *lyn_rbac_roles(LynDb *db);                              /* [{id, slug, name, description, permissions, ...}] */
LynVal *lyn_rbac_role(LynDb *db, int64_t id);
LynVal *lyn_rbac_save_role(LynDb *db, const LynVal *body, char *err, size_t cap);
bool    lyn_rbac_delete_role(LynDb *db, int64_t id);
LynVal *lyn_rbac_groups(LynDb *db);                             /* [{id, slug, name, description, roleIds, memberIds, ...}] */
LynVal *lyn_rbac_group(LynDb *db, int64_t id);
LynVal *lyn_rbac_save_group(LynDb *db, const LynVal *body, char *err, size_t cap);
bool    lyn_rbac_delete_group(LynDb *db, int64_t id);
LynVal *lyn_rbac_effective(LynDb *db, const char *uid, const char *role);
LynVal *lyn_rbac_users(const LynApp *app);                      /* [{id, name, email, role}] */
LynVal *lyn_rbac_inspect(LynApp *app, const char *uid, const char *check); /* NULL: no user has the id */
bool    lyn_rbac_matches(const char *grant, const char *needed);

#ifdef __cplusplus
}
#endif

#endif /* LYN_DEVTOOLS_H */
