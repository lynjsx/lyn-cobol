#ifndef LYN_ACTIVITY_H
#define LYN_ACTIVITY_H

/* What the Activity pages of Lyn Studio show: Live Hub, Schedules and Sent Mail, and the two things Studio keeps for
 * them itself: the last mails and the last run of each scheduled task. In files in the cache folder
 * (.lyn-cache/studio), because `serve` is a new process after each save, and mail is also sent by queue:work.
 *
 * Mails hold sign-in and reset links and people's addresses, so nothing is kept unless all of this is so:
 *  - it isn't production;
 *  - studio/on.json says so, for this machine and a time that isn't over: the development server writes it when it
 *    starts, and each request that Studio answers makes it last 24 hours from then;
 *  - the process is one of Lyn's own commands (lyn_activity_keep), not a test, and the mailer isn't the fake one.
 * Keeping never changes what the app does: every failure here is silent. docs/studio-api.md of lyn-php is the contract. */

#include "lyn_eval.h"
#include "lyn_http.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The one place that takes secrets out of what Studio shows or keeps of an error: the user and password of an address
 * (up to the last @, S3cr/et@1 is a password somebody has), the values of password=, passwd= and pwd=, and those of the
 * secret settings in .env. mask_secrets leaves the length, mask_message gives 1,000 characters at most. Free them. */
char *lyn_mask_secrets(const LynEnv *env, const char *text);
char *lyn_mask_message(const LynEnv *env, const char *text);
/* A value of a query, a form or a header that is an address may have a secret in its own query: /login?next=/reset?token=x, encoded
 * once or several times. mask_url: without it, or all of it hidden when it is encoded; found (a list, or NULL) gets the secrets. */
char *lyn_mask_url(const char *value, LynVal *found);
/* Studio's {"error": msg}, masked */
void lyn_studio_fail(const LynApp *app, LynHttpResponse *resp, int status, const char *msg);

/* From now on this process keeps mails and runs, as long as it may */
void lyn_activity_keep(LynApp *app);
/* Studio is in use here, for the next 24 hours */
void lyn_activity_renew(const LynApp *app);
/* Deletes mails that are too old or too many */
void lyn_activity_prune(const LynApp *app);

/* A task starts and ends. The mark holds a lock that the system gives back when this process dies, so a run that never
 * ends isn't taken for one that goes on. NULL when nothing is kept; end frees it. error: NULL when it ran */
typedef struct LynRunMark LynRunMark;
LynRunMark *lyn_activity_run_start(LynApp *app, size_t task);
void        lyn_activity_run_end(LynApp *app, LynRunMark *mark, double ms, const char *error);

/* One "Run now" of a task at a time: a descriptor to close when it is over, -1 when another one goes on, -2 when this
 * app has no folder for it, -3 when it can't be opened */
int lyn_activity_run_lock(const LynApp *app, size_t task);

/* What schedules/run takes: "0:app.nightly", the position and the name, so that the id of a task that moved finds nothing
 * rather than another one. False: no task has this id. */
bool lyn_activity_find_task(LynApp *app, const char *id, size_t *index, char **name);

/* Studio's actions, after its guards: live, live/send, schedules, schedules/run, mail, mail/message, mail/clear */
void lyn_studio_activity(LynApp *app, LynReqCtx *rc, const char *action, LynHttpResponse *resp);

#ifdef __cplusplus
}
#endif

#endif /* LYN_ACTIVITY_H */
