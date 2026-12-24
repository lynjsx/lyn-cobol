#ifndef LYN_SANDBOX_H
#define LYN_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* False with why: this system has nothing that confines a program */
bool lyn_sandbox_works(char *err, size_t cap);

/* From here on this process draws a page and does nothing else: no network, no other programs, no file written, none
 * read outside dir and the system's libraries. There is no way back. False with why: it isn't confined. */
bool lyn_sandbox(const char *dir, char *err, size_t cap);

/* From here on this process, which is about to become the compiler cxx, reads files in dir, in the system's folders and
 * in the compiler's own: an #include or .incbin gets no other file into what it builds. */
bool lyn_sandbox_compiler(const char *dir, const char *cxx, char *err, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
