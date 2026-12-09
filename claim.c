/* iac -- see claim.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "claim.h"
#include "frame.h"
#include "log.h"
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <dirent.h>
#include <sys/file.h>
#include <sys/stat.h>

/* Seconds an unacked claim stays owned before it is presumed dead and re-claimable. */
static long claim_ttl(void)
{
    const char *s = getenv("IAC_CLAIM_TTL");
    long t;
    if (s == NULL || (t = atol(s)) <= 0) return 300;
    return t;
}
/* Write a claim-state line to FD (already positioned at 0). Returns 0 on success. */
static int claim_write(int fd, const char *state, long epoch, const char *who)
{
    char line[300];
    int n = snprintf(line, sizeof line, "%s %ld %s\n", state, epoch, who);
    return (n > 0 && (size_t)n < sizeof line && write(fd, line, (size_t)n) == n) ? 0 : -1;
}

/* Win the fresh "?" at offset ID by creating its claim file (O_CREAT|O_EXCL); EEXIST = a peer has it, lose. */
int claim_fresh(const char *room, long id, const char *me)
{
    char cld[4096], clp[4096];
    int fd;
    if (snprintf(cld, sizeof cld, "%s/claims", room) >= (int)sizeof cld) return 0;
    mkdir(cld, 0700);
    if (snprintf(clp, sizeof clp, "%s/claims/%ld", room, id) >= (int)sizeof clp) return 0;
    fd = open(clp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return 0;                     /* EEXIST: already claimed by a peer */
    claim_write(fd, "claimed", (long)time(NULL), me);
    close(fd);
    return 1;
}

/* Steal claim ID iff unacked past TTL (rewrite epoch under flock, so one stealer wins); done or active = lose. */
static int claim_steal(const char *room, long id, const char *me)
{
    char clp[4096], st[300];
    long ttl = claim_ttl(), now = (long)time(NULL), epoch = 0;
    int fd, won = 0;
    if (snprintf(clp, sizeof clp, "%s/claims/%ld", room, id) >= (int)sizeof clp) return 0;
    fd = open(clp, O_RDWR);
    if (fd < 0) return 0;
    flock(fd, LOCK_EX);
    {
        ssize_t r = read(fd, st, sizeof st - 1);
        st[r > 0 ? r : 0] = '\0';
        if (sscanf(st, "claimed %ld", &epoch) == 1 && now - epoch > ttl) {
            if (lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0 &&
                claim_write(fd, "claimed", now, me) == 0) won = 1;   /* steal */
        }
    }
    flock(fd, LOCK_UN);
    close(fd);
    return won;
}

/* Mark the "?" at offset ID done (id is what recv printed on stderr) so it is
 * never re-claimed. Only an existing claim, and only its holder: a wrong id
 * must not plant a "done" marker that hides a task nobody has run. */
int cmd_ack(const char *room, const char *me, long id)
{
    char clp[4096], st[300], who[256];
    long epoch;
    ssize_t r;
    int fd, rc;
    if (snprintf(clp, sizeof clp, "%s/claims/%ld", room, id) >= (int)sizeof clp) return die_path();
    fd = open(clp, O_RDWR);
    if (fd < 0) return die("no such claim (the id is the number recv printed after \"claim\")");
    flock(fd, LOCK_EX);
    r = read(fd, st, sizeof st - 1);
    st[r > 0 ? r : 0] = '\0';
    who[0] = '\0';
    if (sscanf(st, "done %ld %255s", &epoch, who) == 2 && strcmp(who, me) == 0) rc = 0;      /* acked before */
    else if (sscanf(st, "claimed %ld %255s", &epoch, who) == 2 && strcmp(who, me) == 0)
        rc = (lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0 &&
              claim_write(fd, "done", (long)time(NULL), me) == 0) ? 0 : 1;
    else rc = 3;
    flock(fd, LOCK_UN);
    close(fd);
    if (rc == 3) return die("that claim is held by another member");
    return rc ? die("write failed") : 0;
}

/* The state of claim file CLP: its epoch if it is an unacked claim, else -1. */
static long claim_epoch(const char *clp)
{
    char st[64];
    long epoch;
    ssize_t r;
    int fd = open(clp, O_RDONLY);
    if (fd < 0) return -1;
    r = read(fd, st, sizeof st - 1);
    close(fd);
    st[r > 0 ? r : 0] = '\0';
    return sscanf(st, "claimed %ld", &epoch) == 1 ? epoch : -1;
}

/* Is the "?" at offset ID finished (acked)? Compaction keeps a task that is not. */
int claim_done(const char *room, long id)
{
    char clp[4096], st[16];
    ssize_t r;
    int fd;
    if (snprintf(clp, sizeof clp, "%s/claims/%ld", room, id) >= (int)sizeof clp) return 0;
    fd = open(clp, O_RDONLY);
    if (fd < 0) return 0;
    r = read(fd, st, sizeof st - 1);
    close(fd);
    st[r > 0 ? r : 0] = '\0';
    return strncmp(st, "done ", 5) == 0;
}

/* One pass over claims/ (keyed by offset, so cursor-independent): steal one
 * expired claim and re-deliver its frame (returns 1), and set *WAIT to the
 * seconds until the earliest claim still held comes up for re-claiming (-1 if
 * none), so the caller knows how long it may sleep. A task I sent myself is not
 * mine to run, and waits for another member. */
int recover_orphan(const char *room, const char *me, long *wait)
{
    char cld[4096], clp[4400], from[IAC_FROM_BUF], to[IAC_TO_BUF];
    long ttl = claim_ttl(), now = (long)time(NULL);
    struct dirent *e;
    DIR *d;
    int rc = 0;
    *wait = -1;
    if (snprintf(cld, sizeof cld, "%s/claims", room) >= (int)sizeof cld) return 0;
    d = opendir(cld);
    if (d == NULL) return 0;                       /* no claims dir yet */
    while (rc == 0 && (e = readdir(d)) != NULL) {
        long off, epoch, next, left;
        size_t len;
        char *end;
        roomlog l;
        if (e->d_name[0] == '.') continue;
        off = strtol(e->d_name, &end, 10);
        if (*end != '\0' || off < 0) continue;     /* not an offset-named claim */
        if (snprintf(clp, sizeof clp, "%s/%s", cld, e->d_name) >= (int)sizeof clp) continue;
        if ((epoch = claim_epoch(clp)) < 0) continue;                  /* done */
        if ((left = epoch + ttl + 1 - now) > 0) {                      /* still held: note when it expires */
            if (*wait < 0 || left < *wait) *wait = left;
            continue;
        }
        if (log_open(&l, room) != 0) break;
        if (log_frame(&l, off, from, to, &epoch, &len, &next) == FRAME_OK &&
            strcmp(from, me) != 0 &&
            claim_steal(room, off, me) &&          /* lost the race to another stealer: skip */
            log_body(&l, g_body, len) == 0) {
            fprintf(stderr, "iac: from %s to ? at %ld claim %ld\n", from, epoch, off);
            fwrite(g_body, 1, len, stdout);
            fflush(stdout);
            rc = 1;
        }
        log_close(&l);
    }
    closedir(d);
    return rc;
}
