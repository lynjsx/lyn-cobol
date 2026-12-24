/* The queue with more than one worker, and the parts that talk to other programs: those programs are stand-ins in
 * this file, on 127.0.0.1. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_activity.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_cron.h"
#include "lyn_crypto.h"
#include "lyn_sandbox.h"

#include <arpa/inet.h>
#include <libcob.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
    if (cond) g_pass++; \
    else { g_fail++; fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

#define DBFILE "build/tmp/queue.sqlite"

static LynDb *fresh_db(void) {
    unlink(DBFILE); unlink(DBFILE "-wal"); unlink(DBFILE "-shm");
    return lyn_db_open(DBFILE);
}
static const char *field(LynQueue *q, int64_t id, const char *key, char out[200]) {
    LynVal *j = lyn_queue_get_job(q, id, NULL, true);
    char *s = j ? lyn_to_cstr_alloc(lyn_obj_get(j, key)) : lyn_strdup("no job");
    snprintf(out, 200, "%s", s);
    free(s);
    lyn_free(j);
    return out;
}
static bool is(LynQueue *q, int64_t id, const char *key, const char *want) {
    char got[200];
    if (strcmp(field(q, id, key, got), want) == 0) return true;
    fprintf(stderr, "       %s is %s, not %s\n", key, got, want);
    return false;
}

/* A job has ended, and the database can't be told: it doesn't run again, also not when its lease is over, and its row gets the end
 * as soon as that can be written, unless another worker has the job by then */
static void test_unsaved(void) {
    printf("  jobs that end while the database can't be written\n");
    LynDb *db = fresh_db();
    LynQueue a, b;
    lyn_queue_init(&a, db, NULL);
    lyn_queue_init(&b, db, NULL);
    db->quiet = true;
    const char *const refuse = "CREATE TRIGGER full BEFORE UPDATE ON lyn_jobs WHEN OLD.status = 'running' AND NEW.lease = '' BEGIN SELECT RAISE(ABORT, 'disk full'); END";
    int64_t id[4];
    LynVal *job[4], *result = lyn_str("sent");
    for (int i = 0; i < 4; i++) id[i] = lyn_queue_push(&a, "mail", NULL, 0, 0, NULL, NULL, i == 2 ? 1 : 3);
    for (int i = 0; i < 3; i++) job[i] = lyn_queue_pop(&a, 0); /* (each lease is over at once; an older job goes first, so:) */
    for (int i = 0; i < 3; i++) lyn_free(job[i]);
    lyn_db_exec_script(db, "UPDATE lyn_jobs SET status = 'pending', attempts = 0, lease = '', lease_until = 0");
    for (int i = 0; i < 3; i++) job[i] = lyn_queue_pop(&a, 60);
    CHECK(job[0] && job[1] && job[2] && lyn_obj_get_int(job[2], "id", 0) == id[2], "three jobs run");
    lyn_db_exec_script(db, refuse);
    CHECK(lyn_queue_complete(&a, id[0], lyn_obj_get_str(job[0], "lease", ""), result) && lyn_queue_complete(&a, id[1], lyn_obj_get_str(job[1], "lease", ""), result) &&
          lyn_queue_fail(&a, id[2], lyn_obj_get_str(job[2], "lease", ""), "no paper", true), "their ends are taken");
    CHECK(!lyn_queue_catch_up(&a) && is(&a, id[0], "status", "running"), "and can't be written yet");
    lyn_db_exec_script(db, "UPDATE lyn_jobs SET lease_until = 1 WHERE status = 'running'");
    LynVal *next = lyn_queue_pop(&a, 60);
    CHECK(next && lyn_obj_get_int(next, "id", 0) == id[3] && is(&a, id[2], "status", "running"), "the next job is another one, though their leases are over");
    CHECK(lyn_queue_pop(&a, 60) == NULL, "and then none");
    lyn_free(next);
    LynVal *theirs = lyn_queue_pop(&b, 60); /* another worker, that knows nothing of it, takes the first one over */
    CHECK(theirs && lyn_obj_get_int(theirs, "id", 0) == id[0], "another worker may have one");
    lyn_db_exec_script(db, "DROP TRIGGER full");
    CHECK(lyn_queue_catch_up(&a) && lyn_queue_catch_up(&a), "now they are written");
    CHECK(is(&a, id[0], "status", "running") && is(&a, id[0], "result", ""), "the job that another worker has is left to it");
    CHECK(is(&a, id[1], "status", "completed") && is(&a, id[1], "result", "\"sent\"") && is(&a, id[1], "attempts", "1"), "the one that ended is completed");
    CHECK(is(&a, id[2], "status", "dead") && is(&a, id[2], "last_error", "no paper"), "the one that failed for the last time has failed");
    lyn_free(theirs);
    for (int i = 0; i < 3; i++) lyn_free(job[i]);
    lyn_free(result);
    lyn_queue_free(&a);
    lyn_queue_free(&b);
    lyn_db_close(db);
}

/* A worker whose lease is over has nothing to say any more, whatever it tries */
static void test_lease(LynQueue *a, LynQueue *b, const char *where) {
    printf("  a lease that ran out (%s)\n", where);
    int64_t id = lyn_queue_push(a, "report", NULL, 0, 0, NULL, NULL, 3);
    LynVal *one = lyn_queue_pop(a, 0); /* over as soon as it begins: this worker is too slow */
    LynVal *two = lyn_queue_pop(b, 60);
    CHECK(one && two && lyn_obj_get_int(one, "id", 0) == id && lyn_obj_get_int(two, "id", 0) == id, "the second worker takes the job over");
    const char *l1 = lyn_obj_get_str(one, "lease", ""), *l2 = lyn_obj_get_str(two, "lease", "");
    CHECK(*l1 && *l2 && strcmp(l1, l2) != 0, "each has its own lease");
    LynVal *late = lyn_str("late"), *good = lyn_str("good");
    CHECK(!lyn_queue_progress(a, id, l1, 99, "late"), "late progress is refused");
    CHECK(!lyn_queue_fail(a, id, l1, "late failure", true), "a late failure is refused");
    CHECK(!lyn_queue_complete(a, id, l1, late), "a late result is refused");
    CHECK(is(a, id, "status", "running") && is(a, id, "progress", "0"), "and nothing changed");
    CHECK(lyn_queue_progress(b, id, l2, 50, "half") && is(b, id, "progress", "50"), "the worker that has it reports");
    CHECK(lyn_queue_complete(b, id, l2, good), "and finishes it");
    CHECK(!lyn_queue_complete(a, id, l1, late) && !lyn_queue_fail(a, id, l1, "late", true) && !lyn_queue_progress(a, id, l1, 1, "late"), "late after that: refused too");
    CHECK(!lyn_queue_complete(b, id, l2, late), "a job is finished once");
    CHECK(is(a, id, "status", "completed") && is(a, id, "result", "\"good\"") && is(a, id, "attempts", "2"), "the result is that of the second");
    CHECK(!lyn_queue_complete(a, id, "", late) && !lyn_queue_complete(a, id, NULL, late), "no lease, no result");
    CHECK(lyn_queue_pop(a, 60) == NULL, "nothing is left");
    lyn_free(one); lyn_free(two); lyn_free(late); lyn_free(good);

    /* every attempt dies: the job ends, and doesn't go round for ever */
    id = lyn_queue_push(a, "dies", NULL, 0, 0, NULL, NULL, 2);
    for (int i = 0; i < 2; i++) { LynVal *j = lyn_queue_pop(a, 0); CHECK(j != NULL, "an attempt"); lyn_free(j); }
    CHECK(lyn_queue_pop(a, 0) == NULL && is(a, id, "status", "dead"), "after its last attempt it is dead");

    id = lyn_queue_push(a, "fails", NULL, 0, 0, NULL, NULL, 2);
    LynVal *j = lyn_queue_pop(a, 60);
    CHECK(lyn_queue_fail(a, id, lyn_obj_get_str(j, "lease", ""), "no paper", true) && is(a, id, "status", "pending") && is(a, id, "last_error", "no paper"), "a failure waits for another try");
    CHECK(lyn_queue_pop(a, 60) == NULL, "and not at once");
    lyn_free(j);

    /* what a page reads of a job that failed: "The job failed", unless its program wrote the text for visitors. retry forgets both */
    LynVal *all = lyn_queue_list(a, 50), *own = lyn_queue_get_job(a, id, "", false);
    int right = 0;
    for (size_t i = 0; i < lyn_arr_len(all); i++) {
        const LynVal *o = lyn_arr_get(all, i);
        const char *type = lyn_obj_get_str(o, "type", ""), *said = lyn_obj_get_str(o, "last_error", "");
        right += !lyn_obj_has(o, "public_error") && !lyn_obj_has(o, "lease") && ((strcmp(type, "fails") == 0 && strcmp(said, "no paper") == 0) || (strcmp(type, "dies") == 0 && strcmp(said, "The job failed") == 0));
    }
    CHECK(right == 2 && strcmp(lyn_obj_get_str(own, "last_error", ""), "no paper") == 0, "a page reads why a job failed only when its program said it to visitors");
    lyn_free(all);
    lyn_free(own);

    /* unique keys, order, owners */
    int64_t k = lyn_queue_push(a, "mail", NULL, 0, 0, "mail-1", "ann", 3);
    CHECK(k > 0 && lyn_queue_push(b, "mail", NULL, 0, 0, "mail-1", "ann", 3) == k, "the same key is the same job");
    int64_t hi = lyn_queue_push(a, "mail", NULL, 9, 0, NULL, "ann", 3);
    j = lyn_queue_pop(a, 60);
    CHECK(lyn_obj_get_int(j, "id", 0) == hi, "a higher priority goes first");
    lyn_free(j);
    j = lyn_queue_pop(a, 60);
    CHECK(lyn_queue_push(b, "mail", NULL, 0, 0, "mail-1", "ann", 3) == k, "also while it runs");
    CHECK(lyn_queue_complete(a, k, lyn_obj_get_str(j, "lease", ""), NULL), "done");
    CHECK(lyn_queue_push(b, "mail", NULL, 0, 9999, "mail-1", "ann", 3) != k, "after that the key is free again");
    CHECK(lyn_queue_pop(b, 60) == NULL, "a delayed job waits");
    lyn_free(j);
    j = lyn_queue_get_job(a, k, "ann", false);
    CHECK(j && !lyn_obj_has(j, "lease"), "the owner sees the job, not the lease");
    lyn_free(j);
    CHECK(!lyn_queue_get_job(a, k, "bob", false) && !lyn_queue_get_job(a, k, "", false) && !lyn_queue_get_job(a, k, NULL, false), "others don't");
}

