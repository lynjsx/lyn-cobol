#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "lyn_val.h"
#include "lyn_cobol_abi.h"
#include "lyn_crypto.h"
#include "lyn_html.h"
#include "lyn_db.h"
#include "lyn_auth.h"
#include "lyn_batteries.h"
#include "lyn_compiler.h"
#include "lyn_eval.h"
#include "lyn_http.h"
#include "lyn_lsp.h"
#include "lyn_project.h"
#include "lyn_visitor.h"
#include "lyn_worker.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <libcob.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The demos run in a copy, so a server that uses examples/ meanwhile keeps its database */
#define DEMOS "build/tmp/demos"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg); } \
} while (0)

static LynVal *mk_req(const char *method, const char *path, const char *qs, const char *body,
                      const char *ctype, const char *cookie_hdr, const char *ip) {
    LynVal *req = lyn_obj();
    lyn_obj_set_str(req, "method", method);
    lyn_obj_set_str(req, "path", path);
    lyn_obj_set(req, "query", lyn_parse_query(qs ? qs : ""));
    lyn_obj_set(req, "params", lyn_obj());
    LynVal *hdrs = lyn_obj();
    lyn_obj_set_str(hdrs, "Host", "127.0.0.1:8080");
    if (ctype) lyn_obj_set_str(hdrs, "Content-Type", ctype);
    lyn_obj_set(req, "headers", hdrs);
    lyn_obj_set(req, "cookies", lyn_parse_cookies(cookie_hdr ? cookie_hdr : ""));
    lyn_obj_set_str(req, "raw_body", body ? body : "");
    lyn_obj_set_str(req, "ip", ip ? ip : "127.0.0.1");
    lyn_obj_set_str(req, "peer", ip ? ip : "127.0.0.1");
    if (ctype && strstr(ctype, "application/json") && body && *body) {
        LynVal *jb = lyn_json_parse(body, NULL, 0);
        lyn_obj_set(req, "body", jb ? jb : lyn_obj());
    } else {
        lyn_obj_set(req, "body", lyn_obj());
    }
    return req;
}

