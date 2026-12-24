#ifndef LYN_BATTERIES_H
#define LYN_BATTERIES_H

#include "lyn_val.h"
#include "lyn_db.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- CSV ---------------- */
/* Rows (array of objects) as CSV with a header line. Every cell is quoted where needed, and text a spreadsheet
 * would run as a formula (= + - @ tab CR in front) gets a ' before it; numbers stay numbers. Free it. */
char *lyn_csv_from_rows(const LynVal *rows);

/* ---------------- Validator ---------------- */
/* rules is obj: { field: "required|min:3|max:50|email|numeric|integer|in:a,b|url" }
 * min and max: of a number its size, of text its length. A rule that doesn't exist is an error.
 * returns obj: { valid: bool, errors: { field: [msg...] } } */
LynVal *lyn_validate(const LynVal *data, const LynVal *rules);

/* ---------------- RateLimiter & Trusted Proxies (H-07) ---------------- */
typedef struct {
    LynVal         *buckets; /* key -> [timestamps...] */
    int64_t         swept;
    pthread_mutex_t mu;
} LynRateLimiter;

void  lyn_rl_init(LynRateLimiter *rl);
void  lyn_rl_free(LynRateLimiter *rl);
bool  lyn_rl_allow(LynRateLimiter *rl, const char *key, int max_hits, int window_sec, int *retry_after_out);
/* How often in the last window_sec seconds, without counting this time; and forget a key. A key that begins with
 * "keep|" stays for 30 days when others are cleared away. */
int   lyn_rl_hits(LynRateLimiter *rl, const char *key, int window_sec);
void  lyn_rl_clear(LynRateLimiter *rl, const char *key);
/* The visitor's address: who connected, or, when that is one of the trusted proxies, whom X-Forwarded-For says it connected
 * for. "*" trusts whoever connected, and nobody that the header names. */
char *lyn_resolve_client_ip(const char *remote_addr, const char *xff_hdr, const char *trusted_proxies_csv);
/* What to count an address by: an IPv6 visitor has a network of 2^64 of them ("2001:db8:1:2::/64"), an IPv4 one has one */
void  lyn_address_key(const char *ip, char out[64]);

/* ---------------- Cache (Memory / File / Redis RESP2) ---------------- */
typedef enum { LYN_CACHE_MEM = 0, LYN_CACHE_FILE, LYN_CACHE_REDIS } LynCacheKind;

typedef struct {
    LynCacheKind    kind;
    char           *path_or_host;
    int             port;
    LynVal         *mem; /* key -> {v, exp} */
    pthread_mutex_t mu;
} LynCache;

void    lyn_cache_init_mem(LynCache *c);
void    lyn_cache_init_file(LynCache *c, const char *dir);
void    lyn_cache_init_redis(LynCache *c, const char *host, int port);
void    lyn_cache_free(LynCache *c);
bool    lyn_cache_set(LynCache *c, const char *key, const LynVal *val, int ttl_sec);
LynVal *lyn_cache_get(LynCache *c, const char *key);
bool    lyn_cache_del(LynCache *c, const char *key);
bool    lyn_cache_flush(LynCache *c);
const char *lyn_cache_store_name(const LynCache *c);
/* Names, sizes and ends of what is cached, never the values; NULL when Redis doesn't answer */
LynVal *lyn_cache_list(LynCache *c, size_t limit);

/* ---------------- Storage (LocalDisk symlink containment H-10 + MIME H-11 + Signed URL + S3 SigV4) ---------------- */
typedef struct {
    char *root_dir;
    char *signing_secret;
} LynDisk;

void        lyn_disk_init(LynDisk *d, const char *root_dir, const char *secret);
void        lyn_disk_free(LynDisk *d);
bool        lyn_disk_resolve_safe(const LynDisk *d, const char *rel_path, char *out_abs, size_t cap);
bool        lyn_disk_put(const LynDisk *d, const char *rel_path, const void *data, size_t len);
char       *lyn_disk_get(const LynDisk *d, const char *rel_path, size_t *out_len);
bool        lyn_disk_exists(const LynDisk *d, const char *rel_path);
bool        lyn_disk_delete(const LynDisk *d, const char *rel_path);
const char *lyn_sniff_mime(const uint8_t *data, size_t len, const char *filename);
bool        lyn_mime_is_safe_upload(const char *mime);
char       *lyn_disk_signed_url(const LynDisk *d, const char *rel_path, int ttl_sec);
bool        lyn_disk_verify_signed_url(const LynDisk *d, const char *rel_path, int64_t exp_ts, const char *sig);
char       *lyn_s3_sigv4_auth(const char *access_key, const char *secret_key,
                              const char *region, const char *method,
                              const char *host, const char *canonical_uri,
                              const char *payload_sha256, const char *amz_date);

