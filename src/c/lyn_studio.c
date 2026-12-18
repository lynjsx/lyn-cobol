#define _POSIX_C_SOURCE 200809L
#include "lyn_http.h"
#include "lyn_cobol_abi.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool lyn_studio_handle(LynApp *app, LynReqCtx *rc, LynHttpResponse *resp) {
    const char *reason = "";
    if (!lyn_http_dev_allowed(app, rc->req, &reason)) {
        LynVal *e = lyn_obj(); lyn_obj_set_bool(e, "ok", false); lyn_obj_set_str(e, "error", reason);
        lyn_http_resp_set_json(resp, 403, e); lyn_free(e);
        return true;
    }

    const char *path = lyn_obj_get_str(rc->req, "path", "");
    char cver[80]; lyn_cob_version(cver, sizeof(cver));

    if (strcmp(path, "/_lyn/studio") == 0 || strcmp(path, "/_lyn/studio/") == 0) {
        LynBuf b; lynbuf_init(&b);
        lynbuf_appendf(&b,
            "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"/>"
            "<title>Lyn Studio — COBOL (.lyncb)</title>"
            "<style>"
            "body{margin:0;font-family:ui-monospace,SFMono-Regular,Menlo,monospace;background:#090d16;color:#e2e8f0;}"
            "header{display:flex;justify-content:space-between;align-items:center;padding:14px 24px;background:#111827;border-bottom:1px solid #1f2937;}"
            ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:14px;padding:20px;}"
            ".box{background:#111827;border:1px solid #1f2937;border-radius:10px;padding:16px;}"
            ".k{font-size:12px;color:#94a3b8;text-transform:uppercase;}.v{font-size:24px;font-weight:700;color:#38bdf8;margin-top:4px;}"
            "</style></head><body>"
            "<header><strong>Lyn Studio</strong><span>%s</span></header>"
            "<div class=\"grid\">"
            "<div class=\"box\"><div class=\"k\">Page Routes</div><div class=\"v\">%zu</div></div>"
            "<div class=\"box\"><div class=\"k\">REST Endpoints</div><div class=\"v\">%zu</div></div>"
            "<div class=\"box\"><div class=\"k\">Components</div><div class=\"v\">%zu</div></div>"
            "<div class=\"box\"><div class=\"k\">RPC Functions</div><div class=\"v\">%zu</div></div>"
            "<div class=\"box\"><div class=\"k\">@Admin Views</div><div class=\"v\">%zu</div></div>"
            "<div class=\"box\"><div class=\"k\">Scheduled Jobs</div><div class=\"v\">%zu</div></div>"
            "</div></body></html>",
            cver,
            app && app->routes ? lyn_arr_len(app->routes) : 0,
            app && app->endpoints ? lyn_arr_len(app->endpoints) : 0,
            app && app->components ? app->components->u.o.len : 0,
            app && app->functions ? app->functions->u.o.len : 0,
            app && app->admin_items ? lyn_arr_len(app->admin_items) : 0,
            app ? app->schedule.count : 0);
        lyn_http_resp_set_body(resp, 200, "text/html; charset=utf-8", b.data, b.len);
        lynbuf_free(&b);
        return true;
    }

    if (strcmp(path, "/_lyn/studio/api/overview") == 0) {
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set_str(o, "engine", cver);
        lyn_obj_set_str(o, "extension", ".lyncb");
        lyn_obj_set(o, "routes", app->routes ? lyn_clone(app->routes) : lyn_arr());
        lyn_obj_set(o, "tables", app->db ? lyn_db_tables(app->db) : lyn_arr());
        lyn_obj_set(o, "queue", lyn_queue_stats(&app->queue));
        lyn_obj_set(o, "schedule", lyn_schedule_list(&app->schedule));
        lyn_obj_set(o, "uikit", lyn_uikit_catalog());
        lyn_obj_set(o, "profiler", app->profiler_reqs ? lyn_clone(app->profiler_reqs) : lyn_arr());
        lyn_http_resp_set_json(resp, 200, o); lyn_free(o);
        return true;
    }

    if (strcmp(path, "/_lyn/studio/api/db") == 0 && app->db) {
        LynVal *q = lyn_obj_get(rc->req, "query");
        const char *tbl = lyn_obj_get_str(q, "table", "");
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set(o, "tables", lyn_db_tables(app->db));
        if (tbl[0]) {
            lyn_obj_set(o, "columns", lyn_db_table_info(app->db, tbl));
            bool ok_id = true;
            for (const char *p = tbl; *p; p++) if (!isalnum((unsigned char)*p) && *p != '_') ok_id = false;
            if (strcmp(tbl, "lyn_sessions") == 0) ok_id = false;
            if (ok_id) {
                char sql[192]; snprintf(sql, sizeof(sql), "SELECT * FROM \"%.100s\" LIMIT 100", tbl);
                LynVal *rows = lyn_db_query(app->db, sql, NULL);
                lyn_db_drop_secrets(rows);
                lyn_obj_set(o, "rows", rows);
            }
        }
        lyn_http_resp_set_json(resp, 200, o); lyn_free(o);
        return true;
    }

    if (strcmp(path, "/_lyn/studio/api/queue") == 0) {
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set(o, "stats", lyn_queue_stats(&app->queue));
        lyn_obj_set(o, "jobs", lyn_queue_list(&app->queue, 50));
        lyn_http_resp_set_json(resp, 200, o); lyn_free(o);
        return true;
    }

    if (strcmp(path, "/_lyn/studio/api/profiler") == 0) {
        LynVal *o = lyn_obj();
        lyn_obj_set_bool(o, "ok", true);
        lyn_obj_set(o, "requests", app->profiler_reqs ? lyn_clone(app->profiler_reqs) : lyn_arr());
        lyn_obj_set(o, "queries", (app->db && app->db->query_log) ? lyn_clone(app->db->query_log) : lyn_arr());
        lyn_http_resp_set_json(resp, 200, o); lyn_free(o);
        return true;
    }

    LynVal *e = lyn_obj(); lyn_obj_set_str(e, "error", "Unknown studio endpoint");
    lyn_http_resp_set_json(resp, 404, e); lyn_free(e);
    return true;
}
