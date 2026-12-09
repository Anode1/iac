/* iac -- see frame.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "frame.h"
#include "constants.h"
#include "log.h"

#include <stdio.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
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
    char tmp[4200], num[32], line[64];
    int fd, n, k = snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());   /* one temp file per writer */
    if (k <= 0 || (size_t)k >= sizeof tmp) return -1;
    snprintf(num, sizeof num, "%ld", c);
    n = snprintf(line, sizeof line, "%s %08lx\n", num, log_sum(0, num, strlen(num)));
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    k = write(fd, line, (size_t)n) == n;
    if (close(fd) != 0 || !k || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* Lock NAME's cursor for one read-deliver-write pass, so two readers on one
 * name (a parked recv and a drain) take turns and neither delivers what the
 * other just did. The lock is on <cursor>.lock, a file that is never replaced;
 * the cursor itself is, at every write. -1 if no lock is to be had: the caller
 * reads without one. */
int cursor_lock(const char *path)
{
    char lockp[4200];
    int fd, k = snprintf(lockp, sizeof lockp, "%s.lock", path);
    if (k <= 0 || (size_t)k >= sizeof lockp) return -1;
    fd = open(lockp, O_RDWR | O_CREAT, 0600);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) { close(fd); fd = -1; }
    return fd;
}
