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

/* Claims a task gets before it is given up as dead: one that kills or outlasts
 * every worker would otherwise go round for ever. Three by default: each claim
 * is a whole run by an agent, and after the third a person should look. */
static int claim_tries(void)
{
    const char *s = getenv("IAC_CLAIM_TRIES");
    long t;
    if (s == NULL || (t = atol(s)) <= 0) return 3;
    return t > 1000000L ? 1000000 : (int)t;
}

static int claim_path(char *b, size_t n, const char *room, long id)
{ int k = snprintf(b, n, "%s/claims/%ld", room, id); return (k > 0 && (size_t)k < n) ? 0 : -1; }

/* Put a claim-state line at CLP in one step: written beside it, then linked
 * (FRESH: fails if a peer's claim is there) or renamed over it. A kill or a
 * full disk leaves the old claim or none, never an empty one. 0 on success. */
static int claim_put(const char *clp, const char *state, long epoch, const char *who, int tries, int fresh)
{
    char tmp[4400], line[300];
    int fd, ok, n = snprintf(line, sizeof line, "%s %ld %s %d\n", state, epoch, who, tries);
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

enum { CL_DONE, CL_CLAIMED, CL_TORN, CL_DEAD };

/* Read the claim open at FD: CL_DONE, CL_CLAIMED, CL_DEAD (EPOCH, WHO and TRIES
 * set; a line from before the count has one try), or CL_TORN, not a claim line
 * (an older build killed mid-write): it counts as a claim made when the file was
 * last written, so it expires and the task is run again. */
static int claim_read(int fd, long *epoch, char *who, int *tries)
{
    char st[300];
    struct stat sb;
    ssize_t r = pread(fd, st, sizeof st - 1, 0);
    st[r > 0 ? r : 0] = '\0';
    who[0] = '\0';
    *tries = 1;
    if (sscanf(st, "done %ld %255s %d", epoch, who, tries) >= 1) return CL_DONE;
    if (sscanf(st, "claimed %ld %255s %d", epoch, who, tries) >= 1) return CL_CLAIMED;
    if (sscanf(st, "dead %ld %255s %d", epoch, who, tries) >= 1) return CL_DEAD;
    *epoch = fstat(fd, &sb) == 0 ? (long)sb.st_mtime : 0;
    return CL_TORN;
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

/* Win the fresh "?" at offset ID by creating its claim file: 1. 0 if a peer has
 * it. -1 if the claim could not be written (claims/ not writable, a full disk):
 * taken for a peer's claim, the task would be passed over and never run. */
int claim_fresh(const char *room, long id, const char *me)
{
    char cld[4096], clp[4096];
    if (snprintf(cld, sizeof cld, "%s/claims", room) >= (int)sizeof cld ||
        claim_path(clp, sizeof clp, room, id)) return -1;
    mkdir(cld, 0700);                          /* there already, or the link below fails and says so */
    if (claim_put(clp, "claimed", (long)time(NULL), me, 1, 1) == 0) return 1;
    return access(clp, F_OK) == 0 ? 0 : -1;
}

/* Give claim ID back: it is expired at once, so the next recv takes it. For a
 * task that was claimed and then could not be handed to its worker. */
void claim_abandon(const char *room, long id, const char *me)
{
    char clp[4096], who[256];
    long epoch;
    int fd, tries = 1;
    if (claim_path(clp, sizeof clp, room, id) || (fd = claim_lock(clp)) < 0) return;
    /* Only a claim that is still mine: while this delivery stalled the claim may
     * have expired, and another worker taken the task and finished it. Written
     * over that, its "done" was lost and the task ran again.
     * The delivery failed, not the task: this claim is not one of its tries. */
    if (claim_read(fd, &epoch, who, &tries) == CL_CLAIMED && strcmp(who, me) == 0)
        claim_put(clp, "claimed", 0, me, tries > 0 ? tries - 1 : 0, 0);
    close(fd);
}

/* An unacked claim past its TTL with every try used: no worker gets it again.
 * The next recv writes "dead" over it; until then it is read as dead. */
static int claim_spent(int k, long epoch, int tries, long now)
{
    return (k == CL_CLAIMED || k == CL_TORN) && now - epoch > claim_ttl() && tries >= claim_tries();
}

/* Steal claim ID iff unacked past TTL (under its lock, so one stealer wins): 1.
 * Done, dead or active: 0. Expired with its tries used up: it is marked dead,
 * never delivered again, and 2 says so. -1: the claim could not be written.
 * TRIES gets the claims made on it, this one included. */
static int claim_steal(const char *room, long id, const char *me, int *tries)
{
    char clp[4096], who[256];
    long now = (long)time(NULL), epoch = 0;
    int fd, k, won = 0;
    if (claim_path(clp, sizeof clp, room, id) || (fd = claim_lock(clp)) < 0) return 0;
    k = claim_read(fd, &epoch, who, tries);
    if ((k == CL_CLAIMED || k == CL_TORN) && now - epoch > claim_ttl()) {
        if (*tries >= claim_tries())
            won = claim_put(clp, "dead", now, who[0] ? who : me, *tries, 0) == 0 ? 2 : -1;
        else
            won = claim_put(clp, "claimed", now, me, ++*tries, 0) == 0 ? 1 : -1;
    }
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
    int fd, k, rc, tries;
    if (claim_path(clp, sizeof clp, room, id)) return die_path();
    fd = claim_lock(clp);
    if (fd < 0) return die("no such claim (the id is the number recv printed after \"claim\")");
    k = claim_read(fd, &epoch, who, &tries);
    if (k == CL_DEAD || claim_spent(k, epoch, tries, (long)time(NULL)))    /* dead: no holder, any member closes it */
        rc = claim_put(clp, "done", (long)time(NULL), me, tries, 0) == 0 ? 0 : 1;
    else if (strcmp(who, me) != 0) rc = k == CL_DONE ? 4 : 3;
    else if (k == CL_DONE) rc = 0;                                         /* acked before */
    else rc = claim_put(clp, "done", (long)time(NULL), me, tries, 0) == 0 ? 0 : 1;
    close(fd);
    if (rc == 4) return die("that task is already done");
    if (rc == 3) return die("that claim is held by another member");
    return rc ? die("write failed") : 0;
}

/* The holder of claim ID is still working: its clock starts again, so the task
 * is not handed to another worker and this claim does not count as failed. */
int cmd_renew(const char *room, const char *me, long id)
{
    char clp[4096], who[256];
    long epoch;
    int fd, k, rc, tries;
    if (claim_path(clp, sizeof clp, room, id)) return die_path();
    fd = claim_lock(clp);
    if (fd < 0) return die("no such claim (the id is the number recv printed after \"claim\")");
    k = claim_read(fd, &epoch, who, &tries);
    if (k == CL_DONE || k == CL_DEAD) rc = 4;
    else if (strcmp(who, me) != 0) rc = 3;
    else rc = claim_put(clp, "claimed", (long)time(NULL), me, tries, 0) == 0 ? 0 : 1;
    close(fd);
    if (rc == 4) return die("that task is closed");
    if (rc == 3) return die("that claim is held by another member");
    return rc ? die("write failed") : 0;
}

/* The state of claim file CLP: its epoch if it is an unacked claim, else -1. */
static long claim_epoch(const char *clp)
{
    char who[256];
    long epoch = -1;
    int k, tries, fd = open(clp, O_RDONLY);
    if (fd < 0) return -1;
    k = claim_read(fd, &epoch, who, &tries);
    close(fd);
    return (k == CL_DONE || k == CL_DEAD) ? -1 : epoch;
}

/* Is the "?" at offset ID finished (acked)? Compaction keeps a task that is not. */
int claim_done(const char *room, long id)
{
    char clp[4096], who[256];
    long epoch;
    int k, tries, fd;
    if (claim_path(clp, sizeof clp, room, id) || (fd = open(clp, O_RDONLY)) < 0) return 0;
    k = claim_read(fd, &epoch, who, &tries);
    close(fd);
    return k == CL_DONE;
}

/* One pass over claims/ (keyed by offset, so cursor-independent): steal one
 * expired claim and re-deliver its frame (returns 1), and set *WAIT to the
 * seconds until the earliest claim still held comes up for re-claiming (-1 if
 * none), so the caller knows how long it may sleep. A task I sent myself is not
 * mine to run, and waits for another member. A task whose body is damaged is
 * left alone: nobody can run it. SEP: a newline after the body. Returns -1
 * when the task could not be written to stdout; the claim is then given back.
 * -2 when a claim could not be written: silent, it left the caller waiting
 * beside a task it can never take. */
int recover_orphan(const char *room, const char *me, long *wait, int sep)
{
    char cld[4096], clp[4400], from[IAC_FROM_BUF], to[IAC_TO_BUF];
    long ttl = claim_ttl(), now = (long)time(NULL);
    struct dirent *e;
    DIR *d;
    int rc = 0, won, tries;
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
            (won = claim_steal(room, off, me, &tries)) != 0) {     /* 0: lost the race to another stealer */
            if (won < 0) { log_close(&l); rc = -2; break; }
            if (won == 2) {
                fprintf(stderr, "iac: task %ld from %s is given up after %d claims (iac tasks shows it)\n",
                        off, from, claim_tries());
                log_close(&l);
                continue;
            }
            /* the id stays last: scripts take all that follows "claim " */
            fprintf(stderr, "iac: from %s to ? at %ld try %d of %d claim %ld\n",
                    from, epoch, tries, claim_tries(), off);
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

/* The room's "?" tasks, oldest first, one line each: its id (what ack takes),
 * its state, who holds or closed it, the seconds since, the claims made on it,
 * the sender and the first line of the task.
 *   pending   no worker has taken it
 *   claimed   a worker holds it
 *   expired   its holder did not ack within the TTL: the next recv takes it
 *   dead      it used up its claims and is not delivered again; ack closes it
 *   done      acked
 *   damaged   its body is not whole: nobody can run it */
int cmd_tasks(const char *room)
{
    char from[IAC_FROM_BUF], to[IAC_TO_BUF], clp[4096], who[256];
    long pos, epoch, next, now = (long)time(NULL), ttl = claim_ttl();
    size_t len, n;
    roomlog l;
    int k = log_open(&l, room);
    if (k == 1) return 0;                           /* no message yet, so no task */
    if (k != 0) return k;
    for (pos = l.base; (k = log_frame(&l, pos, from, to, &epoch, &len, &next)) != FRAME_END; pos = next) {
        const char *state = "pending";
        long since = epoch;
        int tries = 0, fd;
        if (k == FRAME_BAD) { next = log_resync(&l, pos); if (next <= pos) break; continue; }
        if (strcmp(to, "?") != 0) continue;
        who[0] = '\0';
        if (log_body(&l, g_body, len) != 0) { state = "damaged"; len = 0; }
        else if (claim_path(clp, sizeof clp, room, pos) == 0 && (fd = open(clp, O_RDONLY)) >= 0) {
            int c = claim_read(fd, &since, who, &tries);
            close(fd);
            state = c == CL_DONE ? "done" : (c == CL_DEAD || claim_spent(c, since, tries, now)) ? "dead"
                  : now - since > ttl ? "expired" : "claimed";
            if (since <= 0) since = now;            /* given back by its holder: no time to count from */
        }
        for (n = 0; n < len && n < 60 && g_body[n] != '\n' && g_body[n] != '\r'; n++) ;
        if (printf("%ld %s %s %lds %d %s: %.*s\n", pos, state, who[0] ? who : "-",
                   now > since ? now - since : 0, tries, from, (int)n, g_body) < 0) break;
    }
    log_close(&l);
    return fflush(stdout) == 0 ? 0 : die("cannot write the tasks to stdout");
}
