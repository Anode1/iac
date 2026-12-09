/* iac -- the room log as readers and writers see it: where its frames start,
 * one frame at a time, how to tell a whole frame from a damaged or unfinished
 * one, and how to get past damage. The log is the room's data; everything here
 * keeps a fault in it local.
 *
 * A frame:   <from>|<to>|<epoch>|<len>|<sum>\n  <len body bytes>  \n
 * <sum> is 16 hex digits: the CRC-32 of the body, then the CRC-32 of the
 * header's fields together with the frame's offset. The offset is in the sum,
 * so text inside a body that looks like a frame (a quoted log, say) never
 * verifies: it sits at another offset. Frames written before the sum existed
 * have four fields and are read on trust, as they always were.
 *
 * Offsets are LOGICAL: a frame's offset is its byte position since the room
 * began. A compacted log starts with one line, "#base <n> <crc>\n", naming the
 * logical offset of its first frame, so cursors, claim ids and frame sums
 * survive compaction.
 *
 * <room>/log.end records, after each whole append, the logical end and the
 * base, with a CRC of its own. A sender that finds the log longer than the
 * recorded end knows the previous sender died mid-append. A reader never needs
 * the file, except to recover the base when the log's first line is damaged.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#ifndef IAC_LOG_H
#define IAC_LOG_H

#include <stdio.h>

#define IAC_FROM_BUF 256        /* a caller's buffer for a frame's sender    */
#define IAC_TO_BUF   4096       /* a caller's buffer for a frame's recipient */

typedef struct {
    FILE *f;            /* the log, open for reading                           */
    long base;          /* logical offset of the first frame in the file       */
    long hlen;          /* bytes taken by the "#base" line, 0 if there is none */
    long end;           /* logical offset one past the file's last byte        */
    const char *room;   /* the room's path, for the rare look at log.end       */
    int  summed;        /* has a sender that writes sums been here: -1 not looked yet */
    int  checked;       /* the frame last read by log_frame carries a sum      */
    unsigned long bsum; /* that frame's body sum                               */
} roomlog;

enum { FRAME_OK, FRAME_END, FRAME_BAD };

/* 0 opened, 1 the room has no log yet, 2 an error (reported). */
int  log_open(roomlog *l, const char *room);
void log_close(roomlog *l);

/* The frame at logical OFF. FRAME_OK: the header is sound, fields filled,
 * *next is the following frame, the stream is at the body. FRAME_END: nothing
 * whole there yet (the end of the log, or an append in progress). FRAME_BAD:
 * those bytes are not a frame. */
int  log_frame(roomlog *l, long off, char *from, char *to, long *epoch, size_t *len, long *next);

/* After log_frame returned FRAME_OK: read the LEN body bytes into BUF and
 * check them: the sum, or for an old frame the closing newline. 0 if whole,
 * -1 if damaged. log_body_ok does the same without keeping the bytes. */
int  log_body(roomlog *l, char *buf, size_t len);
int  log_body_ok(roomlog *l, size_t len);

/* The first frame with a sound, summed header after OFF, or l->end: the way past damage. */
long log_resync(roomlog *l, long off);
int  log_stale(const roomlog *l);   /* the log changed size since log_open: open it again before judging damage */

/* Where the next frame may be appended: l->end for a sound log, less when the
 * tail is an unfinished frame that must be cut off first. Call under log_lock. */
long log_settle(roomlog *l, const char *room);

/* The same offset for a reader that wants to start at the end (join, ask):
 * takes and releases the writers' lock. 0 if the room has no log. */
long log_tail(const char *room);

long log_phys(const roomlog *l, long off);       /* file position of logical OFF */

unsigned long log_sum(unsigned long crc, const void *buf, size_t n);   /* CRC-32, chainable from 0 */
unsigned long frame_hsum(long off, const char *from, const char *to, long epoch, size_t len, unsigned long bsum);
unsigned long base_sum(long base);               /* the CRC a "#base" line carries */

/* Open the log for appending and lock it against other writers, re-opening if
 * a compaction replaced the file meanwhile. Returns the fd, or -1. */
int  log_lock(const char *room, int create);

int  end_read(const char *room, long *end, long *base);   /* 0 if the record is there and sound */
int  end_write(const char *room, long end, long base);    /* 0 on success */

#endif /* IAC_LOG_H */
