#ifndef LYN_HTML_H
#define LYN_HTML_H

#include "lyn_val.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* HTML Escaping & URL Safety (H-02) */
void  lyn_html_escape_into(const char *s, size_t len, LynBuf *out);
char *lyn_html_escape(const char *s);
bool  lyn_is_void_element(const char *tag);
bool  lyn_url_is_safe(const char *url);
char *lyn_safe_url(const char *url);

/* Page Metadata & Response Control (H-08, H-09) */
typedef struct {
    char   *title;
    LynVal *head_tags;     /* array of raw head HTML strings */
    LynVal *stylesheets;   /* array of href strings */
    LynVal *scripts;       /* array of src strings */
    LynVal *headers;       /* object of header -> value */
    LynVal *set_cookies;   /* array of Set-Cookie header values */
    int     status;
    char   *redirect_url;
    bool    not_found;
    char   *raw_body;
    size_t  raw_body_len;
    char   *raw_ctype;
    bool    is_raw;
} LynPage;

void lyn_page_init(LynPage *p);
void lyn_page_free(LynPage *p);
void lyn_page_set_title(LynPage *p, const char *title);
void lyn_page_add_stylesheet(LynPage *p, const char *href);
void lyn_page_add_script(LynPage *p, const char *src);
void lyn_page_add_head(LynPage *p, const char *html);
bool lyn_page_set_header(LynPage *p, const char *name, const char *value);
void lyn_page_add_cookie(LynPage *p, const char *set_cookie_hdr);
bool lyn_page_redirect(LynPage *p, const char *url, int status, bool allow_external);
void lyn_page_not_found(LynPage *p);
void lyn_page_set_raw(LynPage *p, int status, const char *ctype, const void *body, size_t len);

/* Context Policies (H-22) */
typedef enum {
    LYN_CTX_SAFE = 0,
    LYN_CTX_SESSION,
    LYN_CTX_EXPLICIT
} LynCtxPolicy;

typedef struct {
    LynVal *values;   /* key -> LynVal */
    LynVal *policies; /* key -> int (LynCtxPolicy) */
} LynContext;

void          lyn_ctx_init(LynContext *c);
void          lyn_ctx_free(LynContext *c);
void          lyn_ctx_set(LynContext *c, const char *key, LynVal *val, LynCtxPolicy policy);
LynVal       *lyn_ctx_get(const LynContext *c, const char *key);
LynCtxPolicy  lyn_ctx_policy(const LynContext *c, const char *key);
bool          lyn_ctx_client_writable(const LynContext *c, const char *key);

#ifdef __cplusplus
}
#endif

#endif /* LYN_HTML_H */
