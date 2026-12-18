#define _POSIX_C_SOURCE 200809L
#include "lyn_cron.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= By the clock =================
 * Minute, hour, day of the month, month, day of the week (0 and 7 are Sunday). When both days are given, one of
 * them is enough, as cron does it. */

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
            a = b = (int)strtol(f, &e, 10);
            f = e;
            if (*f == '-') {
                if (!isdigit((unsigned char)f[1])) return false;
                b = (int)strtol(f + 1, &e, 10);
                f = e;
            } else if (*f == '/') b = hi;
        }
        if (*f == '/') {
            if (!isdigit((unsigned char)f[1])) return false;
            step = (int)strtol(f + 1, &e, 10);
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
