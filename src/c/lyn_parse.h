#ifndef LYN_PARSE_H
#define LYN_PARSE_H

#include "lyn_val.h"
#include <stdbool.h>
#include <stddef.h>

/* The source of one file after COPY, with where every line came from */
typedef struct {
    char       *text;
    size_t      len;
    const char *filename;
    int         nlines;
    size_t     *line_at;    /* offset of each line */
    int        *line_no;    /* its number in the file it came from */
    char      **line_file;  /* that file */
    LynVal     *errors;     /* array of { line, col, code, message, file } */
} LynSrc;

bool lyn_src_init(LynSrc *s, const char *source, const char *filename, LynVal *errors);
void lyn_src_free(LynSrc *s);
int  lyn_src_line(const LynSrc *s, size_t pos); /* index into line_at */
void lyn_src_error(const LynSrc *s, size_t pos, const char *code, const char *fmt, ...);

/* Reads markup, expressions and statements between pos and len. `cobol`: plain COBOL, without the
 * backslashes of strings in markup. After the first real mistake `bad` is set and reading stops. */
typedef struct {
    const LynSrc *src;
    size_t        pos, len;
    bool          cobol;
    bool          bad;
    bool          quiet;    /* don't report, only set bad */
    int           depth;
    int           high;     /* how many operators in a row, at most, are in what was read so far */
    bool          places;   /* keep where the parts of a condition stand: ls, le, rs and re beside what is compared, s and e of any other */
} LynParser;

LynVal *lyn_parse_element(LynParser *p);             /* at '<' */
LynVal *lyn_parse_expr(LynParser *p);
LynVal *lyn_parse_statements(LynParser *p);          /* up to '}' or the end */
LynVal *lyn_parse_operands(LynParser *p);            /* the value after EVALUATE */
LynVal *lyn_parse_when(LynParser *p, const LynVal *subject); /* after WHEN: a condition */

/* Tokens of plain COBOL */
typedef enum { LYN_T_EOF, LYN_T_WORD, LYN_T_STR, LYN_T_DOT, LYN_T_PUNCT, LYN_T_COMMENT } LynTokType;
typedef struct { LynTokType type; size_t start, end; } LynTok;
LynTok lyn_next_token(const LynSrc *s, size_t pos, size_t end, bool comments);
bool   lyn_tok_is(const LynSrc *s, LynTok t, const char *word);
bool   lyn_is_verb(const char *w, size_t len);
char  *lyn_tok_text(const LynSrc *s, LynTok t);       /* a string without its quotes */

/* Annotations. The text of one comment: reports what is wrong, adds what is right to `into`.
 * where: what an annotation here would belong to. */
enum { LYN_AT_PROGRAM = 1, LYN_AT_FIELD, LYN_AT_NOTHING };
void lyn_read_annotations(const LynSrc *s, size_t start, size_t end, int where, bool file_level, LynVal *into);
bool lyn_has_annotation_name(const char *txt, size_t len); /* "... @Auth ..." also misspelled */
/* What the program turned out to be: "page", "component", "function", "endpoint", "init", "helper" */
void lyn_check_annotations(const LynSrc *s, const LynVal *anns, const char *kind, const char *name);

LynVal *lyn_node(const char *kind);
int     lyn_edit_distance(const char *a, const char *b);
/* The nearest of the keys of `names`, or NULL when nothing is near */
const char *lyn_nearest(const char *word, const LynVal *names);

#endif
