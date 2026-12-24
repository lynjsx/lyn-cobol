#define _POSIX_C_SOURCE 200809L
#include "lyn_activity.h"
#include "lyn_project.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"
#include "lyn_lsp.h"
#include "lyn_serve.h"
#include "lyn_http.h"
#include "lyn_devtools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void print_help(void) {
    char ver[80]; lyn_cob_version(ver, sizeof(ver));
    printf("%s\n\n"
           "Usage: lyncb <command> [args...]\n\n"
           "Commands:\n"
           "  new <dir> [--ext=lcob]    Scaffold a new project; its files end in .lyncb, or in .lcob\n"
           "  serve [dir] [--port N] [--host A]\n"
           "                            Run the app; the port is lyn.json's \"port\", else 8080\n"
           "  check [dir]               Compile every .lyncb and .lcob file with cobc and report what is wrong\n"
           "  build [dir]               The same; the .cob, the .js and the library are in .lyn-cache/\n"
           "  list [dir]                Pages, endpoints, functions the browser calls, admin views, schedule\n"
           "  queue:work [dir] [--once] Run the jobs of the queue in this process\n"
           "  queue:stats [dir]         How many jobs wait, run, are done or dead\n"
           "  schedule:list [dir]       Programs with @Scheduled\n"
           "  ui:list                   List built-in UiKit components\n"
           "  ui:add <Name> [dir]       Copy a UiKit component into the app\n"
           "  service:keygen            Generate RFC 8032 Ed25519 keypair + HMAC service secret\n"
           "  migrate [dir] [--rollback] [--status]  Apply the migrations folder (or undo the last batch)\n"
           "  admin:hash                Read a password from stdin, print LYN_ADMIN_PASSWORD_HASH for .env\n"
           "  split:plan [dir]          Print microservice split plan from @Service annotations\n"
           "  lsp                       Start LSP 3.17 language server over stdio\n"
           "  --version                 Show GnuCOBOL engine version\n",
           ver);
}

/* The folder is the first argument that isn't an option */
static LynApp *open_app(int nargs, char **argv, int *rc) {
    const char *dir = ".";
    for (int i = nargs - 1; i > 0; i--) if (argv[i][0] != '-') dir = argv[i];
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(dir, &errs);
    if (!app) { lyn_print_errors(errs); *rc = 1; }
    lyn_free(errs);
    return app;
}

static bool lyn_mkdir_p_parent(const char *file) {
    char d[4200];
    snprintf(d, sizeof(d), "%s", file);
    char *slash = strrchr(d, '/');
    if (!slash || slash == d) return true;
    *slash = '\0';
    return lyn_mkdir_p(d);
}

/* Copies a component of the kit into the app: from then on it is the app's own file */
static int ui_add(int nargs, char **argv) {
    const char *name = nargs >= 2 ? argv[1] : "", *dir = nargs >= 3 ? argv[2] : ".";
    char *code = lyn_uikit_scaffold(name);
    if (!code) { fprintf(stderr, "There is no component \"%s\" in the kit. lyncb ui:list shows them all.\n", name); return 1; }
    char path[4200];
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, NULL, pp, true);
    bool fits, there = lyn_source_target(pp->components, name, pp->ext, path, sizeof(path), &fits);
    int rc = 0;
    free(pp);
    if (!fits) { fprintf(stderr, "The path is too long\n"); rc = 1; }
    else if (there) { fprintf(stderr, "%s is already there\n", path); rc = 1; }
    else if (!lyn_mkdir_p_parent(path)) { fprintf(stderr, "%s can't be written\n", path); rc = 1; }
    else if (!lyn_write_file_atomic(path, code, strlen(code), 0644)) { fprintf(stderr, "%s can't be written\n", path); rc = 1; }
    else printf("Added %s\nWrite *> @Use(\"App.Components\") above the first program of a page to use it there.\n", path);
    free(code);
    return rc;
}

