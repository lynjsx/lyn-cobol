#ifndef LYN_LSP_H
#define LYN_LSP_H

#include "lyn_val.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Process a single LSP 3.17 JSON-RPC request object; returns response object or NULL for notifications */
LynVal *lyn_lsp_handle_message(const LynVal *msg, LynVal **notification_out);

/* Run interactive stdio LSP 3.17 loop (Content-Length framed JSON-RPC) */
int lyn_lsp_run_stdio(void);

#ifdef __cplusplus
}
#endif

#endif /* LYN_LSP_H */