/* Many workers, each with a connection of its own, as queue:work has */
#define JOBS 300
static atomic_int g_claims[JOBS + 1];
static void *claim(void *arg) {
    LynDb *db = lyn_db_open(DBFILE);
    LynQueue q;
    lyn_queue_init(&q, db, NULL);
    (void)arg;
    for (int idle = 0; idle < 20;) {
        LynVal *j = lyn_queue_pop(&q, 60);
        if (!j) { idle++; struct timespec t = {0, 2000000}; nanosleep(&t, NULL); continue; }
        int64_t id = lyn_obj_get_int(j, "id", 0);
        if (id >= 1 && id <= JOBS) atomic_fetch_add(&g_claims[id], 1);
        if (!lyn_queue_complete(&q, id, lyn_obj_get_str(j, "lease", ""), NULL)) atomic_fetch_add(&g_claims[0], 1);
        lyn_free(j);
    }
    lyn_queue_free(&q);
    lyn_db_close(db);
    return NULL;
}
static void *push_same(void *arg) {
    LynDb *db = lyn_db_open(DBFILE);
    LynQueue q;
    lyn_queue_init(&q, db, NULL);
    *(int64_t *)arg = lyn_queue_push(&q, "once", NULL, 0, 9999, "only-one", NULL, 3);
    lyn_queue_free(&q);
    lyn_db_close(db);
    return NULL;
}
static void test_queue(void) {
    printf("[1] Queue\n");
    LynQueue mem, a, b;
    lyn_queue_init(&mem, NULL, NULL);
    test_lease(&mem, &mem, "in memory");
    lyn_queue_free(&mem);
    LynDb *da = fresh_db(), *db = lyn_db_open(DBFILE);
    lyn_queue_init(&a, da, NULL);
    lyn_queue_init(&b, db, NULL);
    test_lease(&a, &b, "two connections to one database");
    lyn_queue_free(&b); lyn_db_close(db);
    lyn_queue_free(&a); lyn_db_close(da);

    da = fresh_db();
    lyn_queue_init(&a, da, NULL);
    for (int i = 0; i < JOBS; i++) lyn_queue_push(&a, "work", NULL, 0, 0, NULL, NULL, 3);
    pthread_t th[8];
    for (int i = 0; i < 8; i++) pthread_create(&th[i], NULL, claim, NULL);
    for (int i = 0; i < 8; i++) pthread_join(th[i], NULL);
    int once = 0;
    for (int i = 1; i <= JOBS; i++) once += atomic_load(&g_claims[i]) == 1;
    CHECK(once == JOBS && atomic_load(&g_claims[0]) == 0, "eight workers: every job is claimed once and finished once");
    int64_t got[8];
    for (int i = 0; i < 8; i++) pthread_create(&th[i], NULL, push_same, &got[i]);
    bool same = true;
    for (int i = 0; i < 8; i++) { pthread_join(th[i], NULL); same = same && got[i] == got[0] && got[i] > 0; }
    LynVal *n = lyn_db_query_one(da, "SELECT COUNT(*) AS n FROM lyn_jobs WHERE unique_key='only-one'", NULL);
    CHECK(same && lyn_obj_get_int(n, "n", 0) == 1, "eight pushes with one key: one job");
    lyn_free(n);
    lyn_queue_free(&a);
    /* a table from before there were leases */
    lyn_db_exec_script(da, "DROP TABLE lyn_jobs; CREATE TABLE lyn_jobs (id INTEGER PRIMARY KEY AUTOINCREMENT, type TEXT NOT NULL, payload TEXT NOT NULL,"
        "status TEXT NOT NULL DEFAULT 'pending', priority INTEGER NOT NULL DEFAULT 0, unique_key TEXT, owner_id TEXT DEFAULT '', attempts INTEGER NOT NULL DEFAULT 0,"
        "max_attempts INTEGER NOT NULL DEFAULT 3, progress INTEGER NOT NULL DEFAULT 0, progress_msg TEXT DEFAULT '', result TEXT DEFAULT '', last_error TEXT DEFAULT '',"
        "available_at INTEGER NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);"
        "INSERT INTO lyn_jobs (type,payload,available_at,created_at,updated_at) VALUES ('old','{}',0,0,0);");
    lyn_queue_init(&a, da, NULL);
    LynVal *j = lyn_queue_pop(&a, 60);
    CHECK(j && lyn_queue_complete(&a, lyn_obj_get_int(j, "id", 0), lyn_obj_get_str(j, "lease", ""), NULL), "a queue from before leases goes on");
    lyn_free(j);
    lyn_queue_free(&a);
    lyn_db_close(da);
}

/* ---------------- Stand-ins ---------------- */

typedef struct {
    int         fd, port;
    const char *refuse;      /* answers 550 to the line that starts with this */
    LynBuf      heard;
    LynVal     *store;       /* Redis */
    bool        redis;
    atomic_bool stop;
    pthread_t   th;
} StandIn;

static bool line_from(int fd, char *out, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap && recv(fd, out + n, 1, 0) == 1) if (out[n++] == '\n') { out[n] = '\0'; return true; }
    return false;
}
static void say(int fd, const char *s) { if (send(fd, s, strlen(s), 0) < 0) perror("stand-in"); }

static void mail_session(StandIn *s, int fd) {
    char line[2048];
    bool data = false;
    say(fd, "220 stand-in\r\n");
    while (line_from(fd, line, sizeof(line))) {
        lynbuf_puts(&s->heard, line);
        if (data) { if (strcmp(line, ".\r\n") == 0) { data = false; say(fd, "250 kept\r\n"); } continue; }
        if (s->refuse && strncmp(line, s->refuse, strlen(s->refuse)) == 0) say(fd, "550 no\r\n");
        else if (strncmp(line, "EHLO", 4) == 0) say(fd, "250-stand-in\r\n250-8BITMIME\r\n250 OK\r\n");
        else if (strncmp(line, "DATA", 4) == 0) { data = true; say(fd, "354 go on\r\n"); }
        else if (strncmp(line, "QUIT", 4) == 0) { say(fd, "221 bye\r\n"); return; }
        else say(fd, "250 OK\r\n");
    }
}
static void redis_session(StandIn *s, int fd) {
    char line[256], *arg[8] = {0};
    if (!line_from(fd, line, sizeof(line))) return;
    int n = atoi(line + 1);
    for (int i = 0; i < n && i < 8; i++) {
        if (!line_from(fd, line, sizeof(line))) return;
        size_t len = (size_t)atoi(line + 1);
        arg[i] = calloc(1, len + 3);
        for (size_t got = 0; got < len + 2;) { ssize_t r = recv(fd, arg[i] + got, len + 2 - got, 0); if (r <= 0) return; got += (size_t)r; }
        arg[i][len] = '\0';
    }
    if (strcmp(arg[0], "SET") == 0) { lyn_obj_set_str(s->store, arg[1], arg[2]); lynbuf_appendf(&s->heard, "%s %s;", n > 3 ? arg[3] : "", n > 4 ? arg[4] : ""); say(fd, "+OK\r\n"); }
    else if (strcmp(arg[0], "GET") == 0) {
        const char *v = lyn_obj_get_str(s->store, arg[1], NULL);
        LynBuf b; lynbuf_init(&b);
        if (v) lynbuf_appendf(&b, "$%zu\r\n%s\r\n", strlen(v), v); else lynbuf_puts(&b, "$-1\r\n");
        say(fd, b.data); lynbuf_free(&b);
    } else if (strcmp(arg[0], "DEL") == 0) { lyn_obj_del(s->store, arg[1]); say(fd, ":1\r\n"); }
    else say(fd, "-ERR unknown\r\n");
    for (int i = 0; i < 8; i++) free(arg[i]);
}
static void *stand_in(void *arg) {
    StandIn *s = arg;
    while (!atomic_load(&s->stop)) {
        int fd = accept(s->fd, NULL, NULL);
        if (fd < 0) break;
        if (atomic_load(&s->stop)) { close(fd); break; }
        if (s->redis) redis_session(s, fd); else mail_session(s, fd);
        close(fd);
    }
    return NULL;
}
static void begin(StandIn *s, bool redis, const char *refuse) {
    struct sockaddr_in a = {0};
    socklen_t n = sizeof(a);
    memset(s, 0, sizeof(*s));
    s->redis = redis; s->refuse = refuse; s->store = lyn_obj();
    lynbuf_init(&s->heard);
    lynbuf_puts(&s->heard, "");
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    s->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (bind(s->fd, (struct sockaddr *)&a, sizeof(a)) || listen(s->fd, 8) || getsockname(s->fd, (struct sockaddr *)&a, &n)) { perror("stand-in"); exit(1); }
    s->port = ntohs(a.sin_port);
    pthread_create(&s->th, NULL, stand_in, s);
}
static void end(StandIn *s) {
    struct sockaddr_in a = {0};
    atomic_store(&s->stop, true);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)s->port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a))) perror("stand-in");
    close(fd);
    pthread_join(s->th, NULL);
    close(s->fd);
    lynbuf_free(&s->heard);
    lyn_free(s->store);
}

