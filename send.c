/* iac -- see send.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "send.h"
#include "recv.h"
#include "log.h"
#include "frame.h"
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/uio.h>

int cmd_send(const char *room, const char *to, char **argv, int argi, int argc)
{
    size_t blen = 0;
    const char *from;
    char hdr[4096];
    char nl = '\n';
    int fd, hl, rc = 0;
    struct iovec iov[4];

    if (argi < argc && strcmp(argv[argi], "--") == 0) argi++;   /* optional end-of-opts */
    if (argi < argc) {                      /* body from the remaining args   */
        for (int i = argi; i < argc; i++) {
            size_t l = strlen(argv[i]);
            if (blen + l + 1 > sizeof g_body) return die("message too large");
            if (i > argi) g_body[blen++] = ' ';
            memcpy(g_body + blen, argv[i], l);
            blen += l;
        }
    } else {                                /* body from stdin (exact bytes)  */
        ssize_t r;
        while ((r = read(0, g_body + blen, sizeof g_body - blen)) > 0) {
            blen += (size_t)r;
            if (blen == sizeof g_body) return die("message too large");
        }
        if (r < 0) return die("read stdin failed");
    }

    if (blen == 0) return die("empty message");

    from = getenv("IAC_FROM");
    if (from == NULL) from = "anon";
    else if (!ok_name(from)) return die("IAC_FROM is not a name (letters, digits, _ and -, at most 64)");

    mkdir(room, 0700);                      /* create the room on first use */
    fd = log_lock(room, 1);                 /* serialize senders -> one total order */
    if (fd < 0) return die_at("cannot open room log in", room);

    {
        roomlog l;
        unsigned long bsum = log_sum(0, g_body, blen);
        long end, epoch = (long)time(NULL);
        size_t total;
        int heal = 0;
        if (log_open(&l, room) != 0) { close(fd); return 2; }
        /* Where this frame goes. If the last sender died mid-append, its
         * unfinished frame is cut off first, so this one starts on a boundary
         * and no reader meets half a frame followed by a whole one. */
        end = log_settle(&l, room);
        if (end < l.end) {
            fprintf(stderr, "iac: dropped %ld byte(s) of an unfinished frame at the end of the log\n", l.end - end);
            if (ftruncate(fd, log_phys(&l, end)) != 0) {
                log_close(&l); close(fd); return die("cannot repair the log's end");
            }
        }
        /* Frames end in a newline. If the log's last byte is something else
         * (damage at the tail), put one first: a reader finds a frame by
         * looking at line starts, and this header must be at one. */
        if (end > l.base && (fseek(l.f, log_phys(&l, end) - 1, SEEK_SET) != 0 || fgetc(l.f) != '\n')) heal = 1;
        log_close(&l);
        end += heal;
        /* the header's sum covers this offset, so a copy of the frame anywhere else is not a frame */
        hl = snprintf(hdr, sizeof hdr, "%s|%s|%ld|%zu|%08lx%08lx\n", from, to, epoch, blen,
                      bsum, frame_hsum(end, from, to, epoch, blen, bsum));
        if (hl <= 0 || (size_t)hl >= sizeof hdr) { close(fd); return die("header too long"); }
        iov[0].iov_base = &nl;    iov[0].iov_len = (size_t)heal;
        iov[1].iov_base = hdr;    iov[1].iov_len = (size_t)hl;
        iov[2].iov_base = g_body; iov[2].iov_len = blen;
        iov[3].iov_base = &nl;    iov[3].iov_len = 1;
        total = (size_t)hl + blen + 1;
        if ((size_t)writev(fd, iov, 4) != total + (size_t)heal) {
            /* short append (disk full, file size limit): take it back */
            if (ftruncate(fd, log_phys(&l, end - heal)) != 0) { /* the next sender repairs it */ }
            rc = 1;
        } else if (end_write(room, end + (long)total, l.base) != 0) {
            /* not fatal: the next sender finds the record behind and re-derives it */
        }
    }
    close(fd);                              /* releases the lock */
    return rc ? die("append failed") : 0;
}

/* One-process round-trip: send to <to>, then recv the next message for me (timeout $IAC_ASK_TIMEOUT);
 * unfiltered, so nothing is dropped. */
int cmd_ask(const char *room, const char *to, char **argv, int argi, int argc)
{
    const char *me = getenv("IAC_FROM");
    const char *s = getenv("IAC_ASK_TIMEOUT");
    int t = (s != NULL && atoi(s) > 0) ? atoi(s) : 60;
    int rc;
    if (me == NULL) me = "anon";
    else if (!ok_name(me)) return die("IAC_FROM is not a name (letters, digits, _ and -, at most 64)");
    {   /* a first-time asker has no cursor: start it at the log's end, so the
         * reply is not preceded by the room's whole history */
        char curp[4096];
        if (p_cur(curp, sizeof curp, room, me)) return die_path();
        long tail = (access(curp, F_OK) != 0) ? log_tail(room) : 0;    /* 0: no log yet, nothing to skip */
        if (tail > 0 && write_cursor(curp, tail) != 0) return die_at("cannot write the cursor", curp);
    }
    rc = cmd_send(room, to, argv, argi, argc);   /* ask the question... */
    if (rc != 0) return rc;
    return cmd_recv(room, me, t, 0, 0);           /* ...then wait for the one answer */
}