static LynVal *mk_rpc(const char *fn, const char *args, const char *cookie) {
    char body[1024];
    snprintf(body, sizeof(body), "{\"fn\":\"%s\",\"args\":%s}", fn, args);
    LynVal *q = mk_req("POST", "/_lyn/rpc", NULL, body, "application/json", cookie, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Rpc", "1");
    return q;
}

static char *extract_session_cookie(const LynHttpResponse *resp) {
    for (size_t i = 0; i < lyn_arr_len(resp->set_cookies); i++) {
        const char *sc = lyn_as_str(lyn_arr_get(resp->set_cookies, i), "");
        const char *semi = strchr(sc, ';');
        if (semi) return lyn_strndup(sc, (size_t)(semi - sc));
        return lyn_strdup(sc);
    }
    return lyn_strdup("");
}

static char *sign_in(LynApp *app, const char *fn, const char *email, const char *password) {
    char args[256];
    snprintf(args, sizeof(args), "[\"%s\",\"%s\"]", email, password);
    LynVal *q = mk_rpc(fn, args, NULL);
    LynHttpResponse r;
    lyn_http_handle(app, q, &r);
    char *cookie = extract_session_cookie(&r);
    lyn_http_resp_free(&r);
    lyn_free(q);
    return cookie;
}

/* =========================================================================
 * 1. Real GnuCOBOL 3.2 Subprograms
 * ========================================================================= */
static void test_cobol_subprograms(void) {
    printf("[1] Real GnuCOBOL 3.2 Subprograms (COMP-3 Finance & Security)...\n");
    char ver[80];
    lyn_cob_version(ver, sizeof(ver));
    CHECK(strstr(ver, "lyn-cobol") != NULL && strstr(ver, "GnuCOBOL") != NULL, "LYN-COBOL-VERSION");

    char m1[40], m2[40];
    lyn_cob_fmt_money(1200, m1, sizeof(m1));
    lyn_cob_fmt_money(3000000, m2, sizeof(m2));
    CHECK(strcmp(m1, "12.00") == 0, "LYN-FMT-MONEY 1200 -> 12.00");
    CHECK(strcmp(m2, "30,000.00") == 0, "LYN-FMT-MONEY 3000000 -> 30,000.00");

    CHECK(lyn_cob_html_needs_escape("hello world", 11) == 0, "HTML escape fast-path clean");
    CHECK(lyn_cob_html_needs_escape("<script>", 8) == 1, "HTML escape fast-path detects <");

    /* Real COBOL COMP-3 Flat Loan Amortization: 15,000 @ 6% flat, 6 mos, 1% fee */
    LynAmortResult af;
    lyn_cob_amort_calc(15000.0, 6.0, 6, 1.0, 1, &af);
    CHECK(fabs(af.processing_fee - 150.0) < 0.01, "COBOL COMP-3 flat fee = 150.00");
    CHECK(fabs(af.net_proceeds - 14850.0) < 0.01, "COBOL COMP-3 flat net = 14850.00");
    CHECK(fabs(af.total_interest - 450.0) < 0.01, "COBOL COMP-3 flat interest = 450.00");
    CHECK(fabs(af.monthly_payment - 2575.0) < 0.01, "COBOL COMP-3 flat monthly = 2575.00");
    CHECK(fabs(af.total_payable - 15450.0) < 0.01, "COBOL COMP-3 flat total = 15450.00");

    /* Real COBOL COMP-3 Diminishing Loan Amortization: 30,000 @ 12% p.a., 6 mos, 2% fee */
    LynAmortResult ad;
    lyn_cob_amort_calc(30000.0, 12.0, 6, 2.0, 0, &ad);
    CHECK(fabs(ad.processing_fee - 600.0) < 0.01, "COBOL COMP-3 dim fee = 600.00");
    CHECK(fabs(ad.net_proceeds - 29400.0) < 0.01, "COBOL COMP-3 dim net = 29400.00");
    CHECK(fabs(ad.monthly_payment - 5176.45) < 0.05, "COBOL COMP-3 dim monthly ~ 5176.45");

    /* Real COBOL COMP-3 Payroll (44h @ $42/h, cap 40h -> 40*42=1680, 4*42*1.5=252, total=1932) */
    LynPayrollResult pr;
    lyn_cob_payroll_calc(44.0, 40.0, 42.0, &pr);
    CHECK(fabs(pr.regular_pay - 1680.0) < 0.01, "COBOL COMP-3 payroll reg = 1680.00");
    CHECK(fabs(pr.overtime_pay - 252.0) < 0.01, "COBOL COMP-3 payroll 1.5x OT = 252.00");
    CHECK(fabs(pr.total_pay - 1932.0) < 0.01, "COBOL COMP-3 payroll total = 1932.00");

    /* COBOL Security Validators (H-08, H-09, H-10) */
    CHECK(lyn_cob_check_crlf("ok-header", 9) == 0, "LYN-CHECK-CRLF allows clean");
    CHECK(lyn_cob_check_crlf("bad\r\nX-Inject: 1", 16) == 1, "LYN-CHECK-CRLF blocks CRLF");
    CHECK(lyn_cob_check_redirect("/dashboard", 10, 0) == 1, "LYN-CHECK-REDIRECT allows local");
    CHECK(lyn_cob_check_redirect("//evil.com", 10, 0) == 0, "LYN-CHECK-REDIRECT blocks //evil.com");
    CHECK(lyn_cob_check_redirect("/\\evil.com", 10, 0) == 0, "LYN-CHECK-REDIRECT blocks /\\evil.com");
    CHECK(lyn_cob_check_redirect("https://ok.com", 14, 0) == 0, "LYN-CHECK-REDIRECT blocks external by default");
    CHECK(lyn_cob_check_redirect("https://ok.com", 14, 1) == 1, "LYN-CHECK-REDIRECT allows external when opted in");
    CHECK(lyn_cob_check_dotfile(".env", 4) == 1, "LYN-CHECK-DOTFILE blocks .env");
    CHECK(lyn_cob_check_dotfile("/.git/config", 12) == 1, "LYN-CHECK-DOTFILE blocks /.git/config");
    CHECK(lyn_cob_check_dotfile("/.well-known/acme-challenge/tok", 30) == 0, "LYN-CHECK-DOTFILE allows /.well-known/");
}

/* =========================================================================
 * 2. JSON Depth/Size (H-06) & Pure C11 Crypto (PBKDF2-600k + RFC 8032 Ed25519)
 * ========================================================================= */
static void test_json_and_crypto(void) {
    printf("[2] JSON Depth-64 (H-06) & Pure C11 Crypto (PBKDF2-600k + RFC 8032 Ed25519)...\n");
    /* Depth > 64 rejection */
    char deep[200];
    for (int i = 0; i < 70; i++) deep[i] = '[';
    for (int i = 0; i < 70; i++) deep[70 + i] = ']';
    deep[140] = '\0';
    char jerr[128];
    LynVal *dv = lyn_json_parse(deep, jerr, sizeof(jerr));
    CHECK(dv == NULL && strstr(jerr, "depth") != NULL, "H-06 JSON rejects depth > 64");

    /* A commit that fails leaves no transaction open behind it */
    {
        LynDb *fk = lyn_db_open(":memory:");
        lyn_db_exec_script(fk, "PRAGMA foreign_keys = ON; CREATE TABLE a (id INTEGER PRIMARY KEY);"
                               "CREATE TABLE b (a_id INTEGER REFERENCES a(id) DEFERRABLE INITIALLY DEFERRED);");
        bool went = lyn_db_begin(fk) && lyn_db_exec(fk, "INSERT INTO b VALUES (9)", NULL) >= 0;
        CHECK(went && !lyn_db_commit(fk) && !lyn_db_end_request(fk), "A failed commit rolls back");
        LynVal *left = lyn_db_query(fk, "SELECT * FROM b", NULL);
        CHECK(lyn_arr_len(left) == 0 && lyn_db_begin(fk) && lyn_db_commit(fk), "and the next transaction works");
        lyn_free(left);
        lyn_db_close(fk);
    }

    /* Objects with many keys: the same as with few, and in no time */
    LynVal *big = lyn_obj();
    char key[32];
    bool all = true;
    for (int i = 0; i < 200000; i++) { snprintf(key, sizeof key, "k%d", i); lyn_obj_set_int(big, key, i); }
    for (int i = 0; i < 200000; i += 7) { snprintf(key, sizeof key, "k%d", i); all = all && lyn_obj_get_int(big, key, -1) == i; }
    CHECK(all && big->u.o.len == 200000 && !lyn_obj_has(big, "k200000"), "200,000 keys are found");
    lyn_free(big);
    LynVal *few = lyn_obj();
    for (int i = 0; i < 40; i++) { snprintf(key, sizeof key, "k%d", i); lyn_obj_set_int(few, key, i); }
    all = lyn_obj_del(few, "k3") && !lyn_obj_del(few, "k3") && !lyn_obj_has(few, "k3");
    lyn_obj_set_int(few, "k20", 2000); lyn_obj_set_int(few, "k3", 3000);
    all = all && few->u.o.len == 40 && lyn_obj_get_int(few, "k20", 0) == 2000 && lyn_obj_get_int(few, "k3", 0) == 3000 &&
          strcmp(few->u.o.entries[39].key, "k3") == 0 && lyn_obj_get_int(few, "k39", 0) == 39;
    CHECK(all, "Keys keep their order and place when one is taken out");
    lyn_free(few);

    /* HTML-safe JSON serialization */
    LynVal *sv = lyn_str("</script><img&>");
    char *sjs = lyn_json_stringify_safe(sv);
    CHECK(strstr(sjs, "\\u003c") != NULL && strstr(sjs, "</script>") == NULL, "HTML-safe JSON escapes < > &");
    free(sjs); lyn_free(sv);

    /* SHA-256 NIST vector */
    char sha[65];
    lyn_sha256_hex((const uint8_t *)"abc", 3, sha);
    CHECK(strcmp(sha, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0, "SHA-256 NIST vector");

    /* PBKDF2-HMAC-SHA256 600,000 iterations (H-15) */
    char *ph = lyn_password_hash_iters("super-secret-pass", LYN_PBKDF2_DEFAULT_ITERS);
    CHECK(strstr(ph, "$lyn-pbkdf2-sha256$600000$") == ph, "H-15 PBKDF2 defaults to 600,000 iterations");
    CHECK(lyn_password_verify("super-secret-pass", ph), "PBKDF2-600k verifies correct password");
    CHECK(!lyn_password_verify("wrong-password", ph), "PBKDF2-600k rejects wrong password");
    free(ph);

    /* RFC 8032 Ed25519 Test Vector #1 (empty message) */
    uint8_t seed[32], pk[32], sk[64], sig[64];
    size_t sl = 0;
    lyn_hex_decode("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed, 32, &sl);
    lyn_ed25519_keypair_from_seed(seed, pk, sk);
    char *pk_hex = lyn_hex_encode(pk, 32);
    CHECK(strcmp(pk_hex, "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a") == 0,
          "RFC 8032 Ed25519 Test Vector #1 public key");
    free(pk_hex);

    lyn_ed25519_sign((const uint8_t *)"", 0, sk, sig);
    char *sig_hex = lyn_hex_encode(sig, 64);
    CHECK(strcmp(sig_hex,
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b") == 0,
        "RFC 8032 Ed25519 Test Vector #1 signature");
    free(sig_hex);
    CHECK(lyn_ed25519_verify((const uint8_t *)"", 0, pk, sig), "Ed25519 verifies valid signature");
    sig[0] ^= 0x01;
    CHECK(!lyn_ed25519_verify((const uint8_t *)"", 0, pk, sig), "Ed25519 rejects tampered signature");
}

/* =========================================================================
 * 3. HTML, DB, Migrations, Model (H-27), Auth (H-05/H-17/H-18) & RBAC (H-13)
 * ========================================================================= */
static void test_db_auth_rbac(void) {
    printf("[3] HTML (H-02), SQLite3/Model (H-27), Auth/PKCE (H-05/17/18) & RBAC (H-13)...\n");
    CHECK(!lyn_url_is_safe("javascript:alert(1)"), "H-02 blocks javascript:");
    CHECK(!lyn_url_is_safe("  JaVa\tScRiPt:alert(1)"), "H-02 blocks obfuscated javascript:");
    CHECK(!lyn_url_is_safe("data:text/html,<script>alert(1)</script>"), "H-02 blocks data:text/html");
    CHECK(lyn_url_is_safe("data:image/png;base64,iVBOR"), "H-02 allows safe data:image/png");

    /* H-22 Context policy */
    LynContext ctx; lyn_ctx_init(&ctx);
    lyn_ctx_set(&ctx, "theme", lyn_str("dark"), LYN_CTX_SAFE);
    lyn_ctx_set(&ctx, "role", lyn_str("admin"), LYN_CTX_SESSION);
    CHECK(lyn_ctx_client_writable(&ctx, "theme"), "H-22 SAFE context writable");
    CHECK(!lyn_ctx_client_writable(&ctx, "role"), "H-22 SESSION context non-writable by client");
    lyn_ctx_free(&ctx);

    /* SQLite3 + Migrator + Fail-Closed Model (H-27) */
    LynDb *db = lyn_db_open(":memory:");
    CHECK(db != NULL, "SQLite3 :memory: opens");
    const LynMigration migs[] = {
        {"001_items", "CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT, is_admin INTEGER DEFAULT 0);", "DROP TABLE items;"}
    };
    CHECK(lyn_migrator_run(db, migs, 1) == 1, "Migrator applies 001_items");
    CHECK(lyn_migrator_run(db, migs, 1) == 0, "Migrator idempotent on second run");
    /* back: the last batch only, the newest first; one that can't go back stays applied */
    LynMigration three[] = {migs[0], {"002_tags", "CREATE TABLE tags (item INTEGER);", "DROP TABLE tags;"}, {"003_tag_of", "CREATE VIEW tag_of AS SELECT item FROM tags; CREATE TABLE marks (tag INTEGER);", "SELECT item FROM tag_of; DROP VIEW tag_of; DROP TABLE marks;"}};
    CHECK(lyn_migrator_run(db, three, 3) == 2 && lyn_migrator_rollback(db, three, 3), "Two more, and back again");
    LynVal *st = lyn_migrator_status(db, three, 3), *left = lyn_db_query(db, "SELECT name FROM sqlite_master WHERE name IN ('items', 'tags', 'tag_of', 'marks')", NULL);
    CHECK(lyn_obj_get_bool(lyn_arr_get(st, 0), "applied", false) && !lyn_obj_get_bool(lyn_arr_get(st, 1), "applied", true) && !lyn_obj_get_bool(lyn_arr_get(st, 2), "applied", true), "The batch before stays");
    CHECK(lyn_arr_len(left) == 1 && strcmp(lyn_obj_get_str(lyn_arr_get(left, 0), "name", ""), "items") == 0, "And nothing of the last one is left");
    lyn_free(st); lyn_free(left);
    three[2].down_sql = "DROP TABLE not_there;";
    db->quiet = true;
    CHECK(lyn_migrator_run(db, three, 3) == 2 && !lyn_migrator_rollback(db, three, 3) && strstr(db->last_err, "not_there"), "A part that fails: it says so");
    db->quiet = false;
    st = lyn_migrator_status(db, three, 3);
    CHECK(lyn_obj_get_bool(lyn_arr_get(st, 2), "applied", false) && lyn_obj_get_bool(lyn_arr_get(st, 1), "applied", false), "And it still counts as applied");
    lyn_free(st);
    three[2].down_sql = NULL; /* nothing to undo */
    CHECK(lyn_migrator_rollback(db, three, 3) && lyn_migrator_run(db, three, 1) == 0, "One without a way back is only forgotten");
    LynDb *empty = lyn_db_open(":memory:");
    CHECK(lyn_migrator_rollback(empty, three, 3), "Nothing to go back to");
    lyn_db_close(empty);

    LynModelSchema closed_schema = { "items", "id", NULL, NULL };
    LynVal *a1 = lyn_obj(); lyn_obj_set_str(a1, "name", "x"); lyn_obj_set_int(a1, "is_admin", 1);
    CHECK(lyn_model_create(db, &closed_schema, a1) == -1, "H-27 fail-closed model rejects mass assignment by default");

    const char *fill[] = { "name", NULL };
    LynModelSchema safe_schema = { "items", "id", fill, NULL };
    int64_t mid = lyn_model_create(db, &safe_schema, a1);
    CHECK(mid > 0, "Model with fillable creates row");
    LynVal *fetched = lyn_model_find(db, &safe_schema, mid);
    CHECK(lyn_obj_get_int(fetched, "is_admin", -1) == 0, "H-27 strips non-fillable is_admin");
    lyn_free(fetched); lyn_free(a1);

    /* H-05 Production APP_KEY enforcement */
    setenv("APP_ENV", "production", 1);
    setenv("APP_KEY", "short", 1);
    LynEnv penv; lyn_env_init(&penv, "build/tmp");
    char kerr[128];
    CHECK(!lyn_env_validate_app_key(&penv, kerr, sizeof(kerr)), "H-05 rejects <32B APP_KEY in prod");
    lyn_env_free(&penv);
    unsetenv("APP_ENV"); unsetenv("APP_KEY");

    /* H-17 Signed tokens with typ/aud + FileTokenRevocations */
    LynVal *cl = lyn_obj(); lyn_obj_set_str(cl, "sub", "u42");
    char *tok = lyn_token_sign("secret-key-at-least-32-bytes-long!!", "access", "api.lyn", cl, 600);
    char terr[128];
    LynVal *okc = lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "access", "api.lyn", NULL, terr, sizeof(terr));
    CHECK(okc != NULL && strcmp(lyn_obj_get_str(okc, "sub", ""), "u42") == 0, "Token verifies with matching typ/aud");
    CHECK(lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "refresh", "api.lyn", NULL, terr, sizeof(terr)) == NULL, "H-17 rejects wrong typ");
    CHECK(lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "access", "other", NULL, terr, sizeof(terr)) == NULL, "H-17 rejects wrong aud");
    const char *rev_file = "build/tmp/test_rev.json";
    unlink(rev_file);
    lyn_token_revoke(rev_file, lyn_obj_get_str(okc, "jti", ""), 0);
    CHECK(lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "access", "api.lyn", rev_file, terr, sizeof(terr)) == NULL, "H-17 rejects revoked token");
    /* A list that is damaged, or that this user may not read, doesn't make it good again; nor is it replaced */
    static const char *const DAMAGE[] = {"", "{\"", "[]"};
    for (int i = 0; i < 4; i++) {
        if (i < 3) lyn_write_file_atomic(rev_file, DAMAGE[i], strlen(DAMAGE[i]), 0600);
        else if (geteuid() == 0 || chmod(rev_file, 0) != 0) break;
        CHECK(lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "access", "api.lyn", rev_file, terr, sizeof(terr)) == NULL && strcmp(terr, "token revoked") == 0, "a list of revoked tokens that can't be read");
        CHECK(!lyn_token_revoke(rev_file, "another", 0), "it says that nothing was written");
    }
    unlink(rev_file);
    LynVal *good = lyn_token_verify("secret-key-at-least-32-bytes-long!!", tok, "access", "api.lyn", rev_file, terr, sizeof(terr));
    CHECK(good != NULL, "without a list nothing is revoked");
    lyn_free(good);
    /* Processes that revoke at the same time: every token is in the list */
    pid_t revokers[4];
    for (int p = 0; p < 4; p++) {
        if ((revokers[p] = fork()) == 0) {
            bool all = true;
            for (int i = 0; i < 50; i++) { char jti[32]; snprintf(jti, sizeof(jti), "p%d-%d", p, i); all = lyn_token_revoke(rev_file, jti, 0) && all; }
            _exit(all ? 0 : 1);
        }
    }
    int told = 0, listed = 0;
    for (int p = 0; p < 4; p++) { int st = 1; waitpid(revokers[p], &st, 0); if (st == 0) told++; }
    for (int p = 0; p < 4; p++) for (int i = 0; i < 50; i++) { char jti[32]; snprintf(jti, sizeof(jti), "p%d-%d", p, i); if (lyn_token_is_revoked(rev_file, jti)) listed++; }
    CHECK(told == 4, "four processes that revoke at once say that it was written");
    CHECK(listed == 200, "all 200 tokens that four processes revoked at once are in the list");
    CHECK(!lyn_token_is_revoked(rev_file, "p4-0"), "and no other");
    /* One that waits for the lock goes on when it is free; one that ended has given it back */
    char lock_file[64]; snprintf(lock_file, sizeof(lock_file), "%s.lock", rev_file);
    int ready[2]; char c = 0;
    if (pipe(ready) == 0 && (revokers[0] = fork()) == 0) {
        int fd = open(lock_file, O_RDWR);
        if (fd < 0 || flock(fd, LOCK_EX) != 0 || write(ready[1], "1", 1) != 1) _exit(1);
        usleep(200000);
        _exit(0); /* (without giving it back itself) */
    }
    close(ready[1]);
    CHECK(read(ready[0], &c, 1) == 1 && lyn_token_revoke(rev_file, "waited", 0) && lyn_token_is_revoked(rev_file, "waited") && lyn_token_is_revoked(rev_file, "p3-49"), "a list that another process has locked is waited for");
    waitpid(revokers[0], NULL, 0); close(ready[0]);
    unlink(rev_file); unlink(lock_file);
    /* Where no lock can be made, nothing is said to be written */
    if (mkdir(lock_file, 0700) == 0) {
        CHECK(!lyn_token_revoke(rev_file, "x", 0) && access(rev_file, F_OK) != 0, "no lock, no change");
        rmdir(lock_file);
    }
    lyn_free(okc); lyn_free(cl); free(tok);

    /* H-18 OAuth 2.0 PKCE S256 */
    LynPkce pkce; lyn_pkce_generate(&pkce);
    CHECK(lyn_pkce_verify_s256(pkce.verifier, pkce.challenge), "H-18 PKCE S256 verifies valid pair");
    CHECK(!lyn_pkce_verify_s256("wrong-verifier-value-that-is-over-43-characters-long", pkce.challenge), "H-18 PKCE S256 rejects wrong verifier");
    lyn_pkce_free(&pkce);

    /* H-13 Granular RBAC (7-table SQLite, wildcards, OR, deny precedence, Inspector) */
    LynPermissions *perms = lyn_perms_create(db);
    lyn_perms_define_role(perms, "editor", "Can manage tasks");
    lyn_perms_grant_role(perms, "editor", "tasks.*");
    lyn_perms_assign_user_role(perms, "u1", "editor");
    lyn_perms_deny_user(perms, "u1", "tasks.delete");
    CHECK(lyn_perms_can(perms, "u1", "tasks.edit"), "RBAC wildcard tasks.* grants tasks.edit");
    CHECK(!lyn_perms_can(perms, "u1", "tasks.delete"), "RBAC explicit deny overrides wildcard allow");
    CHECK(lyn_perms_can(perms, "u1", "tasks.delete|tasks.create"), "RBAC OR syntax matches tasks.create");
    LynVal *insp = lyn_perms_inspect(perms, "u1", "tasks.delete");
    CHECK(!lyn_obj_get_bool(insp, "allowed", true) && strstr(lyn_obj_get_str(insp, "reason", ""), "DENY") != NULL,
          "RBAC Effective Access Inspector reports DENY trace");
    lyn_free(insp);
    lyn_perms_free(perms);
    lyn_db_close(db);
}

/* =========================================================================
 * 4. Batteries (RateLimit H-07, Storage H-10/11, Mailer H-31, Queue/Live H-19, Mesh/SSRF H-32)
 * ========================================================================= */