static void test_mail(void) {
    printf("[2] Mail, to a relay that is a stand-in\n");
    StandIn s;
    LynMailer m;
    begin(&s, false, NULL);
    lyn_mailer_init_smtp(&m, "127.0.0.1", s.port);
    CHECK(lyn_mailer_send(&m, "Shop <shop@example.com>", "Ann <ann@example.com>", "Grüße", "one\n.two\n..\nMAIL FROM:<x@y>", false), "a mail goes out");
    CHECK(strstr(s.heard.data, "MAIL FROM:<shop@example.com>\r\n") && strstr(s.heard.data, "RCPT TO:<ann@example.com>\r\n"), "with the bare addresses");
    CHECK(strstr(s.heard.data, "\r\n..two\r\n...\r\nMAIL FROM:<x@y>\r\n.\r\n") != NULL, "lines that begin with a dot stay in the mail");
    CHECK(strstr(s.heard.data, "Subject: =?utf-8?B?") != NULL, "a subject that isn't ASCII is encoded");
    size_t before = s.heard.len;
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "ann@example.com\r\nRCPT TO:<bob@example.com>", "x", "y", false), "no line ends in an address");
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "ann@example.com> <bob@example.com", "x", "y", false), "no second address");
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "Ann <ann@example.com> ben@example.com", "x", "y", false), "nothing behind the address");
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "ann@example.com", "x\r\nBcc: bob@example.com", "y", false), "no line ends in the subject");
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "nobody", "x", "y", false), "an address has an @");
    CHECK(s.heard.len == before, "and none of those reached the relay");
    lyn_mailer_free(&m);
    end(&s);
    begin(&s, false, "RCPT");
    lyn_mailer_init_smtp(&m, "127.0.0.1", s.port);
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "ann@example.com", "x", "y", false), "a relay that refuses is a mail not sent");
    lyn_mailer_free(&m);
    end(&s);
    unlink("build/tmp/mail/out.log");
    lyn_mailer_init_log(&m, "build/tmp/mail/out.log");
    CHECK(lyn_mailer_send(&m, "shop@example.com", "ann@example.com", "x", "y", true), "to a file");
    struct stat st;
    CHECK(stat("build/tmp/mail/out.log", &st) == 0 && (st.st_mode & 0777) == 0600, "that only the owner reads");
    lyn_mailer_free(&m);
    lyn_mailer_init_none(&m);
    CHECK(!lyn_mailer_send(&m, "shop@example.com", "ann@example.com", "x", "y", false), "without a driver nothing is sent, and it says so");
    lyn_mailer_free(&m);
}

static void test_cache(void) {
    printf("[3] Cache: memory, files, and Redis as a stand-in\n");
    StandIn s;
    begin(&s, true, NULL);
    for (int kind = 0; kind < 3; kind++) {
        LynCache c;
        if (kind == 0) lyn_cache_init_mem(&c);
        else if (kind == 1) { lyn_mkdir_p("build/tmp/cache"); lyn_cache_init_file(&c, "build/tmp/cache"); }
        else lyn_cache_init_redis(&c, "127.0.0.1", s.port);
        LynVal *v = lyn_json_parse("{\"b\":[1,2.5,\"x\\r\\n$5\"],\"a\":null}", NULL, 0), *got;
        CHECK(lyn_cache_set(&c, "k ../x\r\nDEL y", v, 60), "set");
        got = lyn_cache_get(&c, "k ../x\r\nDEL y");
        char *a = lyn_json_stringify(v), *b = got ? lyn_json_stringify(got) : lyn_strdup("nothing");
        CHECK(strcmp(a, b) == 0, "what went in comes out, also with line ends in the key and the value");
        free(a); free(b); lyn_free(got);
        lyn_cache_del(&c, "k ../x\r\nDEL y");
        got = lyn_cache_get(&c, "k ../x\r\nDEL y");
        CHECK(!got, "deleted");
        lyn_free(got);
        if (kind < 2) {
            lyn_cache_set(&c, "short", v, 1);
            struct timespec t = {1, 100000000};
            nanosleep(&t, NULL);
            got = lyn_cache_get(&c, "short");
            CHECK(!got, "over after its time");
            lyn_free(got);
        } else CHECK(strstr(s.heard.data, "EX 60;") != NULL, "Redis is told the time");
        lyn_free(v);
        lyn_cache_free(&c);
    }
    end(&s);
    LynCache c;
    lyn_cache_init_redis(&c, "127.0.0.1", s.port); /* nobody is there any more */
    LynVal *v = lyn_int(1);
    CHECK(!lyn_cache_set(&c, "k", v, 60) && !lyn_cache_get(&c, "k"), "without Redis the cache is empty, and nothing breaks");
    lyn_free(v);
    lyn_cache_free(&c);
}

