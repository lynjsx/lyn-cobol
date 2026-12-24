/* lyncb serve: a parent that keeps the socket, and a worker that has the app in it.
 *
 * COBOL in the app runs as machine code in the worker's own process. When it goes wrong there, only the worker
 * ends: the parent still has the socket, starts another worker, and visitors who arrive in between wait a
 * moment. In development a changed source file ends the worker the same way, and the next one has the new code.
 *
 * A page that ends its worker is asked for as often as somebody likes, so that never makes the others wait: the next
 * worker starts at once (one start for each such request, which takes some 10 ms, so there is no loop). Only what goes
 * wrong by itself waits, longer each time: jobs and scheduled programs in a worker that serves visitors meanwhile, and an
 * app that doesn't get as far as that, for which the parent answers. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_serve.h"
#include "lyn_lang.h"
#include "lyn_make.h"
#include "lyn_activity.h"
#include "lyn_cobol_abi.h"
#include "lyn_cobol_rt.h"
#include "lyn_devtools.h"
#include "lyn_project.h"
#include "lyn_worker.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { EXIT_RELOAD = 90, EXIT_NO_START = 92 };

static volatile sig_atomic_t g_stop;
static LynBegun *g_begun; /* shared with every worker */
static LynLife *g_life;    /* the same, about the one that runs */
static void on_stop(int sig) { (void)sig; g_stop = 1; }
static void on_child(int sig) { (void)sig; }

static void nap_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Memory that this process and those it starts have in common, or NULL */
static void *shared_memory(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void lyn_print_errors(const LynVal *errors) {
    for (size_t i = 0; i < lyn_arr_len(errors); i++) {
        const LynVal *e = lyn_arr_get(errors, i);
        const char *file = lyn_obj_get_str(e, "file", "");
        if (*file) fprintf(stderr, "%s:%lld: ", file, (long long)lyn_obj_get_int(e, "line", 1));
        fprintf(stderr, "%s [%s]\n", lyn_obj_get_str(e, "message", "error"), lyn_obj_get_str(e, "code", "ERROR"));
    }
}

/* ---------------- Changed files ---------------- */

static uint64_t mix(uint64_t h, const void *data, size_t n) {
    for (const unsigned char *p = data; n--; p++) h = (h ^ *p) * 1099511628211ULL;
    return h;
}

static uint64_t stamp(uint64_t h, const char *path, int depth) {
    struct stat st;
    if (stat(path, &st) != 0) return h;
    if (!S_ISDIR(st.st_mode)) {
#if defined(__APPLE__)
        long ns = st.st_mtimespec.tv_nsec;
#else
        long ns = st.st_mtim.tv_nsec;
#endif
        int64_t v[3] = {(int64_t)st.st_mtime, ns, (int64_t)st.st_size};
        return mix(mix(h, path, strlen(path)), v, sizeof(v));
    }
    DIR *dp = depth < 12 ? opendir(path) : NULL;
    struct dirent *de;
    uint64_t sum = 0; /* the order of the folder doesn't count */
    while (dp && (de = readdir(dp)) != NULL) {
        char full[PATH_MAX];
        if (de->d_name[0] == '.' || snprintf(full, sizeof(full), "%s/%s", path, de->d_name) >= (int)sizeof(full)) continue;
        sum += stamp(1469598103934665603ULL, full, depth + 1);
    }
    if (dp) closedir(dp);
    return mix(h, &sum, sizeof(sum));
}

static uint64_t sources(const char *root) {
    static const char *const W[] = {"lyn.json", ".env", NULL};
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; W[i]; i++) {
        char p[PATH_MAX];
        if (snprintf(p, sizeof(p), "%s/%s", root, W[i]) < (int)sizeof(p)) h = stamp(h, p, 0);
    }
    /* the source folders: ui/ (or lyn.json's "sources", or the old src/) */
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(root, NULL, pp, false);
    for (size_t i = 0; i < pp->nsources; i++) h = stamp(h, pp->sources[i], 0);
    free(pp);
    return h;
}

/* ---------------- The worker ---------------- */

