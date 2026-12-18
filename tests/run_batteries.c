/* The queue with more than one worker, and the parts that talk to other programs: those programs are stand-ins in
 * this file, on 127.0.0.1. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_crypto.h"

#include <arpa/inet.h>
#include <libcob.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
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
    CHECK(!lyn_queue_fail(a, id, l1, "late failure"), "a late failure is refused");
    CHECK(!lyn_queue_complete(a, id, l1, late), "a late result is refused");
    CHECK(is(a, id, "status", "running") && is(a, id, "progress", "0"), "and nothing changed");
    CHECK(lyn_queue_progress(b, id, l2, 50, "half") && is(b, id, "progress", "50"), "the worker that has it reports");
    CHECK(lyn_queue_complete(b, id, l2, good), "and finishes it");
    CHECK(!lyn_queue_complete(a, id, l1, late) && !lyn_queue_fail(a, id, l1, "late") && !lyn_queue_progress(a, id, l1, 1, "late"), "late after that: refused too");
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
    CHECK(lyn_queue_fail(a, id, lyn_obj_get_str(j, "lease", ""), "no paper") && is(a, id, "status", "pending") && is(a, id, "last_error", "no paper"), "a failure waits for another try");
    CHECK(lyn_queue_pop(a, 60) == NULL, "and not at once");
    lyn_free(j);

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
        {"{\"a\":\"https://example.com/x\"}", "{\"a\":\"url\"}", true}, {"{\"a\":\"javascript:alert(1)\"}", "{\"a\":\"url\"}", false}, {"{\"a\":\"http://\"}", "{\"a\":\"url\"}", false}};
    for (size_t i = 0; i < sizeof(V) / sizeof(*V); i++) {
        LynVal *d = lyn_json_parse(V[i].data, NULL, 0), *r = lyn_json_parse(V[i].rules, NULL, 0), *res = lyn_validate(d, r);
        char what[200];
        snprintf(what, sizeof(what), "%s with %s is %s", V[i].data, V[i].rules, V[i].ok ? "fine" : "wrong");
        CHECK(lyn_obj_get_bool(res, "valid", false) == V[i].ok, what);
        lyn_free(d); lyn_free(r); lyn_free(res);
    }

    static const struct { const char *cron; int min, hour, mday, mon, wday; bool now; } C[] = {
        {"*/15 * * * *", 45, 3, 1, 1, 1, true}, {"*/15 * * * *", 46, 3, 1, 1, 1, false}, {"0 0 1,15 * *", 0, 0, 15, 4, 3, true}, {"0 9 * * 7", 0, 9, 3, 2, 0, true}, {"0 9 * * 0", 0, 9, 3, 2, 0, true},
        {"0 9 13 * 5", 0, 9, 13, 2, 1, true}, {"0 9 13 * 5", 0, 9, 14, 2, 5, true}, {"0 9 13 * 5", 0, 9, 14, 2, 4, false}, {"5-10/5 * * * *", 10, 0, 1, 1, 1, true}, {"0 0 29 2 *", 0, 0, 29, 2, 1, true}};
    for (size_t i = 0; i < sizeof(C) / sizeof(*C); i++) {
        struct tm t = {0};
        t.tm_min = C[i].min; t.tm_hour = C[i].hour; t.tm_mday = C[i].mday; t.tm_mon = C[i].mon - 1; t.tm_wday = C[i].wday;
        CHECK(lyn_cron_matches(C[i].cron, &t) == C[i].now, C[i].cron);
    }
    static const char *const BAD[] = {"", "* * * *", "* * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "* * * 13 *", "* * * * 8", "5-1 * * * *", "*/0 * * * *", "a * * * *", "1, * * * *", "@daily"};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(*BAD); i++) CHECK(!lyn_cron_valid(BAD[i]), BAD[i]);

    /* only looked at, never connected to */
    static const struct { const char *url; bool ok; } U[] = {
        {"https://example.com/x?y=1", true}, {"http://93.184.216.34/", true}, {"http://localhost/", false}, {"http://LOCALHOST./", false}, {"http://127.1/", false}, {"http://2130706433/", false}, {"http://0x7f000001/", false},
        {"http://0177.0.0.1/", false}, {"http://10.1.2.3/", false}, {"http://172.31.0.1/", false}, {"http://172.32.0.1/", true}, {"http://192.168.1.1/", false}, {"http://169.254.169.254/", false}, {"http://[::1]/", false}, {"http://[::ffff:127.0.0.1]/", false},
        {"http://[64:ff9b::7f00:1]/", false}, {"http://[fd00::1]/", false}, {"http://[fe80::1]/", false}, {"http://0.0.0.0/", false}, {"http://user@example.com/", false}, {"http://example.com\\@127.0.0.1/", false}, {"http://intranet/", false},
        {"http://db.internal/", false}, {"ftp://example.com/", false}, {"gopher://127.0.0.1/", false}, {"//example.com/", false}, {"http://exa mple.com/", false}, {"http://example.com/\r\nX: y", false}, {"http://", false}, {"", false}};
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

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    cob_init(0, NULL);
    lyn_mkdir_p("build/tmp");
    test_queue();
    test_mail();
    test_cache();
    test_rules();
    printf("Batteries: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
