#define _POSIX_C_SOURCE 200809L
#include "lyn_html.h"
#include "lyn_cobol_abi.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

void lyn_html_escape_into(const char *s, size_t len, LynBuf *out) {
    if (!s || len == 0) return;
    if (!lyn_html_needs_escape(s, len)) {
        lynbuf_append(out, s, len);
        return;
    }
    for (size_t i = 0; i < len; i++) {
        switch (s[i]) {
            case '&':  lynbuf_puts(out, "&amp;"); break;
            case '<':  lynbuf_puts(out, "&lt;"); break;
            case '>':  lynbuf_puts(out, "&gt;"); break;
            case '"':  lynbuf_puts(out, "&quot;"); break;
            case '\'': lynbuf_puts(out, "&#39;"); break;
            default:   lynbuf_putc(out, s[i]); break;
        }
    }
}

char *lyn_html_escape(const char *s) {
    if (!s) return lyn_strdup("");
    LynBuf b;
    lynbuf_init(&b);
    lyn_html_escape_into(s, strlen(s), &b);
    return lynbuf_steal(&b);
}

bool lyn_is_void_element(const char *tag) {
    static const char *const VOIDS[] = {
        "area","base","br","col","embed","hr","img","input",
        "link","meta","param","source","track","wbr",NULL
    };
    if (!tag) return false;
    for (int i = 0; VOIDS[i]; i++) {
        if (lyn_strcasecmp(tag, VOIDS[i]) == 0) return true;
    }
    return false;
}

bool lyn_url_is_safe(const char *url) {
    if (!url) return true;
    /* Strip control chars and leading whitespace before protocol check (H-02) */
    char clean[512];
    size_t cl = 0;
    bool leading = true;
    for (size_t i = 0; url[i] && cl < sizeof(clean) - 1; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x20 || c == 0x7f) continue;
        if (leading && isspace(c)) continue;
        leading = false;
        clean[cl++] = (char)tolower(c);
    }
    clean[cl] = '\0';
    if (cl == 0) return true;
    if (clean[0] == '/' || clean[0] == '#' || clean[0] == '?') return true;
    /* Find colon before first slash/query/hash */
    const char *colon = NULL;
    for (size_t i = 0; i < cl; i++) {
        if (clean[i] == ':') { colon = clean + i; break; }
        if (clean[i] == '/' || clean[i] == '?' || clean[i] == '#') break;
    }
    if (!colon) return true; /* relative URL */
    size_t scheme_len = (size_t)(colon - clean);
    if ((scheme_len == 4 && memcmp(clean, "http", 4) == 0) ||
        (scheme_len == 5 && memcmp(clean, "https", 5) == 0) ||
        (scheme_len == 6 && memcmp(clean, "mailto", 6) == 0) ||
        (scheme_len == 3 && memcmp(clean, "tel", 3) == 0)) {
        return true;
    }
    /* Allow only safe raster data:image/(png|jpeg|gif|webp);base64, */
    if (scheme_len == 4 && memcmp(clean, "data", 4) == 0) {
        if (strncmp(clean, "data:image/png;base64,", 22) == 0 ||
            strncmp(clean, "data:image/jpeg;base64,", 23) == 0 ||
            strncmp(clean, "data:image/gif;base64,", 22) == 0 ||
            strncmp(clean, "data:image/webp;base64,", 23) == 0) {
            return true;
        }
        return false;
    }
    /* Block javascript:, vbscript:, data:text/html, file:, etc. */
    return false;
}

char *lyn_safe_url(const char *url) {
    if (!url || !*url) return lyn_strdup("");
    if (lyn_url_is_safe(url)) return lyn_strdup(url);
    return lyn_strdup("#");
}

/* ---------------- LynPage ---------------- */

void lyn_page_init(LynPage *p) {
    memset(p, 0, sizeof(*p));
    p->head_tags   = lyn_arr();
    p->stylesheets = lyn_arr();
    p->scripts     = lyn_arr();
    p->headers     = lyn_obj();
    p->set_cookies = lyn_arr();
    p->status      = 200;
}

void lyn_page_free(LynPage *p) {
    if (!p) return;
    free(p->title);
    lyn_free(p->head_tags);
    lyn_free(p->stylesheets);
    lyn_free(p->scripts);
    lyn_free(p->headers);
    lyn_free(p->set_cookies);
    free(p->redirect_url);
    free(p->raw_body);
    free(p->raw_ctype);
    memset(p, 0, sizeof(*p));
}

