#ifndef LYN_VAL_H
#define LYN_VAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Growable string buffer */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} LynBuf;

void  lynbuf_init(LynBuf *b);
void  lynbuf_init_cap(LynBuf *b, size_t cap);
void  lynbuf_free(LynBuf *b);
void  lynbuf_clear(LynBuf *b);
void  lynbuf_reserve(LynBuf *b, size_t extra);
void  lynbuf_putc(LynBuf *b, char c);
void  lynbuf_append(LynBuf *b, const char *s, size_t len);
void  lynbuf_puts(LynBuf *b, const char *s);
void  lynbuf_appendf(LynBuf *b, const char *fmt, ...);
char *lynbuf_steal(LynBuf *b);

/* Dynamic Value Type */
typedef enum {
    LYN_NULL = 0,
    LYN_BOOL,
    LYN_INT,
    LYN_DOUBLE,
    LYN_STR,
    LYN_ARR,
    LYN_OBJ
} LynType;

typedef struct LynVal LynVal;

typedef struct {
    char   *key;
    LynVal *val;
} LynKV;

struct LynVal {
    LynType type;
    union {
        bool    b;
        int64_t i;
        double  d;
        struct {
            char  *ptr;
            size_t len;
        } s;
        struct {
            LynVal **items;
            size_t   len;
            size_t   cap;
        } a;
        struct {
            LynKV  *entries;
            size_t  len;
            size_t  cap;
            uint32_t *index; /* of more than 16 keys: where each is, so that a big object from outside costs no time */
        } o;
    } u;
};

/* Constructors & Destructor */
LynVal *lyn_null(void);
LynVal *lyn_bool(bool b);
LynVal *lyn_int(int64_t i);
LynVal *lyn_double(double d);
LynVal *lyn_str(const char *s);
LynVal *lyn_strn(const char *s, size_t len);
LynVal *lyn_arr(void);
LynVal *lyn_obj(void);
void    lyn_free(LynVal *v);
LynVal *lyn_clone(const LynVal *v);

/* Introspection & Conversion */
bool        lyn_is_truthy(const LynVal *v);
bool        lyn_equal(const LynVal *a, const LynVal *b);
int64_t     lyn_to_int(const LynVal *v);
double      lyn_to_double(const LynVal *v);
char       *lyn_to_cstr_alloc(const LynVal *v);
const char *lyn_as_str(const LynVal *v, const char *fallback);
int64_t     lyn_as_int(const LynVal *v, int64_t fallback);
double      lyn_as_double(const LynVal *v, double fallback);
bool        lyn_as_bool(const LynVal *v, bool fallback);

/* Array Ops */
void    lyn_arr_push(LynVal *arr, LynVal *item);
size_t  lyn_arr_len(const LynVal *arr);
LynVal *lyn_arr_get(const LynVal *arr, size_t idx);
void    lyn_arr_set(LynVal *arr, size_t idx, LynVal *item);

/* Object Ops */
void    lyn_obj_set(LynVal *obj, const char *key, LynVal *val);
void    lyn_obj_set_str(LynVal *obj, const char *key, const char *s);
void    lyn_obj_set_int(LynVal *obj, const char *key, int64_t i);
void    lyn_obj_set_double(LynVal *obj, const char *key, double d);
void    lyn_obj_set_bool(LynVal *obj, const char *key, bool b);
LynVal *lyn_obj_get(const LynVal *obj, const char *key);
bool    lyn_obj_has(const LynVal *obj, const char *key);
bool    lyn_obj_del(LynVal *obj, const char *key);
const char *lyn_obj_get_str(const LynVal *obj, const char *key, const char *fallback);
int64_t     lyn_obj_get_int(const LynVal *obj, const char *key, int64_t fallback);
double      lyn_obj_get_double(const LynVal *obj, const char *key, double fallback);
bool        lyn_obj_get_bool(const LynVal *obj, const char *key, bool fallback);
void        lyn_obj_merge(LynVal *dst, const LynVal *src);

/* JSON (RFC 8259, H-06 max depth 64, max size 1 MB default) */
#define LYN_JSON_MAX_DEPTH 64
#define LYN_JSON_MAX_SIZE  (1024 * 1024)

LynVal *lyn_json_parse_ex(const char *json, size_t len, size_t max_bytes,
                          int max_depth, char *err_buf, size_t err_cap);
LynVal *lyn_json_parse(const char *json, char *err_buf, size_t err_cap);
void    lyn_json_write(const LynVal *v, LynBuf *out, bool html_safe);
char   *lyn_json_stringify(const LynVal *v);
char   *lyn_json_stringify_safe(const LynVal *v);

/* String & URL utilities */
char *lyn_strdup(const char *s);
char *lyn_strndup(const char *s, size_t n);
int   lyn_strcasecmp(const char *a, const char *b);
int   lyn_strncasecmp(const char *a, const char *b, size_t n);
char *lyn_trim_alloc(const char *s);
char *lyn_url_decode(const char *s, size_t len);
char *lyn_path_decode(const char *s, size_t len);
char *lyn_url_encode(const char *s, size_t len);
LynVal *lyn_parse_query(const char *qs);
LynVal *lyn_parse_cookies(const char *cookie_hdr);
char *lyn_read_file_alloc(const char *path, size_t *out_len);
bool  lyn_write_file_atomic(const char *path, const void *data, size_t len, int mode);
bool  lyn_mkdir_p(const char *dir);

#ifdef __cplusplus
}
#endif

/* make coverage: writes down which lines ran, before a process ends without exit() or may write no file any more */
#ifdef LYN_COVERAGE
void __gcov_dump(void);
#define LYN_COUNTED() __gcov_dump()
#else
#define LYN_COUNTED() ((void)0)
#endif

#endif /* LYN_VAL_H */
