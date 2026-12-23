#ifndef LYN_AUTH_H
#define LYN_AUTH_H

#include "lyn_val.h"
#include "lyn_db.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Environment & H-05 APP_KEY Enforcement */
typedef struct {
    LynVal *vars;
    char   *app_key;
    bool    is_prod;
    bool    unreadable; /* .env is there, but nobody knows what it says: production too, so no app starts */
} LynEnv;

/* A line in the terminal or the server's log: where ("ui/Card.lyncb:12: ", or ""), then what is said, without the app's secrets.
 * What a program, the database or another server says may have any of them in it. env: NULL when it isn't known */
void lyn_log(const LynEnv *env, const char *where, const char *format, ...) __attribute__((format(printf, 3, 4)));
void        lyn_env_init(LynEnv *e, const char *project_dir);
/* The same with the key of development kept in cache_dir ("cache" in lyn.json), not in .lyn-cache */
void        lyn_env_init_in(LynEnv *e, const char *project_dir, const char *cache_dir);
void        lyn_env_free(LynEnv *e);
const char *lyn_env_get(const LynEnv *e, const char *key, const char *fallback);
bool        lyn_env_is_prod(const LynEnv *e);
bool        lyn_env_validate_app_key(const LynEnv *e, char *err_buf, size_t err_cap);
const char *lyn_env_app_key(const LynEnv *e);

/* Signed Cookie Session (HttpOnly, SameSite=Lax, rotation, CSRF) */
typedef struct {
    char   *cookie_name;
    char   *secret;
    bool    secure;
    LynVal *data;
    bool    dirty;
    LynDb  *store;   /* table lyn_sessions; NULL keeps the data in the cookie */
    bool    unread;  /* the visitor has a session, and the table can't be read: this is an empty one in its place */
} LynSession;

bool        lyn_session_ensure_schema(LynDb *db);
void        lyn_session_use_store(LynSession *s, LynDb *db);
/* Signs a user out everywhere */
void        lyn_session_end_all(LynDb *db, const char *user_id);

void        lyn_session_init(LynSession *s, const char *cookie_name, const char *secret, bool secure);
void        lyn_session_free(LynSession *s);
bool        lyn_session_load(LynSession *s, const char *cookie_val);
char       *lyn_session_cookie_header(LynSession *s);
char       *lyn_session_clear_cookie_header(const LynSession *s);
const char *lyn_session_id(LynSession *s);
const char *lyn_session_csrf(LynSession *s);
bool        lyn_session_verify_csrf(LynSession *s, const char *token);
void        lyn_session_regenerate(LynSession *s);
void        lyn_session_set(LynSession *s, const char *key, LynVal *val);
LynVal     *lyn_session_get(const LynSession *s, const char *key);
void        lyn_session_del(LynSession *s, const char *key);
void        lyn_session_clear(LynSession *s);

/* Signed Tokens with typ/aud + FileTokenRevocations (H-17) */
char   *lyn_token_sign(const char *secret, const char *typ, const char *aud,
                       const LynVal *claims, int ttl_seconds);
LynVal *lyn_token_verify(const char *secret, const char *token,
                         const char *expected_typ, const char *expected_aud,
                         const char *revocation_file, char *err_buf, size_t err_cap);
bool    lyn_token_revoke(const char *revocation_file, const char *jti, int64_t exp_ts);
bool    lyn_token_is_revoked(const char *revocation_file, const char *jti);

/* OAuth 2.0 PKCE S256 (H-18) */
typedef struct {
    char *verifier;
    char *challenge;
    char *state;
} LynPkce;

void lyn_pkce_generate(LynPkce *out);
void lyn_pkce_free(LynPkce *p);
bool lyn_pkce_verify_s256(const char *verifier, const char *challenge);

/* Granular RBAC Permission Objects (7-table SQLite + memory fallback, H-13) */
typedef struct {
    LynDb  *db;       /* optional; NULL uses pure in-memory tables */
    LynVal *roles;    /* mem fallback: role -> {desc, allow[], deny[]} */
    LynVal *perms;    /* mem fallback: perm -> {group, desc} */
    LynVal *u_roles;  /* mem fallback: user_id -> [role...] */
    LynVal *u_perms;  /* mem fallback: user_id -> {allow[], deny[]} */
    LynVal *audit;    /* mem fallback: array of audit entries */
} LynPermissions;

LynPermissions *lyn_perms_create(LynDb *db);
void            lyn_perms_free(LynPermissions *p);
bool            lyn_perms_ensure_schema(LynPermissions *p);

bool lyn_perms_define_role(LynPermissions *p, const char *role, const char *desc);
bool lyn_perms_define_perm(LynPermissions *p, const char *perm, const char *group, const char *desc);
bool lyn_perms_grant_role(LynPermissions *p, const char *role, const char *perm);
bool lyn_perms_deny_role(LynPermissions *p, const char *role, const char *perm);
bool lyn_perms_revoke_role_perm(LynPermissions *p, const char *role, const char *perm);
bool lyn_perms_assign_user_role(LynPermissions *p, const char *user_id, const char *role);
bool lyn_perms_unassign_user_role(LynPermissions *p, const char *user_id, const char *role);
bool lyn_perms_grant_user(LynPermissions *p, const char *user_id, const char *perm);
bool lyn_perms_deny_user(LynPermissions *p, const char *user_id, const char *perm);
bool lyn_perms_revoke_user_perm(LynPermissions *p, const char *user_id, const char *perm);

/* Wildcard + OR syntax + Deny Precedence + Effective Access Inspector (H-13) */
bool    lyn_perm_match_pattern(const char *pattern, const char *target);
bool    lyn_perms_can(LynPermissions *p, const char *user_id, const char *expr);
LynVal *lyn_perms_inspect(LynPermissions *p, const char *user_id, const char *expr);
/* The same, counting also role (the users table's role column) as one of the user's roles */
bool    lyn_perms_can_as(LynPermissions *p, const char *user_id, const char *role, const char *expr);
LynVal *lyn_perms_inspect_as(LynPermissions *p, const char *user_id, const char *role, const char *expr);
/* Gives every role without one an id (lyn_roles.rid) */
void    lyn_perms_number_roles(LynDb *db);
LynVal *lyn_perms_user_roles(LynPermissions *p, const char *user_id);
LynVal *lyn_perms_effective_set(LynPermissions *p, const char *user_id);
LynVal *lyn_perms_snapshot(LynPermissions *p);

#ifdef __cplusplus
}
#endif

#endif /* LYN_AUTH_H */
