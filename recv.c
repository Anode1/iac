/* iac -- see recv.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "recv.h"
#include "log.h"
#include "frame.h"
#include "claim.h"
#include "presence.h"
#include "common.h"
#include "constants.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#if defined(__linux__)
#include <sys/inotify.h>        /* wake recv on log append, not on a fixed poll */
#include <poll.h>
#endif

#define ALONE_MS 2000           /* how often -e looks at the roster */

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* An inotify fd watching ROOM, so the log's creation (the first message, or a
 * compaction putting a new file in place) is an event. -1 on non-Linux, or
 * when no inotify instance or watch is to be had: the caller then re-checks
 * every IAC_POLL_MS. */
static int watch_open(const char *room)
{
#if defined(__linux__)
    int ino = inotify_init1(IN_NONBLOCK);
    if (ino >= 0 && inotify_add_watch(ino, room, IN_CREATE | IN_MOVED_TO) < 0) { close(ino); ino = -1; }
    return ino;
#else
    (void)room;
    return -1;
#endif
}

/* Watch the log for appends. Called before every scan, so an append that lands
 * after the scan read the log's size is already a queued event and the wait
 * that follows returns at once. Idempotent; fails harmlessly until the log exists. */
static void watch_log(int ino, const char *logp)
{
#if defined(__linux__)
    if (ino >= 0) inotify_add_watch(ino, logp, IN_MODIFY);
#else
    (void)ino; (void)logp;
#endif
}

/* Sleep until the room changes or MS elapse. With inotify this is one poll(2):
 * the process is off the CPU until the kernel has an event for it. Without
 * inotify it sleeps at most IAC_POLL_MS and the caller looks again. On a mount
 * where inotify exists but stays silent for other hosts' writes (NFS), setting
 * $IAC_POLL_MS bounds the sleep the same way. */
static void idle_wait(int ino, long long ms)
{
    const char *e = getenv("IAC_POLL_MS");
    long cap = (e != NULL) ? atol(e) : 0;
    if (cap > 0 && ms > cap) ms = cap;
    if (ms < 0) ms = 0;
#if defined(__linux__)
    if (ino >= 0) {
        struct pollfd pfd = { ino, POLLIN, 0 };
        long long end = now_ms() + ms;
        char buf[4096];
        for (;;) {
            ssize_t r;
            int mine = 0;
            ms = end - now_ms();
            if (ms < 0) ms = 0;
            if (poll(&pfd, 1, ms > INT_MAX ? INT_MAX : (int)ms) <= 0) return;
            /* The room directory also reports cursors and locks that other
             * readers write: only the log is a reason to look again. */
            while ((r = read(ino, buf, sizeof buf)) > 0) {
                ssize_t at = 0;
                while (at + (ssize_t)sizeof(struct inotify_event) <= r) {
                    struct inotify_event ev;
                    memcpy(&ev, buf + at, sizeof ev);
                    if (!(ev.mask & (IN_CREATE | IN_MOVED_TO)) ||
                        (ev.len > 0 && strcmp(buf + at + sizeof ev, "log") == 0)) mine = 1;
                    at += (ssize_t)(sizeof ev + ev.len);
                }
            }
            if (mine) return;
        }
    }
#else
    (void)ino;
#endif
    if (ms > IAC_POLL_MS) ms = IAC_POLL_MS;
    { struct timespec s = { 0, (long)ms * 1000000L }; nanosleep(&s, NULL); }
}

/* What a scan does with the frames it finds: see scan(). */
enum {
    SCAN_ONE    = 1,            /* stop after the first frame delivered        */
    SCAN_CLAIMS = 2,            /* compete for "?" tasks (follow does not)     */
    SCAN_SEP    = 4             /* a newline after each body                   */
};

/* One pass over the log from my cursor. *AGAIN is set when the log changed
 * size under the pass: the caller opens it again and continues. */