static void test_batteries(void) {
    printf("[4] Batteries (H-07/10/11/19/31/32: RL, Cache, Disk, Mailer, Live, Queue, Cron, Mesh)...\n");
    /* H-07 Trusted Proxies */
    char *ip1 = lyn_resolve_client_ip("203.0.113.5", "1.2.3.4", "10.0.0.1");
    CHECK(strcmp(ip1, "203.0.113.5") == 0, "H-07 ignores XFF from untrusted peer");
    char *ip2 = lyn_resolve_client_ip("10.0.0.1", "198.51.100.9, 10.0.0.1", "10.0.0.1");
    CHECK(strcmp(ip2, "198.51.100.9") == 0, "H-07 honors XFF from trusted proxy");
    free(ip1); free(ip2);

    /* H-10 Storage symlink containment + H-11 Magic-byte MIME sniffing */
    const char *droot = "build/tmp/disk_test";
    LynDisk disk; lyn_disk_init(&disk, droot, "disk-sec");
    CHECK(lyn_disk_put(&disk, "notes/hello.txt", "hi", 2), "LocalDisk put works");
    CHECK(!lyn_disk_put(&disk, "../escape.txt", "x", 1), "H-10 blocks ../ traversal");
    char sym[256]; snprintf(sym, sizeof(sym), "%s/evil_link", droot);
    unlink(sym);
    if (symlink("/etc", sym) == 0) {
        CHECK(!lyn_disk_exists(&disk, "evil_link/hosts"), "H-10 blocks symlink escape out of disk root");
        unlink(sym);
    }
    const char *svg_xss = "<svg onload=alert(1)>";
    const char *m_svg = lyn_sniff_mime((const uint8_t *)svg_xss, strlen(svg_xss), "avatar.png");
    CHECK(strcmp(m_svg, "image/svg+xml") == 0 && !lyn_mime_is_safe_upload(m_svg), "H-11 sniffs & blocks SVG disguised as .png");
    const uint8_t png_hdr[8] = {0x89,'P','N','G','\r','\n',0x1a,'\n'};
    CHECK(strcmp(lyn_sniff_mime(png_hdr, 8, "x.bin"), "image/png") == 0, "H-11 sniffs PNG magic bytes");
    lyn_disk_delete(&disk, "notes/hello.txt");
    lyn_disk_free(&disk);

    /* H-31 Mailer CR/LF injection & RFC 5321 dot-stuffing */
    char merr[128];
    CHECK(lyn_smtp_format_message("a@b.com", "c@d.com\r\nBcc: evil@x.com", "hi", "body", false, merr, sizeof(merr)) == NULL,
          "H-31 Mailer rejects CR/LF header injection");
    char *msg = lyn_smtp_format_message("a@b.com", "c@d.com", "hi", "line1\n.hidden\nline3", false, merr, sizeof(merr));
    CHECK(msg != NULL && strstr(msg, "\r\n..hidden\r\n") != NULL, "H-31 Mailer RFC 5321 dot-stuffs leading '.'");
    free(msg);

    /* H-19 Live deny-by-default & Queue owner jobGuard */
    LynLive live; lyn_live_init(&live);
    CHECK(!lyn_live_authorize(&live, "secret", "u1", "member"), "H-19 Live denies undeclared channel by default");
    lyn_live_allow_channel(&live, "board:*", "auth");
    CHECK(!lyn_live_authorize(&live, "board:1", "", ""), "H-19 auth channel denies anonymous");
    CHECK(lyn_live_authorize(&live, "board:1", "u1", "member"), "H-19 auth channel allows authenticated user");

    LynQueue q; lyn_queue_init(&q, NULL, &live);
    int64_t jid = lyn_queue_push(&q, "export", NULL, 5, 0, "uniq-1", "owner-1", 2);
    int64_t jid_dup = lyn_queue_push(&q, "export", NULL, 5, 0, "uniq-1", "owner-1", 2);
    CHECK(jid == jid_dup, "Queue uniqueKey deduplicates");
    CHECK(lyn_queue_get_job(&q, jid, "other-user", false) == NULL, "H-19 Queue owner jobGuard blocks other user");
    LynVal *owned = lyn_queue_get_job(&q, jid, "owner-1", false);
    CHECK(owned != NULL, "Queue owner jobGuard allows owner");
    lyn_free(owned);

    /* The progress of a job: for the account that queued it, whatever its number is */
    char job_ch[32], job_nr[24];
    snprintf(job_ch, sizeof(job_ch), "job:%lld", (long long)jid);
    snprintf(job_nr, sizeof(job_nr), "%lld", (long long)jid);
    CHECK(!lyn_live_authorize(&live, job_ch, "owner-1", "member"), "A job's channel is closed without a rule");
    lyn_live_allow_channel(&live, "job:*", "owner");
    lyn_live_allow_channel(&live, "user:*", "owner");
    CHECK(lyn_live_authorize(&live, job_ch, "owner-1", "member"), "owner: the account that queued the job sees its progress");
    CHECK(!lyn_live_authorize(&live, job_ch, job_nr, "member"), "owner: an account whose id is the job's number doesn't");
    CHECK(!lyn_live_authorize(&live, job_ch, "", ""), "owner: nor does a visitor");
    CHECK(!lyn_live_authorize(&live, "job:999", "999", "member"), "owner: nor anyone for a job that doesn't exist");
    CHECK(!lyn_live_authorize(&live, "job:", "", "member") && !lyn_live_authorize(&live, "job:1x", "1x", "member"), "owner: a job's name is a number");
    int64_t free_job = lyn_queue_push(&q, "export", NULL, 5, 0, NULL, NULL, 2);
    snprintf(job_ch, sizeof(job_ch), "job:%lld", (long long)free_job);
    snprintf(job_nr, sizeof(job_nr), "%lld", (long long)free_job);
    CHECK(!lyn_live_authorize(&live, job_ch, job_nr, "member"), "owner: a job without an owner is nobody's");
    CHECK(lyn_live_authorize(&live, "user:7", "7", "member") && !lyn_live_authorize(&live, "user:7", "8", "member"), "owner: user:<id> is that account's");
    lyn_queue_free(&q);
    lyn_live_free(&live);

    /* Cron 5-field matcher */
    struct tm t = {0}; t.tm_min = 30; t.tm_hour = 8; t.tm_mday = 15; t.tm_mon = 0; t.tm_wday = 3;
    CHECK(lyn_cron_matches("30 8 * * 1-5", &t), "Cron matches weekday 08:30");
    CHECK(!lyn_cron_matches("0 9 * * 1-5", &t), "Cron rejects non-matching hour");

    /* ServiceAuth Ed25519 + Replay Cache + H-32 Outbound SSRF Blocker */
    uint8_t pk[32], sk[64]; lyn_ed25519_keygen(pk, sk);
    LynReplayCache rc; lyn_replay_init(&rc);
    int64_t now = (int64_t)time(NULL);
    char *esig = lyn_service_sign_ed25519(sk, "orders", "POST", "/rpc", "{}", now, "nonce-abc");
    CHECK(lyn_service_verify_ed25519(pk, "orders", "POST", "/rpc", "{}", now, "nonce-abc", esig, &rc), "ServiceAuth Ed25519 verifies");
    CHECK(!lyn_service_verify_ed25519(pk, "orders", "POST", "/rpc", "{}", now, "nonce-abc", esig, &rc), "ServiceAuth ReplayCache blocks replay");
    free(esig); lyn_replay_free(&rc);

    char serr[128];
    CHECK(!lyn_outbound_url_allowed("http://169.254.169.254/latest/meta-data/", false, serr, sizeof(serr)), "H-32 blocks cloud metadata SSRF");
    CHECK(!lyn_outbound_url_allowed("http://127.0.0.1:8080/admin", false, serr, sizeof(serr)), "H-32 blocks loopback SSRF");
    CHECK(!lyn_outbound_url_allowed("file:///etc/passwd", false, serr, sizeof(serr)), "H-32 blocks file:// scheme");
    CHECK(lyn_outbound_url_allowed("https://api.github.com/repos", false, serr, sizeof(serr)), "H-32 allows public https://");
}

/* =========================================================================
 * 5. .lyncb Compiler (H-03, H-14 sendOnly, 0-byte static JS, GnuCOBOL syntax) & LSP
 * ========================================================================= */
/* What the compiler says first about a program with this code and this markup (on line 12 when there is no code), as "line: text"; "" when nothing is wrong */
static const char *first_error(const char *code, const char *markup) {
    static char out[600];
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. X.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n       01 WS-T.\n          05 WS-E            PIC X(9)    OCCURS 5 TIMES.\n"
        "       01 WS-S               PIC X(30)   VALUE \"abc\" IS STATE.\n       01 WS-J               PIC X(200)  VALUE \"[]\" IS STATE IS JSON.\n       01 WS-N               PIC 9(4)    VALUE 1 IS STATE.\n"
        "       PROCEDURE DIVISION.\n%s           RETURN (\n               <p>%s</p>\n           ).\n", code, markup);
    LynCompileResult *r = lyn_compile_source(b.data, "ui/X.lyncb");
    const LynVal *e = lyn_arr_get(r->errors, 0);
    out[0] = '\0';
    if (e) snprintf(out, sizeof(out), "%lld: %s", (long long)lyn_obj_get_int(e, "line", 0), lyn_obj_get_str(e, "message", ""));
    if (r->ok == (e != NULL)) snprintf(out, sizeof(out), "refused without a reason, or accepted with one");
    lyn_compile_free(r);
    lynbuf_free(&b);
    return out;
}

/* What isn't allowed is told with its line, and nothing makes the compiler go round in circles or use up its stack: each of these did, or read what was freed */
static void test_compiler_mistakes(void) {
    static const char TABLES[] = "tables don't work in markup. Put the value in a field of its own, or use JSON in a PIC X field with IS JSON";
    static const struct { const char *code, *before, *again; int times; const char *after, *want; } M[] = {
        {"", "{ws-e}", "", 0, "", "12: WS-E is in a table (OCCURS): put what you want to show in a field of its own, or as JSON in a PIC X field with IS JSON"},
        {"", "{Ws-T}", "", 0, "", "12: WS-T is a group: put what you want to show in a field of its own, or as JSON in a PIC X field with IS JSON"},
        {"", "{WS-E(1)}", "", 0, "", "12: WS-E(...): "}, {"", "{WS-S(1:3)}", "", 0, "", "12: Expected ) after the values"},
        /* a value isn't a function */
        {"", "{WS-J[0](1)}", "", 0, "", "12: This can't be called"}, {"", "{WS-J.a(1)(2)}", "", 0, "", "12: This can't be called"}, {"", "{(WS-N + 1)(2)}", "", 0, "", "12: This can't be called"},
        {"", "{FUNCTION TRIM(WS-S)(1)}", "", 0, "", "12: This can't be called"}, {"", "{FUNCTION UPPER-CASE(WS-S)(1:2)}", "", 0, "", "12: Expected ) after the values"}, {"", "{(WS-N = 1 ? WS-J : WS-S)(1)}", "", 0, "", "12: This can't be called"},
        {"", "{WS-J.map((x) => <b>{x[0](1)}</b>)}", "", 0, "", "12: This can't be called"}, {"", "{Object.keys(WS-J)(1)}", "", 0, "", "12: This can't be called"}, {"", "{\"a\"(1)}", "", 0, "", "12: This can't be called"},
        /* more values than the program takes, and one of them follows the state */
        {"           CALL \"LYN-DB-ONE\" USING \"SELECT 1\" \"[]\" WS-S WS-S WS-S WS-S WS-S WS-S\n", "{WS-S}", "", 0, "", "11: LYN-DB-ONE takes 3 values, and here are 8"},
        {"           CALL \"LYN-RPC-ARG-STR\" USING 4294967297 WS-S\n", "{WS-S}", "", 0, "", "11: X has no value 4294967297: name its values above it, for example *> @Params(id: int, name: string)"},
        /* long and deep: so far, and no further */
        {"", "{", "WS-N + ", 400, "1}", ""}, {"", "{", "WS-N + ", 600, "1}", "12: This is too long: put a part of it in a field of its own"},
        {"", "{WS-J", ".a", 400, "}", ""}, {"", "{WS-J", "[0]", 60000, "}", "12: This is too long: put a part of it in a field of its own"},
        {"", "{", "WS-N = 1 ? ", 60000, "1}", "12: This is nested too deep"}, {"", "{", "(", 60000, "1}", "12: This is nested too deep"},
    };
    for (size_t i = 0; i < sizeof(M) / sizeof(*M); i++) {
        LynBuf b;
        lynbuf_init(&b);
        lynbuf_puts(&b, M[i].before);
        for (int k = 0; k < M[i].times; k++) lynbuf_puts(&b, M[i].again);
        lynbuf_puts(&b, M[i].after);
        const char *got = first_error(M[i].code, b.data);
        bool same = strcmp(M[i].want, "12: WS-E(...): ") == 0 ? strncmp(got, M[i].want, 15) == 0 && strcmp(got + 15, TABLES) == 0 : strcmp(got, M[i].want) == 0;
        if (!same) fprintf(stderr, "  %.60s... %d times: \"%s\"\n", b.data, M[i].times, got);
        CHECK(same, M[i].times ? M[i].again : M[i].before);
        lynbuf_free(&b);
    }
    static const struct { const char *first, *last; } NEST[] = {{"           IF WS-N = 1\n", "           END-IF\n"}, {"           PERFORM UNTIL WS-N = 1\n", "           END-PERFORM\n"}, {"           EVALUATE WS-N WHEN 1\n", "           END-EVALUATE\n"}};
    for (size_t i = 0; i < sizeof(NEST) / sizeof(*NEST); i++) for (int deep = 200; deep <= 60000; deep = deep == 200 ? 201 : deep == 201 ? 60000 : 60001) {
        LynBuf b;
        lynbuf_init(&b);
        for (int k = 0; k < deep; k++) lynbuf_puts(&b, NEST[i].first);
        lynbuf_puts(&b, "           CONTINUE\n");
        for (int k = 0; k < deep; k++) lynbuf_puts(&b, NEST[i].last);
        const char *got = first_error(b.data, "{WS-N}");
        bool same = strcmp(got, deep == 200 ? "" : "211: These statements are nested more than 200 deep: put the inner ones in a paragraph of their own") == 0;
        if (!same) fprintf(stderr, "  %d times: \"%s\"\n", deep, got);
        CHECK(same, NEST[i].first);
        lynbuf_free(&b);
    }
}

