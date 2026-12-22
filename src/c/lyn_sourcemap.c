#include "lyn_sourcemap.h"
#include "lyn_val.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *lyn_map_strip(const char *js) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_puts(&b, "");
    while (*js) {
        size_t n = strcspn(js, "\x01");
        lynbuf_append(&b, js, n);
        js += n;
        if (*js) { js += strcspn(js, "\x02"); if (*js) js++; }
    }
    return lynbuf_steal(&b);
}

static void vlq(LynBuf *b, long n) {
    unsigned long v = n < 0 ? ((unsigned long)-n << 1) | 1 : (unsigned long)n << 1;
    do { unsigned d = v & 31; v >>= 5; lynbuf_putc(b, B64[v ? d | 32 : d]); } while (v);
}

static void base64(LynBuf *b, const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n; i += 3) {
        unsigned long v = (unsigned long)s[i] << 16 | (i + 1 < n ? (unsigned long)s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        for (int k = 0; k < 4; k++) lynbuf_putc(b, i + (size_t)k > n ? '=' : B64[v >> (18 - 6 * k) & 63]);
    }
}

static void url_path(LynBuf *b, const char *s) { /* also safe in a comment, in JSON and inside <script> */
    for (; *s; s++) {
        if (isalnum((unsigned char)*s) || strchr("/-._~", *s)) lynbuf_putc(b, *s);
        else lynbuf_appendf(b, "%%%02X", (unsigned char)*s);
    }
}

/* line and column from 0; a column is a UTF-16 unit, as browsers count */
static void place(const char *text, size_t at, long *line, long *col) {
    *line = *col = 0;
    for (size_t i = 0; i < at && text[i]; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n') { ++*line; *col = 0; }
        else if ((c & 0xC0) != 0x80) *col += c >= 0xF0 ? 2 : 1;
    }
}

char *lyn_map_debug(const char *js, const char *path, const char *text, const char *name) {
    LynBuf out, map, url;
    lynbuf_init(&out); lynbuf_init(&map); lynbuf_init(&url);
    url_path(&url, path);
    lynbuf_appendf(&map, "{\"version\":3,\"sources\":[\"file://%s%s\"],\"names\":[],\"mappings\":\"", *path == '/' ? "" : "/", url.data ? url.data : "");
    long was_line = 0, was_col = 0;
    for (; *js; js++) {
        if (*js != '\x01') { lynbuf_putc(&out, *js); if (*js == '\n') lynbuf_putc(&map, ';'); continue; }
        if (out.len && out.data[out.len - 1] != '\n') { lynbuf_putc(&out, '\n'); lynbuf_putc(&map, ';'); }
        bool from = isdigit((unsigned char)*++js) != 0;
        if (from) {
            long line, col;
            place(text, strtoul(js, NULL, 10), &line, &col);
            lynbuf_puts(&map, "AA");
            vlq(&map, line - was_line); vlq(&map, col - was_col);
            was_line = line; was_col = col;
        }
        while (*js && *js != '\x02') js++;
        if (!*js) break;
    }
    lynbuf_puts(&map, "\"}");
    lynbuf_appendf(&out, "%s//# sourceURL=lyn://%s%s.", out.len && out.data[out.len - 1] != '\n' ? "\n" : "", *path == '/' ? "" : "/", url.data ? url.data : "");
    url_path(&out, name);
    lynbuf_puts(&out, ".js\n//# sourceMappingURL=data:application/json;base64,");
    base64(&out, (const unsigned char *)map.data, map.len);
    lynbuf_putc(&out, '\n');
    lynbuf_free(&map); lynbuf_free(&url);
    return lynbuf_steal(&out);
}
