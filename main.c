/* iac -- inter-agent communication: a shared-log dispatcher with rooms.
 *
 * A ROOM is a directory holding ONE append-only log (<room>/log). Every message
 * is appended once, whatever its audience, so BROADCAST costs one write, not N.
 * Each member keeps a byte CURSOR into the log (<room>/<name>.cur) and receives
 * by long-polling forward, delivering only the frames addressed to it:
 *
 *   to = "*"        broadcast: everyone (bar the sender)
 *   to = "bob"      point-to-point
 *   to = "a,b,c"    a subset (multicast)
 *   to = "?"        any ONE free member claims it (a work queue: competing consumers)
 *
 * The wait happens here in C, so a parked recv is one process asleep and returns
 * once, on delivery -- one wakeup per message, not per poll. No daemon, no
 * sockets, no deps. Frame: <from>|<to>|<epoch>|<len>|<sum>\n, <len> body bytes, \n (log.h).
 *
 * main.c holds argv and dispatches; each verb lives in its own module.
 * Copyright (c) 2026 Vasili Gavrilov. ISC License; see LICENSE.
 */
#include "send.h"
#include "recv.h"
#include "claim.h"
#include "presence.h"
#include "compact.h"
#include "frame.h"
#include "common.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* A whole non-negative decimal number, or -1: "5s", "abc", "-5" and "" are
 * mistakes to report, never 5, 0, 0 and 0. Capped so seconds fit an int. */
static long num(const char *s)
{
    char *end;
    long v;
    if (s == NULL || *s < '0' || *s > '9') return -1;
    v = strtol(s, &end, 10);
    if (*end != '\0' || v < 0) return -1;
    return v > 2000000000L ? 2000000000L : v;
}

/* The room must be a directory. CREATE 1: make it on first use (recv and the
 * other verbs that write). CREATE 2: it may be missing (send creates it itself,
 * after it has checked the message). CREATE 0: a missing room is an error, so
 * a mistyped path is not answered with "nobody here". */
static int room_ok(const char *room, int create)
{
    struct stat st;
    if (room == NULL || *room == '\0') return die("the room path is empty");
    if (create == 1) mkdir(room, 0700);
    if (stat(room, &st) != 0) {
        if (create == 2) return 0;          /* send makes the room once it has a message to put in it */
        return die_at(create ? "cannot create the room" : "no such room", room);
    }
    if (!S_ISDIR(st.st_mode)) return die_at("the room is not a directory", room);
    return 0;
}

/* recv takes options that may appear anywhere among its positionals, so it
 * gets its own parse rather than bloating the dispatch. */
static int run_recv(int argc, char **argv)
{
    static const char use[] = "usage: iac recv <room> <me> [seconds] [-f|--follow] [-a|--all] [-e|--exit-alone [T]]";
    const char *room = NULL, *me = NULL, *secs = NULL;
    int follow = 0, all = 0, stale = 0, i;
    long t = 60;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--follow") == 0 || strcmp(argv[i], "-f") == 0) follow = 1;
        else if (strcmp(argv[i], "--all") == 0 || strcmp(argv[i], "-a") == 0) all = 1;
        else if (strcmp(argv[i], "--exit-alone") == 0 || strcmp(argv[i], "-e") == 0) {
            stale = 600;                       /* T follows -e directly, or defaults */
            if (i + 1 < argc && num(argv[i + 1]) > 0) stale = (int)num(argv[++i]);
        }
        else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "iac: unknown option: %s\n", argv[i]); return die(use);
        }
        else if (room == NULL) room = argv[i];
        else if (me == NULL) me = argv[i];
        else if (secs == NULL) secs = argv[i];
        else { fprintf(stderr, "iac: unexpected argument: %s\n", argv[i]); return die(use); }
    }
    if (me == NULL) return die(use);
    if (!ok_name(me)) return die("<me> is not a name (letters, digits, _ and -, at most 64)");
    if (secs != NULL && (t = num(secs)) < 0) {
        fprintf(stderr, "iac: seconds must be a whole number: %s\n", secs); return die(use);
    }
    if (room_ok(room, 1)) return 2;
    return follow ? cmd_follow(room, me, (int)t) : cmd_recv(room, me, (int)t, all, stale);
}

