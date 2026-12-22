#ifndef LYN_SOURCEMAP_H
#define LYN_SOURCEMAP_H

/* Where browser code came from. The compiler puts a mark before each statement: \x01<position in the source>\x02, and
 * \x01\x02 where what follows comes from no statement. Generated code has these characters nowhere else. */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The code without its marks: what visitors get */
char *lyn_map_strip(const char *js);
/* The code for a page while developing: each mark starts a line, and an inline source map says which line of the file it
 * is. The map has no text of the file: the body of a component can hold what visitors must not see. */
char *lyn_map_debug(const char *js, const char *path, const char *text, const char *name);

#ifdef __cplusplus
}
#endif

#endif
