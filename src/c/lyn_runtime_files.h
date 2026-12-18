#ifndef LYN_RUNTIME_FILES_H
#define LYN_RUNTIME_FILES_H

#include <stddef.h>

/* The browser runtime (runtime/dist/, "hmr.js"), the component kit ("kit/Card.lyncb") and the files of a new
 * project ("new/lyn.json"), built into the binary by tools/embed.c. The server answers /_lyn/assets/<name> from
 * here, so it doesn't matter from which folder it was started. */
typedef struct {
    const char          *name;
    const unsigned char *data;
    size_t               len;
} LynRuntimeFile;

extern const LynRuntimeFile lyn_runtime_files[]; /* ends with name == NULL */

/* NULL when there is no such file */
const LynRuntimeFile *lyn_runtime_file(const char *name);

/* Short hash over all files: the ?v= of the script tags */
const char *lyn_runtime_version(void);

#endif