/* Tables that aren't there yet are the first thing a new app trips over */
static void say_pending(const LynApp *app) {
    LynVal *all = app->paths->database[0] ? lyn_migrate_dir_status(app->db, app->paths->migrations) : NULL;
    int n = 0;
    for (size_t i = 0; i < lyn_arr_len(all); i++) n += strcmp(lyn_obj_get_str(lyn_arr_get(all, i), "status", ""), "ran") != 0;
    char *tool = lyn_command_name();
    if (n) fprintf(stderr, "[lyn] %d migration%s run yet: %s migrate\n", n, n == 1 ? " hasn't" : "s haven't", tool);
    free(tool);
    lyn_free(all);
}

/* ready: a byte goes here when the app answers. alive: closed when the parent is gone. again: this isn't the first
 * worker; in development an app that doesn't compile then shows its errors in the browser until it does.
 * jobs_at: jobs and scheduled programs wait until then (now_ms). */
static int worker(const char *dir, int listen_fd, int ready, int alive, bool again, int64_t jobs_at) {
    uint64_t seen = sources(dir), last = seen;
    LynVal *errors = NULL;
    LynApp *app = lyn_app_load(dir, &errors);
    if (!app) {
        lyn_print_errors(errors);
        app = again ? lyn_app_broken(dir, errors) : NULL;
        lyn_free(errors);
        if (!app) return EXIT_NO_START;
    } else lyn_free(errors);
    bool dev = !lyn_env_is_prod(&app->env);
    if (!again) say_pending(app);
    lyn_activity_keep(app);
    app->schedule.begun = g_begun;
    app->life = g_life;
    if (dev) { lyn_activity_renew(app); lyn_activity_prune(app); }
    LynServer *srv = lyn_server_start_fd(app, listen_fd);
    if (!srv) return EXIT_NO_START;
    bool has_jobs = !app->error_page && strcmp(lyn_env_get(&app->env, "LYN_JOBS", "on"), "off") != 0;
    LynWorker *jobs = NULL;
    ssize_t w = write(ready, "k", 1);
    (void)w;
    close(ready);

    int code = 0;
    while (!g_stop) {
        if (has_jobs && !jobs && now_ms() >= jobs_at) has_jobs = (jobs = lyn_worker_start(app, lyn_server_cut_off, srv)) != NULL;
        struct pollfd pf = {alive, POLLIN, 0};
        if (poll(&pf, 1, 250) > 0) { char c; if (read(alive, &c, 1) <= 0) break; }
        if (!dev) continue;
        /* a file that is still being written: wait until two looks in a row see the same */
        uint64_t now = sources(dir);
        if (now != seen && now == last) { code = EXIT_RELOAD; break; }
        last = now;
    }
    lyn_studio_stop();
    lyn_worker_stop(jobs);
    lyn_server_stop(srv);
    if (jobs) lyn_work_ends(app);
    lyn_cobol_lock(); /* nothing runs any more when the database closes */
    lyn_db_close(app->db);
    fflush(NULL);
    return code;
}

/* ---------------- The parent ---------------- */

static int why_ended(int status, char *out, size_t cap) {
    if (WIFEXITED(status)) { snprintf(out, cap, "exit code %d", WEXITSTATUS(status)); return WEXITSTATUS(status); }
    snprintf(out, cap, "%s", strsignal(WTERMSIG(status)));
    return -1;
}

/* While no worker runs: every visitor reads at once that they should come back, until ms are over, the program is asked to end,
 * or, in development, a file changes (true). */
typedef struct { int fd; int64_t until; bool told; } Caller;

static void come_back(Caller *c, int64_t seconds) {
    char head[8] = "", out[512];
    ssize_t n = c->fd < 0 ? 0 : recv(c->fd, head, sizeof(head) - 1, 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (n > 0) {
        n = send(c->fd, out, lyn_server_come_back(out, sizeof(out), (long long)seconds, strncmp(head, "HEAD ", 5) == 0), 0);
        shutdown(c->fd, SHUT_WR);
        c->told = true;
        if (n > 0) return; /* closed when the rest of the request is read: earlier would take the answer back */
    }
    close(c->fd);
    c->fd = -1;
}

static void read_on(Caller *c) {
    char sink[16384];
    ssize_t got = recv(c->fd, sink, sizeof(sink), 0);
    if (got > 0 || (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))) return;
    close(c->fd);
    c->fd = -1;
}