/* Every statement that the compiler takes over as it is keeps its line in the map, over all the example apps: a wrong line
 * in the map is a wrong line in each error of cobc and of a running program */
static void test_line_maps(void) {
    static const char *const VERBS[] = {"MOVE ", "ADD ", "SUBTRACT ", "COMPUTE ", "IF ", "EVALUATE ", "PERFORM ", "CALL ", "DISPLAY ", "STRING ", "UNSTRING ", "SET ", "INITIALIZE ", "GOBACK", NULL};
    LynVal *list = lyn_arr();
    size_t seen = 0, wrong = 0, short_maps = 0;
    lyn_source_files("examples", list);
    size_t n = lyn_arr_len(list);
    for (size_t f = 0; f < n; f++) {
        const char *path = lyn_as_str(lyn_arr_get(list, f), "");
        LynCompileResult *r = lyn_compile_file(path);
        char *text = lyn_read_file_alloc(path, NULL);
        const char **at = calloc(strlen(text) + 2, sizeof(char *));
        size_t lines = 0, g = 0;
        at[lines++] = text;
        for (char *p = text; *p; p++) if (*p == '\n') at[lines++] = p + 1;
        for (const char *l = r->cobol_src; *l; g++) {
            const char *e = strchr(l, '\n');
            size_t len = e ? (size_t)(e - l) : strlen(l), i = 0;
            while (i < len && l[i] == ' ') i++;
            bool verb = false, there = false;
            for (int v = 0; VERBS[v]; v++) verb = verb || (len - i >= strlen(VERBS[v]) && !strncmp(l + i, VERBS[v], strlen(VERBS[v])));
            for (size_t s = 0; verb && !there && s < lines; s++) there = !strncmp(at[s], l, len) && (at[s][len] == '\n' || !at[s][len]);
            if (there && i > 6) { /* (what the compiler adds begins at the margin) */
                int64_t line = lyn_obj_get_int(lyn_arr_get(r->line_map, g), "line", 0);
                bool ok = line > 0 && (size_t)line <= lines && !strncmp(at[line - 1], l, len); /* (what follows may stand on a line of its own now) */
                if (!ok && wrong++ < 5) fprintf(stderr, "  %s: line %zu of the COBOL is said to be %lld: %.*s\n", path, g + 1, (long long)line, (int)len, l);
                seen++;
            }
            l += len + (e ? 1 : 0);
        }
        if (lyn_arr_len(r->line_map) < g) short_maps++;
        free(at); free(text); lyn_compile_free(r);
    }
    lyn_free(list);
    CHECK(seen > 400 && wrong == 0 && short_maps == 0, "each statement keeps its line");
    if (seen <= 400 || wrong || short_maps) fprintf(stderr, "  %zu statements, %zu wrong, %zu maps too short\n", seen, wrong, short_maps);
}

static void test_compiler_and_lsp(void) {
    printf("[5] .lyncb Compiler (Valid COBOL + JSX, H-03, H-14 sendOnly, 0-byte static JS, cobc) & LSP 3.17...\n");
    LynCompileResult *r1 = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. BAD1.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (<button onclick={ADD 1 TO WS-X}>x</button>).\n"
        "       END PROGRAM BAD1.\n", "bad.lyncb");
    CHECK(!r1->ok && strcmp(lyn_obj_get_str(lyn_arr_get(r1->errors, 0), "code", ""), "H-03") == 0, "H-03 rejects lowercase onclick");
    lyn_compile_free(r1);

    LynCompileResult *r2 = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. BAD2.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (<iframe srcdoc=\"<b>x</b>\" />).\n"
        "       END PROGRAM BAD2.\n", "bad2.lyncb");
    CHECK(!r2->ok && strcmp(lyn_obj_get_str(lyn_arr_get(r2->errors, 0), "code", ""), "H-03") == 0, "H-03 rejects srcdoc");
    lyn_compile_free(r2);

    LynCompileResult *r3 = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. BAD3.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (<div html={\"<b>x</b>\"}>child</div>).\n"
        "       END PROGRAM BAD3.\n", "bad3.lyncb");
    CHECK(!r3->ok && strcmp(lyn_obj_get_str(lyn_arr_get(r3->errors, 0), "code", ""), "H-03") == 0, "H-03 rejects html={} with children");
    lyn_compile_free(r3);
    test_compiler_mistakes();

    /* User's exact approved COBOL + JSX TICKETS component */
    LynCompileResult *rt = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. TICKETS.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-QTY        PIC 9(4) VALUE 2 IS STATE.\n"
        "       01 WS-PRICE      PIC 9(4) VALUE 25.\n"
        "       PROCEDURE DIVISION.\n"
        "       RENDER-COMPONENT.\n"
        "           RETURN (\n"
        "               <section>\n"
        "                   <button disabled={WS-QTY = 0}\n"
        "                           onClick={SUBTRACT 1 FROM WS-QTY}>-</button>\n"
        "                   <span>{WS-QTY}</span>\n"
        "                   <button onClick={ADD 1 TO WS-QTY}>+</button>\n"
        "                   <p>Total: ${WS-QTY * WS-PRICE}</p>\n"
        "               </section>\n"
        "           ).\n"
        "       END PROGRAM TICKETS.\n", "Tickets.lyncb");
    char cerr[512];
    CHECK(rt->ok, "Approved COBOL + JSX TICKETS component compiles cleanly");
    CHECK(rt->ok && strstr(rt->js_src, "$s.WS_QTY") != NULL && strstr(rt->js_src, "$p.WS_PRICE") != NULL,
          "TICKETS emits fine-grained reactive JS with WS_QTY state & WS_PRICE prop");
    CHECK(rt->ok && lyn_verify_cobol_syntax(rt->cobol_src, "build/tmp/lyncb_test", cerr, sizeof(cerr)),
          "TICKETS transpiled .cob passes real GnuCOBOL cobc -fsyntax-only -free");
    lyn_compile_free(rt);

    /* what a CALL gives back is no input of it: the server's value stays the server's, though other code changes it in the browser */
    LynCompileResult *rp = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n       PROGRAM-ID. PICKED.\n       DATA DIVISION.\n       WORKING-STORAGE SECTION.\n"
        "       01 WS-ROW         PIC X(40) VALUE \"{\"\"n\"\":\"\"none\"\"}\" IS JSON.\n"
        "       01 WS-PICK        PIC 9(4) VALUE 0 IS STATE.\n"
        "       01 WS-OUT         PIC X(20) VALUE SPACES.\n"
        "       PROCEDURE DIVISION.\n       RENDER-COMPONENT.\n"
        "           CALL \"LYN-JSON-FIELD\" USING WS-ROW \"n\" WS-OUT\n"
        "           IF WS-PICK > 0\n               MOVE WS-PICK TO WS-OUT\n           END-IF\n"
        "           RETURN (<button onClick={ADD 1 TO WS-PICK}>{WS-OUT}</button>).\n"
        "       END PROGRAM PICKED.\n", "Picked.lyncb");
    CHECK(rp->ok && strstr(rp->js_src, "WS_OUT:$p[\"@WS_OUT\"]") && !strstr(rp->js_src, "WS_ROW"), "The browser starts from the value that the server read out of WS-ROW");
    lyn_compile_free(rp);

    /* Static COBOL component = 0 bytes JS! */
    LynCompileResult *rs = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. STATIC-PAGE.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (<p>Pure static COBOL SSR</p>).\n"
        "       END PROGRAM STATIC-PAGE.\n", "Static.lyncb");
    CHECK(rs->ok && strlen(rs->js_src) == 0, "Static COBOL component emits 0 bytes JS");
    CHECK(rs->ok && lyn_verify_cobol_syntax(rs->cobol_src, "build/tmp/lyncb_test", cerr, sizeof(cerr)),
          "Static .cob passes real GnuCOBOL cobc syntax check");
    lyn_compile_free(rs);

    /* H-14 Minimal state projection (sendOnly) */
    LynCompileResult *rk = lyn_compile_source(
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. PROJ.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-PUB-PROP   PIC 9(4) VALUE 1.\n"
        "       01 WS-SECRET     PIC X(32) VALUE \"sk_live_never_sent\".\n"
        "       01 WS-COUNT      PIC 9(4) VALUE 0 IS STATE.\n"
        "       01 WS-SRV-ONLY   PIC X(32) VALUE \"never_sent\" IS STATE.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (<button onClick={ADD 1 TO WS-COUNT}>{WS-COUNT} {WS-PUB-PROP}</button>).\n"
        "       END PROGRAM PROJ.\n", "Proj.lyncb");
    CHECK(rk->ok, "Reactive COBOL component compiles");
    LynVal *comp = lyn_arr_get(lyn_obj_get(rk->ast, "components"), 0);
    LynVal *ss = lyn_obj_get(comp, "send_state");
    LynVal *sp = lyn_obj_get(comp, "send_props");
    CHECK(lyn_arr_len(ss) == 1 && strcmp(lyn_as_str(lyn_arr_get(ss, 0), ""), "WS-COUNT") == 0, "H-14 projects ONLY used state WS-COUNT");
    CHECK(lyn_arr_len(sp) == 1 && strcmp(lyn_as_str(lyn_arr_get(sp, 0), ""), "WS-PUB-PROP") == 0, "H-14 projects ONLY used prop WS-PUB-PROP");
    lyn_compile_free(rk);

    /* LSP 3.17 */
    LynVal *init_req = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", NULL, 0);
    /* A question it doesn't know gets an answer too, a notification and an answer none */
    LynVal *outline = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"textDocument/documentSymbol\",\"params\":{}}", NULL, 0), *refused = lyn_lsp_handle_message(outline, NULL);
    CHECK(refused && lyn_obj_get_int(lyn_obj_get(refused, "error"), "code", 0) == -32601 && lyn_obj_get_int(refused, "id", 0) == 9, "a question the language server does not know gets an answer");
    lyn_free(refused);
    lyn_free(outline);
    LynVal *note = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"method\":\"$/setTrace\"}", NULL, 0), *answer = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":null}", NULL, 0);
    CHECK(!lyn_lsp_handle_message(note, NULL) && !lyn_lsp_handle_message(answer, NULL), "a notification and an answer get none");
    lyn_free(note);
    lyn_free(answer);
    LynVal *init_res = lyn_lsp_handle_message(init_req, NULL);
    CHECK(init_res != NULL && strcmp(lyn_obj_get_str(lyn_obj_get(lyn_obj_get(init_res, "result"), "serverInfo"), "name", ""), "lyn-cobol-lsp") == 0, "LSP 3.17 initialize");
    lyn_free(init_req); lyn_free(init_res);

    LynVal *open_msg = lyn_json_parse("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":\"file:///x.lyncb\",\"text\":\"IDENTIFICATION DIVISION.\\nPROGRAM-ID. A.\\nPROCEDURE DIVISION.\\nRETURN (<div onclick={ADD 1 TO WS-X}/>).\\nEND PROGRAM A.\"}}} ", NULL, 0);
    LynVal *notif = NULL;
    lyn_lsp_handle_message(open_msg, &notif);
    CHECK(notif != NULL && lyn_arr_len(lyn_obj_get(lyn_obj_get(notif, "params"), "diagnostics")) >= 1, "LSP 3.17 publishes H-03 diagnostics");
    lyn_free(open_msg); lyn_free(notif);
}