static void test_rules(void) {
    printf("[4] Validation, times, addresses, limits, passwords\n");
    static const struct { const char *data, *rules; bool ok; } V[] = {
        {"{\"a\":\"x\"}", "{\"a\":\"required\"}", true}, {"{\"a\":\"\"}", "{\"a\":\"required\"}", false}, {"{}", "{\"a\":\"required\"}", false}, {"{}", "{\"a\":\"email\"}", true},
        {"{\"a\":\"ann@example.com\"}", "{\"a\":\"email\"}", true}, {"{\"a\":\"ann@com\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"a@b@c.d\"}", "{\"a\":\"email\"}", false},
        {"{\"a\":\"12\"}", "{\"a\":\"integer|min:13\"}", false}, {"{\"a\":\"12\"}", "{\"a\":\"integer|max:12\"}", true}, {"{\"a\":\"1.5\"}", "{\"a\":\"integer\"}", false},
        {"{\"a\":\"1e5\"}", "{\"a\":\"numeric\"}", false}, {"{\"a\":\"nan\"}", "{\"a\":\"numeric\"}", false}, {"{\"a\":\"0x1\"}", "{\"a\":\"numeric\"}", false}, {"{\"a\":\"-3.5\"}", "{\"a\":\"numeric\"}", true},
        {"{\"a\":\"ñañañ\"}", "{\"a\":\"max:5\"}", true}, {"{\"a\":\"abcdef\"}", "{\"a\":\"max:5\"}", false}, {"{\"a\":[1,2]}", "{\"a\":\"min:3\"}", false}, {"{\"a\":[]}", "{\"a\":\"required\"}", false},
        {"{\"a\":\"b\"}", "{\"a\":\"in:a,b\"}", true}, {"{\"a\":\"a,b\"}", "{\"a\":\"in:a,b\"}", false}, {"{\"a\":\"x\"}", "{\"a\":\"requird\"}", false}, {"{\"a\":\"x\"}", "{\"a\":\"min:abc\"}", false},
        {"{\"a\":\"https://example.com/x\"}", "{\"a\":\"url\"}", true}, {"{\"a\":\"javascript:alert(1)\"}", "{\"a\":\"url\"}", false}, {"{\"a\":\"http://\"}", "{\"a\":\"url\"}", false},
        /* a line break at the end, a blank or a NUL isn't part of any of them */
        {"{\"a\":\"ann@example.com\\n\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"ann@example.com\\r\\nBcc: x@example.com\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"ann@example.com \"}", "{\"a\":\"email\"}", false},
        {"{\"a\":\"an n@example.com\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"ann@exam\\tple.com\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"añn@example.com\"}", "{\"a\":\"email\"}", true},
        {"{\"a\":\"12\\n\"}", "{\"a\":\"numeric\"}", false}, {"{\"a\":\"12\\n\"}", "{\"a\":\"integer\"}", false}, {"{\"a\":\"b\\n\"}", "{\"a\":\"in:a,b\"}", false},
        {"{\"a\":\"https://example.com/x\\n\"}", "{\"a\":\"url\"}", false}, {"{\"a\":\"https://example.com/\\tx\"}", "{\"a\":\"url\"}", false}, {"{\"a\":\"two\\nlines\"}", "{\"a\":\"required|max:9\"}", true},
        {"{\"a\":\"b\\u0000c\"}", "{\"a\":\"in:a,b\"}", false}, {"{\"a\":\"abc\\u0000defghi\"}", "{\"a\":\"max:5\"}", false}, {"{\"a\":\"ann@example.com\\u0000\"}", "{\"a\":\"email\"}", false}, {"{\"a\":\"\\u0000\"}", "{\"a\":\"max:5\"}", false}};
    for (size_t i = 0; i < sizeof(V) / sizeof(*V); i++) {
        LynVal *d = lyn_json_parse(V[i].data, NULL, 0), *r = lyn_json_parse(V[i].rules, NULL, 0), *res = lyn_validate(d, r);
        char what[200];
        snprintf(what, sizeof(what), "%s with %s is %s", V[i].data, V[i].rules, V[i].ok ? "fine" : "wrong");
        CHECK(lyn_obj_get_bool(res, "valid", false) == V[i].ok, what);
        lyn_free(d); lyn_free(r); lyn_free(res);
    }

    static const struct { const char *cron; int min, hour, mday, mon, wday; bool now; } C[] = {
        {"*/15 * * * *", 45, 3, 1, 1, 1, true}, {"*/15 * * * *", 46, 3, 1, 1, 1, false}, {"0 0 1,15 * *", 0, 0, 15, 4, 3, true}, {"0 9 * * 7", 0, 9, 3, 2, 0, true}, {"0 9 * * 0", 0, 9, 3, 2, 0, true},
        {"0 9 13 * 5", 0, 9, 13, 2, 1, true}, {"0 9 13 * 5", 0, 9, 14, 2, 5, true}, {"0 9 13 * 5", 0, 9, 14, 2, 4, false}, {"5-10/5 * * * *", 10, 0, 1, 1, 1, true}, {"0 0 29 2 *", 0, 0, 29, 2, 1, true},
        {"*/4294967297 * * * *", 0, 3, 1, 1, 1, true}, {"*/4294967297 * * * *", 1, 3, 1, 1, 1, false}, {"1/2147483647 * * * *", 1, 3, 1, 1, 1, true}, {"1/2147483647 * * * *", 2, 3, 1, 1, 1, false}};
    for (size_t i = 0; i < sizeof(C) / sizeof(*C); i++) {
        struct tm t = {0};
        t.tm_min = C[i].min; t.tm_hour = C[i].hour; t.tm_mday = C[i].mday; t.tm_mon = C[i].mon - 1; t.tm_wday = C[i].wday;
        CHECK(lyn_cron_matches(C[i].cron, &t) == C[i].now, C[i].cron);
    }
    static const char *const BAD[] = {"", "* * * *", "* * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "* * * 13 *", "* * * * 8", "5-1 * * * *", "*/0 * * * *", "a * * * *", "1, * * * *", "@daily",
        "4294967296 * * * *", "0-4294967296 * * * *", "* * * * 4294967303", "99999999999999999999 * * * *"};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(*BAD); i++) CHECK(!lyn_cron_valid(BAD[i]), BAD[i]);

    /* only looked at, never connected to */
    static const struct { const char *url; bool ok; } U[] = {
        {"https://example.com/x?y=1", true}, {"http://93.184.216.34/", true}, {"http://localhost/", false}, {"http://LOCALHOST./", false}, {"http://127.1/", false}, {"http://2130706433/", false}, {"http://0x7f000001/", false},
        {"http://0177.0.0.1/", false}, {"http://10.1.2.3/", false}, {"http://172.31.0.1/", false}, {"http://172.32.0.1/", true}, {"http://192.168.1.1/", false}, {"http://169.254.169.254/", false}, {"http://[::1]/", false}, {"http://[::ffff:127.0.0.1]/", false},
        {"http://[64:ff9b::7f00:1]/", false}, {"http://[fd00::1]/", false}, {"http://[fe80::1]/", false}, {"http://0.0.0.0/", false}, {"http://user@example.com/", false}, {"http://example.com\\@127.0.0.1/", false}, {"http://intranet/", false},
        {"http://db.internal/", false}, {"http://localhost?x", false}, {"http://localhost#x", false}, {"http://a@b@localhost/", false}, {"http://127.0.0.1.?x", false}, {"http://fda.example/", true}, {"http://10.example/", true}, {"ftp://example.com/", false}, {"gopher://127.0.0.1/", false}, {"//example.com/", false}, {"http://exa mple.com/", false}, {"http://example.com/\r\nX: y", false}, {"http://", false}, {"", false}};
    for (size_t i = 0; i < sizeof(U) / sizeof(*U); i++) { char e[160]; CHECK(lyn_outbound_url_allowed(U[i].url, false, e, sizeof(e)) == U[i].ok, U[i].url); }

    LynRateLimiter rl;
    lyn_rl_init(&rl);
    int again = 0, yes = 0;
    for (int i = 0; i < 5; i++) yes += lyn_rl_allow(&rl, "ann", 3, 1, &again);
    CHECK(yes == 3 && again == 1, "three in a second, and when to come back");
    CHECK(lyn_rl_allow(&rl, "bob", 3, 1, NULL), "others have their own count");
    struct timespec t = {1, 100000000};
    nanosleep(&t, NULL);
    CHECK(lyn_rl_allow(&rl, "ann", 3, 1, NULL), "and after a second again");
    for (int i = 0; i < 3000; i++) { char k[24]; snprintf(k, sizeof(k), "k%d", i); lyn_rl_allow(&rl, k, 3, 60, NULL); }
    lyn_rl_free(&rl);

    /* asking how many there were adds none, and one that is cleared starts anew */
    lyn_rl_init(&rl);
    for (int i = 0; i < 5; i++) lyn_rl_allow(&rl, "ann", 3, 60, NULL);
    for (int i = 0; i < 5; i++) CHECK(lyn_rl_hits(&rl, "ann", 60) == 3, "how many tries counted: those that were refused didn't");
    CHECK(lyn_rl_hits(&rl, "bob", 60) == 0 && lyn_rl_hits(&rl, NULL, 60) == 0 && lyn_rl_hits(NULL, "ann", 60) == 0, "none of somebody who wasn't there");
    LynVal *once = lyn_arr();
    lyn_arr_push(once, lyn_int((int64_t)time(NULL) - 100));
    lyn_obj_set(rl.buckets, "earlier", once);
    CHECK(lyn_rl_hits(&rl, "earlier", 60) == 0 && lyn_rl_hits(&rl, "earlier", 3600) == 1, "only those of the time that is asked about");
    lyn_rl_clear(&rl, "ann");
    lyn_rl_clear(&rl, "bob");
    CHECK(lyn_rl_hits(&rl, "ann", 60) == 0 && lyn_rl_allow(&rl, "ann", 3, 60, NULL), "cleared");
    lyn_rl_free(&rl);

    /* what is forgotten when many came by, and what begins with keep| */
    static const struct { const char *key; int64_t ago; bool stays; } AGO[] = {{"quiet", 7200, false}, {"lately", 600, true}, {"keep|week", 7 * 86400, true}, {"keep|month", 31 * 86400, false}};
    for (int many = 999; many <= 100000; many = many == 999 ? 1000 : many * 100) {
        lyn_rl_init(&rl);
        for (size_t i = 0; i < sizeof(AGO) / sizeof(*AGO); i++) {
            LynVal *when = lyn_arr();
            lyn_arr_push(when, lyn_int((int64_t)time(NULL) - AGO[i].ago));
            lyn_obj_set(rl.buckets, AGO[i].key, when);
        }
        for (int i = 4; i < many; i++) { char k[24]; snprintf(k, sizeof(k), "k%d", i); LynVal *when = lyn_arr(); lyn_arr_push(when, lyn_int((int64_t)time(NULL))); lyn_obj_set(rl.buckets, k, when); }
        lyn_rl_allow(&rl, "one more", 3, 60, NULL);
        for (size_t i = 0; i < sizeof(AGO) / sizeof(*AGO); i++) {
            /* with 999 nothing goes; with 100,000 the older half goes too, but not what is kept */
            bool there = many < 1000 || (AGO[i].stays && (many < 100000 || strncmp(AGO[i].key, "keep|", 5) == 0));
            if (lyn_obj_has(rl.buckets, AGO[i].key) != there) { printf("  %s of %d\n", AGO[i].key, many); CHECK(false, "What is forgotten when many came by"); }
        }
        CHECK(lyn_obj_has(rl.buckets, "one more") && rl.buckets->u.o.len < 100000, "never more than 100,000");
        CHECK(lyn_obj_has(rl.buckets, "k10") == (many < 100000), "at 100,000 the older half goes");
        lyn_rl_free(&rl);
    }

    /* S10 */
    setenv("LYN_PBKDF2_ITERS", "10000", 1);
    char *h = lyn_password_hash("a password");
    CHECK(strstr(h, "$600000$") != NULL, "LYN_PBKDF2_ITERS can't ask for fewer rounds than 600,000");
    free(h);
    unsetenv("LYN_PBKDF2_ITERS");
    h = lyn_password_hash_iters("a password", 10000);
    CHECK(lyn_password_verify("a password", h) && lyn_password_needs_rehash(h), "a hash with fewer rounds still opens, and asks to be made anew");
    free(h);
}

/* ---- what the languages with the same C code share: the tables of lyn-cpp's tests/run_core_tests.c */
/* Which of these files a process reads that is confined to dir, as the compiler cobc or (NULL) as a demo that runs; one bit each, -1: it wasn't confined */
static int reads_when_confined(const char *dir, const char *cobc, const char *const *files, int n) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        char why[200] = "";
        int got = 0;
        if (!(cobc ? lyn_sandbox_compiler(dir, cobc, why, sizeof(why)) : lyn_sandbox(dir, why, sizeof(why)))) _exit(*why ? 255 : 254);
        for (int i = 0; i < n; i++) if (access(files[i], F_OK) == 0) { FILE *f = fopen(files[i], "r"); if (f && fgetc(f) == 'x') got |= 1 << i; if (f) fclose(f); }
        _exit(got);
    }
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return -2;
    return WEXITSTATUS(st) == 255 ? -1 : WEXITSTATUS(st);
}

static void note_table(const char *table, bool is_write, void *ud) { if (is_write) lyn_arr_push(ud, lyn_str(table)); }

static bool masks(const LynEnv *env, const char *text, const char *want) {
    char *got = lyn_mask_message(env, text);
    bool same = strcmp(got, want) == 0;
    if (!same) fprintf(stderr, "  \"%s\"\n  is \"%s\"\n", text, got);
    free(got);
    return same;
}

/* The first minute that matches, looked for one by one */
static int64_t next_by_minute(const char *expr, int64_t now, int days) {
    for (int64_t m = (now / 60 + 1) * 60; m < now + days * (int64_t)86400; m += 60) {
        time_t tt = (time_t)m;
        struct tm t;
        localtime_r(&tt, &t);
        if (lyn_cron_matches(expr, &t)) return m;
    }
    return 0;
}