/* The password comes on stdin (not as an argument, which the shell's history and ps would keep): its first line */
static int admin_hash(void) {
    if (isatty(STDIN_FILENO)) fprintf(stderr, "Password (10 characters or more), then Enter: ");
    char line[4098];
    if (!fgets(line, sizeof(line), stdin)) { fprintf(stderr, "No password on stdin\n"); return 1; }
    size_t n = strlen(line);
    if (n == sizeof(line) - 1 && line[n - 1] != '\n') { fprintf(stderr, "The password is longer than 4096 characters\n"); return 1; }
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    if (n < 10) { fprintf(stderr, "The password needs 10 characters or more\n"); return 1; }
    char *hash = lyn_password_hash(line);
    for (volatile char *z = line; z < line + sizeof(line); z++) *z = 0;
    if (!hash) { fprintf(stderr, "Could not hash the password\n"); return 1; }
    printf("LYN_ADMIN_PASSWORD_HASH='%s'\n", hash);
    free(hash);
    return 0;
}

/* lyncb migrate [dir] [--rollback] [--status]: the migrations folder, as Studio's Migrations tab runs it (also in production) */
static int migrate(int nargs, char **argv) {
    bool back = false, status = false;
    const char *dir = ".";
    for (int i = 1; i < nargs; i++) {
        if (strcmp(argv[i], "--rollback") == 0) back = true;
        else if (strcmp(argv[i], "--status") == 0) status = true;
        else if (argv[i][0] == '-') { fprintf(stderr, "migrate doesn't know %s. Usage: lyncb migrate [dir] [--rollback] [--status]\n", argv[i]); return 1; }
        else dir = argv[i];
    }
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(dir, &errs);
    if (!app) { lyn_print_errors(errs); lyn_free(errs); return 1; }
    lyn_free(errs);
    int rc = 0;
    const char *folder = app->paths && app->paths->migrations[0] ? app->paths->migrations : "database/migrations";
    if (!app->db) { fprintf(stderr, "The app has no database (\"database\" in lyn.json)\n"); rc = 1; }
    else if (status) {
        LynVal *ls = lyn_migrate_dir_status(app->db, folder);
        for (size_t i = 0; i < lyn_arr_len(ls); i++) {
            const LynVal *m = lyn_arr_get(ls, i);
            printf("  %-8s %s\n", lyn_obj_get_str(m, "status", ""), lyn_obj_get_str(m, "migration", ""));
        }
        if (!lyn_arr_len(ls)) printf("No migrations in %s\n", lyn_paths_rel(app->paths, folder));
        lyn_free(ls);
    } else {
        LynVal *done = lyn_migrate_dir(app->db, folder, back);
        if (!done) { char *why = lyn_mask_message(&app->env, app->db->last_err); fprintf(stderr, "Nothing was changed: %s\n", why); free(why); rc = 1; }
        else if (!lyn_arr_len(done)) printf(back ? "Nothing to roll back\n" : "Nothing to migrate\n");
        else for (size_t i = 0; i < lyn_arr_len(done); i++) printf("%s %s\n", back ? "Rolled back" : "Migrated", lyn_as_str(lyn_arr_get(done, i), ""));
        lyn_free(done);
    }
    lyn_app_free(app);
    return rc;
}

static int serve(int nargs, char **argv) {
    const char *dir = ".", *host = "127.0.0.1", *port = NULL;
    for (int i = 1; i < nargs; i++) {
        bool more = i + 1 < nargs;
        if (strcmp(argv[i], "--port") == 0 && more) port = argv[++i];
        else if (strcmp(argv[i], "--host") == 0 && more) host = argv[++i];
        else if (argv[i][0] == '-') { fprintf(stderr, "serve doesn't know %s. Usage: lyncb serve [dir] [--port N] [--host ADDRESS]\n", argv[i]); return 1; }
        else dir = argv[i];
    }
    char path[4200], *end = NULL;
    snprintf(path, sizeof(path), "%s/lyn.json", dir);
    char *raw = lyn_read_file_alloc(path, NULL);
    LynVal *cfg = raw ? lyn_json_parse(raw, NULL, 0) : NULL;
    /* lyn.json's "port" must be a whole number: "x" or 80.5 isn't one (and isn't port 0) */
    const LynVal *pv = lyn_obj_get(cfg, "port");
    bool bad = !port && pv && pv->type != LYN_INT && pv->type != LYN_NULL;
    long n = port ? strtol(port, &end, 10) : pv && pv->type == LYN_INT ? (long)pv->u.i : 8080;
    lyn_free(cfg);
    free(raw);
    if (bad || (port && (!*port || *end)) || n < 0 || n > 65535) { fprintf(stderr, "%s is not a port\n", port ? port : "\"port\" in lyn.json"); return 1; }
    return lyn_serve(dir, host, (int)n);
}