/* =========================================================================
 * 6. All 4 Flagship phpeir Demo Apps Parity + Security + Studio + Admin
 * ========================================================================= */
static void put_file(const char *dir, const char *rel, const char *text) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, rel);
    char *slash = strrchr(path, '/');
    *slash = '\0';
    lyn_mkdir_p(path);
    *slash = '/';
    lyn_write_file_atomic(path, text, strlen(text), 0644);
}

static const LynVal *graph_find(const LynVal *list, const char *id) {
    for (size_t i = 0; i < lyn_arr_len(list); i++) if (strcmp(lyn_obj_get_str(lyn_arr_get(list, i), "id", ""), id) == 0) return lyn_arr_get(list, i);
    return NULL;
}

static bool str_list_is(const LynVal *arr, const char *joined) {
    LynBuf b; lynbuf_init(&b); lynbuf_puts(&b, "");
    for (size_t i = 0; i < lyn_arr_len(arr); i++) lynbuf_appendf(&b, "%s%s", i ? "," : "", lyn_as_str(lyn_arr_get(arr, i), "?"));
    bool same = strcmp(b.data, joined) == 0;
    if (!same) fprintf(stderr, "    got [%s], want [%s]\n", b.data, joined);
    lynbuf_free(&b);
    return same;
}

static void test_component_graph(void) {
    printf("[5b] Studio's component graph (props, renders, layouts, contexts, problems)...\n");
    const char *dir = "build/tmp/graph_app";
    if (system("rm -rf build/tmp/graph_app") != 0) {}
    put_file(dir, "src/pages/Layout.lyncb",
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. Layout.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-THEME           PIC X(10)  VALUE \"light\" IS CONTEXT \"theme\".\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN ( <div class={WS-THEME}>{children}</div> ).\n"
        "       END PROGRAM Layout.\n");
    put_file(dir, "src/pages/Index.lyncb",
        "*> @Use(\"Kit\")\n"
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. Index.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-ROWS            PIC X(100) VALUE '[\"a\",\"b\"]' IS JSON.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN (\n"
        "               <main>\n"
        "                   <Panel title=\"Hi\" level={2}><p>Inside</p></Panel>\n"
        "                   {WS-ROWS.map((r) => (<Panel key={r} title={r} />))}\n"
        "                   <ThemeButton />\n"
        "                   <Missing />\n"
        "               </main>\n"
        "           ).\n"
        "       END PROGRAM Index.\n");
    put_file(dir, "src/pages/Receipt.lyncb",
        "*> @NoLayout\n"
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. Receipt.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN ( <main><ThemeReset /></main> ).\n"
        "       END PROGRAM Receipt.\n");
    put_file(dir, "src/components/Panel.lyncb",
        "*> @Namespace(\"Kit\")\n"
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. Panel.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-TITLE           PIC X(60)  VALUE \"Untitled\".\n"
        "       01 WS-LEVEL           BINARY-LONG VALUE 1.\n"
        "       PROCEDURE DIVISION.\n"
        "           CALL \"LYN-PROP-GET\" USING \"title\" WS-TITLE\n"
        "           CALL \"LYN-PROP-INT\" USING \"level\" WS-LEVEL\n"
        "           RETURN ( <section><h2>{WS-TITLE}</h2>{children}</section> ).\n"
        "       END PROGRAM Panel.\n");
    put_file(dir, "src/components/Theme.lyncb",
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. ThemeButton.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-THEME           PIC X(10)  VALUE \"light\" IS CONTEXT \"theme\".\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN ( <button onClick={MOVE \"dark\" TO WS-THEME}>{WS-THEME}</button> ).\n"
        "       END PROGRAM ThemeButton.\n"
        "\n"
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. ThemeReset.\n"
        "       DATA DIVISION.\n"
        "       WORKING-STORAGE SECTION.\n"
        "       01 WS-THEME           PIC X(10)  VALUE \"light\" IS CONTEXT \"theme\".\n"
        "       PROCEDURE DIVISION.\n"
        "           MOVE \"plain\" TO WS-THEME\n"
        "           RETURN ( <p>{WS-THEME}</p> ).\n"
        "       END PROGRAM ThemeReset.\n");
    put_file(dir, "src/components/Broken.lyncb",
        "       IDENTIFICATION DIVISION.\n"
        "       PROGRAM-ID. Broken.\n"
        "       PROCEDURE DIVISION.\n"
        "           RETURN ( <div><p>oops</div> ).\n"
        "       END PROGRAM Broken.\n");

    LynVal *g = lyn_project_graph(dir);
    const LynVal *comps = lyn_obj_get(g, "components"), *ctxs = lyn_obj_get(g, "contexts"), *probs = lyn_obj_get(g, "problems");
    const LynVal *index = graph_find(comps, "Index"), *panel = graph_find(comps, "Kit.Panel"), *layout = graph_find(comps, "Layout");
    const LynVal *receipt = graph_find(comps, "Receipt"), *button = graph_find(comps, "ThemeButton"), *reset = graph_find(comps, "ThemeReset");
    CHECK(index && panel && layout && receipt && button && reset, "graph: every component of the project, by its qualified name");
    /* sorted by file, then line */
    CHECK(lyn_arr_len(comps) >= 6 && strcmp(lyn_obj_get_str(lyn_arr_get(comps, 0), "file", ""), "src/components/Broken.lyncb") == 0 &&
          strcmp(lyn_obj_get_str(lyn_arr_get(comps, lyn_arr_len(comps) - 1), "file", ""), "src/pages/Receipt.lyncb") == 0, "graph: sorted by file and line");
    CHECK(panel && strcmp(lyn_obj_get_str(panel, "name", ""), "Panel") == 0 && strcmp(lyn_obj_get_str(panel, "kind", ""), "component") == 0 &&
          lyn_obj_get_int(panel, "line", 0) == 3, "graph: a component's short name, kind and the line of its PROGRAM-ID");
    const LynVal *props = lyn_obj_get(panel, "props");
    const LynVal *p0 = lyn_arr_get(props, 0), *p1 = lyn_arr_get(props, 1);
    CHECK(lyn_arr_len(props) == 2 && strcmp(lyn_obj_get_str(p0, "name", ""), "title") == 0 && strcmp(lyn_obj_get_str(p0, "type", ""), "PIC X(60)") == 0 &&
          strcmp(lyn_obj_get_str(p0, "default", ""), "\"Untitled\"") == 0 && !lyn_obj_get_bool(p0, "required", true) &&
          strcmp(lyn_obj_get_str(p1, "name", ""), "level") == 0 && strcmp(lyn_obj_get_str(p1, "type", ""), "BINARY-LONG") == 0 &&
          strcmp(lyn_obj_get_str(p1, "default", ""), "1") == 0, "graph: props from LYN-PROP-GET/INT with the field's type and VALUE as written");
    CHECK(index && strcmp(lyn_obj_get_str(index, "kind", ""), "page") == 0 && strcmp(lyn_obj_get_str(index, "route", ""), "/") == 0 &&
          str_list_is(lyn_obj_get(index, "layouts"), "Layout"), "graph: a page with its route and its layout");
    CHECK(receipt && strcmp(lyn_obj_get_str(receipt, "route", ""), "/receipt") == 0 && lyn_arr_len(lyn_obj_get(receipt, "layouts")) == 0,
          "graph: @NoLayout leaves the layouts empty");
    CHECK(layout && strcmp(lyn_obj_get_str(layout, "kind", ""), "layout") == 0 && lyn_obj_get(layout, "route")->type == LYN_NULL, "graph: src/pages/Layout is the layout");
    const LynVal *rs = lyn_obj_get(index, "renders");
    const LynVal *r0 = lyn_arr_get(rs, 0), *r1 = lyn_arr_get(rs, 1), *r2 = lyn_arr_get(rs, 2), *r3 = lyn_arr_get(rs, 3);
    CHECK(lyn_arr_len(rs) == 4, "graph: every component tag, also the one inside .map() in {...}");
    CHECK(r0 && strcmp(lyn_obj_get_str(r0, "component", ""), "Kit.Panel") == 0 && str_list_is(lyn_obj_get(r0, "props"), "title,level,children") &&
          lyn_obj_get_int(r0, "line", 0) == 10, "graph: a render with its props, children and line");
    CHECK(r1 && strcmp(lyn_obj_get_str(r1, "component", ""), "Kit.Panel") == 0 && str_list_is(lyn_obj_get(r1, "props"), "key,title") &&
          lyn_obj_get_int(r1, "line", 0) == 11, "graph: the nested tag in an expression");
    CHECK(r2 && strcmp(lyn_obj_get_str(r2, "component", ""), "ThemeButton") == 0, "graph: a tag without a namespace");
    CHECK(r3 && lyn_obj_get(r3, "component")->type == LYN_NULL && strcmp(lyn_obj_get_str(r3, "tag", ""), "Missing") == 0, "graph: a tag that doesn't resolve has component null");
    const LynVal *bu = lyn_arr_get(lyn_obj_get(button, "contexts"), 0), *ru = lyn_arr_get(lyn_obj_get(reset, "contexts"), 0), *lu = lyn_arr_get(lyn_obj_get(layout, "contexts"), 0);
    CHECK(bu && strcmp(lyn_obj_get_str(bu, "id", ""), "client:theme") == 0 && strcmp(lyn_obj_get_str(bu, "access", ""), "write") == 0 &&
          strcmp(lyn_obj_get_str(bu, "variable", ""), "WS-THEME") == 0, "graph: an event that changes an IS CONTEXT field writes it");
    CHECK(ru && strcmp(lyn_obj_get_str(ru, "access", ""), "write") == 0, "graph: a MOVE to the context field on the server writes it");
    CHECK(lu && strcmp(lyn_obj_get_str(lu, "access", ""), "read") == 0 && strcmp(lyn_obj_get_str(lu, "kind", ""), "client") == 0, "graph: only showing it reads it");
    const LynVal *theme = lyn_arr_get(ctxs, 0);
    CHECK(lyn_arr_len(ctxs) == 1 && strcmp(lyn_obj_get_str(theme, "id", ""), "client:theme") == 0 && strcmp(lyn_obj_get_str(theme, "default", ""), "\"light\"") == 0 &&
          str_list_is(lyn_obj_get(theme, "readers"), "ThemeButton,ThemeReset,Layout") && str_list_is(lyn_obj_get(theme, "writers"), "ThemeButton,ThemeReset"),
          "graph: the context with its default, readers and writers");
    const LynVal *pr = lyn_arr_get(probs, 0);
    CHECK(lyn_arr_len(probs) == 1 && strcmp(lyn_obj_get_str(pr, "file", ""), "src/components/Broken.lyncb") == 0 && lyn_obj_get_int(pr, "line", 0) == 4 &&
          strstr(lyn_obj_get_str(pr, "message", ""), "closes") != NULL, "graph: a file that can't be read is a problem, with its line");
    lyn_free(g);
}

static void test_demo_site(void) {
    printf("[6] Demo 1: examples/site (Tea shop) 1:1 parity...\n");
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(DEMOS "/site", &errs);
    if (!app) { char *why = lyn_json_stringify(errs); printf("  %.2000s\n", why); free(why); }
    CHECK(app != NULL, "examples/site loads cleanly");
    lyn_free(errs);
    if (!app) return;

    LynHttpResponse r;
    /* Versionless /_lyn/health + H-01 SecurityHeaders */
    LynVal *q = mk_req("GET", "/_lyn/health", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strcmp(r.body, "{\"ok\":true}") == 0, "H-04 versionless /_lyn/health");
    CHECK(strcmp(lyn_obj_get_str(r.headers, "Cross-Origin-Opener-Policy", ""), "same-origin") == 0, "H-01 COOP security header");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Home page */
    q = mk_req("GET", "/", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "<h1>Welcome</h1>") != NULL && strstr(r.body, "/site.css") != NULL, "site / renders Welcome & site.css");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Static /about (About component emits 0 bytes JS!) */
    CHECK(lyn_obj_has(app->components, "Site.Pages.About") && !lyn_obj_has(app->comp_js, "Site.Pages.About"), "site About component emits 0 bytes JS");
    q = mk_req("GET", "/about", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "About us") != NULL, "site /about renders");
    lyn_http_resp_free(&r); lyn_free(q);

    /* /products + COBOL money formatting + filter/sort */
    q = mk_req("GET", "/products", "sort=price&q=tea", NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Black tea") != NULL && strstr(r.body, "$3.90") != NULL && strstr(r.body, "$4.50") != NULL,
          "site /products formats prices with COBOL LYN-FMT-MONEY");
    CHECK(strstr(r.body, "Black tea") < strstr(r.body, "Green tea"), "site /products?sort=price orders $3.90 before $4.50");
    lyn_http_resp_free(&r); lyn_free(q);

    /* /products/tea redirects 302 -> /products/green-tea */
    q = mk_req("GET", "/products/tea", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 302 && strcmp(lyn_obj_get_str(r.headers, "Location", ""), "/products/green-tea") == 0, "site /products/tea redirects to green-tea");
    lyn_http_resp_free(&r); lyn_free(q);

    /* /products/mug renders product detail with COBOL formatted price & CartControls */
    q = mk_req("GET", "/products/mug", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Stoneware, 350 ml.") != NULL && strstr(r.body, "$12.00") != NULL,
          "site /products/mug renders Mug (Stoneware, 350 ml.) & $12.00 via native COBOL");
    lyn_http_resp_free(&r); lyn_free(q);

    /* /nowhere -> 404 NotFound */
    q = mk_req("GET", "/nowhere", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 404 && strstr(r.body, "Nothing here") != NULL, "site /nowhere returns 404 NotFound");
    lyn_http_resp_free(&r); lyn_free(q);

    /* /site.css is served as it is on disk, and is still the stylesheet of the other ports (its SHA-256) */
    q = mk_req("GET", "/site.css", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    char css_sha[65]; lyn_sha256_hex((const uint8_t *)r.body, r.body_len, css_sha);
    CHECK(r.status == 200 && strcmp(css_sha, "f6de5e24e1f0a12cf6753df91725299dd83c49c1c56cebae41f20df6451029d2") == 0, "site /site.css byte-for-byte identical to the other ports");
    lyn_http_resp_free(&r); lyn_free(q);

    /* H-20 Studio DNS rebinding & cross-site protection */
    q = mk_req("GET", "/_lyn/studio/api/overview", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "GnuCOBOL") != NULL, "Studio overview works on loopback");
    lyn_http_resp_free(&r); lyn_free(q);

    /* The Components tab: the page carries the shared graph view, and api/graph draws the app */
    q = mk_req("GET", "/_lyn/studio", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "data-tab=\"graph\"") != NULL && strstr(r.body, "window.LynGraph = { mount, layout };") != NULL &&
          strstr(r.body, "const API = '/_lyn/studio/api/';") != NULL && strstr(r.body, "__STUDIO_GRAPH_JS__") == NULL,
          "Studio has the Components tab and the graph view");
    lyn_http_resp_free(&r); lyn_free(q);
    q = mk_req("GET", "/_lyn/studio/api/graph", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "\"id\":\"Site.Pages.Products.Product\"") != NULL && strstr(r.body, "\"route\":\"/products/{sku}\"") != NULL &&
          strstr(r.body, "\"component\":\"Site.Components.DeliveryQuote\"") != NULL && strstr(r.body, "\"id\":\"client:cart\"") != NULL,
          "Studio api/graph answers the site's components, routes, renders and the cart context");
    lyn_http_resp_free(&r); lyn_free(q);
    q = mk_req("GET", "/_lyn/studio/api/graph", NULL, NULL, NULL, NULL, "203.0.113.9");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 403, "Studio api/graph is off for another computer");
    lyn_http_resp_free(&r); lyn_free(q);

    q = mk_req("GET", "/_lyn/studio/api/overview", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "Host", "evil-rebind.com");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 403, "H-20 Studio blocks DNS rebinding Host");
    lyn_http_resp_free(&r); lyn_free(q);

    q = mk_req("GET", "/_lyn/studio/api/overview", NULL, NULL, NULL, NULL, "203.0.113.9");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 403, "H-20 Studio blocks non-loopback IP");
    lyn_http_resp_free(&r); lyn_free(q);

    lyn_app_free(app);
}