void lyn_page_set_title(LynPage *p, const char *title) {
    free(p->title);
    p->title = lyn_strdup(title ? title : "");
}

void lyn_page_add_stylesheet(LynPage *p, const char *href) {
    if (!href || !*href) return;
    for (size_t i = 0; i < lyn_arr_len(p->stylesheets); i++) {
        if (strcmp(lyn_as_str(lyn_arr_get(p->stylesheets, i), ""), href) == 0) return;
    }
    lyn_arr_push(p->stylesheets, lyn_str(href));
}

void lyn_page_add_script(LynPage *p, const char *src) {
    if (!src || !*src) return;
    for (size_t i = 0; i < lyn_arr_len(p->scripts); i++) {
        if (strcmp(lyn_as_str(lyn_arr_get(p->scripts, i), ""), src) == 0) return;
    }
    lyn_arr_push(p->scripts, lyn_str(src));
}

void lyn_page_add_head(LynPage *p, const char *html) {
    if (!html || !*html) return;
    lyn_arr_push(p->head_tags, lyn_str(html));
}

bool lyn_page_set_header(LynPage *p, const char *name, const char *value) {
    if (!name || !value) return false;
    /* H-08: Reject CR/LF/NUL in names and values */
    if (lyn_has_crlf(name, strlen(name)) || lyn_has_crlf(value, strlen(value))) {
        return false;
    }
    lyn_obj_set_str(p->headers, name, value);
    return true;
}

void lyn_page_add_cookie(LynPage *p, const char *set_cookie_hdr) {
    if (!set_cookie_hdr) return;
    if (lyn_has_crlf(set_cookie_hdr, strlen(set_cookie_hdr))) return;
    lyn_arr_push(p->set_cookies, lyn_str(set_cookie_hdr));
}

bool lyn_page_redirect(LynPage *p, const char *url, int status, bool allow_external) {
    if (!url || !*url) return false;
    /* H-08 + H-09: only an address of this app, without line breaks */
    if (!lyn_redirect_is_safe(url, strlen(url), allow_external ? 1 : 0)) {
        return false;
    }
    /* A header has ASCII alone: /č goes out as /%C4%8D, so that nobody on the way reads other characters in it */
    LynBuf b;
    lynbuf_init(&b);
    for (const char *c = url; *c; c++) {
        if ((unsigned char)*c >= 0x80 || *c == ' ') lynbuf_appendf(&b, "%%%02X", (unsigned char)*c);
        else lynbuf_putc(&b, *c);
    }
    free(p->redirect_url);
    p->redirect_url = lynbuf_steal(&b);
    p->status = (status >= 300 && status < 400) ? status : 302;
    return true;
}

void lyn_page_not_found(LynPage *p) {
    p->not_found = true;
    p->status = 404;
}

void lyn_page_set_raw(LynPage *p, int status, const char *ctype, const void *body, size_t len) {
    free(p->raw_body);
    free(p->raw_ctype);
    p->raw_body = (char *)malloc(len + 1);
    if (body && len) memcpy(p->raw_body, body, len);
    p->raw_body[len] = '\0';
    p->raw_body_len = len;
    p->raw_ctype = lyn_strdup(ctype ? ctype : "application/octet-stream");
    p->status = status;
    p->is_raw = true;
}

/* ---------------- LynContext (H-22) ---------------- */

void lyn_ctx_init(LynContext *c) {
    c->values   = lyn_obj();
    c->policies = lyn_obj();
}

void lyn_ctx_free(LynContext *c) {
    lyn_free(c->values);
    lyn_free(c->policies);
    c->values = c->policies = NULL;
}

void lyn_ctx_set(LynContext *c, const char *key, LynVal *val, LynCtxPolicy policy) {
    lyn_obj_set(c->values, key, val ? val : lyn_null());
    lyn_obj_set_int(c->policies, key, (int64_t)policy);
}

LynVal *lyn_ctx_get(const LynContext *c, const char *key) {
    return lyn_obj_get(c->values, key);
}

LynCtxPolicy lyn_ctx_policy(const LynContext *c, const char *key) {
    if (!lyn_obj_has(c->policies, key)) return LYN_CTX_SAFE;
    return (LynCtxPolicy)lyn_obj_get_int(c->policies, key, LYN_CTX_SAFE);
}

bool lyn_ctx_client_writable(const LynContext *c, const char *key) {
    /* H-22: Only LYN_CTX_SAFE keys may be mutated directly by untrusted client context updates */
    return lyn_ctx_policy(c, key) == LYN_CTX_SAFE;
}