int32_t lyn_c_cli_main(int32_t *argc_ptr, char *cmdline, int32_t *cmdlen_ptr) {
    int argc = argc_ptr ? *argc_ptr : 0;
    int clen = cmdlen_ptr ? *cmdlen_ptr : 0;
    if (argc <= 0 || clen <= 0) {
        print_help();
        return 0;
    }

    char *buf = lyn_strndup(cmdline, (size_t)clen);
    char **argv = calloc((size_t)clen + 1, sizeof(char *)); /* never more than the line has characters */
    int nargs = 0;
    char *p = buf;
    while (p) {
        char *sep = strchr(p, 0x1F);
        if (sep) *sep = '\0';
        argv[nargs++] = p;
        p = sep ? sep + 1 : NULL;
    }

    const char *cmd = argv[0];
    int rc = 0;

    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0 || strcmp(cmd, "version") == 0) {
        char ver[80]; lyn_cob_version(ver, sizeof(ver));
        printf("%s\n", ver);
    } else if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        print_help();
    } else if (strcmp(cmd, "new") == 0) {
        const char *dir = NULL, *ext = NULL;
        for (int i = 1; i < nargs && !rc; i++) {
            if (strncmp(argv[i], "--ext=", 6) == 0) ext = argv[i] + 6;
            else if (strcmp(argv[i], "--ext") == 0) ext = i + 1 < nargs ? argv[++i] : "";
            else if (argv[i][0] == '-' && argv[i][1] == '-' && argv[i][2]) { fprintf(stderr, "new doesn't know %s. Usage: lyncb new <dir> [--ext=lyncb|lcob]\n", argv[i]); rc = 1; }
            else if (!dir) dir = argv[i];
        }
        if (rc) { }
        else if (!dir) { fprintf(stderr, "Usage: lyncb new <dir> [--ext=lyncb|lcob]\n"); rc = 1; }
        else {
            char err[4300];
            if (lyn_app_scaffold_new(dir, ext, err, sizeof(err))) printf("Made a new project in %s. Start it: lyncb serve %s\n", dir, dir);
            else { fprintf(stderr, "%s\n", err); rc = 1; }
        }
    } else if (strcmp(cmd, "check") == 0 || strcmp(cmd, "build") == 0) {
        const char *dir = nargs >= 2 ? argv[1] : ".";
        LynVal *errs = NULL;
        if (lyn_app_build(dir, &errs)) printf("OK: %s\n", dir);
        else { lyn_print_errors(errs); rc = 1; }
        lyn_free(errs);
    } else if (strcmp(cmd, "list") == 0) {
        LynApp *app = open_app(nargs, argv, &rc);
        if (app) {
            printf("App: %s\n", lyn_obj_get_str(app->config, "name", "Lyn COBOL App"));
            printf("Pages (%zu):\n", lyn_arr_len(app->routes));
            for (size_t i = 0; i < lyn_arr_len(app->routes); i++) {
                LynVal *r = lyn_arr_get(app->routes, i);
                printf("  %-5s%-28s %s\n", "GET", lyn_obj_get_str(r, "path", ""), lyn_obj_get_str(r, "component", ""));
            }
            printf("Endpoints (%zu):\n", lyn_arr_len(app->endpoints));
            for (size_t i = 0; i < lyn_arr_len(app->endpoints); i++) {
                LynVal *e = lyn_arr_get(app->endpoints, i);
                printf("  %-5s%-28s %s\n", lyn_obj_get_str(e, "method", ""), lyn_obj_get_str(e, "path", ""), lyn_obj_get_str(lyn_obj_get(e, "ast"), "name", ""));
            }
            printf("Functions the browser calls (%zu):\n", app->rpc->u.o.len);
            for (size_t i = 0; i < app->rpc->u.o.len; i++)
                printf("  %-33s %s\n", app->rpc->u.o.entries[i].key, lyn_as_str(app->rpc->u.o.entries[i].val, ""));
            printf("Jobs: %zu, admin views: %zu, scheduled programs: %zu\n", app->jobs->u.o.len, lyn_admin_count(app), app->schedule.count);
            lyn_app_free(app);
        }
    } else if (strcmp(cmd, "serve") == 0) {
        rc = serve(nargs, argv);
    } else if (strcmp(cmd, "studio:demo") == 0) { /* Studio's own: a remote demo, apart from the dev server */
        if (nargs < 2) { fprintf(stderr, "Usage: lyncb studio:demo <dir> (Studio starts it)\n"); rc = 1; }
        else rc = lyn_studio_print_demo(argv[1]);
    } else if (strcmp(cmd, "schedule:run") == 0) { /* the same: Run now, with its result on descriptor 3 */
        if (nargs != 4 || strcmp(argv[3], "--studio") != 0) { fprintf(stderr, "Usage: lyncb schedule:run <id> <dir> --studio (Studio starts it)\n"); rc = 1; }
        else rc = lyn_schedule_run(argv[2], argv[1], 3);
    } else if (strcmp(cmd, "ui:list") == 0) {
        LynVal *cat = lyn_uikit_catalog();
        for (size_t i = 0; i < lyn_arr_len(cat); i++) {
            LynVal *it = lyn_arr_get(cat, i);
            printf("  %-16s [%s] %s\n", lyn_obj_get_str(it, "name", ""),
                   lyn_obj_get_str(it, "category", ""), lyn_obj_get_str(it, "description", ""));
        }
        lyn_free(cat);
    } else if (strcmp(cmd, "ui:add") == 0) {
        rc = ui_add(nargs, argv);
    } else if (strcmp(cmd, "service:keygen") == 0) {
        uint8_t pk[32], sk[64];
        lyn_ed25519_keygen(pk, sk);
        char *pk_b64 = lyn_b64_encode(pk, 32, true);
        char *sk_b64 = lyn_b64_encode(sk, 64, true);
        char *hmac = lyn_random_hex(32);
        printf("ED25519_PUBLIC_KEY=%s\nED25519_SECRET_KEY=%s\nSERVICE_HMAC_SECRET=%s\n", pk_b64, sk_b64, hmac);
        free(pk_b64); free(sk_b64); free(hmac);
    } else if (strcmp(cmd, "migrate") == 0) {
        rc = migrate(nargs, argv);
    } else if (strcmp(cmd, "admin:hash") == 0) {
        rc = admin_hash();
    } else if (strcmp(cmd, "schedule:list") == 0) {
        LynApp *app = open_app(nargs, argv, &rc);
        if (app) {
            LynVal *ls = lyn_schedule_list(&app->schedule);
            for (size_t i = 0; i < lyn_arr_len(ls); i++) {
                LynVal *t = lyn_arr_get(ls, i);
                const char *cron = lyn_obj_get_str(t, "cron", "");
                printf("  %-32s %s%s\n", lyn_obj_get_str(t, "name", ""), cron, lyn_cron_valid(cron) ? "" : "   (isn't a time: it never runs)");
            }
            lyn_free(ls);
            lyn_app_free(app);
        }
    } else if (strcmp(cmd, "queue:work") == 0) {
        bool once = false;
        const char *dir = ".";
        for (int i = 1; i < nargs && !rc; i++) {
            if (strcmp(argv[i], "--once") == 0) once = true;
            else if (argv[i][0] == '-') { fprintf(stderr, "queue:work doesn't know %s. Usage: lyncb queue:work [dir] [--once]\n", argv[i]); rc = 1; }
            else dir = argv[i];
        }
        if (!rc) rc = lyn_queue_work(dir, once);
    } else if (strcmp(cmd, "queue:stats") == 0) {
        LynApp *app = open_app(nargs, argv, &rc);
        if (app) {
            LynVal *st = lyn_queue_stats(&app->queue);
            char *js = lyn_json_stringify(st);
            printf("%s\n", js);
            free(js);
            lyn_free(st);
            lyn_app_free(app);
        }
    } else if (strcmp(cmd, "split:plan") == 0) {
        LynApp *app = open_app(nargs, argv, &rc);
        if (app) {
            printf("Microservices Split Plan (%zu @Service exports):\n", lyn_arr_len(app->services));
            for (size_t i = 0; i < lyn_arr_len(app->services); i++) {
                LynVal *s = lyn_arr_get(app->services, i);
                printf("  - %s (%s)\n", lyn_obj_get_str(s, "name", ""), lyn_obj_get_str(s, "file", ""));
            }
            lyn_app_free(app);
        }
    } else if (strcmp(cmd, "lsp") == 0) {
        rc = lyn_lsp_run_stdio();
    } else {
        fprintf(stderr, "Unknown command '%s'. Run 'lyncb --help'.\n", cmd);
        rc = 1;
    }

    free(argv);
    free(buf);
    return rc;
}
