/* iac -- see log.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "log.h"
#include "frame.h"
#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#define END_LEN 51              /* 20 digits, space, 20 digits, space, 8 hex, newline */

unsigned long log_sum(unsigned long crc, const void *buf, size_t n)
{
    static unsigned long tab[256];
    static int ready;
    const unsigned char *p = buf;
    if (!ready) {
        unsigned long c;
        int i, k;
        for (i = 0; i < 256; i++) {
            for (c = (unsigned long)i, k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
        ready = 1;
    }
    crc = ~crc & 0xFFFFFFFFUL;
    while (n-- > 0) crc = tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc & 0xFFFFFFFFUL;
}

unsigned long frame_hsum(long off, const char *from, const char *to, long epoch, size_t len, unsigned long bsum)
{
    char num[96];
    unsigned long c;
    int n = snprintf(num, sizeof num, "%ld|", off);
    c = log_sum(0, num, (size_t)n);
    c = log_sum(c, from, strlen(from));
    c = log_sum(c, "|", 1);
    c = log_sum(c, to, strlen(to));
    n = snprintf(num, sizeof num, "|%ld|%zu|%08lx", epoch, len, bsum);
    return log_sum(c, num, (size_t)n);
}

unsigned long base_sum(long base)
{
    char num[32];
    int n = snprintf(num, sizeof num, "%ld", base);
    return log_sum(0, num, (size_t)n);
}

static int p_end(char *b, size_t n, const char *room)
{ int k = snprintf(b, n, "%s/log.end", room); return (k > 0 && (size_t)k < n) ? 0 : -1; }

int end_read(const char *room, long *end, long *base)
{
    char p[4096], b[END_LEN + 1];
    unsigned long sum;
    ssize_t r;
    int fd, i;
    if (p_end(p, sizeof p, room)) return -1;
    fd = open(p, O_RDONLY);
    if (fd < 0) return -1;
    r = read(fd, b, sizeof b);
    close(fd);
    if (r != END_LEN || b[20] != ' ' || b[41] != ' ' || b[END_LEN - 1] != '\n') return -1;
    for (i = 0; i < 41; i++) if (i != 20 && !isdigit((unsigned char)b[i])) return -1;
    for (i = 42; i < 50; i++) if (!isxdigit((unsigned char)b[i])) return -1;
    b[END_LEN - 1] = '\0';
    sum = strtoul(b + 42, NULL, 16);
    if (sum != log_sum(0, b, 41)) return -1;           /* a damaged record is no record */
    b[20] = b[41] = '\0';
    *end = strtol(b, NULL, 10);
    *base = strtol(b + 21, NULL, 10);
    return 0;
}

/* One pwrite of 51 bytes: a kill cannot leave it half done, and anything a
 * failing disk leaves there fails its own sum and reads back as "no record". */
int end_write(const char *room, long end, long base)
{
    char p[4096], b[END_LEN + 8];
    int fd, ok;
    if (end < 0 || base < 0 || p_end(p, sizeof p, room)) return -1;
    fd = open(p, O_WRONLY | O_CREAT, 0600);
    if (fd < 0) return -1;
    snprintf(b, sizeof b, "%020ld %020ld", end, base);
    snprintf(b + 41, sizeof b - 41, " %08lx\n", log_sum(0, b, 41));
    ok = pwrite(fd, b, END_LEN, 0) == END_LEN;
    return (close(fd) == 0 && ok) ? 0 : -1;
}

long log_phys(const roomlog *l, long off) { return off - l->base + l->hlen; }

int log_open(roomlog *l, const char *room)
{
    char p[4096], h[64];
    struct stat st;
    unsigned long sum;
    long b, got, e_end, e_base;
    int n = 0;
    memset(l, 0, sizeof *l);
    if (p_log(p, sizeof p, room)) return die_path();
    l->f = fopen(p, "r");
    if (l->f == NULL) return errno == ENOENT ? 1 : die_at("cannot open room log", p);
    if (fstat(fileno(l->f), &st) != 0) { log_close(l); return die_at("cannot stat room log", p); }
    l->room = room;
    l->summed = -1;
    got = (fgets(h, sizeof h, l->f) != NULL) ? ftell(l->f) : 0;        /* bytes read, NULs included */
    if (got > 0 && sscanf(h, "#base %ld %8lx%n", &b, &sum, &n) == 2 && n == got - 1 && h[n] == '\n' &&
        b >= 0 && b < LONG_MAX / 2 && sum == base_sum(b)) {
        l->base = b; l->hlen = got;
    } else if (got > 0 && (h[0] == '#' || sscanf(h, "%*[^|\n]|%*[^|\n]|%ld|%ld", &b, &e_end) != 2) &&
               end_read(room, &e_end, &e_base) == 0 && e_base > 0 && e_base < LONG_MAX / 2) {
        /* neither a sound base line nor a frame: a damaged base line. log.end
         * kept a copy of the base, and the line's length follows from it. */
        l->base = e_base;
        l->hlen = snprintf(h, sizeof h, "#base %ld %08lx\n", e_base, base_sum(e_base));
    }
    /* otherwise the first line is a frame (or damage a reader will skip): base 0 */
    l->end = (long)st.st_size - l->hlen + l->base;
    return 0;
}

/* Has a sender that writes sums appended to this room? It leaves log.end, so
 * a room without one holds only old four-field frames. */
static int summed_room(roomlog *l)
{
    long e, b;
    if (l->summed < 0) l->summed = (end_read(l->room, &e, &b) == 0);
    return l->summed;
}

void log_close(roomlog *l) { if (l->f != NULL) { fclose(l->f); l->f = NULL; } }

int log_frame(roomlog *l, long off, char *from, char *to, long *epoch, size_t *len, long *next)
{
    char hdr[8192];
    long got;
    int n = 0, i;
    l->checked = 0;
    if (off < l->base || off >= l->end) return off == l->end ? FRAME_END : FRAME_BAD;
    if (fseek(l->f, log_phys(l, off), SEEK_SET) != 0) return FRAME_BAD;
    if (fgets(hdr, sizeof hdr, l->f) == NULL) return FRAME_END;
    got = ftell(l->f) - log_phys(l, off);
    if (got <= 0 || hdr[got - 1] != '\n')
        /* no newline: a header still being appended at the tail, or not a header */
        return off + got >= l->end ? FRAME_END : FRAME_BAD;
    if (sscanf(hdr, "%255[^|]|%4095[^|]|%ld|%zu%n", from, to, epoch, len, &n) != 4 ||
        !ok_name(from) || !ok_spec(to) || *len > IAC_MSG_MAX)
        return FRAME_BAD;
    if (hdr[n] == '|' && (long)n + 17 == got - 1) {    /* the sum: 8 hex of the body, 8 of the header */
        char b8[9], h8[9];
        for (i = 1; i <= 16; i++) if (!isxdigit((unsigned char)hdr[n + i])) return FRAME_BAD;
        memcpy(b8, hdr + n + 1, 8); b8[8] = '\0';
        memcpy(h8, hdr + n + 9, 8); h8[8] = '\0';
        l->bsum = strtoul(b8, NULL, 16);
        if (strtoul(h8, NULL, 16) != frame_hsum(off, from, to, *epoch, *len, l->bsum)) return FRAME_BAD;
        l->checked = 1;
    } else if ((long)n != got - 1) return FRAME_BAD;   /* neither a summed header nor an old four-field one */
    *next = off + got + (long)*len + 1;
    if (*next <= l->end) return FRAME_OK;
    /* The body is not all there. A summed frame is being appended (or was cut
     * short at the tail). An old frame cannot be in flight once summing senders
     * use the room, so there it is a damaged length. */
    return (!l->checked && summed_room(l)) ? FRAME_BAD : FRAME_END;
}

/* A summed frame is whole when its body matches the sum; its closing newline
 * adds nothing, so damage there costs nothing. An old frame has only the newline. */
int log_body(roomlog *l, char *buf, size_t len)
{
    if (fread(buf, 1, len, l->f) != len) return -1;
    if (l->checked) return log_sum(0, buf, len) == l->bsum ? 0 : -1;
    return fgetc(l->f) == '\n' ? 0 : -1;
}

int log_body_ok(roomlog *l, size_t len)
{
    char buf[16384];
    unsigned long c = 0;
    size_t n;
    for (; len > 0; len -= n) {
        n = len < sizeof buf ? len : sizeof buf;
        if (fread(buf, 1, n, l->f) != n) return 0;
        c = log_sum(c, buf, n);
    }
    return l->checked ? c == l->bsum : fgetc(l->f) == '\n';
}

/* The next frame start after OFF. Only a summed header counts, since any text
 * can look like an old four-field one; OLD also accepts a whole four-field
 * frame. A reader passes OLD only in a room no summing sender has touched,
 * where every frame is of that kind. */
static long resync(roomlog *l, long off, int old)
{
    char line[8192], from[IAC_FROM_BUF], to[IAC_TO_BUF];
    long pos = off, epoch, next;
    size_t len;
    for (;;) {
        long got;
        int k;
        if (pos >= l->end || fseek(l->f, log_phys(l, pos), SEEK_SET) != 0) return l->end;
        if (fgets(line, sizeof line, l->f) == NULL) return l->end;
        got = ftell(l->f) - log_phys(l, pos);
        if (got <= 0) return l->end;
        if (line[got - 1] != '\n') {
            /* The last line has no end yet: a header a sender is writing, or
             * left by a killed one. The next sender cuts it there, so a cursor
             * must not be put past its start. */
            if (pos + got >= l->end) return pos;
            pos += got; continue;                      /* mid-line: keep going to its end */
        }
        pos += got;
        k = log_frame(l, pos, from, to, &epoch, &len, &next);
        if (l->checked && k != FRAME_BAD) return pos;  /* whole, or still being appended */
        if (old && k == FRAME_OK && log_body_ok(l, len)) return pos;
    }
}

long log_resync(roomlog *l, long off) { return resync(l, off, !summed_room(l)); }

/* Has the log changed size since it was opened? A sender may have cut a torn
 * tail and appended: END is then not a frame boundary any more, and what looks
 * like damage may be a frame still being written. */
int log_stale(const roomlog *l)
{
    struct stat st;
    return fstat(fileno(l->f), &st) != 0 || (long)st.st_size - l->hlen + l->base != l->end;
}

/* Walk whole frames from FROM (a frame boundary) and return where the next
 * append belongs. An unfinished frame at the tail is the one thing to cut:
 * a killed sender leaves exactly that. Damage with a whole frame after it is
 * walked past, and damage with nothing after it is left in place for readers
 * to skip, so nothing that might be a message is ever truncated on a guess. */
static long boundary(roomlog *l, long from)
{
    char a[IAC_FROM_BUF], b[IAC_TO_BUF];
    long pos = from, epoch, next;
    size_t len;
    while (pos < l->end) {
        int k = log_frame(l, pos, a, b, &epoch, &len, &next);
        if (k == FRAME_OK && log_body_ok(l, len)) { pos = next; continue; }
        if (k == FRAME_END && l->checked) return pos;  /* a sound header, a body cut short */
        next = resync(l, pos, 1);
        if (next >= l->end || next <= pos) return k == FRAME_END ? pos : l->end;   /* nothing whole after it */
        pos = next;
    }
    return pos;
}

long log_settle(roomlog *l, const char *room)
{
    long e_end, e_base;
    int rec = end_read(room, &e_end, &e_base) == 0 && e_end >= l->base && e_end <= l->end;
    if (rec && e_end == l->end) return l->end;         /* the usual case: nothing to check */
    return boundary(l, rec ? e_end : l->base);
}

long log_tail(const char *room)
{
    roomlog l;
    long end = 0;
    int fd = log_lock(room, 0);
    if (fd < 0) return 0;
    if (log_open(&l, room) == 0) { end = log_settle(&l, room); log_close(&l); }
    close(fd);
    return end;
}

int log_lock(const char *room, int create)
{
    char p[4096];
    int tries;
    if (p_log(p, sizeof p, room)) return -1;
    for (tries = 0; tries < 1000; tries++) {
        struct stat a, b;
        int fd = open(p, O_RDWR | O_APPEND | (create ? O_CREAT : 0), 0600);
        if (fd < 0) return -1;
        if (flock(fd, LOCK_EX) != 0) { close(fd); return -1; }
        /* a compaction renames a new file over the log: appending to the old
         * one would be writing into a deleted file */
        if (stat(p, &a) == 0 && fstat(fd, &b) == 0 && a.st_ino == b.st_ino && a.st_dev == b.st_dev) return fd;
        close(fd);
    }
    return -1;                                         /* a mount whose inode numbers do not hold still */
}
