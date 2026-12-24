/* Broken input gives an error, never a crash: .lyncb files that are cut off, mixed up or full of odd bytes, and
 * everything that reads what a visitor sends.   lyn_broken_test [rounds] [first round] [print]
 * Round n always has the same input, so a failure can be repeated: "1 n print" also shows the file of round n. Most
 * telling with CFLAGS that include -fsanitize=address,undefined. */
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_activity.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_cobol_abi.h"
#include "lyn_compiler.h"
#include "lyn_cron.h"
#include "lyn_crypto.h"
#include "lyn_devtools.h"
#include "lyn_html.h"
#include "lyn_http.h"
#include "lyn_lsp.h"
#include "lyn_visitor.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static uint64_t seed;
static size_t pick(size_t n) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return n ? (size_t)(seed % n) : 0; }

static char *files[512];
static size_t lens[512], nfiles;
static void collect(const char *dir) {
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        char p[1200];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        if (stat(p, &st) != 0) continue;
        size_t n = strlen(p);
        if (S_ISDIR(st.st_mode)) collect(p);
        else if (nfiles < 512 && n > 6 && strcmp(p + n - 6, ".lyncb") == 0) { files[nfiles] = lyn_read_file_alloc(p, &lens[nfiles]); if (files[nfiles]) nfiles++; }
    }
    if (d) closedir(d);
}

static const char *const PIECES[] = {"{", "}", "(", ")", "<", ">", "/>", "</", "<>", "</>", ").", ".", "\"", "'", "`", "\\", "\n", "\r\n", "\r", "\t", "\xEF\xBB\xBF", "\xFF", "\xC3", "\xF0\x9F\x8D\xB5",
    "*>", "*> @Auth\n", "*> @Auth(", "*> @Route(\"", "*> @Params(a: int, ", "*> @Namespace(\"A.B\")\n", "*> @Admin(title=\"", "*> @Endpoint(GET, \"/x/{", "       01 WS-X PIC X(9) VALUE \"", " IS STATE", " IS STATE IS JSON.", " IS CONTEXT \"", " IS LIVE \"x\"",
    " PIC 9(99999999999)", " PIC X(", " OCCURS 99999999 TIMES", " REDEFINES ", " VALUE ALL \"", "COPY \"", "REPLACE ==A== BY ==", "PROGRAM-ID. X.\n", "END PROGRAM X.\n", "PROCEDURE DIVISION.\n", "DATA DIVISION.\n", "WORKING-STORAGE SECTION.\n", "LINKAGE SECTION.\n",
    "RETURN (", "RETURN ( <p>{", "CALL \"", " USING ", " ON EXCEPTION ", "END-CALL", "PERFORM UNTIL ", "END-PERFORM", "IF ", "ELSE", "END-IF", "EVALUATE TRUE WHEN ", "FUNCTION TRIM(", "WS-A = 1 ? ", " ? <b/> : null", "OF WS-X", "WS-X(1:", "WS-X.a.b[", "FOR EACH ",
    "onClick={", " class=", "style={", "html={", "permission=\"", "<script>", "</script>", "<textarea>", "{children}", "=", ";", ",", "[", "]", ":", "%s%n", "0x", "1e999", "999999999999999999999999", "-", "--", "&&", "||", "&amp;", "&#x110000;"};
#define NPIECES (sizeof(PIECES) / sizeof(*PIECES))

/* Cuts, repeats, swaps and adds; may contain NUL */
static char *broken(const char *text, size_t len, size_t *out) {
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_append(&b, text, len);
    for (size_t k = 1 + pick(4); k > 0; k--) {
        size_t at = pick(b.len + 1), n = pick(b.len - at + 1);
        if (n > 400 && pick(4)) n = pick(60);
        LynBuf c;
        lynbuf_init(&c);
        lynbuf_append(&c, b.data, at);
        switch (pick(7)) {
            case 0: break;                                                          /* ends here */
            case 1: lynbuf_append(&c, b.data + at + n, b.len - at - n); break;      /* a piece is gone */
            case 2: lynbuf_append(&c, b.data + at, n); lynbuf_append(&c, b.data + at, b.len - at); break;   /* twice */
            case 3: { const char *p = PIECES[pick(NPIECES)]; lynbuf_puts(&c, p); lynbuf_append(&c, b.data + at, b.len - at); break; }
            case 4: for (size_t i = at; i < b.len; i++) lynbuf_putc(&c, i < at + 3 ? (char)pick(256) : b.data[i]); break;
            case 5: { const char *p = PIECES[pick(NPIECES)]; for (size_t i = 1 + pick(pick(20) ? 5 : 3000); i; i--) lynbuf_puts(&c, p); lynbuf_append(&c, b.data + at, b.len - at); break; }
            default: { size_t f = pick(nfiles), s = pick(lens[f] + 1), m = pick(lens[f] - s + 1); if (m > 300) m = 300; lynbuf_append(&c, files[f] + s, m); lynbuf_append(&c, b.data + at, b.len - at); }
        }
        lynbuf_free(&b);
        b = c;
    }
    *out = b.len;
    return lynbuf_steal(&b);
}

