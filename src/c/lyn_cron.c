#define _POSIX_C_SOURCE 200809L
#include "lyn_cron.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= By the clock =================
 * Minute, hour, day of the month, month, day of the week (0 and 7 are Sunday). When both days are given, one of
 * them is enough, as cron does it. */

/* A number, never cut: one that is too large for each of the five stays too large */
static int number(const char *f, char **end) {
    long n = strtol(f, end, 10);
    return n > 9999 ? 9999 : (int)n;
}

/* One of the five: lists, ranges, steps. *star: it begins with "*". false = it isn't written right */
static bool cron_field(const char *f, int val, int lo, int hi, bool *match, bool *star) {
    *match = false;
    *star = *f == '*';
    while (true) {
        int a = lo, b = hi, step = 1;
        char *e;
        if (*f == '*') f++;
        else {
            if (!isdigit((unsigned char)*f)) return false;
            a = b = number(f, &e);
            f = e;
            if (*f == '-') {
                if (!isdigit((unsigned char)f[1])) return false;
                b = number(f + 1, &e);
                f = e;
            } else if (*f == '/') b = hi;
        }
        if (*f == '/') {
            if (!isdigit((unsigned char)f[1])) return false;
            step = number(f + 1, &e);
            f = e;
        }
        if (a < lo || b > hi || a > b || step < 1) return false;
        for (int v = a; v <= b; v += step) if (v == val || (hi == 7 && v == 7 && val == 0)) *match = true;
        if (*f == '\0') return true;
        if (*f++ != ',') return false;
    }
}

static bool cron_read(const char *expr, const struct tm *t, bool *now) {
    static const struct { int lo, hi; } R[5] = {{0, 59}, {0, 23}, {1, 31}, {1, 12}, {0, 7}};
    const int val[5] = {t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon + 1, t->tm_wday};
    char f[5][64], rest[2];
    bool m[5], star[5];
    if (!expr || sscanf(expr, "%63s %63s %63s %63s %63s %1s", f[0], f[1], f[2], f[3], f[4], rest) != 5) return false;
    for (int i = 0; i < 5; i++) if (!cron_field(f[i], val[i], R[i].lo, R[i].hi, &m[i], &star[i])) return false;
    *now = m[0] && m[1] && m[3] && (star[2] || star[4] ? m[2] && m[4] : m[2] || m[4]);
    return true;
}

bool lyn_cron_valid(const char *expr) {
    struct tm t;
    bool now;
    memset(&t, 0, sizeof(t));
    t.tm_mday = 1;
    return cron_read(expr, &t, &now);
}

bool lyn_cron_matches(const char *expr, const struct tm *t) {
    bool now = false;
    return t && cron_read(expr, t, &now) && now;
}

/* Does it match at some minute of this day? */
static bool cron_day(const char *expr, struct tm t) {
    char f[5][64], day[200];
    bool now = false;
    if (sscanf(expr, "%63s %63s %63s %63s %63s", f[0], f[1], f[2], f[3], f[4]) != 5) return false;
    snprintf(day, sizeof(day), "* * %s %s %s", f[2], f[3], f[4]);
    return cron_read(day, &t, &now) && now;
}

int64_t lyn_cron_next(const char *expr, int64_t now) {
    if (!lyn_cron_valid(expr)) return 0;
    const int64_t end = now + (4 * 366 + 1) * (int64_t)86400;
    for (int64_t m = (now / 60 + 1) * 60; m < end;) {
        time_t tt = (time_t)m;
        struct tm t;
        localtime_r(&tt, &t);
        if (lyn_cron_matches(expr, &t)) return m;
        /* Not a day of its: on to 21:00, and from there by the hour, as a day may have 23 or 25 of them */
        if (cron_day(expr, t)) m += 60;
        else m += (int64_t)(t.tm_hour < 21 ? 21 - t.tm_hour : 1) * 3600 - t.tm_min * 60;
    }
    return 0;
}
