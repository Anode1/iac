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

/* Seconds an unacked claim stays owned before it is presumed dead and
 * re-claimable. Bounded, so the sums and products made from it cannot overflow. */
static long claim_ttl(void)
{
    const char *s = getenv("IAC_CLAIM_TTL");
    long t;
    if (s == NULL || (t = atol(s)) <= 0) return 300;
    return t > 315360000L ? 315360000L : t;            /* ten years */
}

static int claim_path(char *b, size_t n, const char *room, long id)
{ int k = snprintf(b, n, "%s/claims/%ld", room, id); return (k > 0 && (size_t)k < n) ? 0 : -1; }

/* Put a claim-state line at CLP in one step: written beside it, then linked
 * (FRESH: fails if a peer's claim is there) or renamed over it. A kill or a
 * full disk leaves the old claim or none, never an empty one. 0 on success. */
static int claim_put(const char *clp, const char *state, long epoch, const char *who, int fresh)
{
    char tmp[4400], line[300];
    int fd, ok, n = snprintf(line, sizeof line, "%s %ld %s\n", state, epoch, who);
    int k = snprintf(tmp, sizeof tmp, "%s.%ld.tmp", clp, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof line || k <= 0 || (size_t)k >= sizeof tmp) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    ok = write(fd, line, (size_t)n) == n;
    if (close(fd) != 0) ok = 0;
    if (ok) ok = fresh ? link(tmp, clp) == 0 : rename(tmp, clp) == 0;
    if (fresh || !ok) unlink(tmp);
    return ok ? 0 : -1;
}

/* Read the claim open at FD: 0 done, 1 claimed (EPOCH and WHO set), 2 not a
 * claim line (an older build killed mid-write): it counts as a claim made when
 * the file was last written, so it expires and the task is run again. */
static int claim_read(int fd, long *epoch, char *who)
{
    char st[300];
    struct stat sb;
    ssize_t r = pread(fd, st, sizeof st - 1, 0);
    st[r > 0 ? r : 0] = '\0';
    who[0] = '\0';
    if (sscanf(st, "done %ld %255s", epoch, who) >= 1) return 0;
    if (sscanf(st, "claimed %ld %255s", epoch, who) >= 1) return 1;
    *epoch = fstat(fd, &sb) == 0 ? (long)sb.st_mtime : 0;
    return 2;
}

/* Open claim CLP and lock it. A steal or an ack replaces the file, so the file
 * locked must still be the one at the path. -1 if there is no such claim. */
static int claim_lock(const char *clp)
{
    int tries;
    for (tries = 0; tries < 1000; tries++) {
        struct stat a, b;
        int fd = open(clp, O_RDWR);
        if (fd < 0 || flock(fd, LOCK_EX) != 0) { if (fd >= 0) close(fd); return -1; }
        if (stat(clp, &a) == 0 && fstat(fd, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev) return fd;
        close(fd);
    }
    return -1;
}

/* Win the fresh "?" at offset ID by creating its claim file; 0 if a peer has it. */
int claim_fresh(const char *room, long id, const char *me)
{
    char cld[4096], clp[4096];
    if (snprintf(cld, sizeof cld, "%s/claims", room) >= (int)sizeof cld ||
        claim_path(clp, sizeof clp, room, id)) return 0;
    mkdir(cld, 0700);                          /* there already, or the link below fails and says so */
    return claim_put(clp, "claimed", (long)time(NULL), me, 1) == 0;
}

/* Give claim ID back: it is expired at once, so the next recv takes it. For a
 * task that was claimed and then could not be handed to its worker. */
void claim_abandon(const char *room, long id, const char *me)
{
    char clp[4096];
    if (claim_path(clp, sizeof clp, room, id) == 0) claim_put(clp, "claimed", 0, me, 0);
}

/* Steal claim ID iff unacked past TTL (under its lock, so one stealer wins); done or active = lose. */
static int claim_steal(const char *room, long id, const char *me)
{
    char clp[4096], who[256];
    long now = (long)time(NULL), epoch = 0;
    int fd, won;
    if (claim_path(clp, sizeof clp, room, id) || (fd = claim_lock(clp)) < 0) return 0;
    won = claim_read(fd, &epoch, who) != 0 && now - epoch > claim_ttl() &&
          claim_put(clp, "claimed", now, me, 0) == 0;
    close(fd);
    return won;
}

/* Mark the "?" at offset ID done (id is what recv printed on stderr) so it is
 * never re-claimed. Only an existing claim, and only its holder: a wrong id
 * must not plant a "done" marker that hides a task nobody has run. */
int cmd_ack(const char *room, const char *me, long id)
{
    char clp[4096], who[256];
    long epoch;
    int fd, k, rc;
    if (claim_path(clp, sizeof clp, room, id)) return die_path();
    fd = claim_lock(clp);
    if (fd < 0) return die("no such claim (the id is the number recv printed after \"claim\")");
    k = claim_read(fd, &epoch, who);
    if (strcmp(who, me) != 0) rc = 3;
    else if (k == 0) rc = 0;                                               /* acked before */
    else rc = claim_put(clp, "done", (long)time(NULL), me, 0) == 0 ? 0 : 1;
    close(fd);
    if (rc == 3) return die("that claim is held by another member");
    return rc ? die("write failed") : 0;
}

/* The state of claim file CLP: its epoch if it is an unacked claim, else -1. */
static long claim_epoch(const char *clp)
{
    char who[256];
    long epoch = -1;
    int k, fd = open(clp, O_RDONLY);
    if (fd < 0) return -1;
    k = claim_read(fd, &epoch, who);
    close(fd);
    return k == 0 ? -1 : epoch;
}

/* Is the "?" at offset ID finished (acked)? Compaction keeps a task that is not. */
int claim_done(const char *room, long id)
{
    char clp[4096], who[256];
    long epoch;
    int k, fd;
    if (claim_path(clp, sizeof clp, room, id) || (fd = open(clp, O_RDONLY)) < 0) return 0;
    k = claim_read(fd, &epoch, who);
    close(fd);
    return k == 0;
}

/* One pass over claims/ (keyed by offset, so cursor-independent): steal one
 * expired claim and re-deliver its frame (returns 1), and set *WAIT to the
 * seconds until the earliest claim still held comes up for re-claiming (-1 if
 * none), so the caller knows how long it may sleep. A task I sent myself is not
 * mine to run, and waits for another member. A task whose body is damaged is
 * left alone: nobody can run it. SEP: a newline after the body. Returns -1
 * when the task could not be written to stdout; the claim is then given back. */
int recover_orphan(const char *room, const char *me, long *wait, int sep)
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
            log_body(&l, g_body, len) == 0 &&
            claim_steal(room, off, me)) {          /* lost the race to another stealer: skip */
            fprintf(stderr, "iac: from %s to ? at %ld claim %ld\n", from, epoch, off);
            if (fwrite(g_body, 1, len, stdout) != len || (sep && fputc('\n', stdout) == EOF) || fflush(stdout) != 0) {
                claim_abandon(room, off, me);
                rc = -1;
            } else rc = 1;
        }
        log_close(&l);
    }
    closedir(d);
    return rc;
}