/* A request with these headers ("Name", "value", ...). A Host of the list replaces 127.0.0.1:8080 */
static LynVal *visit(const char *method, const char *path, const char *cookie, const char *peer, const char *const *h) {
    LynVal *q = mk_req(method, path, NULL, NULL, NULL, cookie, peer);
    for (; h && *h; h += 2) lyn_obj_set_str(lyn_obj_get(q, "headers"), h[0], h[1]);
    if (!peer) { lyn_obj_del(q, "peer"); } /* (the "ip" says 127.0.0.1) */
    return q;
}

/* Who the developer is: a tunnel or proxy on this computer connects from 127.0.0.1 for anyone */
static void test_local_visitor(void) {
    printf("[6b] The developer at this computer: tunnels, proxies, odd spellings...\n");
    static const struct { const char *peer, *h[5]; bool local; } V[] = {
        {"127.0.0.1", {NULL}, true}, {"::1", {NULL}, true}, {"::ffff:127.0.0.1", {NULL}, true}, {"127.8.9.10", {NULL}, true},
        {"10.0.0.5", {NULL}, false}, {"", {NULL}, false}, {NULL, {NULL}, false}, {"127.1", {NULL}, false}, {"127.evil.example", {NULL}, false},
        {"::ffff:10.0.0.1", {NULL}, false}, {"::127.0.0.1", {NULL}, false}, {"::1%lo0", {NULL}, false}, {"128.0.0.1", {NULL}, false},
        /* headers only make a visitor less local */
        {"10.0.0.5", {"X-Forwarded-For", "127.0.0.1"}, false}, {NULL, {"X-Forwarded-For", "127.0.0.1"}, false},
        /* a proxy here that serves this computer's own browser */
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1"}, true}, {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1, ::1, [::1]:4711, 127.0.0.1:80"}, true},
        {"127.0.0.1", {"X-Forwarded-For", ""}, true}, {"127.0.0.1", {"X-Forwarded-For", " , \"127.0.0.1\""}, true},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1", "X-Forwarded-Host", "localhost:8080"}, true},
        /* every header that names the visitor's address */
        {"127.0.0.1", {"X-Forwarded-For", "203.0.113.7"}, false}, {"127.0.0.1", {"X-Real-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"CF-Connecting-IP", "203.0.113.7"}, false}, {"127.0.0.1", {"True-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Client-IP", "203.0.113.7"}, false}, {"127.0.0.1", {"X-Cluster-Client-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"Fly-Client-IP", "2001:db8::7"}, false}, {"127.0.0.1", {"X-Original-Forwarded-For", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1", "X-Real-IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Real-IP", "127.0.0.1", "CF-Connecting-IP", "::1"}, true},
        /* as servers that fold names spell them */
        {"127.0.0.1", {"X_Forwarded_For", "203.0.113.7"}, false}, {"127.0.0.1", {"CF.Connecting.IP", "203.0.113.7"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1", "x_FORWARDED_for", "203.0.113.7"}, false},
        /* one place in the list */
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1, 203.0.113.7"}, false}, {"127.0.0.1", {"X-Forwarded-For", "203.0.113.7, 127.0.0.1"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "unknown"}, false}, {"127.0.0.1", {"X-Forwarded-For", "_hidden"}, false}, {"127.0.0.1", {"X-Forwarded-For", "127.1"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "2130706433"}, false}, {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1:x"}, false}, {"127.0.0.1", {"X-Forwarded-For", "[::1]:"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "[::1"}, false}, {"127.0.0.1", {"X-Forwarded-For", "[::1]x"}, false}, {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1 203.0.113.7"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1:80 203.0.113.7"}, false}, {"127.0.0.1", {"X-Forwarded-For", "\"127.0.0.1"}, false}, {"127.0.0.1", {"X-Forwarded-For", "\xff\xfe"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.1.evil.example"}, false}, {"127.0.0.1", {"X-Forwarded-For", "0000000000000000000000000000000000000000000000000000000000000000001"}, false},
        /* Forwarded (RFC 7239) */
        {"127.0.0.1", {"Forwarded", "for=203.0.113.7"}, false}, {"127.0.0.1", {"Forwarded", "For = 203.0.113.7"}, false}, {"127.0.0.1", {"Forwarded", "proto=http;for=203.0.113.7"}, false},
        {"127.0.0.1", {"Forwarded", "for=127.0.0.1, for=\"[2001:db8::7]:4711\";proto=https"}, false}, {"127.0.0.1", {"Forwarded", "for=_hidden"}, false},
        {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1:, for=\"203.0.113.9:4711\";host=\"localhost\""}, false}, {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1:, for=203.0.113.9"}, false},
        {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1\"203.0.113.9"}, false}, {"127.0.0.1", {"Forwarded", "for=127.0.0.1 for=203.0.113.9"}, false}, {"127.0.0.1", {"Forwarded", "for=\",\""}, false},
        {"127.0.0.1", {"Forwarded", "by=\"x, for=203.0.113.9"}, false}, {"127.0.0.1", {"Forwarded", "proto=http;for=\"\" 203.0.113.9"}, false},
        {"127.0.0.1", {"Forwarded", "for=\"[::1]:4711\";proto=http"}, true}, {"127.0.0.1", {"Forwarded", "for = \"127.0.0.1\" ; proto=http , for=127.0.0.1 ;by=203.0.113.1"}, true},
        {"127.0.0.1", {"Forwarded", "xfor=203.0.113.7;by=\"203.0.113.1\";for=\"127.0.0.\\1\""}, true},
        /* read from its first letter to its last: a visitor's part could hide what the proxy added behind it */
        {"127.0.0.1", {"Forwarded", "for="}, false}, {"127.0.0.1", {"Forwarded", "for=127.0.0.1;by"}, false}, {"127.0.0.1", {"Forwarded", "for=127.0.0.1 x"}, false},
        {"127.0.0.1", {"Forwarded", "proto=https for=203.0.113.7"}, false}, {"127.0.0.1", {"Forwarded", "for=\"127.0.0.1\\"}, false}, {"127.0.0.1", {"Forwarded", "=127.0.0.1"}, false},
        {"127.0.0.1", {"Forwarded", "for=127.0.0.1;;, ,proto=http"}, true}, {"127.0.0.1", {"Forwarded", "for=127.0.0.1;host=abc.example-tunnel.dev"}, false},
        {"127.0.0.1", {"Forwarded", "for=127.0.0.1;host=\"localhost:8080\""}, true}, {"127.0.0.1", {"Host", "dev.test", "Forwarded", "for=127.0.0.1;Host=DEV.test:443"}, true},
        {"127.0.0.1", {"X-Forwarded-For", "127.0.0.010"}, false}, {"127.0.0.1", {"X-Forwarded-For", "::ffff:127.0.0.01"}, false},
        {"127.0.0.1", {"X-Forwarded-For", "::ffff:192.0.2.7"}, false}, {"::ffff:192.0.2.7", {NULL}, false}, {"::ffff:126.0.0.1", {NULL}, false}, {"::ffff:128.0.0.1", {NULL}, false}, {"::ffff:127.0.0.1", {NULL}, true},
        /* two lines that a server made one of */
        {"127.0.0.1", {"note X-Note", "x"}, false}, {"127.0.0.1", {"note X-Forwarded-For", "127.0.0.1"}, false}, {"127.0.0.1", {"note X-Note", " "}, true},
        /* the name the visitor used */
        {"127.0.0.1", {"X-Forwarded-Host", "abc.example-tunnel.dev"}, false}, {"127.0.0.1", {"X-Forwarded-Host", "localhost, abc.example-tunnel.dev"}, false},
        {"127.0.0.1", {"X-Forwarded-Host", "\"abc.example-tunnel.dev\""}, false}, {"127.0.0.1", {"X-Forwarded-Host", " , app.localhost, [::1]:80"}, true},
        {"127.0.0.1", {"Host", "dev.test", "X-Forwarded-Host", "DEV.test:443"}, true}, {"127.0.0.1", {"Host", "dev.test", "X-Forwarded-Host", "other.test"}, false},
        /* a proxy that doesn't say for whom, and headers that name nobody */
        {"127.0.0.1", {"Via", "1.1 proxy"}, false}, {"127.0.0.1", {"Via", " "}, true}, {"127.0.0.1", {"X-Forwarded-Proto", "https", "Referer", "203.0.113.7"}, true},
    };
    for (size_t i = 0; i < sizeof(V) / sizeof(V[0]); i++) {
        LynVal *q = visit("GET", "/", NULL, V[i].peer, V[i].h);
        char what[400];
        snprintf(what, sizeof(what), "peer %s, %s: %s, %s: %s is %s", V[i].peer ? V[i].peer : "unknown", V[i].h[0] ? V[i].h[0] : "no header", V[i].h[0] ? V[i].h[1] : "",
                 V[i].h[0] && V[i].h[2] ? V[i].h[2] : "", V[i].h[0] && V[i].h[2] ? V[i].h[3] : "", V[i].local ? "local" : "not local");
        CHECK(lyn_local_visitor(q) == V[i].local, what);
        lyn_free(q);
    }
    static const char *const HERE[] = {"localhost", "LOCALHOST:8080", "app.localhost", "127.0.0.1", "127.8.9.10:80", "[::1]", "[::1]:80", "localhost:65535", "::1", NULL};
    static const char *const NOT[] = {"", ":80", "[]", "[::1", "evil.example", "localhost.evil.example", "evillocalhost", ".localhost", "127.evil.example", "127.0.0.1.evil.example", "192.168.1.5", "0.0.0.0", "localhost:80x", "localhost:123456", "localhost:", "localhost:80@evil.example", "[::1].evil.example", "[localhost]", "evil@x.localhost", "a b.localhost", "127.0.0.010", NULL};
    for (int i = 0; HERE[i]; i++) CHECK(lyn_is_local_host(HERE[i]), HERE[i]);
    for (int i = 0; NOT[i]; i++) CHECK(!lyn_is_local_host(NOT[i]), NOT[i]);
    /* The name that LYN_STUDIO_HOSTS and LYN_ADMIN_HOSTS are compared with */
    static const char *const NAMES[][2] = {{"Dev.TEST:80", "dev.test"}, {" dev.test. ", "dev.test"}, {"[::1]:80", "::1"}, {"::1", "::1"}, {"localhost:80@evil.example", "localhost:80@evil.example"},
                                           {"[::1].evil.example", "[::1].evil.example"}, {"", ""}, {NULL, ""}};
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++) {
        char name[64];
        lyn_host_name(NAMES[i][0], name, sizeof(name));
        CHECK(strcmp(name, NAMES[i][1]) == 0, name);
        lyn_host_name(NAMES[i][0], name, 5);
        CHECK(strcmp(name, strlen(NAMES[i][1]) < 5 ? NAMES[i][1] : "") == 0, "a name with no room for it is none");
    }
    CHECK(!lyn_is_local_host(NULL) && !lyn_is_loopback(NULL) && lyn_is_loopback(" 127.0.0.1\t"), "no name, no address, and spaces around one");

    /* The refusal names the first header in a fixed order, 100 characters of it, printable ASCII */
    char why[200] = "", long_one[300], tiny[10];
    LynVal *q = visit("GET", "/", NULL, "127.0.0.1", (const char *const[]){"Forwarded", "for=198.51.100.1", "X-Real-IP", "198.51.100.2", "x_forwarded_for", "198.51.100.3", NULL});
    CHECK(lyn_remote_header(q, why, sizeof(why)) && strcmp(why, "X-Forwarded-For: 198.51.100.3") == 0, why);
    CHECK(lyn_remote_header(q, tiny, sizeof(tiny)) && strcmp(tiny, "X-Forwar") != 0 && strlen(tiny) == 9, "no more than there is room for");
    lyn_free(q);
    memset(long_one, '9', 299); long_one[299] = '\0'; long_one[0] = '\xff';
    q = visit("GET", "/", NULL, "127.0.0.1", (const char *const[]){"X-Real-IP", long_one, NULL});
    CHECK(lyn_remote_header(q, why, sizeof(why)) && strlen(why) == 111 && strncmp(why, "X-Real-Ip: ?999", 15) == 0, why);
    lyn_free(q);

    struct sockaddr_in sa;
    char ip[INET_ADDRSTRLEN] = "";
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(lyn_server_peer(&sa, sizeof(sa), ip, sizeof(ip)) && strcmp(ip, "127.0.0.1") == 0, "the address that connected");
    CHECK(!lyn_server_peer(&sa, 0, ip, sizeof(ip)), "a connection that is over gives none: what is left in memory doesn't count");
    sa.sin_family = 0;
    CHECK(!lyn_server_peer(&sa, sizeof(sa), ip, sizeof(ip)), "nor another kind of address");
}