static int told = 2; /* where this program writes to; what the library logs goes nowhere unless a round is repeated */

static void compile_it(const char *text) {
    LynCompileResult *r = lyn_compile_source(text, "broken.lyncb");
    if (!r->ok && !lyn_arr_len(r->errors)) { dprintf(told, "a file was refused without a reason\n"); abort(); }
    for (size_t i = 0; i < lyn_arr_len(r->errors); i++)
        if (lyn_obj_get_int(lyn_arr_get(r->errors, i), "line", 0) < 1) { dprintf(told, "an error without its line: %s\n", lyn_obj_get_str(lyn_arr_get(r->errors, i), "message", "")); abort(); }
    if (r->ok) lyn_free(lyn_component_outline(r));
    lyn_compile_free(r);
}

static void requests(void) {
    static const char *const TEXT[] = {
        "{\"a\":[1,2.5e3,{\"b\":\"\\u00e9\\ud83c\\udf75\"}],\"c\":null,\"d\":-0.0}", "a=1&b=%20x&c[]=2&d=%zz&e=+", "lyn_session=abc.def; b=\"2\"; c", "Mon, 01 Jan 2026 00:00:00 GMT",
        "--X\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\n1\r\n--X\r\nContent-Disposition: form-data; name=\"f\"; filename=\"a/../b.png\"\r\nContent-Type: image/png\r\n\r\n\x89PNG\r\n--X--\r\n",
        "*/5 0-3,7 * 1-12/2 1-5", "eyJhbGciOiJIUzI1NiJ9.eyJ0eXAiOiJhIn0.c2ln", "$lyn-pbkdf2-sha256$1000$c2FsdA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", "https://user@[::1]:80/a/../b?q#f", "10.0.0.1, 1.2.3.4,  ::1",
        "members.*|loans.approve", "../a/%2e%2e//b\\c", "required|min:3|max:x|in:a,b,", "for=\"[2001:db8::7]:4711\";proto=https, for=127.0.0.1;host=\"localhost:8080\"", "[::ffff:127.0.0.1]:8080",
        "INSERT INTO \"users\" VALUES (?, 'it''s', x'00ff') -- token\n; SELECT data->>'token' /* a */ FROM t WHERE pin = ?", "app:S3cr/et@1@db.internal said password=\"hunter2\" at https://ann:pw@example.com/?token=abc"};
    size_t n, w = pick(sizeof(TEXT) / sizeof(*TEXT));
    char *t = broken(TEXT[w], strlen(TEXT[w]), &n), why[256];
    char *copy = malloc(n ? n : 1); /* without a NUL behind it, so that reading too far is seen */
    memcpy(copy, t, n);
    lyn_free(lyn_json_parse_ex(copy, n, LYN_JSON_MAX_SIZE, LYN_JSON_MAX_DEPTH, why, sizeof(why)));
    free(lyn_url_decode(copy, n));
    free(lyn_path_decode(copy, n));
    free(lyn_url_encode(copy, n));
    lyn_html_needs_escape(copy, n); lyn_has_crlf(copy, n); lyn_redirect_is_safe(copy, n, 0); lyn_path_has_dotfile(copy, n);
    lyn_sniff_mime((const uint8_t *)copy, n, t);
    lyn_free(lyn_parse_query(t));
    lyn_free(lyn_parse_cookies(t));
    lyn_free(lyn_parse_multipart("multipart/form-data; boundary=X", t, n, why, sizeof(why)));
    lyn_free(lyn_parse_multipart(t, TEXT[4], strlen(TEXT[4]), why, sizeof(why)));
    free(lyn_html_escape(t));
    free(lyn_safe_url(t));
    size_t m;
    free(lyn_b64_decode(t, &m));
    uint8_t hex[32];
    lyn_hex_decode(t, hex, sizeof(hex), &m);
    if (strncmp(t, "$lyn-pbkdf2-sha256$", 19) != 0 || strtoul(t + 19, NULL, 10) < 20000) lyn_password_verify("x", t);
    lyn_free(lyn_token_verify("a-secret-that-is-long-enough-32-by", t, "a", "b", NULL, why, sizeof(why)));
    free(lyn_resolve_client_ip("127.0.0.1", t, "127.0.0.1"));
    lyn_outbound_url_allowed(*t == 'h' ? "http://[::ffff:127.0.0.1]/" : t, false, why, sizeof(why));
    lyn_perm_match_pattern(t, "loans.approve");
    if (lyn_cron_valid(t)) { time_t now = 1800000000; struct tm tm; gmtime_r(&now, &tm); lyn_cron_matches(t, &tm); }
    LynVal *params = lyn_obj(), *data = lyn_obj(), *rules = lyn_obj();
    lyn_route_match("/a/{id}/:b/[...c]", t, params);
    lyn_route_match(t, "/a/b/c", params);
    lyn_obj_set_str(data, "x", t);
    lyn_obj_set_str(rules, "x", t);
    lyn_free(lyn_validate(data, rules));
    LynSession s;
    lyn_session_init(&s, "lyn_session", "a-secret-that-is-long-enough-32-by", false);
    lyn_session_load(&s, t);
    lyn_session_free(&s);
    free(lyn_smtp_format_message("a@b.co", t, t, t, false, why, sizeof(why)));

    /* who is at this computer, and what Studio shows of a request, a message and a statement */
    static const char *const NAMES[] = {"X-Forwarded-For", "Forwarded", "X-Forwarded-Host", "X-Real-IP", "Host", "Origin", "Referer"};
    LynVal *req = lyn_obj(), *headers = lyn_obj(), *secrets = lyn_arr();
    lyn_obj_set_str(headers, pick(9) ? NAMES[pick(sizeof(NAMES) / sizeof(*NAMES))] : t, t);
    lyn_obj_set(req, "headers", headers);
    lyn_obj_set_str(req, "peer", "127.0.0.1");
    lyn_remote_header(req, why, sizeof(why));
    lyn_local_visitor(req);
    lyn_is_local_host(t);
    lyn_is_loopback(t);
    lyn_origin_mismatch(req);
    lyn_http_is_cross_site(req);
    lyn_free(req);
    LynVal *secret = lyn_str(pick(2) ? "S3cr/et@1" : t);
    lyn_secrets_remember(secrets, secret);
    lyn_secrets_collect(secrets, data, "password", 0);
    static const char *const TYPES[] = {"application/json", "text/html", "application/xml", "application/x-www-form-urlencoded", "text/plain", NULL};
    lyn_free(lyn_profile_preview(secrets, copy, n, TYPES[pick(6)]));
    free(lyn_secrets_forget(secrets, t));
    free(lyn_secrets_forget_url(secrets, t));
    LynEnv env;
    memset(&env, 0, sizeof(env));
    env.vars = lyn_obj();
    lyn_obj_set_str(env.vars, "DB_PASSWORD", "S3cr/et@1");
    free(lyn_mask_message(&env, t));
    lyn_free(env.vars);
    lyn_free(secret);
    lyn_free(secrets);
    free(copy);

    LynVal *msg = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file:///x.lyncb\"}}}", NULL, 0), *note = NULL;
    size_t k;
    size_t sf = pick(nfiles); char *src = broken(files[sf], lens[sf] < 300 ? lens[sf] : 300, &k);
    lyn_obj_set_str(lyn_obj_get(lyn_obj_get(msg, "params"), "textDocument"), "text", src);
    lyn_free(lyn_lsp_handle_message(msg, &note));
    lyn_free(note);
    free(src);
    lyn_free(msg); lyn_free(params); lyn_free(data); lyn_free(rules);
    free(t);
}