static int scan1(const char *room, const char *me, const char *curp, int flags, int *err, int *again)
{
    char from[IAC_FROM_BUF], to[IAC_TO_BUF], f2[IAC_FROM_BUF], t2[IAC_TO_BUF];
    long cursor, start, epoch, next, e2, n2;
    size_t len, l2;
    int got = 0, k;
    roomlog l;

    *again = 0;
    k = log_open(&l, room);
    if (k == 1) return 0;                               /* no log yet: nothing to read */
    if (k != 0) { *err = k; return -1; }
    cursor = start = read_cursor(curp);
    if (cursor < l.base) {
        if (cursor > 0)
            fprintf(stderr, "iac: %ld byte(s) before %s's cursor were compacted away\n", l.base - cursor, me);
        cursor = l.base;
    }
    if (cursor > l.end) {
        /* the log was replaced by a shorter one: everything in it is unread here */
        fprintf(stderr, "iac: %s's cursor was past the end of the log (the log was replaced); "
                        "reading it from its start\n", me);
        cursor = l.base;
    }
    while ((k = log_frame(&l, cursor, from, to, &epoch, &len, &next)) != FRAME_END) {
        int is_claim = 0, mine, whole = (k == FRAME_OK), summed = l.checked;
        if (whole) {
            is_claim = (strcmp(to, "?") == 0);
            mine = strcmp(from, me) != 0 && (is_claim ? (flags & SCAN_CLAIMS) != 0 : to_me(to, me));
            if (!mine) { cursor = next; continue; }
            whole = (log_body(&l, g_body, len) == 0);
            /* claim only a task that is whole: a damaged one must not be taken and then dropped */
            if (whole && is_claim) {
                int c = claim_fresh(room, cursor, me);
                if (c == 0) { cursor = next; continue; }
                if (c < 0) {                            /* not a peer's claim: the task waits here */
                    *err = die_at("cannot write a claim; the task stays unclaimed", room);
                    got = -1; break;
                }
            }
        }
        if (!whole) {                                   /* not a frame, or its body does not match */
            /* A sender may have cut a torn tail and appended since the log was
             * opened: what failed may be a frame still being written. */
            if (log_stale(&l)) { *again = 1; break; }
            /* A sound header says where its frame ends, whatever became of the
             * body: the frame after it is not lost with it. */
            if (!(k == FRAME_OK && summed && log_frame(&l, next, f2, t2, &e2, &l2, &n2) != FRAME_BAD))
                next = log_resync(&l, cursor);
            fprintf(stderr, "iac: skipped %ld damaged byte(s) of the log at offset %ld\n", next - cursor, cursor);
            if (next <= cursor) break;                  /* an unfinished line at the tail: wait for its sender */
            cursor = next;
            continue;
        }
        if (is_claim)   /* the id lets the worker `iac ack` on completion */
            fprintf(stderr, "iac: from %s to ? at %ld claim %ld\n", from, epoch, cursor);
        else
            fprintf(stderr, "iac: from %s to %s at %ld\n", from, to, epoch);
        if (fwrite(g_body, 1, len, stdout) != len ||
            ((flags & SCAN_SEP) && fputc('\n', stdout) == EOF) || fflush(stdout) != 0) {
            if (is_claim) claim_abandon(room, cursor, me);     /* the task goes to the next recv */
            *err = die("cannot write the message to stdout; it stays unread");
            got = -1; break;                            /* the cursor stays before this frame */
        }
        cursor = start = next;
        if (write_cursor(curp, cursor) != 0) { *err = die_at("cannot write the cursor", curp); got = -1; break; }
        got++;
        if (flags & SCAN_ONE) break;
    }
    if (got >= 0 && cursor != start && write_cursor(curp, cursor) != 0) {   /* persist the frames skipped */
        *err = die_at("cannot write the cursor", curp); got = -1;
    }
    log_close(&l);
    return got;
}

/* Deliver the frames for ME from my cursor on, advancing it, as FLAGS (the
 * SCAN_ values) say. Damage in the log is skipped and reported, so one bad
 * stretch costs the frames inside it and nothing after. The cursor is locked
 * for the pass, so a second reader on the same name waits its turn. Returns
 * the number delivered, or -1 with *ERR set after an error that was reported. */
static int scan(const char *room, const char *me, const char *curp, int flags, int *err)
{
    int total = 0, tries, again = 1, n, lock = cursor_lock(curp);
    for (tries = 0; again && tries < 100; tries++) {
        n = scan1(room, me, curp, flags, err, &again);
        if (n < 0) { total = -1; break; }
        total += n;
        if ((flags & SCAN_ONE) && total > 0) break;
    }
    if (lock >= 0) close(lock);
    return total;
}