/* One-screen help: every verb, and the env knobs that shape them. */
static void usage(FILE *out)
{
    fputs(
        "iac -- inter-agent communication over a shared-log room\n\n"
        "usage:\n"
        "  iac send  <room> <to> [text...]  append a message (to: name | a,b,c | * | ?; stdin if no text)\n"
        "  iac recv  <room> <me> [secs] [-f] [-a] [-e [T]]\n"
        "                                   block for the next message for me (default 60; "
        "-f/--follow: tail -f, no claim;\n"
        "                                   -a/--all: deliver the whole queued burst in one return, "
        "newline-separated;\n"
        "                                   -e/--exit-alone [T]: exit 3 when no other member "
        "is active within T secs, default 600)\n"
        "  iac drain <room> <me>            deliver ALL my queued messages at once, non-blocking (exit 1 if none)\n"
        "  iac ask   <room> <to> [text...]  send, then block for the reply (timeout $IAC_ASK_TIMEOUT)\n"
        "  iac ack   <room> <me> <id>       mark a claimed \"?\" task done (id from recv's stderr);\n"
        "                                   any member closes a dead one\n"
        "  iac renew <room> <me> <id>       still working on a claimed task: restart its clock\n"
        "                                   (for one longer than the TTL)\n"
        "  iac tasks <room>                 list the \"?\" tasks: id, state (pending claimed expired\n"
        "                                   dead done damaged), holder, seconds since, claims made,\n"
        "                                   sender: first line, up to 60 bytes\n"
        "  iac join  <room> <me>            register and start at the log's end (skip backlog)\n"
        "  iac leave <room> <me>            drop registration\n"
        "  iac hold  <room> <me>            presence beacon: hold until killed (run in background)\n"
        "  iac who   <room>                 list members: online (parked/held) or last-seen\n"
        "  iac log   <room> [-n K]          print the room log (last K frames with -n K)\n"
        "  iac compact <room>               drop the frames every member has passed (unacked tasks "
        "and unread mail stay)\n\n"
        "exit: 0 done or delivered, 1 nothing (timeout, empty), 2 an error with a message, 3 alone (recv -e)\n\n"
        "env:\n"
        "  IAC_FROM=<name>       sender name (default anon)\n"
        "  IAC_CLAIM_TTL=<secs>  a \"?\" task is re-claimable this long after an unacked claim (300)\n"
        "  IAC_CLAIM_TRIES=<n>   claims a \"?\" task gets before it is dead and no longer delivered (3)\n"
        "                        each process reads its own: give every member of a room the same TTL and TRIES\n"
        "  IAC_ASK_TIMEOUT=<secs> how long `ask` waits for the reply (60)\n"
        "  IAC_POLL_MS=<ms>      also look every <ms>: for a mount where other hosts' writes raise no event\n",
        out);
}

int main(int argc, char **argv)
{
    const char *cmd;
    signal(SIGPIPE, SIG_IGN);       /* a closed stdout is a failed write and exit 2, not a silent death */
    if (argc >= 2 && (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "-h") == 0 ||
                      strcmp(argv[1], "--help") == 0)) { usage(stdout); return 0; }
    if (argc < 3) { usage(stderr); return 2; }
    cmd = argv[1];

    if (strcmp(cmd, "recv") == 0) return run_recv(argc, argv);
    if (strcmp(cmd, "send") == 0 || strcmp(cmd, "ask") == 0) {
        if (argc < 4) return die(cmd[0] == 's' ? "usage: iac send <room> <to> [text...]"
                                               : "usage: iac ask <room> <to> [text...]");
        if (!ok_spec(argv[3])) return die("bad recipient (name, a,b,c, *, or ?)");
        if (room_ok(argv[2], 2)) return 2;
        return cmd[0] == 's' ? cmd_send(argv[2], argv[3], argv, 4, argc) : cmd_ask(argv[2], argv[3], argv, 4, argc);
    }
    if (strcmp(cmd, "drain") == 0) {
        if (argc != 4 || !ok_name(argv[3])) return die("usage: iac drain <room> <me>");
        return room_ok(argv[2], 1) ? 2 : cmd_drain(argv[2], argv[3]);
    }
    if (strcmp(cmd, "ack") == 0 || strcmp(cmd, "renew") == 0) {
        int renew = cmd[0] == 'r';
        if (argc != 5 || !ok_name(argv[3]))
            return die(renew ? "usage: iac renew <room> <me> <id>" : "usage: iac ack <room> <me> <id>");
        char *end;
        long id;
        errno = 0;
        id = strtol(argv[4], &end, 10);                /* a log offset: not capped as the counts are */
        if (argv[4][0] < '0' || argv[4][0] > '9' || *end != '\0' || errno == ERANGE)
            return die("the claim id is the number recv printed after \"claim\"");
        if (room_ok(argv[2], 0)) return 2;
        return renew ? cmd_renew(argv[2], argv[3], id) : cmd_ack(argv[2], argv[3], id);
    }
    if (strcmp(cmd, "join") == 0) {
        if (argc != 4 || !ok_name(argv[3])) return die("usage: iac join <room> <me>");
        return room_ok(argv[2], 1) ? 2 : cmd_join(argv[2], argv[3]);
    }
    if (strcmp(cmd, "leave") == 0) {
        if (argc != 4 || !ok_name(argv[3])) return die("usage: iac leave <room> <me>");
        return room_ok(argv[2], 0) ? 2 : cmd_leave(argv[2], argv[3]);
    }
    if (strcmp(cmd, "hold") == 0) {
        if (argc != 4 || !ok_name(argv[3])) return die("usage: iac hold <room> <me>");
        return room_ok(argv[2], 1) ? 2 : cmd_hold(argv[2], argv[3]);
    }
    if (strcmp(cmd, "who") == 0) {
        if (argc != 3) return die("usage: iac who <room>");
        return room_ok(argv[2], 0) ? 2 : cmd_who(argv[2]);
    }
    if (strcmp(cmd, "compact") == 0) {
        if (argc != 3) return die("usage: iac compact <room>");
        return room_ok(argv[2], 0) ? 2 : cmd_compact(argv[2]);
    }
    if (strcmp(cmd, "tasks") == 0) {
        if (argc != 3) return die("usage: iac tasks <room>");
        return room_ok(argv[2], 0) ? 2 : cmd_tasks(argv[2]);
    }
    if (strcmp(cmd, "log") == 0) {
        long tail = 0;
        if (argc == 5 && strcmp(argv[3], "-n") == 0 && num(argv[4]) > 0) tail = num(argv[4]);
        else if (argc != 3) return die("usage: iac log <room> [-n K]");
        return room_ok(argv[2], 0) ? 2 : cmd_log(argv[2], tail);
    }
    fprintf(stderr, "iac: unknown command: %s (iac help lists them)\n", cmd);
    return 2;
}