static bool answer_meanwhile(int listen_fd, int64_t ms, const char *watch) {
    enum { CALLERS = 64, HOLD_MS = 2000, FINISH_MS = 300 };
    Caller callers[CALLERS];
    struct pollfd pf[CALLERS + 1];
    int64_t end = now_ms() + ms, look = now_ms() + 250;
    uint64_t seen = watch ? sources(watch) : 0, last = seen;
    bool changed = false;
    void (*was)(int) = signal(SIGPIPE, SIG_IGN);
    fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL, 0) | O_NONBLOCK);
    for (int i = 0; i < CALLERS; i++) callers[i].fd = -1;
    for (int64_t now; !g_stop && !changed && (now = now_ms()) < end;) {
        int64_t left = end - now, seconds = (left + 999) / 1000;
        for (int i = 0; i < CALLERS; i++) pf[i] = (struct pollfd){callers[i].fd, POLLIN, 0}; /* (poll passes over -1) */
        pf[CALLERS] = (struct pollfd){listen_fd, POLLIN, 0};
        int n = poll(pf, CALLERS + 1, left < 100 ? (int)left : 100);
        now = now_ms();
        for (int i = 0; i < CALLERS; i++) {
            Caller *c = &callers[i];
            if (c->fd < 0) continue;
            if (n > 0 && pf[i].revents) {
                if (c->told) read_on(c); else come_back(c, seconds);
            }
            if (c->fd >= 0 && now >= c->until) { close(c->fd); c->fd = -1; }
        }
        if (n > 0 && pf[CALLERS].revents) {
            int fd = accept(listen_fd, NULL, NULL);
            if (fd < 0) { if (errno == EMFILE || errno == ENFILE) nap_ms(50); }
            else {
                Caller *c = &callers[0]; /* a free place, or that of who is here longest */
                for (int i = 0; i < CALLERS && c->fd >= 0; i++) if (callers[i].fd < 0 || callers[i].until < c->until) c = &callers[i];
                if (c->fd >= 0) close(c->fd);
                fcntl(fd, F_SETFD, FD_CLOEXEC);
                fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
                *c = (Caller){fd, now + HOLD_MS, false};
            }
        }
        if (watch && now >= look) { /* (two looks in a row, as in worker) */
            uint64_t is = sources(watch);
            changed = is != seen && is == last;
            last = is;
            look = now_ms() + 250;
        }
    }
    /* The next worker waits a moment for those who have their answer and are still sending, or have just come: closed now,
     * they would lose it */
    for (int i = 0; i < CALLERS; i++) {
        Caller *c = &callers[i];
        if (c->fd >= 0 && !c->told) come_back(c, 1);
        bool fresh = now_ms() < c->until - HOLD_MS + FINISH_MS; /* (its request may be on its way) */
        if (c->fd >= 0 && !c->told && !fresh) { close(c->fd); c->fd = -1; }
    }
    for (int64_t left, until = now_ms() + FINISH_MS; !g_stop && (left = until - now_ms()) > 0;) {
        int here = 0;
        for (int i = 0; i < CALLERS; i++) { pf[i] = (struct pollfd){callers[i].fd, POLLIN, 0}; here += callers[i].fd >= 0; }
        if (here == 0) break;
        if (poll(pf, CALLERS, (int)left) > 0) for (int i = 0; i < CALLERS; i++) {
            if (callers[i].fd < 0 || !pf[i].revents) continue;
            if (callers[i].told) read_on(&callers[i]); else come_back(&callers[i], 1);
        }
    }
    for (int i = 0; i < CALLERS; i++) if (callers[i].fd >= 0) close(callers[i].fd);
    signal(SIGPIPE, was);
    return changed;
}

static int longer(int seconds) { return seconds == 0 ? 1 : seconds < 16 ? seconds * 2 : 30; }