/* ---------------- Mailer (Log 0600, Fake, SMTP CR/LF + dot-stuffing H-31) ---------------- */
typedef enum { LYN_MAIL_FAKE = 0, LYN_MAIL_LOG, LYN_MAIL_SMTP, LYN_MAIL_NONE } LynMailDriver;

/* A message that was handed to its transport, for Studio's Sent Mail */
typedef struct {
    const char *from, *to, *subject, *body;
    bool        is_html;
    const char *raw;       /* with its headers */
    const char *transport; /* smtp, log, none */
    const char *status;    /* sent, logged, failed */
} LynMailNote;

typedef struct {
    LynMailDriver   driver;
    char           *log_path;
    char           *smtp_host;
    int             smtp_port;
    LynVal         *sent; /* what the fake one got */
    void          (*note)(void *ctx, const LynMailNote *n); /* NULL, or called after each message; not by the fake one */
    void           *note_ctx;
    pthread_mutex_t mu;
} LynMailer;

void  lyn_mailer_init_fake(LynMailer *m);
void  lyn_mailer_init_none(LynMailer *m);   /* sends nothing and says so */
void  lyn_mailer_init_log(LynMailer *m, const char *log_path);
/* A relay on this computer or network: no TLS, no sign-in */
void  lyn_mailer_init_smtp(LynMailer *m, const char *host, int port);
void  lyn_mailer_free(LynMailer *m);
char *lyn_smtp_format_message(const char *from, const char *to, const char *subject,
                              const char *body, bool is_html, char *err_buf, size_t err_cap);
bool  lyn_mailer_send(LynMailer *m, const char *from, const char *to,
                      const char *subject, const char *body, bool is_html);
LynVal *lyn_mailer_sent(LynMailer *m);

/* ---------------- Live Channels (Deny-by-default H-19, ETag 304, SSE) ---------------- */
/* An open stream, in the list from lyn_live_follow to lyn_live_unfollow */
typedef struct LynLiveStream {
    const char           *channels; /* comma separated */
    struct LynLiveStream *next;
} LynLiveStream;

typedef struct {
    LynVal         *events;          /* array of {cursor, channel, payload, ts} */
    LynVal         *allowed_channels;/* channel_prefix -> required_role_or_public */
    int64_t         cursor;
    LynVal         *gone;            /* channel -> its last event of those that aren't kept any more */
    int64_t         lost;            /* the number of the newest event that isn't kept any more; the start of the process */
    char         *(*job_owner)(void *queue, int64_t job_id); /* set by the queue: the account that queued a job, or NULL; free it */
    void           *queue;
    LynLiveStream  *streams;
    pthread_mutex_t mu;
} LynLive;

void    lyn_live_init(LynLive *l);
void    lyn_live_free(LynLive *l);
void    lyn_live_allow_channel(LynLive *l, const char *channel_or_prefix, const char *policy);
bool    lyn_live_authorize(LynLive *l, const char *channel, const char *user_id, const char *user_role);
int64_t lyn_live_emit(LynLive *l, const char *channel, const LynVal *payload);
/* The number of the last event; 0 before the first */
int64_t lyn_live_last(LynLive *l);
LynVal *lyn_live_since(LynLive *l, const char *channel, int64_t since_cursor, int64_t *latest_cursor_out);
void    lyn_live_prune(LynLive *l, size_t keep_max);
char   *lyn_live_etag(int64_t cursor);
void    lyn_live_follow(LynLive *l, LynLiveStream *s);
void    lyn_live_unfollow(LynLive *l, LynLiveStream *s);
/* Can a page follow this channel: is there a rule for it? */
bool    lyn_live_has_rule(LynLive *l, const char *channel);
/* {channels: [{name, pattern, subscribers}], events: [{id, channel, event, payload, createdAt}]} for Studio, latest event
 * first, at most so many */
LynVal *lyn_live_overview(LynLive *l, size_t max_channels, size_t max_events);

/* ---------------- Queue (lyn_queue.c): priority, delay, unique key, leases, attempts, owner ---------------- */
#define LYN_QUEUE_LEASE 300 /* seconds without a sign of life after which another worker takes the job over */

typedef struct {
    LynDb          *db;       /* NULL: in memory, for tests */
    LynVal         *mem_jobs;
    int64_t         next_id;
    LynLive        *live;     /* progress goes to the channel job:<id> */
    LynVal         *unsaved;         /* how jobs ended that the database couldn't be told: [{id, lease, ok, result, error, visitors}] */
    pthread_mutex_t mu;
} LynQueue;

void    lyn_queue_ensure_schema(LynDb *db);
void    lyn_queue_init(LynQueue *q, LynDb *db, LynLive *live);
void    lyn_queue_free(LynQueue *q);
/* The number of the job; with a unique_key that a waiting or running job has, the number of that one */
int64_t lyn_queue_push(LynQueue *q, const char *job_type, const LynVal *payload,
                       int priority, int delay_sec, const char *unique_key,
                       const char *owner_id, int max_attempts);