static int answer_to(LynApp *app, LynVal *q, char **cookie, char *body, size_t cap) {
    LynHttpResponse r;
    lyn_http_handle(app, q, &r);
    int status = r.status;
    if (cookie) *cookie = extract_session_cookie(&r);
    if (body) snprintf(body, cap, "%s", r.body ? r.body : "");
    lyn_http_resp_free(&r);
    lyn_free(q);
    return status;
}

/* Who the session's user is for a request; "" for nobody */
static const char *user_of(LynApp *app, const char *cookie, const char *peer, const char *const *h) {
    static char name[64];
    LynVal *q = visit("GET", "/", cookie, peer, h);
    LynReqCtx rc;
    lyn_cobol_lock();
    lyn_req_init(&rc, app, q);
    snprintf(name, sizeof(name), "%s", rc.user ? lyn_obj_get_str(rc.user, "name", "?") : "");
    lyn_req_free(&rc);
    lyn_cobol_unlock();
    lyn_free(q);
    return name;
}

/* A click on the account "admin" */
static LynVal *dev_login(const char *const *h) {
    LynVal *q = mk_req("POST", "/_lyn/admin/api/dev-login", NULL, "{\"id\":\"admin\"}", "application/json", NULL, "127.0.0.1");
    for (; h && *h; h += 2) lyn_obj_set_str(lyn_obj_get(q, "headers"), h[0], h[1]);
    return q;
}

/* A session as another version or the app itself would make it; quick: with the mark of 0.2.1 */
static char *session_with(LynApp *app, const char *user_json, bool login, bool quick) {
    LynVal *q = visit("GET", "/", NULL, "127.0.0.1", NULL), *u = lyn_json_parse(user_json, NULL, 0);
    LynReqCtx rc;
    lyn_req_init(&rc, app, q);
    if (login) lyn_req_login(&rc, u); else lyn_session_set(&rc.session, "_user", lyn_clone(u));
    if (quick) lyn_session_set(&rc.session, "_quick", lyn_bool(true));
    char *set = lyn_session_cookie_header(&rc.session), *semi = strchr(set, ';');
    if (semi) *semi = '\0';
    lyn_req_free(&rc);
    lyn_free(u); lyn_free(q);
    return set;
}

static void test_quick_sign_in(void) {
    printf("[6c] The console's quick sign-in, and its sessions...\n");
    LynApp *app = lyn_app_load(DEMOS "/kanban", NULL);
    CHECK(app != NULL, "examples/kanban loads");
    if (!app) return;
    lyn_db_exec(app->db, "CREATE TABLE people (id TEXT PRIMARY KEY, name TEXT, role TEXT)", NULL);
    lyn_db_exec(app->db, "INSERT INTO people VALUES ('admin', 'Root', 'admin'), ('7', 'Ann', 'member')", NULL);
    if (!lyn_obj_get(app->config, "auth")) lyn_obj_set(app->config, "auth", lyn_obj());
    lyn_obj_set_str(lyn_obj_get(app->config, "auth"), "table", "people");
    static const char *const X[] = {"X-Lyn-Admin", "1", NULL}, *const TUNNEL[] = {"X-Lyn-Admin", "1", "CF-Connecting-IP", "203.0.113.7", NULL};
    static const char *const NAME[] = {"Host", "dev.test", NULL}, *const PROXY[] = {"X-Forwarded-For", "127.0.0.1", "Host", "app.localhost:8080", NULL};
    char *cookie = NULL, *none = NULL, body[1200];
#define QUICK(headers, out) answer_to(app, dev_login(headers), out, body, sizeof(body))
#define SIGNED_IN(headers, from) strcmp(user_of(app, cookie, from, headers), "Root") == 0
    CHECK(QUICK(X, &cookie) == 200 && *cookie, body);
    CHECK(QUICK(TUNNEL, &none) == 403 && !*none, body);
    free(none);
    CHECK(answer_to(app, visit("GET", "/_lyn/admin", NULL, "127.0.0.1", TUNNEL), NULL, body, sizeof(body)) == 403 && strstr(body, "Cf-Connecting-Ip: 203.0.113.7"), body);

    /* Its session works here, and nowhere else */
    CHECK(SIGNED_IN(NULL, "127.0.0.1") && SIGNED_IN(PROXY, "127.0.0.1"), "the quick session at this computer");
    CHECK(!*user_of(app, cookie, "10.0.0.5", NULL) && !*user_of(app, cookie, "127.0.0.1", TUNNEL) && !*user_of(app, cookie, "127.0.0.1", NAME), "is nobody's from elsewhere");
    CHECK(SIGNED_IN(NULL, "127.0.0.1"), "which doesn't end it");

    /* It ends when something else decides who gets in, also when that is too short to sign in with */
    static const char *const SET[] = {"LYN_ADMIN_PASSWORD", "LYN_ADMIN_PASSWORD_HASH", "LYN_ADMIN_TOKEN", NULL};
    for (int i = 0; SET[i]; i++) {
        setenv(SET[i], "x", 1);
        CHECK(!*user_of(app, cookie, "127.0.0.1", NULL), SET[i]);
        CHECK(QUICK(X, &none) == 403 && !*none, body);
        free(none);
        unsetenv(SET[i]);
        CHECK(!*user_of(app, cookie, "127.0.0.1", NULL), "the session doesn't come back");
        free(cookie);
        QUICK(X, &cookie);
        CHECK(SIGNED_IN(NULL, "127.0.0.1"), "a new one");
    }
    lyn_obj_set(app->config, "admin", lyn_json_parse("{\"ability\":\"admin\"}", NULL, 0));
    CHECK(!*user_of(app, cookie, "127.0.0.1", NULL) && QUICK(X, NULL) == 403, "an ability decides too");
    lyn_obj_set(app->config, "admin", lyn_obj());
    free(cookie);
    QUICK(X, &cookie);
    app->env.is_prod = true;
    CHECK(!*user_of(app, cookie, "127.0.0.1", NULL), "nor does it count in production");
    app->env.is_prod = false;
    free(cookie);

    /* Version 0.2.1 marked its quick sessions with true, 0.2.0 not at all, and both made up the account */
    lyn_obj_set_str(lyn_obj_get(app->config, "auth"), "table", "");
    const char *MADE_UP = "{\"id\":\"admin\",\"name\":\"Dev Admin\",\"role\":\"admin\"}";
    for (int marked = 0; marked < 2; marked++) {
        cookie = session_with(app, MADE_UP, false, marked);
        CHECK(answer_to(app, visit("GET", "/", cookie, "127.0.0.1", NULL), &none, NULL, 0) == 200 && *none && !*user_of(app, none, "127.0.0.1", NULL), "an older quick session ends, with a new cookie");
        CHECK(!*user_of(app, cookie, "127.0.0.1", NULL), "the old cookie is worth nothing");
        free(none); free(cookie);
    }
    cookie = session_with(app, "{\"id\":\"7\",\"name\":\"Ann\",\"role\":\"admin\"}", false, false);
    CHECK(strcmp(user_of(app, cookie, "203.0.113.7", NULL), "Ann") == 0, "an older session of the app stays");
    free(cookie);
    cookie = session_with(app, MADE_UP, true, false);
    CHECK(strcmp(user_of(app, cookie, "203.0.113.7", TUNNEL), "Dev Admin") == 0, "the app's own account of that name signs in from anywhere");
    free(cookie);
#undef QUICK
#undef SIGNED_IN
    lyn_app_free(app);
}

