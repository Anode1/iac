/* iac -- see compact.h.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE. */
#include "compact.h"
#include "log.h"
#include "claim.h"
#include "frame.h"
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

/* Print the room log's frames; with TAIL > 0, only the last TAIL of them. */
int cmd_log(const char *room, long tail)
{
    char buf[8192], from[IAC_FROM_BUF], to[IAC_TO_BUF];
    long pos, epoch, next, total = 0;
    size_t len, n;
    roomlog l;
    int k = log_open(&l, room);
    if (k == 1) {
        /* members and no message yet: an empty log. No roster either: a wrong path. */
        struct stat st;
        if (snprintf(buf, sizeof buf, "%s/roster", room) < (int)sizeof buf &&
            stat(buf, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
        return die_at("no log in room", room);
    }
    if (k != 0) return k;
    pos = l.base;
    if (tail > 0) {
        /* two passes: count the frames, then walk to the first one wanted; a damaged stretch is stepped over */
        for (k = 0; k < 2; k++) {
            long seen = 0;
            for (pos = l.base; (n = (size_t)log_frame(&l, pos, from, to, &epoch, &len, &next)) != FRAME_END; ) {
                if (n == FRAME_BAD) { next = log_resync(&l, pos); if (next <= pos) break; pos = next; continue; }
                if (k == 1 && seen >= total - tail) break;
                seen++; pos = next;
            }
            if (k == 0) total = seen;
        }
    }
    k = 0;
    if (fseek(l.f, log_phys(&l, pos), SEEK_SET) == 0)
        while (k == 0 && (n = fread(buf, 1, sizeof buf, l.f)) > 0)
            if (fwrite(buf, 1, n, stdout) != n) k = die("cannot write the log to stdout");
    if (k == 0 && fflush(stdout) != 0) k = die("cannot write the log to stdout");
    log_close(&l);
    return k;
}

static int exists(const char *room, const char *sub, const char *name)
{
    char p[4400];
    return snprintf(p, sizeof p, "%s/%s%s", room, sub, name) < (int)sizeof p && access(p, F_OK) == 0;
}

/* The lowest cursor among the room's members (the names in roster/); a member
 * with no cursor file has read nothing. Returns -1 if the room has no members. */
static long min_cursor(const char *room, long *members)
{
    char p[4400];
    long keep = -1, c;
    struct dirent *e;
    DIR *d;
    *members = 0;
    if (snprintf(p, sizeof p, "%s/roster", room) >= (int)sizeof p || (d = opendir(p)) == NULL) return -1;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || !ok_name(e->d_name)) continue;
        if (p_cur(p, sizeof p, room, e->d_name)) continue;
        c = read_cursor(p);
        if (keep < 0 || c < keep) keep = c;
        (*members)++;
    }
    closedir(d);
    return keep;
}

/* Must the frame at OFF stay? An unfinished "?" task, or mail for a name that
 * has never been in the room (no roster entry and no cursor): dropping either
 * would lose a message nobody has had the chance to read. WHY gets the reason. */
static int pinned(const char *room, const char *to, long off, char *why, size_t n)
{
    char name[IAC_NAME_MAX + 1];
    const char *p = to;
    if (strcmp(to, "*") == 0) return 0;
    if (strcmp(to, "?") == 0) {
        if (claim_done(room, off)) return 0;
        snprintf(why, n, "a \"?\" task at offset %ld that no worker has acked", off);
        return 1;
    }
    while (*p != '\0') {
        size_t k = strcspn(p, ",");
        if (k <= IAC_NAME_MAX) {
            memcpy(name, p, k); name[k] = '\0';
            if (!exists(room, "roster/", name)) {
                char cur[IAC_NAME_MAX + 8];
                snprintf(cur, sizeof cur, "%s.cur", name);
                if (!exists(room, "", cur)) {
                    snprintf(why, n, "mail at offset %ld for \"%s\", who has never read "
                             "(to release it: iac join <room> %s)", off, name, name);
                    return 1;
                }
            }
        }
        p += k;
        if (*p == ',') p++;
    }
    return 0;
}