static void test_shared(void) {
    printf("[5] Roles that aren't there, confined programs, masking, the next run\n");
    LynDb *db = lyn_db_open(":memory:");
    LynPermissions *perms = lyn_perms_create(db);
    CHECK(lyn_perms_ensure_schema(perms), "the tables of the roles");
    lyn_perms_define_role(perms, "editor", "Content editor");
    lyn_perms_grant_role(perms, "editor", "posts.*");
    lyn_perms_deny_role(perms, "editor", "posts.delete");
    /* Rows of a role or a group that isn't there (written by hand, or by an earlier version) give nobody a permission */
    static const char *const LOOSE[] = {
        "INSERT INTO lyn_role_permissions (role_name, permission_name) VALUES ('ghost', '*')", "INSERT INTO lyn_user_roles VALUES ('11', 'ghost')",
        "INSERT INTO lyn_user_group_roles VALUES (77, 'editor')", "INSERT INTO lyn_user_group_members VALUES (77, '12')",
        "INSERT INTO lyn_user_groups (id, name, slug) VALUES (5, 'Desk', 'desk')", "INSERT INTO lyn_user_group_roles VALUES (5, 'editor')",
        "INSERT INTO lyn_user_group_members VALUES (5, '13')", NULL};
    for (int i = 0; LOOSE[i]; i++) CHECK(lyn_db_exec(db, LOOSE[i], NULL) >= 0, LOOSE[i]);
    CHECK(!lyn_perms_can(perms, "11", "posts.edit"), "A role that isn't there gives nothing");
    CHECK(!lyn_perms_can(perms, "12", "posts.edit"), "Nor does a group that isn't");
    CHECK(lyn_perms_can(perms, "13", "posts.edit") && !lyn_perms_can(perms, "13", "posts.delete"), "One that is does");
    LynVal *none = lyn_perms_effective_set(perms, "12"), *ghosts = lyn_perms_effective_set(perms, "11");
    CHECK(lyn_arr_len(none) == 0 && lyn_arr_len(ghosts) == 0, "The lists say so too");
    lyn_free(none); lyn_free(ghosts);
    /* What can't be read isn't "nothing": it may be what denies it. Each of these has posts.*, and is denied one of them in
     * another table: the table is away, or its rows can be read as far as the denial */
    static const struct { const char *user, *role, *denied, *table, *rows; } DENIED[] = {
        {"13", NULL, "posts.publish", "lyn_user_permissions", "effect = 'allow'"}, {"14", "editor", "posts.delete", "lyn_role_permissions", "effect = 'allow'"},
        {"15", NULL, "posts.delete", "lyn_user_roles", "0"}, {"16", NULL, "posts.delete", "lyn_user_group_members", "0"}};
    static const char *const OWN[] = {
        "INSERT INTO lyn_user_permissions VALUES ('13', 'posts.read', 'allow'), ('13', 'posts.publish', 'deny'), ('14', 'posts.*', 'allow'), ('15', 'posts.*', 'allow'), ('16', 'posts.*', 'allow')",
        "INSERT INTO lyn_user_roles VALUES ('15', 'editor')", "INSERT INTO lyn_user_group_members VALUES (5, '16')", NULL};
    for (int i = 0; OWN[i]; i++) CHECK(lyn_db_exec(db, OWN[i], NULL) >= 0, OWN[i]);
    db->quiet = true;
    for (size_t i = 0; i < 2 * sizeof(DENIED) / sizeof(*DENIED); i++) {
        const char *user = DENIED[i / 2].user, *role = DENIED[i / 2].role, *denied = DENIED[i / 2].denied, *table = DENIED[i / 2].table;
        char sql[400];
        bool before = lyn_perms_can_as(perms, user, role, "posts.edit") && !lyn_perms_can_as(perms, user, role, denied);
        snprintf(sql, sizeof(sql), "ALTER TABLE %s RENAME TO kept", table);
        bool made = lyn_db_exec(db, sql, NULL) >= 0;
        snprintf(sql, sizeof(sql), "CREATE VIEW %s AS SELECT * FROM kept WHERE %s UNION ALL SELECT * FROM kept WHERE NOT (%s) AND abs(-9223372036854775807 - (rowid > 0)) > 0", table, DENIED[i / 2].rows, DENIED[i / 2].rows);
        if (i % 2) made = made && lyn_db_exec(db, sql, NULL) >= 0;
        LynVal *said = lyn_perms_inspect_as(perms, user, role, denied), *other = lyn_perms_inspect_as(perms, user, role, "posts.edit");
        bool refused = !lyn_obj_get_bool(said, "allowed", true) && !lyn_obj_get_bool(other, "allowed", true) && !lyn_perms_can_as(perms, user, role, "none|posts.*");
        if (!made || !before || !refused || strcmp(lyn_obj_get_str(said, "reason", ""), "UNREADABLE") != 0)
            fprintf(stderr, "  %s %s: made %d, before %d, refused %d: %s\n", table, i % 2 ? "halfway" : "away", made, before, refused, lyn_obj_get_str(said, "reason", ""));
        CHECK(made && before && refused && strcmp(lyn_obj_get_str(said, "reason", ""), "UNREADABLE") == 0, "A denial that can't be read isn't none");
        lyn_free(said); lyn_free(other);
        if (i % 2) { snprintf(sql, sizeof(sql), "DROP VIEW %s", table); lyn_db_exec(db, sql, NULL); }
        snprintf(sql, sizeof(sql), "ALTER TABLE kept RENAME TO %s", table);
        CHECK(lyn_db_exec(db, sql, NULL) >= 0 && lyn_perms_can_as(perms, user, role, "posts.edit") && !lyn_perms_can_as(perms, user, role, denied), "And it is as before when it can be read again");
    }
    db->quiet = false;
    lyn_perms_free(perms);
    /* Several statements in one text: with a list of values, also an empty one, none of them runs */
    static const struct { const char *sql, *values; int64_t gives; const char *rows; } EXEC[] = {
        {"CREATE TABLE sent (x); INSERT INTO sent VALUES (1); INSERT INTO sent VALUES (2)", NULL, 0, "[1,2]"}, {"INSERT INTO sent VALUES (3); INSERT INTO sent VALUES (4)", "[]", -1, "[1,2]"}, {"DELETE FROM sent WHERE x = 1; DROP TABLE sent", "{}", -1, "[1,2]"},
        {"INSERT INTO sent VALUES (?); DELETE FROM sent", "[5]", -1, "[1,2]"}, {"INSERT INTO sent VALUES (:x); DELETE FROM sent", "{\"x\":5}", -1, "[1,2]"}, {"INSERT INTO sent VALUES (?); no sql", "[5]", -1, "[1,2]"},
        {"INSERT INTO sent VALUES (?);  -- one more\n /* and that's all */ ; ", "[4]", 1, "[1,2,4]"}, {"DELETE FROM sent WHERE x > 2;", "[]", 1, "[1,2]"}, {"UPDATE sent SET x = x + 1 ;\n", NULL, 2, "[2,3]"}, {"INSERT INTO sent VALUES (9); no sql", NULL, -1, "[2,3,9]"}};
    db->quiet = true;
    for (size_t i = 0; i < sizeof(EXEC) / sizeof(*EXEC); i++) {
        LynVal *values = EXEC[i].values ? lyn_json_parse(EXEC[i].values, NULL, 0) : NULL, *list = lyn_arr();
        int64_t gave = lyn_db_exec(db, EXEC[i].sql, values);
        char why[200];
        snprintf(why, sizeof(why), "%s", db->last_err);
        LynVal *rows = lyn_db_query(db, "SELECT x FROM sent ORDER BY x", NULL);
        for (size_t k = 0; k < lyn_arr_len(rows); k++) lyn_arr_push(list, lyn_int(lyn_obj_get_int(lyn_arr_get(rows, k), "x", 0)));
        char *now = lyn_json_stringify(list);
        if (gave != EXEC[i].gives || strcmp(now, EXEC[i].rows) != 0) fprintf(stderr, "  gave %lld, and there is %s\n", (long long)gave, now);
        CHECK(gave == EXEC[i].gives && strcmp(now, EXEC[i].rows) == 0, EXEC[i].sql);
        CHECK(gave >= 0 || strcmp(why, EXEC[i].values ? "this is more than one statement, and none of them ran: LYN-DB-EXEC-SCRIPT runs several, without values" : "near \"no\": syntax error") == 0, "and it says why");
        free(now); lyn_free(list); lyn_free(rows); lyn_free(values);
    }
    db->quiet = false;
    LynVal *num = lyn_double(1e300);
    bool all = lyn_to_int(num) == INT64_MAX; lyn_free(num);
    num = lyn_double(-1e300); all = all && lyn_to_int(num) == INT64_MIN; lyn_free(num);
    num = lyn_double(NAN); all = all && lyn_to_int(num) == 0; lyn_free(num);
    CHECK(all, "A number no int64_t holds");

    /* A job's payload is JSON in a table: every character of a text comes back, also one of a zero byte; what isn't UTF-8 (a field cut in
     * the middle of one) becomes U+FFFD, so that it stays JSON */
    char bytes[131];
    for (int i = 0; i < 128; i++) bytes[i] = (char)i;
    memcpy(bytes + 128, "\xC3\xB1\xC3", 3);
    LynVal *sent = lyn_obj();
    lyn_obj_set(sent, "file", lyn_strn(bytes, 131));
    char *stored = lyn_json_stringify(sent);
    LynVal *row_in = lyn_arr();
    lyn_arr_push(row_in, lyn_str(stored));
    LynVal *kept = lyn_db_query_one(db, "SELECT ? AS payload", row_in), *parsed = lyn_json_parse(lyn_obj_get_str(kept, "payload", ""), NULL, 0);
    const LynVal *file = lyn_obj_get(parsed, "file");
    CHECK(file && file->type == LYN_STR && file->u.s.len == 133 && memcmp(file->u.s.ptr, bytes, 130) == 0 && memcmp(file->u.s.ptr + 130, "\xEF\xBF\xBD", 3) == 0, "Bytes in a payload");
    lyn_free(sent); lyn_free(row_in); lyn_free(kept); lyn_free(parsed); free(stored);

    lyn_db_close(db);
    /* A commit that fails leaves no transaction open behind it */
    {
        LynDb *fk = lyn_db_open(":memory:");
        lyn_db_exec_script(fk, "PRAGMA foreign_keys = ON; CREATE TABLE a (id INTEGER PRIMARY KEY);"
                               "CREATE TABLE b (a_id INTEGER REFERENCES a(id) DEFERRABLE INITIALLY DEFERRED);");
        bool went = lyn_db_begin(fk) && lyn_db_exec(fk, "INSERT INTO b VALUES (9)", NULL) >= 0;
        CHECK(went && !lyn_db_commit(fk) && strstr(fk->last_err, "FOREIGN KEY") && !lyn_db_end_request(fk), "A failed commit rolls back, and its own error is the one that is kept");
        LynVal *left = lyn_db_query(fk, "SELECT * FROM b", NULL);
        CHECK(lyn_arr_len(left) == 0 && lyn_db_begin(fk) && lyn_db_commit(fk), "and the next transaction works");
        lyn_free(left);
        lyn_db_close(fk);
    }

    /* What a demo and the compiler that builds it can read: app/.env, app/demo/own, tools/bin/cobc, tools/lib/x, bin/cobc beside the app */
    char why[200] = "", base[] = "build/sandbox-XXXXXX", root[PATH_MAX], paths[6][PATH_MAX + 32], demo_dir[PATH_MAX + 32], beside[PATH_MAX + 32], tools[PATH_MAX + 32];
    if (lyn_sandbox_works(why, sizeof(why))) {
        CHECK(mkdtemp(base) && realpath(base, root), "a folder");
        static const char *const DIRS[] = {"app", "app/demo", "tools", "tools/bin", "tools/lib", "bin"}, *const FILES[] = {"app/demo/own", "app/.env", "tools/bin/cobc", "tools/lib/x", "bin/cobc", "note"};
        const char *all[6];
        for (int i = 0; i < 6; i++) { char p[PATH_MAX + 32]; snprintf(p, sizeof(p), "%s/%s", root, DIRS[i]); CHECK(mkdir(p, 0755) == 0, "a folder in it"); }
        for (int i = 0; i < 6; i++) {
            snprintf(paths[i], sizeof(paths[i]), "%s/%s", root, FILES[i]);
            all[i] = paths[i];
            FILE *f = fopen(paths[i], "w");
            CHECK(f && fputs("x", f) >= 0 && fclose(f) == 0 && chmod(paths[i], 0755) == 0, "a file in it");
        }
        snprintf(demo_dir, sizeof(demo_dir), "%s/app/demo", root);
        snprintf(beside, sizeof(beside), "%s/bin", root);
        snprintf(tools, sizeof(tools), "/nowhere:%s/tools/bin", root);
        char *path_was = lyn_strdup(getenv("PATH") ? getenv("PATH") : "");
        CHECK(reads_when_confined(demo_dir, NULL, all, 6) == 1, "A demo reads its own folder");
        CHECK(reads_when_confined(demo_dir, all[2], all, 6) == (1 | 4 | 8), "The compiler reads the demo and what belongs to it");
        CHECK(reads_when_confined(demo_dir, all[4], all, 6) == (1 | 16), "One in ~/bin gets no access to all of ~, where the app is too");
        setenv("PATH", tools, 1);
        CHECK(reads_when_confined(demo_dir, "cobc", all, 6) == (1 | 4 | 8), "One that is found in PATH");
        CHECK(reads_when_confined(demo_dir, "no-such-cobc", all, 6) == 1, "One that isn't there");
        setenv("PATH", path_was, 1);
        setenv("SDKROOT", root, 1);
        CHECK(reads_when_confined(demo_dir, "no-such-cobc", all, 6) == 1, "SDKROOT around the app opens nothing");
        setenv("SDKROOT", beside, 1);
        CHECK(reads_when_confined(demo_dir, "no-such-cobc", all, 6) == (1 | 16), "SDKROOT elsewhere is read");
        unsetenv("SDKROOT");
        CHECK(reads_when_confined("build/no-such-folder", NULL, all, 6) == -1 && reads_when_confined("build/no-such-folder", "cobc", all, 6) == -1, "Without its folder nothing is confined, and it says so");
        for (int i = 0; i < 6; i++) unlink(paths[i]);
        for (int i = 5; i >= 0; i--) { char p[PATH_MAX + 32]; snprintf(p, sizeof(p), "%s/%s", root, DIRS[i]); rmdir(p); }
        CHECK(rmdir(root) == 0, "nothing is left");
        free(path_was);
    } else CHECK(*why, "Where nothing can be confined, it says so");

    /* What Studio shows of an error: without secrets, and 1,000 characters at most */
    {
#define M "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"
        LynEnv env;
        memset(&env, 0, sizeof(env));
        env.vars = lyn_obj();
        lyn_obj_set_str(env.vars, "API_TOKEN", "a+b/c d");
        lyn_obj_set_str(env.vars, "LONG_TOKEN", "a+b/c d and more");
        lyn_obj_set_str(env.vars, "PIN_KEY", "123");
        lyn_obj_set_str(env.vars, "KEYS_FOLDER", "/usr/lib");
        lyn_obj_set_str(env.vars, "PATH_TOKEN", "/no/such/folder");
        lyn_obj_set_str(env.vars, "APP_NAME", "Little Shop");
        static const char *const T[][2] = {
            {"", ""}, {"nothing here", "nothing here"},
            {"redis://ada:S3cr/et@1@10.0.0.9:6379/0 is down", "redis://" M "@10.0.0.9:6379/0 is down"},
            {"redis://:S3cr/et@1@h, pg://u:p@h2", "redis://" M "@h, pg://" M "@h2"},
            {"see https://example.com/a and mail ann@example.com", "see https://example.com/a and mail ann@example.com"},
            {"host=h password=x;user=y", "host=h password=" M ";user=y"},
            {"DB_PASSWORD = \"a b\" PassWd='c d', pwd=e&f=1 (pwd=z)", "DB_PASSWORD = " M " PassWd=" M ", pwd=" M "&f=1 (pwd=" M ")"},
            {"password: is not one, password= ", "password: is not one, password= "},
            {"password='never closed", "password=" M},
            {"a+b/c d", M}, {"[a+b/c d and more]", "[" M "]"}, {"q=a%2Bb%2Fc%20d.", "q=" M "."},
            {"123 of Little Shop", "123 of Little Shop"},
            {"/usr/lib/x.pem, /no/such/folder", "/usr/lib/x.pem, " M},
            /* without a scheme, as many clients are given it */
            {"dial app:S3cr/et@1@cache.internal: refused", "dial " M "@cache.internal: refused"},
            {"(app:S3cr/et@1@cache.internal:6379/0)", "(" M "@cache.internal:6379/0)"},
            {"dsn=app:S3cr@db/shop,next", "dsn=" M "@db/shop,next"},
            {"for ':S3cr@cache'\tand `u:p@h`", "for '" M "@cache'\tand `" M "@h`"},
            {"jdbc:mysql://u:p@h", "jdbc:mysql://" M "@h"},
            {"{\"dsn\":\"app:S3cr@db\",\"to\":\"x\"}", "{\"dsn\":\"" M "@db\",\"to\":\"x\"}"},
            {"{\"to\":\"ann@x.example\"}", "{\"to\":\"ann@x.example\"}"},
            {"{\"id\":7,\"to\":\"ann@x.example\",\"cc\":[\"bob@x.example\"]}", "{\"id\":7,\"to\":\"ann@x.example\",\"cc\":[\"bob@x.example\"]}"},
            {"{\"id\":7,\"to\":\"app:pw@host\"}", "{\"id\":7,\"to\":\"" M "@host\"}"},
            {"to: ann@x.example, npm:@scope/x, @1:2, 12:30 @ home, a:b", "to: ann@x.example, npm:@scope/x, @1:2, 12:30 @ home, a:b"},
            /* a quote that opens in front of the colon, and one that closes */
            {"dsn=\":secretpw@host\" x", "dsn=\"" M "@host\" x"}, {"['app:pw@host']", "['" M "@host']"}, {"{'id':7,'to':'ann@x.example'}", "{'id':7,'to':'ann@x.example'}"},
            {"{\\\"id\\\":7,\\\"to\\\":\\\"ann@x.example\\\"}", "{\\\"id\\\":7,\\\"to\\\":\\\"ann@x.example\\\"}"},
            /* an address in an address */
            {"GET /login?next=/reset?token=abc123&x=1 failed", "GET /login?next=/reset?token=" M "&x=1 failed"},
            {"GET /login?next=%2Freset%3Ftoken%3Dabc123&x=1 failed", "GET /login?next=" M "&x=1 failed"},
            {"/login?a=b&next=%252Freset%253Fa%253D1%2526token%253Dabc123", "/login?a=b&next=" M},
            {"%2Flogin%3Fnext%3D%252Freset%253Ftoken%253Dabc123", M}, {"/x?next=%2Fa%00%3Ftoken%3Dabc123", "/x?next=" M},
            {"/x?q=%25252525252525&r=100%", "/x?q=" M "&r=100%"}, {"/shop?q=tea%20pot&next=%2Fnotes%3Fpage%3D2", "/shop?q=tea%20pot&next=%2Fnotes%3Fpage%3D2"},
            {"/x?%74oken=abc123 \"/x?token=abc123\"", "/x?%74oken=" M " \"/x?token=" M "\""},
            {"\xC3( \xFF caf\xC3\xA9", "\xEF\xBF\xBD( \xEF\xBF\xBD caf\xC3\xA9"},
        };
        for (size_t i = 0; i < sizeof(T) / sizeof(*T); i++) CHECK(masks(&env, T[i][0], T[i][1]), "What is masked");
        /* Every shell sets these, or its programs do: a folder isn't a secret because its name ends in PWD or begins with AUTH */
        lyn_obj_set_str(env.vars, "OLDPWD", "/srv/elsewhere"); lyn_obj_set_str(env.vars, "PWD", "/srv/shop"); lyn_obj_set_str(env.vars, "SSH_AUTH_SOCK", "/run/agent.sock");
        CHECK(masks(&env, "/srv/shop/a.lyncb, /srv/elsewhere, /run/agent.sock", "/srv/shop/a.lyncb, /srv/elsewhere, /run/agent.sock"), "The folders of the shell");
        CHECK(masks(NULL, "a+b/c d", "a+b/c d") && masks(&env, NULL, ""), "Without an app, and without a text");
        /* Long words take no time */
        static const char *const ODD[][2] = {{"a:", ""}, {"a-", "@"}, {"\":\"", "@"}, {"@", ""}, {"://", "@"}, {"?a=", "?token=x"}, {"?token=", "x"}, {"?a=%3F", "%26token=x"}, {"%3Fa%3D", "%3Ftoken%3Dx"}};
        clock_t t0 = clock();
        for (size_t i = 0; i < sizeof(ODD) / sizeof(*ODD); i++) {
            LynBuf w;
            lynbuf_init(&w);
            while (w.len < 60000) lynbuf_puts(&w, ODD[i][0]);
            lynbuf_puts(&w, ODD[i][1]);
            free(lyn_mask_message(&env, w.data));
            lynbuf_free(&w);
        }
        CHECK(clock() - t0 < 2 * CLOCKS_PER_SEC, "Long words are masked in no time");
        LynBuf b;
        lynbuf_init(&b);
        for (int i = 0; i < 1000; i++) lynbuf_puts(&b, "\xC3\xA9");
        CHECK(masks(&env, b.data, b.data), "1,000 characters stay");
        lynbuf_puts(&b, " redis://u:hidden@h");
        char *cut = lyn_mask_message(&env, b.data), *whole = lyn_mask_secrets(&env, b.data);
        CHECK(strlen(cut) == 2003 && strcmp(cut + 2000, "\xE2\x80\xA6") == 0, "One more is cut");
        CHECK(strlen(whole) > 2020 && !strstr(whole, "hidden"), "A job's error is masked and whole");
        free(cut); free(whole);
        lynbuf_free(&b);
        lyn_free(env.vars);
    }

    /* The next time of a task */
    {
        static const char *const ZONES[] = {"UTC", "Europe/Amsterdam", "America/Sao_Paulo", "Australia/Lord_Howe", "Asia/Tokyo"};
        static const char *const WHEN[] = {"* * * * *", "30 2 * * *", "0 0 * * *", "15 0 * * 1", "59 23 31 * *", "*/7 3-4 * * 0", "0 12 1 * 5", "0 1 5 11 *"};
        char *was = getenv("TZ") ? lyn_strdup(getenv("TZ")) : NULL;
        for (int z = 0; z < 5; z++) {
            setenv("TZ", ZONES[z], 1);
            tzset();
            /* around the days on which these zones changed their clocks: March and October 2026, November 2017 (at midnight, in Sao Paulo) */
            static const int64_t FROM[] = {1774656000, 1792800000, 1508025600 - 86400, 1711800000, 1798761540};
            for (int f = 0; f < 5; f++) for (int w = 0; w < 8; w++) {
                int64_t from = FROM[f] + w * 5411, want = next_by_minute(WHEN[w], from, 62);
                int64_t got = lyn_cron_next(WHEN[w], from);
                CHECK(want ? got == want : got > from + 61 * 86400, "The next time is the first minute that matches");
            }
        }
        setenv("TZ", "UTC", 1);
        tzset();
        CHECK(lyn_cron_next("0 0 29 2 *", 1767225600) == 1835395200, "29 February 2028");
        clock_t c = clock();
        CHECK(lyn_cron_next("0 0 31 2 *", 1767225600) == 0 && lyn_cron_next("0 0 30 2 *", 1767225600) == 0, "A day that never comes");
        CHECK((double)(clock() - c) / CLOCKS_PER_SEC < 1, "is known at once");
        CHECK(lyn_cron_next("not a cron", 1767225600) == 0 && lyn_cron_next("", 1767225600) == 0 && lyn_cron_next("60 * * * *", 1767225600) == 0, "What can't be read has no next time");
        if (was) setenv("TZ", was, 1); else unsetenv("TZ");
        tzset();
        free(was);
    }

    /* Run now takes the lock against overlapping, and not the scheduler's turn in this minute */
    {
        LynSchedule sch;
        lyn_schedule_init(&sch);
        lyn_schedule_add(&sch, "a", "* * * * *");
        lyn_schedule_add(&sch, "a", "* * * * *");
        size_t at = 9;
        CHECK(lyn_schedule_take(&sch, 0) && !lyn_schedule_take(&sch, 0) && !lyn_schedule_take(&sch, 2), "One at a time");
        char *n = lyn_schedule_due(&sch, 1767225600, &at);
        CHECK(n && at == 1, "The scheduler leaves the one that runs, and takes the other one of the same name");
        free(n);
        CHECK(!lyn_schedule_due(&sch, 1767225601, &at), "Nothing else is due");
        lyn_schedule_release(&sch, 0);
        lyn_schedule_release(&sch, 2);
        n = lyn_schedule_due(&sch, 1767225602, &at);
        CHECK(n && at == 0, "After Run now the task still has its turn in this minute");
        free(n);
        lyn_schedule_release(&sch, 0);
        lyn_schedule_release(&sch, 1);
        CHECK(!lyn_schedule_due(&sch, 1767225603, &at) && lyn_schedule_take(&sch, 0), "Then not again, and Run now isn't refused for that");
        lyn_schedule_free(&sch);
    }

    /* The address of a visitor, behind a proxy or not; one that isn't known is nobody's, and no proxy's */
    {
        static const char *const T[][4] = {
            {"203.0.113.5", "10.0.0.1", "", "203.0.113.5"}, {"127.0.0.1", "203.0.113.5, 10.0.0.2", "127.0.0.1, 10.0.0.2", "203.0.113.5"},
            {"127.0.0.1", NULL, "127.0.0.1", "127.0.0.1"}, {"", "127.0.0.1", "127.0.0.1", ""}, {NULL, NULL, "", ""}, {"", "203.0.113.5", "*", ""},
            /* what stands left of the visitor's address the visitor may have written; "*" trusts who connected, nobody else */
            {"10.0.0.1", "1.2.3.4, 203.0.113.5", "*", "203.0.113.5"}, {"10.0.0.1", "203.0.113.5", " 10.9.9.9 , * ", "203.0.113.5"}, {"127.0.0.1", "1.2.3.4, 203.0.113.5", "127.0.0.1", "203.0.113.5"},
            {"127.0.0.1", "10.0.0.3, 10.0.0.2", "127.0.0.1,10.0.0.2,10.0.0.3", "10.0.0.3"}, {"203.0.113.9", "1.2.3.4", "127.0.0.1", "203.0.113.9"}, {"10.0.0.1", "203.0.113.5", "10.0.0.11", "10.0.0.1"},
            /* with a port, in brackets, and an IPv4 address written as one of IPv6 */
            {"127.0.0.1", "203.0.113.5:4711", "127.0.0.1", "203.0.113.5"}, {"127.0.0.1", "[2001:db8::7]:443", "127.0.0.1", "2001:db8::7"}, {"127.0.0.1", "[2001:DB8:0::7]", "127.0.0.1", "2001:db8::7"},
            {"::ffff:127.0.0.1", "203.0.113.5", "127.0.0.1", "203.0.113.5"}, {"0:0::1", "203.0.113.5", "::1", "203.0.113.5"}, {"127.0.0.1", "::ffff:203.0.113.5", "127.0.0.1", "203.0.113.5"},
            /* what is no address says nothing, and neither does what stands before it */
            {"127.0.0.1", "203.0.113.5, unknown", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "1.2.3.4, _hidden, 10.0.0.2", "127.0.0.1,10.0.0.2", "10.0.0.2"}, {"127.0.0.1", "203.0.113.5,", "127.0.0.1", "127.0.0.1"},
            {"127.0.0.1", ",,,", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "203.0.113.5:x", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "203.0.113.5:", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "[2001:db8::7", "127.0.0.1", "127.0.0.1"},
            {"127.0.0.1", "[2001:db8::7]x", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "203.0.113.5 203.0.113.6", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "*", "*", "127.0.0.1"}};
        for (size_t i = 0; i < sizeof(T) / sizeof(*T); i++) {
            char *ip = lyn_resolve_client_ip(T[i][0], T[i][1], T[i][2]);
            CHECK(strcmp(ip, T[i][3]) == 0, ip);
            free(ip);
        }
        /* however many addresses the visitor writes before their own */
        LynBuf hops;
        lynbuf_init(&hops);
        for (int i = 0; i < 300; i++) lynbuf_appendf(&hops, "198.51.100.%d, ", i % 250 + 1);
        lynbuf_puts(&hops, "203.0.113.5, 10.0.0.2");
        char *ip = lyn_resolve_client_ip("127.0.0.1", hops.data, "127.0.0.1, 10.0.0.2");
        CHECK(strcmp(ip, "203.0.113.5") == 0, ip);
        free(ip);
        lynbuf_free(&hops);
        /* An IPv6 visitor can take another of their 2^64 addresses for each request, so their network counts */
        static const char *const KEYS[][2] = {
            {"203.0.113.5", "203.0.113.5"}, {"::ffff:203.0.113.5", "203.0.113.5"}, {"::ffff:203.0.113.6", "203.0.113.6"}, {"2001:db8:1:2:3:4:5:6", "2001:db8:1:2::/64"}, {"2001:db8:1:2:ffff::1", "2001:db8:1:2::/64"},
            {"2001:db8:1:3::1", "2001:db8:1:3::/64"}, {"::1", "::1"}, {"127.0.0.1", "127.0.0.1"}, {"fe80::1%en0", "fe80::/64"}, {"ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "ffff:ffff:ffff:ffff::/64"}, {"?", "?"}, {"", ""}, {NULL, "?"}};
        for (size_t i = 0; i < sizeof(KEYS) / sizeof(*KEYS); i++) {
            char key[64];
            lyn_address_key(KEYS[i][0], key);
            CHECK(strcmp(key, KEYS[i][1]) == 0, key);
        }
        char longer[200], key[64];
        memset(longer, 'x', sizeof(longer) - 1);
        longer[sizeof(longer) - 1] = '\0';
        lyn_address_key(longer, key);
        CHECK(strlen(key) == 63, "what is no address is cut, not written past the end");
    }

    /* A page that follows a table hears of what is written in it */
    {
        LynVal *seen = lyn_arr();
        LynDb *d = lyn_db_open(":memory:");
        lyn_free(lyn_db_query(d, "CREATE TABLE prices (id INTEGER PRIMARY KEY, n INTEGER)", NULL));
        lyn_db_set_hook(d, note_table, seen);
        lyn_free(lyn_db_query(d, "INSERT INTO prices VALUES (1, 2) ON CONFLICT(id) DO UPDATE SET n = excluded.n", NULL));
        lyn_free(lyn_db_query(d, "UPDATE prices SET n = 3", NULL));
        char *all = lyn_json_stringify(seen);
        CHECK(strcmp(all, "[\"prices\",\"prices\"]") == 0, all);
        free(all);
        /* In a transaction it hears of that after the COMMIT: earlier it would read the old rows, and hear nothing more. What is
         * rolled back never comes. Calls with | between them (one with ; is a script), and what was heard before the last one and
         * after it */
        lyn_db_exec_script(d, "CREATE TABLE stock (id INTEGER PRIMARY KEY, n INTEGER UNIQUE); INSERT INTO stock VALUES (1, 1);"
                              "CREATE TABLE part (price INTEGER REFERENCES prices(id) DEFERRABLE INITIALLY DEFERRED)");
        static const struct { const char *calls, *before, *after, *what; } T[] = {
            {"BEGIN|UPDATE prices SET n = 4|UPDATE stock SET n = 2|UPDATE prices SET n = 5|COMMIT", "[]", "[\"prices\",\"stock\"]", "a transaction: each of its tables once, after the COMMIT"},
            {"BEGIN IMMEDIATE|UPDATE prices SET n = 4|ROLLBACK", "[]", "[]", "a transaction that is rolled back"},
            {"UPDATE stock SET n = 3|BEGIN|COMMIT", "[\"stock\"]", "[\"stock\"]", "the statement after it stands for itself"},
            {"BEGIN|UPDATE prices SET n = 4|INSERT OR ROLLBACK INTO stock VALUES (2, 3)", "[]", "[]", "a statement that takes the transaction with it"},
            {"BEGIN|UPDATE stock SET n = 4|COMMIT", "[]", "[\"stock\"]", "and the next transaction has only its own"},
            {"INSERT INTO stock VALUES (2, 4)", "[]", "[]", "a statement that fails"},
            {"BEGIN|UPDATE stock SET n = 5|INSERT INTO stock VALUES (2, 5)|COMMIT", "[]", "[\"stock\"]", "one that fails in a transaction, whose rest is committed"},
            {"SAVEPOINT a|UPDATE prices SET n = 6|RELEASE a", "[]", "[\"prices\"]", "a savepoint is a transaction too"},
            {"BEGIN|INSERT INTO part VALUES (99)|COMMIT|ROLLBACK", "[]", "[]", "a COMMIT that fails, and the ROLLBACK after it"},
            {"BEGIN|UPDATE prices SET n = 7|SELECT 1; COMMIT", "[]", "[\"prices\"]", "a COMMIT in a script"},
            {"BEGIN|UPDATE prices SET n = 8|ROLLBACK; BEGIN; COMMIT", "[]", "[]", "a ROLLBACK in a script"},
            {"BEGIN|UPDATE prices SET n = 8|<end>|UPDATE stock SET n = 9", "[]", "[\"stock\"]", "a transaction that the request leaves open"},
        };
        d->quiet = true;
        for (size_t i = 0; i < sizeof(T) / sizeof(*T); i++) {
            LynVal *heard = lyn_arr();
            d->hook_ud = heard;
            char *calls = lyn_strdup(T[i].calls), *before = NULL;
            for (char *call = calls, *next; call; call = next) {
                next = strchr(call, '|');
                if (next) *next++ = '\0'; else before = lyn_json_stringify(heard);
                if (strcmp(call, "<end>") == 0) lyn_db_end_request(d); else lyn_db_exec(d, call, NULL);
            }
            char *after = lyn_json_stringify(heard), msg[300];
            snprintf(msg, sizeof(msg), "%s: %s, then %s", T[i].what, before, after);
            CHECK(strcmp(before, T[i].before) == 0 && strcmp(after, T[i].after) == 0, msg);
            free(before); free(after); free(calls);
            lyn_free(heard);
        }
        lyn_db_close(d);
        lyn_free(seen);
    }

}

/* A request that emits 120 events */
typedef struct { LynLive *hub; int64_t ids[120]; } Emits;

static void *emit_many(void *arg) {
    Emits *e = arg;
    for (int i = 0; i < 120; i++) e->ids[i] = lyn_live_emit(e->hub, "orders", NULL);
    return NULL;
}

/* An event without a payload: "read the value again" */
static bool is_reread(const LynVal *events, size_t i, const char *channel) {
    const LynVal *e = lyn_arr_get(events, i), *p = lyn_obj_get(e, "payload");
    return p && p->type == LYN_NULL && strcmp(lyn_obj_get_str(e, "channel", ""), channel) == 0;
}

/* An open page keeps the last number it saw while the server starts again: the numbers of the new hub are higher */
static void test_live(void) {
    printf("[6] Live events\n");
    LynLive hub;
    int64_t seen = 0, latest = 0;
    lyn_live_init(&hub);
    for (int i = 0; i < 5; i++) {
        int64_t n = lyn_live_emit(&hub, "orders", NULL);
        CHECK(n > seen, "each event has a higher number, also within a millisecond");
        seen = n;
    }
    lyn_free(lyn_live_since(&hub, "orders", 0, &latest));
    CHECK(latest == seen && hub.cursor == seen, "a page starts with the number of the last event");
    lyn_live_free(&hub);

    nanosleep(&(struct timespec){ .tv_nsec = 20000000 }, NULL);
    lyn_live_init(&hub);
    LynVal *before = lyn_live_since(&hub, "orders", seen, &latest);
    CHECK(is_reread(before, 0, "orders") && lyn_arr_len(before) == 1, "a page that was open before the start is told to read again: nobody knows what it missed");
    lyn_free(before);
    before = lyn_live_since(&hub, "orders", latest, &latest);
    CHECK(lyn_arr_len(before) == 0, "and once is enough");
    lyn_free(before);
    LynVal *payload = lyn_str("ready");
    lyn_live_emit(&hub, "orders", payload);
    LynVal *after = lyn_live_since(&hub, "orders", seen, &latest);
    CHECK(lyn_arr_len(after) == 2 && strcmp(lyn_obj_get_str(lyn_arr_get(after, 1), "payload", ""), "ready") == 0, "its first event reaches a page that was open before");
    CHECK(latest > seen, "and moves that page's number on");
    lyn_free(after); lyn_free(payload);

    hub.cursor = INT64_C(9000000000000000);
    CHECK(lyn_live_emit(&hub, "orders", NULL) == INT64_C(9000000000000001), "a clock that was set back gives no number twice");
    lyn_live_free(&hub);

    /* More than are kept between two questions */
    lyn_live_init(&hub);
    LynVal *points = lyn_int(7);
    int64_t start = lyn_live_last(&hub), score = lyn_live_emit(&hub, "score", points);
    lyn_free(points);
    for (int i = 0; i < 999; i++) lyn_live_emit(&hub, "orders", NULL);
    after = lyn_live_since(&hub, "score,,orders", start, &latest);
    CHECK(lyn_arr_len(after) == 1000 && lyn_obj_get_int(lyn_arr_get(after, 0), "cursor", 0) == score, "1,000 events are kept, each of them");
    lyn_free(after);
    int64_t middle = lyn_live_last(&hub);
    for (int i = 0; i < 100; i++) lyn_live_emit(&hub, "orders", NULL);
    after = lyn_live_since(&hub, "score,,orders", start, &latest);
    CHECK(is_reread(after, 0, "score") && is_reread(after, 2, "orders") && !is_reread(after, 3, "orders") && lyn_arr_len(after) < 1000, "then a page that slept is told so, on each of its channels");
    CHECK(strcmp(lyn_obj_get_str(lyn_arr_get(after, 1), "channel", ""), "score") == 0 && lyn_obj_get_int(lyn_arr_get(after, 1), "payload", 0) == 7 &&
          lyn_obj_get_int(lyn_arr_get(after, 1), "cursor", 0) == lyn_obj_get_int(lyn_arr_get(after, 0), "cursor", 0), "and gets the last value of a channel that is quiet since");
    lyn_free(after);
    after = lyn_live_since(&hub, "orders", middle, &latest);
    CHECK(lyn_arr_len(after) == 100 && !is_reread(after, 0, "orders"), "one that has seen the last of the lost ones isn't");
    lyn_free(after);
    after = lyn_live_since(&hub, "orders", latest + 5000, &latest);
    CHECK(lyn_arr_len(after) == 1 && is_reread(after, 0, "orders") && lyn_obj_get_int(lyn_arr_get(after, 0), "cursor", 0) == latest, "a number that isn't there yet: the clock was set back, read again");
    lyn_free(after);
    for (int i = 0; i < 1200; i++) { char name[24]; snprintf(name, sizeof(name), "job:%d", i); lyn_live_emit(&hub, name, NULL); }
    lyn_live_prune(&hub, 0);
    CHECK(hub.gone->u.o.len == 1000 && lyn_obj_has(hub.gone, "job:1199") && !lyn_obj_has(hub.gone, "score"), "of 1,000 channels at most: the list doesn't grow for ever");
    middle = lyn_live_last(&hub);
    for (int i = 0; i < 9; i++) lyn_live_emit(&hub, "orders", NULL);
    lyn_live_prune(&hub, 3);
    after = lyn_live_since(&hub, "orders", middle, &latest);
    CHECK(lyn_arr_len(after) == 5 && is_reread(after, 0, "orders"), "also when somebody else shortens the list");
    lyn_free(after);
    lyn_live_free(&hub);

    /* From eight requests at once: the hub's list goes up, and each request finds its own events in it, in its order */
    int wrong = 0;
    for (int round = 0; round < 20; round++) {
        lyn_live_init(&hub);
        static Emits e[8];
        pthread_t th[8];
        for (int t = 0; t < 8; t++) { e[t].hub = &hub; pthread_create(&th[t], NULL, emit_many, &e[t]); }
        for (int t = 0; t < 8; t++) pthread_join(th[t], NULL);
        LynVal *all = lyn_live_since(&hub, "orders", 0, &latest);
        size_t at[8] = {0};
        int64_t last = 0;
        for (size_t i = 0; i < lyn_arr_len(all); i++) {
            int64_t n = lyn_obj_get_int(lyn_arr_get(all, i), "cursor", 0);
            wrong += n <= last;
            last = n;
            for (int t = 0; t < 8; t++) if (at[t] < 120 && e[t].ids[at[t]] == n) at[t]++;
        }
        wrong += lyn_arr_len(all) != 960 || latest != last;
        for (int t = 0; t < 8; t++) wrong += at[t] != 120;
        lyn_free(all);
        lyn_live_free(&hub);
    }
    CHECK(wrong == 0, "events of several requests at once: each has a number of its own, and none is lost");
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    cob_init(0, NULL);
    lyn_mkdir_p("build/tmp");
    test_queue();
    test_unsaved();
    test_mail();
    test_cache();
    test_rules();
    test_shared();
    test_live();
    printf("Batteries: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
