#ifndef LYN_MARKUP_H
#define LYN_MARKUP_H

#include "lyn_eval.h"

/* Markup on the server. What a value means (as text, as a number, as a condition) follows the same rules as
 * runtime/dist/cobol.js in the browser: change both. tests/test_same_rules.mjs compares them. */

/* A value as text: 2.5 -> "2.5", 1e21 -> "1e+21", false -> "" */
char  *lyn_text_of(const LynVal *v);
/* A value as a number: "12 boxes" -> 12 */
double lyn_number_of(const LynVal *v);
/* As a condition: nothing, false, 0, "0", only spaces, and an empty list are not so */
bool   lyn_holds(const LynVal *v);
/* A number the way JavaScript writes it */
void   lyn_number_text(double d, char out[40]);
/* v rounded to so many digits that count, as JavaScript's toPrecision does */
double lyn_precise(double v, int digits);

/* One expression with the fields in vars (tests). Free the result. */
LynVal *lyn_eval_markup(const LynVal *node, const LynVal *vars);

/* RETURN number view (from 1; 0 = none was reached) of the component, with the fields COBOL has given */
char *lyn_render_view(LynReqCtx *rc, const LynVal *comp, const LynVal *bindings, const LynVal *branches, const char *children_html, int view);

/* "javascript:..." and the like become "about:blank" */
char *lyn_safe_attr_url(const char *attr, const char *url);

#endif