/* Claims the next job for lease_seconds, or NULL. Its "lease" proves in the calls below that the caller still
 * has it; they give false when the lease ran out and another worker took over, and then change nothing. */
LynVal *lyn_queue_pop(LynQueue *q, int lease_seconds);
bool    lyn_queue_progress(LynQueue *q, int64_t job_id, const char *lease, int pct, const char *message);
bool    lyn_queue_complete(LynQueue *q, int64_t job_id, const char *lease, const LynVal *result);
/* complete and fail keep what the database can't take now; this writes it, as long as the job is still this worker's. Before a job is
 * taken, and at the end. false: something is left */
bool    lyn_queue_catch_up(LynQueue *q);
/* for_visitors: the program wrote the text for them (LYN-RPC-THROW); else pages read "The job failed" */
bool    lyn_queue_fail(LynQueue *q, int64_t job_id, const char *lease, const char *error, bool for_visitors);
LynVal *lyn_queue_get_job(LynQueue *q, int64_t job_id, const char *requester_id, bool is_admin);
LynVal *lyn_queue_stats(LynQueue *q);
LynVal *lyn_queue_list(LynQueue *q, int limit);
/* Jobs that failed for good: they run again, or are removed. job_id 0 means all of them. How many it were. */
int64_t lyn_queue_retry(LynQueue *q, int64_t job_id);
int64_t lyn_queue_forget(LynQueue *q, int64_t job_id);

/* ---------------- Cron Schedule (5-field + Overlap Lock) ---------------- */
#include "lyn_cron.h"

typedef struct {
    char   *name;
    char   *cron_expr;
    bool    running;
    int64_t last_run_ts;
} LynCronTask;

/* When a task last began, in memory that `serve` shares with the workers it starts one after another: a task that ended
 * its worker, or one that ran just before a file changed, isn't due again in the same minute */
enum { LYN_BEGUN = 256 };
typedef struct { uint64_t task; int64_t at; } LynBegun;

/* What a worker of `serve` was doing when it ended, in memory that its parent reads afterwards */
typedef struct {
    atomic_bool asked;    /* it had taken a visitor's request */
    atomic_bool working;  /* a job or a scheduled program was running (requests wait for it: only one of them runs) */
    atomic_bool worked;   /* one has come to its end */
} LynLife;

typedef struct {
    LynCronTask    *tasks;
    LynBegun       *begun; /* LYN_BEGUN of them, or NULL */
    size_t          count;
    size_t          cap;
    pthread_mutex_t mu;
} LynSchedule;

void    lyn_schedule_init(LynSchedule *s);
void    lyn_schedule_free(LynSchedule *s);
void    lyn_schedule_add(LynSchedule *s, const char *name, const char *cron_expr);
char   *lyn_schedule_due(LynSchedule *s, int64_t now, size_t *index);
/* For Run now: the lock against overlapping of the task at this position, without counting as its run in this minute */
bool    lyn_schedule_take(LynSchedule *s, size_t index);
void    lyn_schedule_release(LynSchedule *s, size_t index);
LynVal *lyn_schedule_list(LynSchedule *s);

/* ---------------- Microservices Mesh, ServiceAuth (HMAC/Ed25519 + Replay) & Outbound SSRF Blocker (H-32) ---------------- */
typedef struct {
    LynVal         *nonces; /* nonce -> exp_ts */
    pthread_mutex_t mu;
} LynReplayCache;

void  lyn_replay_init(LynReplayCache *rc);
void  lyn_replay_free(LynReplayCache *rc);
bool  lyn_replay_check_and_record(LynReplayCache *rc, const char *nonce, int ttl_sec);

char *lyn_service_sign_hmac(const char *secret, const char *service, const char *method,
                            const char *path, const char *body, int64_t ts, const char *nonce);
bool  lyn_service_verify_hmac(const char *secret, const char *service, const char *method,
                              const char *path, const char *body, int64_t ts,
                              const char *nonce, const char *sig_hex, LynReplayCache *rc);

char *lyn_service_sign_ed25519(const uint8_t sk[64], const char *service, const char *method,
                               const char *path, const char *body, int64_t ts, const char *nonce);
bool  lyn_service_verify_ed25519(const uint8_t pk[32], const char *service, const char *method,
                                 const char *path, const char *body, int64_t ts,
                                 const char *nonce, const char *sig_b64, LynReplayCache *rc);

/* H-32 Outbound SSRF Blocker */
bool  lyn_outbound_url_allowed(const char *url, bool allow_private, char *err_buf, size_t err_cap);

/* ---------------- UiKit ---------------- */
LynVal *lyn_uikit_catalog(void);
char   *lyn_uikit_scaffold(const char *component_name);

#ifdef __cplusplus
}
#endif

#endif /* LYN_BATTERIES_H */