int lyn_serve(const char *root_dir, const char *host, int port) {
    char dir[PATH_MAX], err[256], why[96];
    int actual = 0, alive[2];
    if (!realpath(root_dir, dir)) { fprintf(stderr, "There is no folder %s\n", root_dir); return 1; }
    bool shared = lyn_server_port_is_shared(host, port);
    int fd = lyn_server_listen(host, port, &actual, err, sizeof(err));
    if (fd < 0) { fprintf(stderr, "%s\n", err); return 1; }
    if (shared) fprintf(stderr, "Another program answers on port %d at this computer's other addresses. Use --port to have one of your own\n", port);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_handler = on_child; /* only so that it ends sigsuspend */
    sigaction(SIGCHLD, &sa, NULL);
    if (pipe(alive) != 0) { perror("pipe"); return 1; }
    fcntl(alive[1], F_SETFD, FD_CLOEXEC);
    fcntl(alive[0], F_SETFD, FD_CLOEXEC);

    LynEnv env;
    LynPaths *pp = malloc(sizeof(LynPaths));
    lyn_paths_resolve(dir, NULL, pp, false);
    lyn_env_init_in(&env, dir, pp->cache);
    free(pp);
    bool dev = !lyn_env_is_prod(&env);
    lyn_env_free(&env);
    g_begun = shared_memory(LYN_BEGUN * sizeof(LynBegun));
    g_life = shared_memory(sizeof(LynLife));
    if (!g_life) { perror("mmap"); return 1; }
    bool first = true;
    int wait_s = 0, jobs_wait_s = 0;
    int64_t jobs_at = 0;
    while (!g_stop) {
        int ready[2], status = 0;
        if (pipe(ready) != 0) { perror("pipe"); return 1; }
        fcntl(ready[1], F_SETFD, FD_CLOEXEC);
        fflush(NULL);
        atomic_store(&g_life->asked, false);
        atomic_store(&g_life->working, false);
        atomic_store(&g_life->worked, false);
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid == 0) {
            signal(SIGCHLD, SIG_DFL);
            close(alive[1]);
            close(ready[0]);
            if (!first) lyn_paths_quiet(); /* the first worker has said which names are old */
            int code = worker(dir, fd, ready[1], alive[0], dev && !first, jobs_at);
            fflush(NULL);
            LYN_COUNTED();
            _exit(code); /* libcob's own ending belongs to the parent */
        }
        close(ready[1]);
        char c = 0;
        ssize_t n;
        while ((n = read(ready[0], &c, 1)) < 0 && errno == EINTR && !g_stop) {}
        close(ready[0]);
        int64_t since = now_ms();
        if (n == 1 && first) {
            char ver[80];
            lyn_cob_version(ver, sizeof(ver));
            printf("%s\nListening on http://%s:%d%s\n", ver, strcmp(host, "0.0.0.0") == 0 ? "127.0.0.1" : host, actual,
                   dev ? "  (development; Studio: /_lyn/studio, Admin: /_lyn/admin)" : "");
            fflush(stdout);
        }
        bool told = false;
        sigset_t hold, was; /* a signal between the look at g_stop and the wait must not be lost */
        sigemptyset(&hold);
        sigaddset(&hold, SIGINT); sigaddset(&hold, SIGTERM); sigaddset(&hold, SIGHUP); sigaddset(&hold, SIGCHLD);
        sigprocmask(SIG_BLOCK, &hold, &was);
        while (waitpid(pid, &status, WNOHANG) == 0) {
            if (g_stop && !told) { kill(pid, SIGTERM); told = true; }
            sigsuspend(&was);
        }
        sigprocmask(SIG_SETMASK, &was, NULL);
        if (g_stop) break;
        int code = why_ended(status, why, sizeof(why));
        if (n != 1 && first) { close(fd); return 1; }
        first = false;
        if (code == EXIT_RELOAD) { printf("Changed: starting again\n"); fflush(stdout); wait_s = jobs_wait_s = 0; jobs_at = 0; continue; }
        if (atomic_load(&g_life->worked)) jobs_wait_s = 0;
        if (atomic_load(&g_life->working)) {
            wait_s = 0;
            jobs_wait_s = longer(jobs_wait_s);
            jobs_at = now_ms() + jobs_wait_s * 1000;
            fprintf(stderr, "[lyn] the worker ended (%s); starting another one; jobs and scheduled programs wait %d s\n", why, jobs_wait_s);
        } else if (atomic_load(&g_life->asked) || (n == 1 && now_ms() - since > 10000)) {
            wait_s = 0;
            fprintf(stderr, "[lyn] the worker ended (%s); starting another one\n", why);
        } else {
            wait_s = longer(wait_s);
            fprintf(stderr, "[lyn] the worker ended (%s) before it could answer anybody; starting another one in %d s\n", why, wait_s);
            if (answer_meanwhile(fd, wait_s * 1000, dev ? dir : NULL)) { printf("Changed: starting again\n"); fflush(stdout); wait_s = 0; }
            continue;
        }
    }
    close(fd);
    return 0;
}