/* Remove the claim files of frames that are gone (all below KEEP are acked). */
static void drop_claims(const char *room, long keep)
{
    char cld[4096], p[4400];
    struct dirent *e;
    DIR *d;
    if (snprintf(cld, sizeof cld, "%s/claims", room) >= (int)sizeof cld || (d = opendir(cld)) == NULL) return;
    while ((e = readdir(d)) != NULL) {
        char *end;
        long o = strtol(e->d_name, &end, 10);
        if (e->d_name[0] == '.' || *end != '\0' || o >= keep) continue;
        if (snprintf(p, sizeof p, "%s/%s", cld, e->d_name) < (int)sizeof p) unlink(p);
    }
    closedir(d);
}

/* Reclaim: drop the frames every member has passed. Under the writers' lock,
 * so no append is lost; readers take no lock and need none, because the old
 * file stays whole until the rename and a reader's offsets mean the same in
 * the new one. */
int cmd_compact(const char *room)
{
    char logp[4096], tmp[4200], buf[65536], from[IAC_FROM_BUF], to[IAC_TO_BUF], why[400] = "";
    long minc, members, pos, epoch, next, keep;
    size_t len, n;
    roomlog l;
    FILE *out;
    struct stat st;
    int fd, k, ok;

    if (p_log(logp, sizeof logp, room) ||
        snprintf(tmp, sizeof tmp, "%s.new", logp) >= (int)sizeof tmp) return die_path();
    fd = log_lock(room, 0);
    if (fd < 0) return die_at("no log in room", room);
    unlink(tmp);                                        /* what a killed compaction left behind */
    k = log_open(&l, room);
    if (k != 0) { close(fd); return k == 1 ? die_at("no log in room", room) : k; }

    /* a sender killed mid-append left half a frame: cut it here as the next
     * sender would, so the end recorded below is the end of whole frames */
    pos = log_settle(&l, room);
    if (pos < l.end) {
        fprintf(stderr, "iac: dropped %ld byte(s) of an unfinished frame at the end of the log\n", l.end - pos);
        if (ftruncate(fd, log_phys(&l, pos)) != 0) {
            log_close(&l); close(fd); return die("cannot repair the log's end");
        }
        l.end = pos;
    }
    minc = min_cursor(room, &members);
    if (minc > l.end) minc = l.end;
    /* walk the frames below the lowest cursor; stop at the first that must stay.
     * POS is always a frame boundary, whatever the cursors say. */
    for (pos = l.base; pos < minc; pos = next) {
        k = log_frame(&l, pos, from, to, &epoch, &len, &next);
        if (k == FRAME_END) break;
        /* damage goes with the rest */
        if (k == FRAME_BAD) { next = log_resync(&l, pos); if (next > minc) break; continue; }
        if (next > minc) break;
        if (strcmp(to, "?") == 0 && !log_body_ok(&l, len)) continue;       /* a damaged task: nobody can run it */
        if (pinned(room, to, pos, why, sizeof why)) break;
    }
    keep = pos;
    if (keep <= l.base) {
        printf("compact: nothing to drop (lowest cursor %ld over %ld member(s))%s%s\n",
               minc < 0 ? 0 : minc, members, why[0] ? "; kept: " : "", why);
        log_close(&l); close(fd);
        return 0;
    }

    /* the new log: its base line, then every byte from KEEP on */
    out = fopen(tmp, "w");
    /* the mode the log had */
    if (out != NULL && fstat(fileno(l.f), &st) == 0) fchmod(fileno(out), st.st_mode & 0777);
    ok = out != NULL && fprintf(out, "#base %ld %08lx\n", keep, base_sum(keep)) > 0 &&
         fseek(l.f, log_phys(&l, keep), SEEK_SET) == 0;
    while (ok && (n = fread(buf, 1, sizeof buf, l.f)) > 0) ok = fwrite(buf, 1, n, out) == n;
    ok = ok && !ferror(l.f) && fflush(out) == 0 && fsync(fileno(out)) == 0;
    if (out != NULL && fclose(out) != 0) ok = 0;
    if (!ok || rename(tmp, logp) != 0) {                /* the old log is untouched */
        unlink(tmp); log_close(&l); close(fd);
        return die("could not write the compacted log; the log is unchanged");
    }
    log_close(&l);
    end_write(room, l.end, keep);                       /* the base's second copy; the end has not moved */
    close(fd);                                          /* waiting senders re-open the new file */
    drop_claims(room, keep);
    printf("compact: dropped %ld bytes below offset %ld; %ld member(s)%s%s\n",
           keep - l.base, keep, members, why[0] ? "; kept: " : "", why);
    return 0;
}