static void test_demo_kanban(void) {
    printf("[7] Demo 2: examples/kanban (SprintFlow) 1:1 parity + RPC + RBAC + Admin...\n");
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(DEMOS "/kanban", &errs);
    if (!app) { char *why = lyn_json_stringify(errs); printf("  %.2000s\n", why); free(why); }
    CHECK(app != NULL, "examples/kanban loads & seeds cleanly");
    lyn_free(errs);
    if (!app) return;

    LynHttpResponse r;
    /* /api/health verifies 3 projects, 26 tasks, 6 users */
    LynVal *q = mk_req("GET", "/api/health", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    LynVal *h = lyn_json_parse(r.body, NULL, 0);
    CHECK(r.status == 200 && lyn_obj_get_int(h, "projects", 0) == 3 && lyn_obj_get_int(h, "tasks", 0) == 26 && lyn_obj_get_int(h, "users", 0) == 6,
          "kanban /api/health reports 3 projects, 26 tasks, 6 users");
    lyn_free(h); lyn_http_resp_free(&r); lyn_free(q);

    /* /api/projects/metrics */
    q = mk_req("GET", "/api/projects/metrics", "project=SFL", NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "\"projectCode\":\"SFL\"") != NULL && strstr(r.body, "\"totalTasks\":16") != NULL,
          "kanban SFL metrics reports 16 tasks");
    lyn_http_resp_free(&r); lyn_free(q);

    /* RPC hardening: missing X-Lyn-Rpc header blocked */
    q = mk_req("POST", "/_lyn/rpc", NULL, "{\"fn\":\"signInUser\",\"args\":[\"maya@sprintflow.io\",\"demo1234\"]}", "application/json", NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 403, "RPC blocks missing X-Lyn-Rpc: 1 header");
    lyn_http_resp_free(&r); lyn_free(q);

    /* RPC signInUser as admin Maya Lin */
    q = mk_req("POST", "/_lyn/rpc", NULL, "{\"fn\":\"signInUser\",\"args\":[\"maya@sprintflow.io\",\"demo1234\"]}", "application/json", NULL, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Rpc", "1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Maya Lin") != NULL, "kanban RPC signInUser succeeds for Maya Lin");
    char *admin_cookie = extract_session_cookie(&r);
    lyn_http_resp_free(&r); lyn_free(q);

    /* Board SSR as admin shows permission-gated Auto-Balance button */
    q = mk_req("GET", "/", NULL, NULL, NULL, admin_cookie, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "SprintFlow Core") != NULL && strstr(r.body, "SFL-108") != NULL && strstr(r.body, "Auto-Balance Sprint") != NULL,
          "kanban / renders SprintFlow Core, SFL-108 & admin Auto-Balance button");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Switch to member Lucas Meyer (id 4) -> RBAC DOM stripping removes Auto-Balance Sprint button! */
    q = mk_req("POST", "/_lyn/rpc", NULL, "{\"fn\":\"switchUser\",\"args\":[4]}", "application/json", admin_cookie, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Rpc", "1");
    lyn_http_handle(app, q, &r);
    char *member_cookie = extract_session_cookie(&r);
    lyn_http_resp_free(&r); lyn_free(q);

    q = mk_req("GET", "/", NULL, NULL, NULL, member_cookie, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Auto-Balance Sprint") == NULL,
          "H-13 RBAC strips permission=\"board.manage_columns\" button from DOM for member role!");
    lyn_http_resp_free(&r); lyn_free(q);

    /* All kanban pages & Admin API */
    const char *kpages[] = {"/sprints", "/team", "/insights", "/jobs", "/login", "/_lyn/admin", NULL};
    for (int i = 0; kpages[i]; i++) {
        q = mk_req("GET", kpages[i], NULL, NULL, NULL, admin_cookie, "127.0.0.1");
        lyn_http_handle(app, q, &r);
        CHECK(r.status == 200, kpages[i]);
        lyn_http_resp_free(&r); lyn_free(q);
    }
    /* The app has accounts: the console asks for an administrator's sign-in, here the quick one of development */
    q = mk_req("GET", "/_lyn/admin/api/schema", NULL, NULL, NULL, admin_cookie, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Admin", "1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 401, "kanban Admin schema waits for the console's sign-in");
    lyn_http_resp_free(&r); lyn_free(q);
    q = mk_req("POST", "/_lyn/admin/api/dev-login", NULL, "{\"id\":1}", "application/json", NULL, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Admin", "1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Maya Lin") != NULL, "kanban Admin quick sign-in as Maya Lin");
    char *console_cookie = extract_session_cookie(&r);
    lyn_http_resp_free(&r); lyn_free(q);
    q = mk_req("GET", "/_lyn/admin/api/schema", NULL, NULL, NULL, console_cookie, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Admin", "1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "\"title\":\"Workspace Health\"") != NULL && strstr(r.body, "\"title\":\"Team Directory\"") != NULL &&
          strstr(r.body, "\"loggedIn\":true") != NULL, "kanban Admin schema lists the @Admin programs");
    lyn_http_resp_free(&r); lyn_free(q);
    free(console_cookie);

    free(admin_cookie); free(member_cookie);
    lyn_app_free(app);
}

static void test_demo_roster(void) {
    printf("[8] Demo 3: examples/roster (ShiftGrid) 1:1 parity + GnuCOBOL COMP-3 Payroll...\n");
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(DEMOS "/roster", &errs);
    if (!app) { char *why = lyn_json_stringify(errs); printf("  %.2000s\n", why); free(why); }
    CHECK(app != NULL, "examples/roster loads & seeds cleanly");
    lyn_free(errs);
    if (!app) return;

    LynHttpResponse r;
    LynVal *q = mk_req("GET", "/api/health", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    LynVal *h = lyn_json_parse(r.body, NULL, 0);
    CHECK(r.status == 200 && lyn_obj_get_int(h, "employees", 0) == 12 && lyn_obj_get_int(h, "shifts", 0) == 46,
          "roster /api/health reports 12 employees & 46 shifts");
    lyn_free(h); lyn_http_resp_free(&r); lyn_free(q);

    /* Forecast calculated via real GnuCOBOL COMP-3 LYN-PAYROLL-CALC */
    q = mk_req("GET", "/api/roster/forecast", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    LynVal *fc = lyn_json_parse(r.body, NULL, 0);
    CHECK(r.status == 200 && lyn_obj_get_double(fc, "projectedCost", 0) > 10000.0 &&
          lyn_obj_get_double(fc, "overtimeHours", 0) > 0.0 && lyn_obj_get_int(fc, "openCount", 0) == 5,
          "roster /api/roster/forecast computes COBOL COMP-3 payroll + overtime + 5 open shifts");
    lyn_free(fc); lyn_http_resp_free(&r); lyn_free(q);

    /* Holidays PH */
    q = mk_req("GET", "/api/holidays", "country=PH&year=2026", NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Rizal Day") != NULL, "roster /api/holidays?country=PH returns Rizal Day");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Export Payroll CSV via RPC + job + download: for a manager or lead, and only for who asked */
    q = mk_rpc("runPayrollExport", "[]", NULL);
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 401, "roster runPayrollExport refuses a guest");
    lyn_http_resp_free(&r); lyn_free(q);
    char *manager = sign_in(app, "signInEmployee", "elena@shiftgrid.io", "demo1234");
    char *lead = sign_in(app, "signInEmployee", "marcus@shiftgrid.io", "demo1234");
    char *staff = sign_in(app, "signInEmployee", "priya@shiftgrid.io", "demo1234");
    q = mk_rpc("runPayrollExport", "[]", staff);
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 403, "roster runPayrollExport refuses staff");
    lyn_http_resp_free(&r); lyn_free(q);
    q = mk_rpc("runPayrollExport", "[]", manager);
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "/api/payroll/") != NULL, "roster RPC runPayrollExport succeeds");
    LynVal *pr = lyn_json_parse(r.body, NULL, 0);
    char *dl_copy = lyn_strdup(lyn_obj_get_str(lyn_obj_get(pr, "result"), "downloadUrl", ""));
    lyn_free(pr); lyn_http_resp_free(&r); lyn_free(q);
    CHECK(lyn_work_one_job(app), "the worker runs the export");

    q = mk_req("GET", dl_copy, NULL, NULL, NULL, manager, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Elena Vance") != NULL && strstr(r.body, "Marcus Reyes") != NULL,
          "roster payroll CSV downloads with COBOL-computed rows");
    lyn_http_resp_free(&r); lyn_free(q);
    const struct { const char *cookie; int status; const char *msg; } others[] = {
        {NULL, 302, "roster payroll CSV: a guest goes to sign in"}, {staff, 403, "roster payroll CSV refuses staff"}, {lead, 404, "roster payroll CSV of somebody else isn't found"}};
    for (int i = 0; i < 3; i++) {
        q = mk_req("GET", dl_copy, NULL, NULL, NULL, others[i].cookie, "127.0.0.1");
        lyn_http_handle(app, q, &r);
        CHECK(r.status == others[i].status || (i == 0 && r.status == 401), others[i].msg);
        CHECK(!r.body || strstr(r.body, "Elena Vance") == NULL, "roster payroll CSV: no rows for others");
        lyn_http_resp_free(&r); lyn_free(q);
    }
    free(dl_copy); free(manager); free(lead); free(staff);

    const char *rpages[] = {"/", "/requests", "/staff", "/analytics", "/jobs", "/login", NULL};
    for (int i = 0; rpages[i]; i++) {
        q = mk_req("GET", rpages[i], NULL, NULL, NULL, NULL, "127.0.0.1");
        lyn_http_handle(app, q, &r);
        CHECK(r.status == 200, rpages[i]);
        lyn_http_resp_free(&r); lyn_free(q);
    }

    lyn_app_free(app);
}

static void test_demo_coop(void) {
    printf("[9] Demo 4: examples/coop (BayaniCoop) 1:1 parity + GnuCOBOL COMP-3 Loans...\n");
    LynVal *errs = NULL;
    LynApp *app = lyn_app_load(DEMOS "/coop", &errs);
    if (!app) { char *why = lyn_json_stringify(errs); printf("  %.2000s\n", why); free(why); }
    CHECK(app != NULL, "examples/coop loads & seeds cleanly");
    lyn_free(errs);
    if (!app) return;

    LynHttpResponse r;
    /* Unauthenticated / redirects 302 -> /login */
    LynVal *q = mk_req("GET", "/", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 302 && strcmp(lyn_obj_get_str(r.headers, "Location", ""), "/login") == 0, "coop unauth / redirects to /login");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Public /api/v1 endpoints */
    q = mk_req("GET", "/api/v1/summary", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    LynVal *sum = lyn_json_parse(r.body, NULL, 0);
    CHECK(r.status == 200 && lyn_obj_get_int(sum, "totalMembers", 0) == 7 &&
          lyn_obj_get_int(sum, "activeMembers", 0) == 6 && lyn_obj_get_int(sum, "storeProducts", 0) == 8,
          "coop /api/v1/summary reports 7 members (6 active) & 8 store products");
    lyn_free(sum); lyn_http_resp_free(&r); lyn_free(q);

    /* Real GnuCOBOL COMP-3 loan quote API */
    q = mk_req("GET", "/api/v1/loan-quote", "configId=2&principal=15000&termMonths=6", NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    LynVal *lq = lyn_json_parse(r.body, NULL, 0);
    CHECK(r.status == 200 && fabs(lyn_obj_get_double(lq, "monthlyPayment", 0) - 2575.0) < 0.01 &&
          strstr(lyn_obj_get_str(lq, "engine", ""), "GnuCOBOL") != NULL,
          "coop /api/v1/loan-quote computes exact 2575.00 via GnuCOBOL COMP-3");
    lyn_free(lq); lyn_http_resp_free(&r); lyn_free(q);

    /* CSV ledger export: one's own, so not for a guest */
    q = mk_req("GET", "/export/ledger.csv", NULL, NULL, NULL, NULL, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK((r.status == 401 || r.status == 302) && (!r.body || strstr(r.body, "COOP-2026-") == NULL), "coop /export/ledger.csv isn't for a guest");
    lyn_http_resp_free(&r); lyn_free(q);

    /* Sign in as Chair Elena Santos (elena@coop.local / coop1234) */
    q = mk_req("POST", "/_lyn/rpc", NULL, "{\"fn\":\"signInMember\",\"args\":[\"elena@coop.local\",\"coop1234\"]}", "application/json", NULL, "127.0.0.1");
    lyn_obj_set_str(lyn_obj_get(q, "headers"), "X-Lyn-Rpc", "1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "Elena Santos") != NULL, "coop RPC signInMember succeeds for Elena Santos");
    char *cookie = extract_session_cookie(&r);
    lyn_http_resp_free(&r); lyn_free(q);

    /* Every authenticated BayaniCoop page returns 200 with BayaniCoop Shell! */
    const char *cpages[] = {"/", "/balances", "/savings", "/loans", "/appliances", "/store", "/raffles", "/approvals", "/employees", "/board", "/petty-cash", NULL};
    for (int i = 0; cpages[i]; i++) {
        q = mk_req("GET", cpages[i], NULL, NULL, NULL, cookie, "127.0.0.1");
        lyn_http_handle(app, q, &r);
        CHECK(r.status == 200 && strstr(r.body, "BayaniCoop") != NULL && strstr(r.body, "Elena Santos") != NULL, cpages[i]);
        lyn_http_resp_free(&r); lyn_free(q);
    }

    q = mk_req("GET", "/export/ledger.csv", NULL, NULL, NULL, cookie, "127.0.0.1");
    lyn_http_handle(app, q, &r);
    CHECK(r.status == 200 && strstr(r.body, "COOP-2026-001") != NULL && strstr(r.body, "COOP-2026-002") == NULL, "coop /export/ledger.csv exports the member's own ledger");
    lyn_http_resp_free(&r); lyn_free(q);

    free(cookie);
    lyn_app_free(app);
}

int main(void) {
    cob_init(0, NULL);
    lyn_mkdir_p("build/tmp");
    if (system("rm -rf " DEMOS " && cp -R examples " DEMOS " && rm -rf " DEMOS "/*/data " DEMOS "/*/storage " DEMOS "/*/.lyn-cache " DEMOS "/*/database/*.sqlite*") != 0) { fprintf(stderr, "can't copy the demos\n"); return 1; }

    test_cobol_subprograms();
    test_json_and_crypto();
    test_db_auth_rbac();
    test_batteries();
    test_compiler_and_lsp();
    test_line_maps();
    test_component_graph();
    test_demo_site();
    test_local_visitor();
    test_quick_sign_in();
    test_demo_kanban();
    test_demo_roster();
    test_demo_coop();

    printf("\n========================================\n");
    printf("Lyn COBOL Test Suite: %d passed, %d failed\n", g_pass, g_fail);
    printf("========================================\n");
    return g_fail == 0 ? 0 : 1;
}