/* lyncb queue:work: jobs in a process beside the server. once: until nothing waits */
int lyn_queue_work(const char *dir, bool once) {
    LynVal *errors = NULL;
    LynApp *app = lyn_app_load(dir, &errors);
    if (!app) { lyn_print_errors(errors); lyn_free(errors); return 1; }
    lyn_free(errors);
    if (!app->paths->database[0]) {
        fprintf(stderr, "This app keeps its database in memory, so no other process can see its jobs: " LYN_TOOL " serve runs them\n");
        lyn_app_free(app);
        return 1;
    }
    lyn_activity_keep(app);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    int done = 0;
    while (!g_stop) {
        if (lyn_work_one_job(app)) { done++; continue; }
        if (once) break;
        nap_ms(500);
    }
    for (int i = 0; i < 60 && !g_stop && !lyn_work_catch_up(app); i++) nap_ms(500); /* a database that is away for a moment */
    lyn_work_ends(app);
    bool readable = app->db_ready; /* (at the start it was said why it isn't) */
    if (readable) printf("%d job%s done\n", done, done == 1 ? "" : "s");
    else fprintf(stderr, "The database can't be read, so its jobs didn't run\n");
    lyn_app_free(app);
    return readable ? 0 : 1;
}

typedef struct { int out; const char *status; double ms; char err[512]; } Result;

static bool say(const Result *r) {
    LynVal *said = lyn_obj();
    lyn_obj_set_str(said, "status", r->status);
    lyn_obj_set(said, "durationMs", r->ms < 0 ? lyn_null() : lyn_double(r->ms));
    lyn_obj_set_str(said, "error", r->err);
    char *js = lyn_json_stringify(said);
    size_t len = strlen(js), at = 0;
    for (ssize_t n; at < len && (n = write(r->out, js + at, len - at)) > 0;) at += (size_t)n;
    free(js);
    lyn_free(said);
    close(r->out);
    return at == len;
}

static void say_cut_off(void *ctx, const char *what) { (void)what; say(ctx); } /* (lyn_run_task has filled it in) */

int lyn_schedule_run_due(const char *dir) {
    LynVal *errors = NULL;
    LynApp *app = lyn_app_load(dir, &errors);
    if (!app) lyn_print_errors(errors);
    lyn_free(errors);
    if (!app) return 1;
    int ran = 0, failed = 0;
    char *name, err[512];
    size_t index = 0;
    double ms = 0;
    lyn_activity_keep(app);
    for (int64_t now = (int64_t)time(NULL); (name = lyn_schedule_due(&app->schedule, now, &index)); ran++) {
        bool ok = lyn_run_task(app, index, name, &ms, err, sizeof(err)); /* (it says itself why it failed) */
        printf("%s %s\n", ok ? "ran   " : "failed", name);
        failed += !ok;
        free(name);
    }
    if (!ran) puts(app->schedule.count ? "Nothing is due in this minute" : "No scheduled tasks");
    lyn_app_free(app);
    return failed ? 1 : 0;
}

int lyn_schedule_run(const char *dir, const char *id, int out) {
    LynVal *errors = NULL;
    LynApp *app = lyn_app_load(dir, &errors);
    char *name = NULL;
    Result r = {.out = out, .status = "failed", .ms = -1};
    size_t index = 0;
    fcntl(out, F_SETFD, FD_CLOEXEC); /* not for a program that the task starts */
    if (!app) {
        lyn_print_errors(errors);
        snprintf(r.err, sizeof(r.err), "The app doesn't compile: %.400s", lyn_obj_get_str(lyn_arr_get(errors, 0), "message", ""));
    } else {
        lyn_activity_keep(app);
        int lock = -2;
        LynAtEnd at_end = {say_cut_off, &r, NULL};
        lyn_cobrt_at_end(&at_end);
        if (!lyn_activity_find_task(app, id, &index, &name)) snprintf(r.err, sizeof(r.err), "No task has this id");
        else if ((lock = lyn_activity_run_lock(app, index)) == -1) { r.status = "skipped"; snprintf(r.err, sizeof(r.err), "Not run: it is still running"); }
        else if (lock == -3) snprintf(r.err, sizeof(r.err), "Not run: its lock can't be opened, so it isn't known whether it is still running");
        else if (lyn_run_task(app, index, name, &r.ms, r.err, sizeof(r.err))) r.status = "ran";
        lyn_cobrt_went_well(&at_end);
        if (lock >= 0) close(lock);
        lyn_app_free(app);
    }
    lyn_free(errors);
    free(name);
    return say(&r) ? 0 : 1;
}