static long round_now;
static void stuck(int sig) {
    char t[100];
    int n = snprintf(t, sizeof(t), "\nround %ld %s\n", round_now, sig == SIGALRM ? "takes too long" : "crashed");
    if (write(told, t, (size_t)n)) {}
    signal(sig, SIG_DFL);
    if (sig == SIGALRM) _exit(1);
    raise(sig);
}

/* On a stack of its own: a program that has used up its stack still says in which round */
static void watch(int sig) {
    static char room[65536];
    stack_t other;
    memset(&other, 0, sizeof(other));
    other.ss_sp = room;
    other.ss_size = sizeof(room);
    sigaltstack(&other, NULL);
    struct sigaction how;
    memset(&how, 0, sizeof(how));
    how.sa_handler = stuck;
    how.sa_flags = SA_ONSTACK;
    sigaction(sig, &how, NULL);
}

#define TOP "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. X.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n       01 WS-N               PIC 9(4)    VALUE 0 IS STATE.\n"
#define CODE TOP "       PROCEDURE DIVISION.\n"
#define PAGE CODE "           RETURN ( "

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 2000, first = argc > 2 ? atol(argv[2]) : 1;
    collect("examples");
    collect("runtime");
    if (nfiles < 20) { fprintf(stderr, "run it in the folder of the repository\n"); return 1; }
    watch(SIGALRM); watch(SIGSEGV); watch(SIGABRT); watch(SIGBUS);
    int nowhere = argc < 2 ? open("/dev/null", O_WRONLY) : -1;
    if (nowhere >= 0) { told = dup(2); dup2(nowhere, 2); close(nowhere); }
    for (round_now = first; round_now < first + rounds; round_now++) {
        seed = (uint64_t)round_now * 0x9E3779B97F4A7C15ull + 1;
        for (int i = 0; i < 5; i++) pick(2);
        alarm(20);
        size_t f = pick(nfiles), n;
        if (lens[f] > 20000) f = pick(nfiles);
        char *t = broken(files[f], lens[f], &n);
        if (argc > 3) { fwrite(t, 1, n, stdout); fflush(stdout); }
        compile_it(t);
        free(t);
        requests();
    }
    /* Very large, very deep (once is enough: not when it starts at a later round) */
    static const char *const DEEP[][3] = {{PAGE, "<b>", "x"}, {PAGE "<p>{", "(", "1"}, {PAGE "<p>{", "FUNCTION TRIM(", "WS-N"}, {PAGE "<p>{", "NOT ", "WS-N"}, {PAGE "<p>{", "WS-N = 1 ? ", "\"a\""}, {PAGE "<p>{", "WS-N + ", "1"},
        {CODE, "           IF WS-N = 1\n", "           RETURN ( <p/> )."}, {CODE, "           PERFORM UNTIL WS-N = 1\n", ""}, {CODE, "           EVALUATE TRUE WHEN ", "WS-N"}, {PAGE "<p onClick={", "IF WS-N = 1 ", "ADD 1 TO WS-N"},
        {PAGE "<p onClick={", "ADD 1 TO WS-N ", "}/> )."}, {TOP, "          05 WS-A.\n", ""}, {TOP, "       01 WS-B PIC X VALUE SPACES IS STATE.\n", ""}, {"", "*> ", ""}, {"", "*> @Auth\n", ""}, {"", "\n", ""}, {"", "       PROGRAM-ID. X.\n", ""},
        {PAGE "<p title=\"", "x", "\"/> )."}, {PAGE "<p ", "a=\"1\" ", "/> )."}, {PAGE "<p>{\"", "x", "\"}</p> )."}, {PAGE "<p>", "{WS-N}", "</p> )."}, {PAGE "<p>", "&amp;", "</p> )."},
        {PAGE "<p>{", "WS-N.map((x) => ", "x"}, {PAGE "<p>{", "WS-N[", "1"}, {PAGE "<p>{WS-N", "(1)", "}</p> )."}, {PAGE "<p>{", "- ", "1"}, {PAGE "<p>{", "WS-N && <b>{", "1"}, {PAGE "<p>{", "WS-N = 1 OR ", "2"},
        {CODE "           COMPUTE WS-N = ", "(", "1"}, {CODE "           MOVE 1 TO ", "WS-N OF ", "WS-N"}, {CODE, "           PERFORM P-A\n", ""}, {CODE, "       P-A.\n", ""}, {"*> @Params(", "a: int, ", ")\n" TOP}, {"*> @Route(\"/", "{a}/", "\")\n" TOP}, {CODE "           CALL \"X\" USING ", "WS-N ", ""}};
    int long_ones = 0;
    for (size_t i = 0; first == 1 && i < sizeof(DEEP) / sizeof(*DEEP); i++) for (int n = 100; n <= 100000; n *= 1000) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_puts(&b, DEEP[i][0]);
        for (int k = 0; k < n; k++) lynbuf_puts(&b, DEEP[i][1]);
        lynbuf_puts(&b, DEEP[i][2]);
        alarm(100); /* (a build with sanitizers takes ten times as long) */
        round_now = -(long)(i + 1);
        compile_it(b.data);
        lynbuf_free(&b);
        long_ones++;
    }
    for (size_t i = 0; i < nfiles; i++) free(files[i]);
    printf("Broken input: %ld rounds and %d long or deep files, no crash\n", rounds, long_ones);
    return 0;
}
