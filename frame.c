/* iac -- see frame.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "frame.h"
#include "constants.h"
#include "log.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

/* A NAME is one component: [A-Za-z0-9_-]+ (never escapes the room dir). */
int ok_name(const char *s)
{
    size_t n = 0;
    if (s == NULL || *s == '\0') return 0;
    for (const char *p = s; *p; p++, n++) {
        if (n >= IAC_NAME_MAX) return 0;    /* bounded so it always fits the frame header */
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return 0;
    }
    return 1;
}

/* A recipient SPEC is "*"/"?" or a comma-list of names (no empty segments). */
int ok_spec(const char *s)
{
    size_t seg = 0, total = 0;
    if (s != NULL && (strcmp(s, "*") == 0 || strcmp(s, "?") == 0)) return 1;
    if (s == NULL || *s == '\0') return 0;
    for (const char *p = s; *p; p++) {
        if (++total > IAC_SPEC_MAX) return 0;               /* whole spec fits the header */
        if (*p == ',') { if (seg == 0) return 0; seg = 0; }
        else if (isalnum((unsigned char)*p) || *p == '_' || *p == '-') {
            if (++seg > IAC_NAME_MAX) return 0;             /* each segment is one name */
        }
        else return 0;
    }
    return seg > 0;                          /* must not end on a comma */
}

/* Does recipient spec TO address ME? ("*" or ME is one of the comma segments) */
int to_me(const char *to, const char *me)
{
    size_t ml = strlen(me);
    if (strcmp(to, "*") == 0) return 1;
    for (const char *p = to; *p; ) {
        const char *c = strchr(p, ',');
        size_t seg = c ? (size_t)(c - p) : strlen(p);
        if (seg == ml && strncmp(p, me, ml) == 0) return 1;
        if (c == NULL) break;
        p = c + 1;
    }
    return 0;
}

int p_log(char *b, size_t n, const char *room)
{ int k = snprintf(b, n, "%s/log", room); return (k > 0 && (size_t)k < n) ? 0 : -1; }
int p_cur(char *b, size_t n, const char *room, const char *me)
{ int k = snprintf(b, n, "%s/%s.cur", room, me); return (k > 0 && (size_t)k < n) ? 0 : -1; }
int p_ros(char *b, size_t n, const char *room, const char *me)
{ int k = snprintf(b, n, "%s/roster/%s", room, me); return (k > 0 && (size_t)k < n) ? 0 : -1; }

/* A cursor is "<offset> <crc>\n"; one written before the sum existed is
 * "<offset>\n" and is taken as it is. A cursor that fails its sum says nothing
 * about where the reader was, so the log is read again from its start: every
 * message twice is better than some never. */
long read_cursor(const char *path)
{
    char line[64], num[32];
    unsigned long sum;
    long c = 0;
    int k;
    FILE *f = fopen(path, "r");
    if (f == NULL) return 0;
    if (fgets(line, sizeof line, f) == NULL) line[0] = '\0';
    fclose(f);
    k = sscanf(line, "%ld %8lx", &c, &sum);
    if (k == 2 && c >= 0) {
        snprintf(num, sizeof num, "%ld", c);
        if (sum == log_sum(0, num, strlen(num))) return c;
    } else if (k == 1 && c >= 0 && strchr(line, ' ') == NULL) return c;
    fprintf(stderr, "iac: the cursor %s is damaged; reading the log from its start\n", path);
    return 0;
}
/* Write beside the cursor and rename over it, so a kill or a full disk leaves
 * the old cursor in place: never an empty file that reads back as 0. */
int write_cursor(const char *path, long c)
{
    char tmp[4200], num[32];
    FILE *f;
    int k = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (k <= 0 || (size_t)k >= sizeof tmp) return -1;
    f = fopen(tmp, "w");
    if (f == NULL) return -1;
    snprintf(num, sizeof num, "%ld", c);
    k = fprintf(f, "%s %08lx\n", num, log_sum(0, num, strlen(num)));
    if (fclose(f) != 0 || k < 0 || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}