/* recv: hold presence and a kernel wait until a message for ME is delivered.
 * all=1 (-a): deliver every frame already queued for me in the same return,
 * one wakeup per burst, so an LLM seat pays one turn where recv-then-drain
 * would cost two. stale_s>0 (-e): exit 3 when others are registered and none
 * is online or seen within stale_s, so a seat never spends model turns
 * discovering that its peers are gone.
 *
 * The wait ends on an append, on the timeout, when an unacked "?" claim comes
 * up for re-claiming, or (with -e) every ALONE_MS. Nothing else wakes it. */
int cmd_recv(const char *room, const char *me, int timeout_s, int all, int stale_s)
{
    char logp[4096], curp[4096];
    long long deadline, next_alone, left;
    long exp;
    int pfd, ino, rc = 0, n;

    if (p_log(logp, sizeof logp, room) || p_cur(curp, sizeof curp, room, me)) return die_path();
    pfd = presence_enter(room, me);
    ino = watch_open(room);
    deadline = now_ms() + (long long)timeout_s * 1000;
    next_alone = now_ms() + ALONE_MS;
    for (;;) {
        watch_log(ino, logp);
        n = scan(room, me, curp, SCAN_CLAIMS | (all ? SCAN_SEP : SCAN_ONE), &rc);
        if (n != 0) { if (n > 0) rc = 0; break; }
        n = recover_orphan(room, me, &exp, all);                /* re-run a dead worker's task */
        if (n != 0) {
            rc = n > 0 ? 0 : n == -2 ? die_at("cannot write a claim; the task stays unclaimed", room)
                           : die("cannot write the message to stdout; it stays unread");
            break;
        }
        if (stale_s > 0 && now_ms() >= next_alone) {
            if (presence_alone(room, me, stale_s)) {
                fprintf(stderr, "iac: alone in %s (no peer active within %ds)\n", room, stale_s);
                rc = 3; break;                                  /* -e: everyone else is gone */
            }
            next_alone = now_ms() + ALONE_MS;
        }
        left = deadline - now_ms();
        if (left <= 0) { rc = 1; break; }                       /* nothing for me in time */
        if (exp >= 0 && (long long)exp * 1000 < left) left = (long long)exp * 1000;
        if (stale_s > 0 && left > ALONE_MS) left = ALONE_MS;
        idle_wait(ino, left);
    }
    if (ino >= 0) close(ino);
    if (pfd >= 0) close(pfd);
    return rc;
}

/* drain: one non-blocking sweep. Deliver every queued frame for me in order,
 * claiming fresh "?" too. Exit 0 if any, 1 if none. */
int cmd_drain(const char *room, const char *me)
{
    char curp[4096];
    int pfd, n, rc = 0;
    if (p_cur(curp, sizeof curp, room, me)) return die_path();
    pfd = presence_enter(room, me);          /* stamp last-seen; drain is instant, no need to hold the lock */
    if (pfd >= 0) close(pfd);
    n = scan(room, me, curp, SCAN_CLAIMS | SCAN_SEP, &rc);
    return n < 0 ? rc : (n > 0 ? 0 : 1);
}

/* tail -f for my messages: stream each frame for me as it lands (never claims
 * "?"); return after IDLE_S of silence. */
int cmd_follow(const char *room, const char *me, int idle_s)
{
    char logp[4096], curp[4096];
    long long deadline, left;
    int pfd, ino, n, rc = 0;
    if (p_log(logp, sizeof logp, room) || p_cur(curp, sizeof curp, room, me)) return die_path();
    pfd = presence_enter(room, me);
    ino = watch_open(room);
    deadline = now_ms() + (long long)idle_s * 1000;
    for (;;) {
        watch_log(ino, logp);
        n = scan(room, me, curp, SCAN_SEP, &rc);
        if (n < 0) break;
        if (n > 0) { deadline = now_ms() + (long long)idle_s * 1000; continue; }   /* activity resets the idle clock */
        left = deadline - now_ms();
        if (left <= 0) break;
        idle_wait(ino, left);
    }
    if (ino >= 0) close(ino);
    if (pfd >= 0) close(pfd);
    return n < 0 ? rc : 0;
}
