#ifndef LYN_CRON_H
#define LYN_CRON_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

bool lyn_cron_matches(const char *expr, const struct tm *t);
/* The first minute after now that it matches, in local time; 0: none within four years, or it isn't written right */
int64_t lyn_cron_next(const char *expr, int64_t now);
bool lyn_cron_valid(const char *expr); /* the five fields are written right */

#ifdef __cplusplus
}
#endif

#endif
