#ifndef LYN_COBOL_RT_H
#define LYN_COBOL_RT_H

#include "lyn_eval.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Active per-thread COBOL execution state (set around every native COBOL program invocation) */
typedef struct {
    LynReqCtx *rc;
    const LynVal *comp;        /* the component that is drawn, or NULL */
    const char   *children;    /* HTML between its tags */
    const LynVal *props;       /* NULL outside a component */
    LynVal    *branches;       /* "k1" -> the branch of an IF that the program took (LYN-BRANCH) */
    const LynVal *fn_args;     /* for a FUNCTION-ID that markup uses */
    LynVal    *fn_result;
    int64_t    job_id;         /* the job that a worker runs, or 0 */
    const char *job_lease;
    LynVal    *rpc_args;
    LynVal    *bindings;       /* VAR-NAME -> LynVal bound by COBOL before LYN-RENDER-VIEW */
    char      *rendered_html;  /* HTML produced by LYN-RENDER-VIEW */
    LynVal    *rpc_result;     /* JSON result set by LYN-RPC-RETURN-JSON */
    bool       has_rpc_result;
    bool       has_error;
    int        error_status;
    char       error_msg[512];
} LynCobolExecCtx;

void             lyn_cobrt_enter(LynCobolExecCtx *ctx);
void             lyn_cobrt_leave(LynCobolExecCtx *prev);
LynCobolExecCtx *lyn_cobrt_current(void);

/* Mangle COBOL PROGRAM-ID (hyphens -> double underscores) to C/dlsym symbol */
void lyn_mangle_program_id(const char *prog_id, char *out, size_t cap);

/* Invoke a compiled native GnuCOBOL program symbol with thread-safe libcob guard */
int  lyn_cobrt_invoke(void *fn_ptr);

/* "ui/pages/Shop.lyncb:39: " for the statement of the app that this thread is in, to put in front of what the terminal is
 * told; "" outside the app's programs. It stands until the next call. */
const char *lyn_cobrt_place(void);

/* A program that goes wrong can end the whole process: libcob does that for a subscript outside its table, a file that
 * isn't there, STOP RUN. Whoever has begun something in this thread says here what has to be done then, before the process
 * is gone: answer a visitor, write down that a job failed. what: the app's file and line, and the reason. Innermost first. */
typedef struct LynAtEnd {
    void (*fn)(void *ctx, const char *what);
    void *ctx;
    struct LynAtEnd *outer;
} LynAtEnd;
void lyn_cobrt_at_end(LynAtEnd *mine);
void lyn_cobrt_went_well(LynAtEnd *mine); /* it isn't needed any more */

#ifdef __cplusplus
}
#endif

#endif /* LYN_COBOL_RT_H */
