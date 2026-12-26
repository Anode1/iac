/* End-to-end tests for iac: drive the real binary over scratch rooms, one room
 * per case so cursors stay isolated. Linear and self-contained. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE          /* glibc: re-expose BSD mkdtemp()/etc. under strict _POSIX_C_SOURCE */
#define _DARWIN_C_SOURCE         /* macOS: the same (strict _POSIX_C_SOURCE hides them); no-op on glibc */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>              /* mkdtemp: <unistd.h> on macOS/BSD (glibc also exposes it via <stdlib.h>) */

static int fails = 0;
#define CHECK(c, m) do { if (c) printf("  ok   %s\n", m); \
    else { printf("  FAIL %s\n", m); fails++; } } while (0)

static char g_out[8192];
/* Run a shell command, printf-style; return what it wrote to stdout. */
static const char *sh(const char *fmt, ...)
{
    char cmd[8192];
    va_list ap;
    size_t r = 0;
    FILE *p;
    va_start(ap, fmt); vsnprintf(cmd, sizeof cmd, fmt, ap); va_end(ap);
    p = popen(cmd, "r");
    if (p != NULL) { r = fread(g_out, 1, sizeof g_out - 1, p); pclose(p); }
    g_out[r] = '\0';
    return g_out;
}
/* Run a shell command, printf-style, for its effect: its output goes where the
 * command sends it. */
static void run(const char *fmt, ...)
{
    char cmd[8192];
    va_list ap;
    va_start(ap, fmt); vsnprintf(cmd, sizeof cmd, fmt, ap); va_end(ap);
    if (system(cmd)) {}
}
#define IS(want, got, m) CHECK(strcmp(got, want) == 0, m)
#define HAS(want, got, m) CHECK(strstr(got, want) != NULL, m)

static const char *slurp(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "r");
    size_t r = 0;
    if (f != NULL) { r = fread(buf, 1, n - 1, f); fclose(f); }
    buf[r] = '\0';
    return buf;
}

int main(void)
{
    char base[] = "/tmp/iac_ut_XXXXXX";
    char out[4096], path[1200], room[1100];

    if (mkdtemp(base) == NULL) { perror("mkdtemp"); return 2; }

    /* 1. point-to-point: only the addressee gets it */
    snprintf(room, sizeof room, "%s/r1", base);
    run("IAC_FROM=A ./iac send %s B -- ping", room);
    run("./iac recv %s B 3 >%s/o 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "ping") == 0, "p2p: the addressee receives");
    run("./iac recv %s A 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "p2p: a non-addressee gets nothing");

    /* 2. broadcast: one append, every member receives (own cursor each) */
    snprintf(room, sizeof room, "%s/r2", base);
    run("IAC_FROM=X ./iac send %s '*' -- hi-all", room);
    run("./iac recv %s A 3 >%s/oa 2>/dev/null", room, base);
    run("./iac recv %s B 3 >%s/ob 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/oa", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "hi-all") == 0, "broadcast: member A receives");
    snprintf(path, sizeof path, "%s/ob", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "hi-all") == 0, "broadcast: member B receives");

    /* 3. subset/multicast: only the listed names receive */
    snprintf(room, sizeof room, "%s/r3", base);
    run("IAC_FROM=X ./iac send %s A,C -- subset", room);
    run("./iac recv %s A 3 >%s/oa 2>/dev/null", room, base);
    run("./iac recv %s C 3 >%s/oc 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/oa", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "subset") == 0, "multicast: a listed member (A) receives");
    snprintf(path, sizeof path, "%s/oc", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "subset") == 0, "multicast: a listed member (C) receives");
    run("./iac recv %s B 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "multicast: an unlisted member (B) gets nothing");

    /* 4. the sender does not receive its own broadcast */
    snprintf(room, sizeof room, "%s/r4", base);
    run("IAC_FROM=A ./iac send %s '*' -- mine", room);
    run("./iac recv %s A 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "no self-delivery: sender skips its own message");

    /* 5. cursor advances: two messages arrive in order */
    snprintf(room, sizeof room, "%s/r5", base);
    run("IAC_FROM=X ./iac send %s A -- one; IAC_FROM=X ./iac send %s A -- two", room, room);
    run("./iac recv %s A 3 >%s/o1 2>/dev/null; ./iac recv %s A 3 >%s/o2 2>/dev/null", room, base, room, base);
    snprintf(path, sizeof path, "%s/o1", base); slurp(path, out, sizeof out);
    CHECK(strcmp(out, "one") == 0, "order: first recv returns the first message");
    snprintf(path, sizeof path, "%s/o2", base); slurp(path, out, sizeof out);
    CHECK(strcmp(out, "two") == 0, "order: second recv returns the second, cursor advanced");

    /* 6. a blocking recv wakes on a message that arrives mid-wait */
    snprintf(room, sizeof room, "%s/r6", base);
    run("( sleep 1; IAC_FROM=X ./iac send %s A -- late ) & ./iac recv %s A 5 >%s/o 2>/dev/null; wait",
        room, room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "late") == 0, "long-poll: recv wakes on a mid-wait message");

    /* 7. multi-line body round-trips exactly */
    snprintf(room, sizeof room, "%s/r7", base);
    run("printf 'l1\\nl2\\n' | IAC_FROM=X ./iac send %s A", room);
    run("./iac recv %s A 3 >%s/o 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "l1\nl2\n") == 0, "framing: a multi-line body round-trips exactly");

    /* 8. join starts at the log's end: no backlog, but future messages arrive */
    snprintf(room, sizeof room, "%s/r8", base);
    run("IAC_FROM=X ./iac send %s '*' -- old; ./iac join %s C", room, room);
    run("./iac recv %s C 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "join: a joiner skips the backlog");
    run("IAC_FROM=X ./iac send %s '*' -- fresh", room);
    run("./iac recv %s C 3 >%s/o 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "fresh") == 0, "join: a joiner receives messages sent after it joined");

    /* 9. who lists current members */
    snprintf(room, sizeof room, "%s/r9", base);
    run("./iac join %s alice; ./iac join %s bob; ./iac who %s >%s/o 2>/dev/null", room, room, room, base);
    snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "alice") && strstr(out, "bob"), "who: the roster lists joined members");

    /* 10. "whoever is free": a to="?" task is claimed by exactly one worker */
    snprintf(room, sizeof room, "%s/r_q", base);
    run("IAC_FROM=hub ./iac send %s '?' -- claimjob", room);
    run("./iac recv %s w1 3 >%s/o 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "claimjob") == 0, "claim: the first free worker gets the ? task");
    run("./iac recv %s w2 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "claim: a second worker gets nothing (already claimed)");

    /* 11. presence: a held beacon reads online + maps name->pid; it self-clears
     *     to offline when the process dies (flock released by the OS) */
    snprintf(room, sizeof room, "%s/r10", base);
    run("./iac hold %s nick & echo $! >%s/hp; sleep 0.4; "
        "./iac who %s >%s/w1 2>/dev/null; "
        "kill $(cat %s/hp) 2>/dev/null; sleep 0.4; "
        "./iac who %s >%s/w2 2>/dev/null", room, base, room, base, base, room, base);
    snprintf(path, sizeof path, "%s/w1", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "nick") && strstr(out, "online") && strstr(out, "pid "),
          "presence: a held beacon shows online and maps name -> pid");
    snprintf(path, sizeof path, "%s/w2", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "offline") != NULL,
          "presence: it self-clears to offline when the beacon process dies");

    /* 12. crash-recovery: an unacked "?" claim is protected within TTL, re-claimable past it */
    snprintf(room, sizeof room, "%s/r_rec", base);
    run("IAC_FROM=hub ./iac send %s '?' -- recjob", room);
    run("./iac recv %s w1 3 >%s/o1 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o1", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "recjob") == 0, "recovery: first worker claims the ? task");
    /* within TTL (default 300s), a second worker must NOT steal the live claim */
    run("./iac recv %s w2 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "recovery: an active claim is not stolen within TTL");
    /* w1 never acked (simulated crash); past a short TTL, w2 re-claims and reruns it */
    run("sleep 2; IAC_CLAIM_TTL=1 ./iac recv %s w2 3 >%s/o2 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o2", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "recjob") == 0, "recovery: an unacked claim past TTL is re-claimed");

    /* 13. ack: a completed "?" task is never re-run, even past its TTL */
    snprintf(room, sizeof room, "%s/r_ack", base);
    run("IAC_FROM=hub ./iac send %s '?' -- ackjob", room);
    /* w1 claims, reads the claim id off recv's stderr, and acks it */
    run("./iac recv %s w1 3 >%s/o 2>%s/e; "
        "id=$(sed -n 's/.*claim //p' %s/e | tr -d ' \\n'); "
        "grep -q 'claim ' %s/e && printf yes >%s/g; "
        "./iac ack %s w1 \"$id\"",
        room, base, base, base, base, base, room);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "ackjob") == 0, "ack: worker receives the ? task");
    snprintf(path, sizeof path, "%s/g", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "yes") == 0, "ack: recv prints the claim id on stderr");
    /* past the TTL, a done-marked task stays done: nobody re-runs it */
    run("sleep 2; IAC_CLAIM_TTL=1 ./iac recv %s w3 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "ack: an acked task is not re-claimed past TTL");

    /* 14. fork-storm: N workers race one "?" task -> exactly ONE claims it */
    snprintf(room, sizeof room, "%s/r_race", base);
    run("IAC_FROM=hub ./iac send %s '?' -- racejob", room);
    run("for i in $(seq 20); do ./iac recv %s w$i 3 >%s/rc.$i 2>/dev/null & done; wait; "
        "n=0; for i in $(seq 20); do [ -s %s/rc.$i ] && n=$((n+1)); done; printf %%d $n >%s/n",
        room, base, base, base);
    snprintf(path, sizeof path, "%s/n", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "fork-storm: exactly one of 20 workers wins the ? task");

    /* 15. fork-storm: N senders append at once -> all frames land intact and distinct */
    snprintf(room, sizeof room, "%s/r_storm", base);
    run("./iac join %s rdr", room);   /* start at end */
    run("for i in $(seq -w 1 16); do IAC_FROM=s$i ./iac send %s rdr -- storm$i & done; wait",
        room);
    run("rm -f %s/drain; for i in $(seq 16); do ./iac recv %s rdr 3 >>%s/drain 2>/dev/null && echo >>%s/drain; done",
        base, room, base, base);
    run(/* count then distinct-count; grep -c (not `wc -l`, which pads with leading spaces on BSD/macOS) */
        "printf '%%s %%s' \"$(grep -c '^storm' %s/drain)\" \"$(grep '^storm' %s/drain | sort -u | grep -c '^storm')\" >%s/cnt",
        base, base, base);
    snprintf(path, sizeof path, "%s/cnt", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "16 16") == 0, "fork-storm: 16 concurrent senders append 16 intact, distinct frames");

    /* 16. presence-in-recv: parked recv shows online (no beacon), then "seen Ns ago" after */
    snprintf(room, sizeof room, "%s/r_pir", base);
    run("( ./iac recv %s parker 5 >/dev/null 2>&1 ) & rp=$!; sleep 1; "
        "./iac who %s >%s/w1 2>/dev/null; "
        "IAC_FROM=hub ./iac send %s parker -- wake; wait $rp; "
        "./iac who %s >%s/w2 2>/dev/null",
        room, room, base, room, room, base);
    snprintf(path, sizeof path, "%s/w1", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "parker") && strstr(out, "online"),
          "presence-in-recv: a parked recv shows online without a beacon");
    snprintf(path, sizeof path, "%s/w2", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "parker") && strstr(out, "offline") && strstr(out, "seen "),
          "presence-in-recv: who reports last-seen once recv returns");

    /* 17. a hold beacon and a recv on the SAME name coexist (shared lock), not deadlock */
    snprintf(room, sizeof room, "%s/r_coex", base);
    run("./iac hold %s dual & hp=$!; sleep 1; "
        "IAC_FROM=hub ./iac send %s dual -- ping; "
        /* portable watchdog instead of `timeout` (absent on macOS): recv self-bounds
              * at its 3s arg, and the sleep-then-kill caps a hypothetical lock deadlock at 4s */
        "./iac recv %s dual 3 >%s/o 2>/dev/null & rp=$!; "
        "(sleep 4; kill $rp) 2>/dev/null & wp=$!; "
        "wait $rp; printf %%d $? >%s/rc; kill $wp 2>/dev/null; "
        "kill $hp 2>/dev/null",
        room, room, room, base, base);
    snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
    CHECK(strcmp(out, "ping") == 0, "coexist: recv delivers while the agent's own hold beacon is up");
    snprintf(path, sizeof path, "%s/rc", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "0") == 0, "coexist: recv does not deadlock against its own beacon");

    /* 18. ask: send a question and block for the reply in one process (bob echoes it back) */
    snprintf(room, sizeof room, "%s/r_ask", base);
    run("( q=$(./iac recv %s bob 3 2>/dev/null); IAC_FROM=bob ./iac send %s alice -- \"reply:$q\" ) & "
        "sleep 1; IAC_ASK_TIMEOUT=3 IAC_FROM=alice ./iac ask %s bob -- question >%s/o 2>/dev/null; wait",
        room, room, room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "reply:question") == 0, "ask: send-and-await-reply returns the peer's answer");

    /* 19. log -n K: orientation shows only the last K frames, not the whole log */
    snprintf(room, sizeof room, "%s/r_tail", base);
    run("for m in one two three four; do IAC_FROM=x ./iac send %s '*' -- $m; done; "
        "./iac log %s -n 2 >%s/o 2>/dev/null", room, room, base);
    snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "three") && strstr(out, "four") && !strstr(out, "one") && !strstr(out, "two"),
          "log -n K: prints only the last K frames");

    /* 20. recv --follow: stream successive messages for me, skip "?" work, return after idle */
    snprintf(room, sizeof room, "%s/r_follow", base);
    run("( sleep 1; IAC_FROM=x ./iac send %s watch -- alpha; "
        "IAC_FROM=y ./iac send %s '?' -- work; "
        "IAC_FROM=z ./iac send %s watch -- beta ) & "
        "./iac recv %s watch 3 --follow >%s/o 2>/dev/null; wait",
        room, room, room, room, base);
    snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "alpha") && strstr(out, "beta") && !strstr(out, "work"),
          "recv --follow: streams successive messages and skips ? work");

    /* 21. compact: drop frames every reader has passed, shift cursors so recv resumes right */
    snprintf(room, sizeof room, "%s/r_compact", base);
    run("for m in one two three four; do IAC_FROM=x ./iac send %s a -- $m; done; "
        "./iac recv %s a 2 >/dev/null 2>&1; ./iac recv %s a 2 >/dev/null 2>&1; "  /* a reads one,two */
        "./iac compact %s >/dev/null 2>&1; "
        "./iac log %s >%s/lg 2>/dev/null; ./iac recv %s a 2 >%s/nx 2>/dev/null",
        room, room, room, room, room, base, room, base);
    snprintf(path, sizeof path, "%s/lg", base); slurp(path, out, sizeof out);
    CHECK(strstr(out, "three") && strstr(out, "four") && !strstr(out, "one") && !strstr(out, "two"),
          "compact: drops frames every reader has already passed");
    snprintf(path, sizeof path, "%s/nx", base); slurp(path, out, sizeof out);
    CHECK(strcmp(out, "three") == 0, "compact: cursors shift so recv resumes at the right frame");

    /* 22. drain: one non-blocking call returns the whole backlog for me, in order */
    snprintf(room, sizeof room, "%s/r_drain", base);
    run("IAC_FROM=x ./iac send %s a -- one; IAC_FROM=y ./iac send %s a -- two; "
        "IAC_FROM=z ./iac send %s b -- other; IAC_FROM=w ./iac send %s a -- three; "
        "./iac drain %s a >%s/o 2>/dev/null; printf %%d $? >%s/rc",
        room, room, room, room, room, base, base);
    snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
    CHECK(strcmp(out, "one\ntwo\nthree\n") == 0, "drain: returns my whole backlog in order (skips others)");
    snprintf(path, sizeof path, "%s/rc", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "0") == 0, "drain: exit 0 when it delivered messages");
    run("./iac drain %s a >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "drain: exit 1 on an empty box");

    /* 22. who reports a LIVE holder's pid, not a stale stored one: join writes a
     *     pid that dies, then a recv-only park must refresh it (kill -0 the shown pid) */
    snprintf(room, sizeof room, "%s/r_pidlive", base);
    run("./iac join %s x >/dev/null 2>&1; "                 /* roster pid = the join proc, which exits */
        "./iac recv %s x 3 >/dev/null 2>&1 & sleep 1; "     /* a recv-only park holds presence + refreshes pid */
        "p=$(./iac who %s | awk '/^x /{print $4}'); "
        "kill -0 \"$p\" 2>/dev/null && printf alive >%s/o || printf dead >%s/o; wait",
        room, room, room, base, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "alive") == 0, "who: an online member's pid is the live flock holder, not stale");

    /* 23-25. length caps on names and recipient specs (IAC_NAME_MAX 64,
     *     IAC_SPEC_MAX 1024): a validated name/spec must always fit the frame
     *     header, so anything longer is rejected up front rather than silently
     *     truncated at recv's %255[^|] / %4095[^|]. */
    {
        char n64[65], n65[66], big[2048];
        int k; size_t bl = 0;
        memset(n64, 'a', 64); n64[64] = '\0';
        memset(n65, 'a', 65); n65[65] = '\0';

        /* 23. recv <me>: a 64-char name is valid (recv just times out -> exit 1);
         *     a 65-char name is rejected by the usage guard -> exit 2. */
        snprintf(room, sizeof room, "%s/r_recvname", base);
        run("./iac recv %s %s 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, n64, base);
        snprintf(path, sizeof path, "%s/r", base);
        CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "name cap: a 64-char me is accepted (recv times out)");
        run("./iac recv %s %s 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, n65, base);
        CHECK(strcmp(slurp(path, out, sizeof out), "2") == 0, "name cap: a 65-char me is rejected (exit 2)");

        /* 24. IAC_FROM: an over-long sender name is refused and nothing is logged;
         *     a 64-char sender is kept verbatim in the frame header. */
        snprintf(room, sizeof room, "%s/r_fromname", base);
        run("IAC_FROM=%s ./iac send %s dest -- hi 2>/dev/null; printf %%d $? >%s/o; ls %s/log >>%s/o 2>/dev/null", n65, room, base, room, base);
        snprintf(path, sizeof path, "%s/o", base); slurp(path, out, sizeof out);
        CHECK(strcmp(out, "2") == 0, "name cap: a 65-char IAC_FROM is refused (exit 2) and nothing is logged");
        snprintf(room, sizeof room, "%s/r_fromok", base);
        run("IAC_FROM=%s ./iac send %s dest -- hi; ./iac log %s >%s/o 2>/dev/null", n64, room, room, base);
        slurp(path, out, sizeof out);
        CHECK(strncmp(out, n64, 64) == 0 && out[64] == '|', "name cap: a 64-char IAC_FROM is kept verbatim");

        /* 25. recipient spec: a 64-char name is a valid recipient (exit 0); a 65-char
         *     segment is rejected; and a comma-list over 1024 chars total is rejected
         *     even though each segment is valid (16 x 64 + 15 commas = 1039). */
        snprintf(room, sizeof room, "%s/r_spec", base);
        snprintf(path, sizeof path, "%s/r", base);
        run("./iac send %s %s -- hi >/dev/null 2>&1; printf %%d $? >%s/r", room, n64, base);
        CHECK(strcmp(slurp(path, out, sizeof out), "0") == 0, "spec cap: a 64-char recipient name is accepted");
        run("./iac send %s %s -- hi >/dev/null 2>&1; printf %%d $? >%s/r", room, n65, base);
        CHECK(strcmp(slurp(path, out, sizeof out), "2") == 0, "spec cap: a 65-char recipient segment is rejected");
        for (k = 0; k < 16; k++) { if (k) big[bl++] = ','; memcpy(big + bl, n64, 64); bl += 64; }
        big[bl] = '\0';                                   /* 1039 chars, > IAC_SPEC_MAX */
        run("./iac send %s %s -- hi >/dev/null 2>&1; printf %%d $? >%s/r", room, big, base);
        CHECK(strcmp(slurp(path, out, sizeof out), "2") == 0, "spec cap: a comma-list over 1024 chars total is rejected");
    }

    /* 26. recv -a: one wakeup delivers the whole queued burst, in order */
    snprintf(room, sizeof room, "%s/r26", base);
    run("IAC_FROM=X ./iac send %s A -- one; IAC_FROM=Y ./iac send %s A -- two; "
        "IAC_FROM=X ./iac send %s B -- other; IAC_FROM=Y ./iac send %s A -- three",
        room, room, room, room);
    run("./iac recv %s A 3 -a >%s/o 2>/dev/null", room, base);
    snprintf(path, sizeof path, "%s/o", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "one\ntwo\nthree\n") == 0,
          "recv -a: the burst arrives in one return, in order, others' frames skipped");
    run("./iac recv %s A 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "recv -a: cursor advanced past the burst");

    /* 27. recv -e: exit 3 once every other member is stale; never fires alone in the room */
    snprintf(room, sizeof room, "%s/r27", base);
    run("./iac join %s A >/dev/null 2>&1; ./iac join %s B >/dev/null 2>&1", room, room);
    run("./iac recv %s A 8 -e 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    snprintf(path, sizeof path, "%s/r", base);
    CHECK(strcmp(slurp(path, out, sizeof out), "3") == 0, "recv -e: exits 3 when the only peer goes stale");
    snprintf(room, sizeof room, "%s/r27b", base);
    run("./iac join %s A >/dev/null 2>&1", room);
    run("./iac recv %s A 3 -e 1 >/dev/null 2>&1; printf %%d $? >%s/r", room, base);
    CHECK(strcmp(slurp(path, out, sizeof out), "1") == 0, "recv -e: a room with no other member times out normally");

    /* ---- the log survives a killed writer, damage, and compaction ---- */

    /* 28. a sender killed mid-append leaves half a frame (here: a real frame cut short, the end record still at the
     *     frame before it); the next sender cuts it off, and both whole messages arrive */
    snprintf(room, sizeof room, "%s/r28", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; cp $R/log.end $R/e; IAC_FROM=A ./iac send $R B -- half-a-body-that-was-never-finished;"
       " s=$(wc -c <$R/log); truncate -s $((s - 9)) $R/log; cp $R/e $R/log.end; rm $R/e", room);
    HAS("unfinished frame", sh("R=%s; IAC_FROM=A ./iac send $R B -- two 2>&1", room), "torn tail: the next sender reports and removes it");
    IS("one|two|1", sh("R=%s; ./iac recv $R B 1 2>/dev/null; printf '|'; ./iac recv $R B 1 2>/dev/null; printf '|'; ./iac recv $R B 0 >/dev/null 2>&1; printf %%d $?", room),
       "torn tail: the messages around it are delivered, and nothing else");
    IS("0\n", sh("grep -c 'half-a-body' %s/log", room), "torn tail: the half frame is gone from the log");
    /* 28b. killed while still writing the header: the same */
    snprintf(room, sizeof room, "%s/r28b", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; printf 'A|B|17967' >>$R/log; IAC_FROM=A ./iac send $R B -- two 2>/dev/null", room);
    IS("one\ntwo\n", sh("./iac drain %s B 2>%s/e", room, base), "torn header: cut, both messages delivered");
    IS("0\n", sh("grep -c damaged %s/e", base), "torn header: no reader saw damage");

    /* 29. the same with the end record lost: the sender finds the boundary by reading the frames */
    snprintf(room, sizeof room, "%s/r29", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; rm $R/log.end; printf 'A|B|1|100\\nhalf' >>$R/log; IAC_FROM=A ./iac send $R B -- two 2>/dev/null", room);
    IS("one\ntwo\n", sh("./iac drain %s B 2>/dev/null", room), "torn tail, no end record: repaired from the frames themselves");
    IS("51\n", sh("wc -c <%s/log.end | tr -d ' '", room), "the end record is written again");

    /* 30. a sender killed after its append but before recording it: that frame is whole and must stay */
    snprintf(room, sizeof room, "%s/r30", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; cp $R/log.end $R/e; IAC_FROM=A ./iac send $R B -- two; cp $R/e $R/log.end; IAC_FROM=A ./iac send $R B -- three 2>/dev/null", room);
    IS("one\ntwo\nthree\n", sh("./iac drain %s B 2>/dev/null", room), "unrecorded whole frame: kept, not cut");

    /* 31. bytes damaged in the middle: the reader skips to the next whole frame, says so, and goes on */
    snprintf(room, sizeof room, "%s/r31", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; o=$(($(wc -c <$R/log))); IAC_FROM=A ./iac send $R B -- two; IAC_FROM=A ./iac send $R B -- three;"
       " printf '####' | dd of=$R/log bs=1 seek=$o conv=notrunc 2>/dev/null", room);
    IS("one\nthree\n", sh("./iac drain %s B 2>%s/e", room, base), "damaged header: the frames before and after are delivered");
    HAS("damaged", sh("cat %s/e", base), "damaged header: the skip is reported on stderr");
    sh("R=%s; IAC_FROM=A ./iac send $R B -- four", room);
    IS("four", sh("./iac recv %s B 1 2>/dev/null", room), "damaged header: the room keeps working afterwards");

    /* 32. a damaged length that runs a frame into its neighbour: that frame is skipped, not delivered as garbage */
    snprintf(room, sizeof room, "%s/r32", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; IAC_FROM=A ./iac send $R B -- twotwo7; IAC_FROM=A ./iac send $R B -- three; sed -i.bak 's/|7|/|9|/' $R/log; rm -f $R/log.bak", room);
    IS("one\nthree\n", sh("./iac drain %s B 2>/dev/null", room), "damaged length: only the damaged frame is lost");

    /* 33. compact: the new log names its base, cursors and later messages keep working */
    snprintf(room, sizeof room, "%s/r33", base);
    sh("R=%s; for m in one two three; do IAC_FROM=x ./iac send $R a -- $m; done; ./iac recv $R a 1 >/dev/null 2>&1; ./iac recv $R a 1 >/dev/null 2>&1", room);
    sh("R=%s; cp $R/a.cur %s/c0; ./iac compact $R >/dev/null", room, base);
    HAS("#base ", sh("head -c 6 %s/log", room), "compact: the compacted log starts with its base line");
    IS("", sh("cmp %s/a.cur %s/c0 2>&1", room, base), "compact: a cursor is not rewritten");
    IS("three", sh("./iac recv %s a 1 2>/dev/null", room), "compact: the unread frame is still next");
    sh("R=%s; IAC_FROM=x ./iac send $R a -- four", room);
    IS("four", sh("./iac recv %s a 1 2>/dev/null", room), "compact: a send after it lands in the new log and is received");
    IS("1\n", sh("./iac log %s -n 1 | grep -c four", room), "compact: log -n counts frames in a compacted log");

    /* 34. compact keeps mail for a name that has never read, and delivers it later */
    snprintf(room, sizeof room, "%s/r34", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- for-bob; IAC_FROM=x ./iac send $R alice -- for-alice; ./iac recv $R alice 1 >/dev/null 2>&1", room);
    HAS("never read", sh("./iac compact %s", room), "compact: says what it kept and why");
    IS("for-bob", sh("./iac recv %s bob 1 2>/dev/null", room), "compact: unread mail for a new name survives");

    /* 35. compact keeps a claimed, unacked "?" task; past its TTL another worker still gets it */
    snprintf(room, sizeof room, "%s/r35", base);
    sh("R=%s; IAC_FROM=hub ./iac send $R '?' -- jobA; IAC_CLAIM_TTL=1 ./iac recv $R w1 1 >/dev/null 2>&1; ./iac recv $R hub 0 >/dev/null 2>&1; ./iac compact $R >/dev/null; sleep 2", room);
    IS("jobA", sh("IAC_CLAIM_TTL=1 ./iac recv %s w2 2 2>/dev/null", room), "compact: an unacked task survives and is re-claimed");

    /* 36. an acked task is dropped by compact, and a claim id is the same number before and after */
    snprintf(room, sizeof room, "%s/r36", base);
    sh("R=%s; IAC_FROM=hub ./iac send $R w1 -- pad; ./iac recv $R w1 1 >/dev/null 2>&1; IAC_FROM=hub ./iac send $R '?' -- jobB;"
       " ./iac recv $R w1 1 2>%s/e >/dev/null; ./iac recv $R hub 0 >/dev/null 2>&1; ./iac compact $R >/dev/null", room, base);
    IS("0", sh("id=$(sed -n 's/.*claim //p' %s/e); ./iac ack %s w1 $id; printf %%d $?", base, room), "compact: a claim id from before it still acks after it");

    /* 37. a reader parked across a compaction still gets the next message */
    snprintf(room, sizeof room, "%s/r37", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- old; ./iac recv $R bob 1 >/dev/null 2>&1; (./iac recv $R bob 6 >%s/o 2>/dev/null &);"
       " sleep 0.5; ./iac compact $R >/dev/null; IAC_FROM=x ./iac send $R bob -- URGENT; sleep 0.5", room, base);
    IS("URGENT", sh("cat %s/o", base), "compact under a parked recv: the next message wakes it");

    /* 38. a compaction killed before its rename leaves log.new behind: the log is whole and the next compaction works */
    snprintf(room, sizeof room, "%s/r38", base);
    sh("R=%s; IAC_FROM=x ./iac send $R a -- one; IAC_FROM=x ./iac send $R a -- two; ./iac recv $R a 1 >/dev/null 2>&1; printf 'junk' >$R/log.new", room);
    HAS("dropped", sh("./iac compact %s", room), "leftover log.new: compaction still runs");
    IS("two", sh("./iac recv %s a 1 2>/dev/null", room), "leftover log.new: no message lost");

    /* 39. senders racing compactions: every message arrives (none appended to a replaced file) */
    snprintf(room, sizeof room, "%s/r39", base);
    sh("R=%s; for i in 1 2 3 4 5; do IAC_FROM=x ./iac send $R r -- pre$i; done; ./iac drain $R r >/dev/null 2>&1;"
       " for i in $(seq 40); do IAC_FROM=x ./iac send $R r -- m$i & done;"
       " for i in 1 2 3 4 5 6; do ./iac compact $R >/dev/null 2>&1; ./iac drain $R r >>%s/o39 2>/dev/null; done; wait; ./iac drain $R r >>%s/o39 2>/dev/null", room, base, base);
    IS("40\n", sh("sort -u %s/o39 | grep -c '^m'", base), "send against compact: all 40 messages delivered once");

    /* 40. a damaged base line: the end record still places the frames */
    snprintf(room, sizeof room, "%s/r40", base);
    sh("R=%s; IAC_FROM=x ./iac send $R a -- one; IAC_FROM=x ./iac send $R a -- two; ./iac recv $R a 1 >/dev/null 2>&1; ./iac compact $R >/dev/null;"
       " sed -i.bak '1s/^#base/#bqse/' $R/log; rm -f $R/log.bak", room);
    IS("two", sh("./iac recv %s a 1 2>/dev/null", room), "damaged base line: reading goes on from the end record");

    /* 41. a log replaced by a shorter one: a cursor past its end starts over, and says so */
    snprintf(room, sizeof room, "%s/r41", base);
    sh("R=%s; IAC_FROM=x ./iac send $R a -- fresh; echo 99999 >$R/a.cur", room);
    IS("fresh", sh("./iac recv %s a 1 2>%s/e", room, base), "cursor past the end: the log is read from its start");
    HAS("replaced", sh("cat %s/e", base), "cursor past the end: reported");

    /* ---- the wait ---- */

    /* 42. the timeout is wall-clock time, whatever traffic for others passes by */
    snprintf(room, sizeof room, "%s/r42", base);
    IS("1 ok\n", sh("R=%s; (for i in $(seq 60); do IAC_FROM=x ./iac send $R other -- n; done &); s=$(date +%%s);"
                  " ./iac recv $R bob 3 >/dev/null 2>&1; rc=$?; e=$(date +%%s); wait; [ $((e - s)) -ge 3 ] && echo \"$rc ok\" || echo \"$rc after $((e - s))s\"", room),
       "timeout: 3 s means 3 s under traffic addressed to others");

    /* 43. a parked recv sleeps in the kernel: in two idle seconds it is scheduled a handful of times, not twenty (Linux /proc) */
    snprintf(room, sizeof room, "%s/r43", base);
    IS("asleep\n", sh("R=%s; ./iac recv $R bob 5 >/dev/null 2>&1 & p=$!; sleep 2;"
                    " n=$(awk '/^voluntary_ctxt_switches/{print $2}' /proc/$p/status 2>/dev/null); kill $p 2>/dev/null;"
                    " [ -z \"$n\" ] || [ \"$n\" -lt 8 ] && echo asleep || echo \"woke $n times\"", room),
       "wait: a parked recv does not tick");

    /* 44. the first message into a room that has no log yet still wakes a parked recv at once */
    snprintf(room, sizeof room, "%s/r44", base);
    IS("first", sh("R=%s; (./iac recv $R bob 5 >%s/o 2>/dev/null &); sleep 0.3; IAC_FROM=x ./iac send $R bob -- first; sleep 0.3; cat %s/o", room, base, base),
       "wait: the log's creation is an event too");

    /* ---- mistakes are refused, not guessed at ---- */

    /* 45. an IAC_FROM that is not a name is an error, not "anon" */
    snprintf(room, sizeof room, "%s/r45", base);
    IS("2", sh("IAC_FROM='has space' ./iac send %s bob -- hi 2>/dev/null; printf %%d $?", room), "send: a bad IAC_FROM is refused");
    /* 46. an empty message is refused before the room is created (the forgotten-room slip: iac send bob hello) */
    IS("2 no\n", sh("cd %s && %s/iac send bob hello </dev/null 2>/dev/null; printf '%%d ' $?; [ -d bob ] && echo yes || echo no", base, getcwd(path, sizeof path)),
       "send: an empty message is refused and no room appears");
    /* 47. recv: seconds must be a number, options must exist, arguments must not be left over */
    IS("2 2 2 2", sh("R=%s; ./iac recv $R bob 5s 2>/dev/null; printf '%%d ' $?; ./iac recv $R bob -5 2>/dev/null; printf '%%d ' $?;"
                     " ./iac recv $R bob 0 --bogus 2>/dev/null; printf '%%d ' $?; ./iac recv $R bob 0 extra 2>/dev/null; printf %%d $?", room),
       "recv: bad seconds, unknown option, extra argument are all exit 2");
    /* 48. a room that is a file, or a room that does not exist for a read-only verb, is exit 2 and not a timeout */
    IS("2 2 2", sh("touch %s/afile; ./iac recv %s/afile bob 0 2>/dev/null; printf '%%d ' $?; ./iac who %s/nowhere 2>/dev/null; printf '%%d ' $?; ./iac join '' x 2>/dev/null; printf %%d $?", base, base, base),
       "room: a file, a missing room and an empty path are errors");
    /* 49. ack takes only a real claim id held by the caller */
    snprintf(room, sizeof room, "%s/r49", base);
    sh("R=%s; IAC_FROM=hub ./iac send $R '?' -- job; ./iac recv $R w1 1 2>%s/e >/dev/null", room, base);
    IS("2 2 2 0", sh("R=%s; id=$(sed -n 's/.*claim //p' %s/e); ./iac ack $R w1 oops 2>/dev/null; printf '%%d ' $?; ./iac ack $R w1 777 2>/dev/null; printf '%%d ' $?;"
                     " ./iac ack $R w2 $id 2>/dev/null; printf '%%d ' $?; ./iac ack $R w1 $id; printf %%d $?", room, base),
       "ack: a non-number, an unknown id and another member's claim are refused; the holder's ack works");
    IS("1\n", sh("ls %s/claims | wc -l | tr -d ' '", room), "ack: a refused ack plants no claim file");
    /* 50. an unknown command is named */
    HAS("unknown command: frob", sh("./iac frob x 2>&1"), "unknown command: the message names it");

    /* ---- output and cursor failures are loud, and lose nothing ---- */

    /* 51. stdout that cannot be written: exit 2, and the message is still unread */
    snprintf(room, sizeof room, "%s/r51", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- keepme", room);
    if (access("/dev/full", W_OK) == 0) {
        IS("2", sh("./iac recv %s bob 0 >/dev/full 2>/dev/null; printf %%d $?", room), "stdout full: recv exits 2");
        IS("keepme", sh("./iac recv %s bob 0 2>/dev/null", room), "stdout full: the message was not consumed");
    }
    /* 52. a cursor that cannot be written: exit 2 instead of redelivering in silence */
    snprintf(room, sizeof room, "%s/r52", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- once; ./iac join $R carol", room);
    if (getuid() != 0)
        IS("2", sh("R=%s; chmod 500 $R; ./iac recv $R bob 0 >/dev/null 2>&1; printf %%d $?; chmod 700 $R", room), "cursor unwritable: recv exits 2");
    /* 53. drain with stderr and stdout merged keeps each sender line beside its body */
    snprintf(room, sizeof room, "%s/r53", base);
    sh("R=%s; IAC_FROM=a ./iac send $R bob -- one; IAC_FROM=c ./iac send $R bob -- two", room);
    IS("one\n", sh("./iac drain %s bob 2>&1 | sed -n 2p", room), "drain: output is flushed per message");

    /* ---- ask ---- */

    /* 54. a first-time asker is not handed the room's old messages as its reply */
    snprintf(room, sizeof room, "%s/r54", base);
    sh("R=%s; IAC_FROM=a ./iac send $R '*' -- old-news", room);
    IS("1", sh("IAC_ASK_TIMEOUT=1 IAC_FROM=newbie ./iac ask %s nobody -- q 2>/dev/null; printf %%d $?", room), "ask: no backlog as the reply for a new asker");
    /* 55. ask "?": the asker never gets its own question back when the worker's claim expires */
    snprintf(room, sizeof room, "%s/r55", base);
    IS("1", sh("R=%s; (sleep 0.3; IAC_CLAIM_TTL=1 ./iac recv $R w 2 >/dev/null 2>&1) & IAC_CLAIM_TTL=1 IAC_ASK_TIMEOUT=4 IAC_FROM=asker ./iac ask $R '?' -- do-it 2>/dev/null; printf %%d $?; wait", room),
       "ask ?: the asker's own task is not re-delivered to it");

    /* ---- frames carry a sum bound to their offset ---- */

    /* 56. a killed sender whose body is full of frame-looking lines: the next sender cuts the whole torn frame, and none of those lines is delivered */
    snprintf(room, sizeof room, "%s/r56", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; cp $R/log.end $R/e; for i in $(seq 4000); do printf 'x|*|1700000000|5\\nhello\\n'; done | IAC_FROM=A ./iac send $R B;"
       " s=$(wc -c <$R/log); truncate -s $((s - 3000)) $R/log; cp $R/e $R/log.end; rm $R/e; IAC_FROM=A ./iac send $R B -- two 2>/dev/null", room);
    IS("one\ntwo\n", sh("./iac drain %s B 2>/dev/null", room), "torn frame of frame-like text: cut whole, nothing in it delivered");
    /* 57. the same body sent whole arrives byte for byte, and a later reader is not fooled by it either */
    snprintf(room, sizeof room, "%s/r57", base);
    sh("R=%s; for i in $(seq 50); do printf 'x|*|1700000000|5\\nhello\\n'; done >%s/q; IAC_FROM=A ./iac send $R B <%s/q; IAC_FROM=A ./iac send $R B -- after", room, base, base);
    IS("", sh("./iac recv %s B 1 2>/dev/null | cmp - %s/q 2>&1", room, base), "frame-like body: round trip exact");
    IS("after", sh("./iac recv %s B 1 2>/dev/null", room), "frame-like body: the next real frame follows");

    /* 58. an end record with one damaged digit is no record: the last whole frame is not cut */
    snprintf(room, sizeof room, "%s/r58", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- first; IAC_FROM=A ./iac send $R B -- SECOND-WHOLE; sed -i.bak 's/^\\(.\\{19\\}\\)./\\17/' $R/log.end; rm -f $R/log.end.bak; IAC_FROM=A ./iac send $R B -- third 2>%s/e", room, base);
    IS("first\nSECOND-WHOLE\nthird\n", sh("./iac drain %s B 2>/dev/null", room), "damaged end record: no acknowledged frame is truncated");
    IS("", sh("cat %s/e", base), "damaged end record: nothing was cut");

    /* 59. a damaged length in a frame addressed to someone else is caught, reported, and costs only that frame */
    snprintf(room, sizeof room, "%s/r59", base);
    sh("R=%s; IAC_FROM=A ./iac send $R carol -- hi; for i in 1 2 3; do IAC_FROM=A ./iac send $R bob -- m$i; done; sed -i.bak '1s/|2|/|9|/' $R/log; rm -f $R/log.bak", room);
    IS("m1\nm2\nm3\n", sh("./iac drain %s bob 2>%s/e", room, base), "damaged length elsewhere: every later frame is delivered");
    HAS("damaged", sh("cat %s/e", base), "damaged length elsewhere: reported");
    /* 59b. bytes INSERTED into the log (an editor) move every later frame off the offset its sum names: those frames are
     *      reported and skipped, never delivered wrong, and the room takes new messages */
    snprintf(room, sizeof room, "%s/r59b", base);
    sh("R=%s; IAC_FROM=A ./iac send $R carol -- hi; IAC_FROM=A ./iac send $R bob -- shifted; sed -i.bak '1s/|2|/|92|/' $R/log; rm -f $R/log.bak", room);
    IS("1", sh("./iac drain %s bob >/dev/null 2>%s/e; printf %%d $?", room, base), "inserted bytes: the moved frame is not delivered");
    HAS("damaged", sh("cat %s/e", base), "inserted bytes: reported");
    sh("R=%s; IAC_FROM=A ./iac send $R bob -- fresh 2>/dev/null", room);
    IS("fresh", sh("./iac recv %s bob 1 2>/dev/null", room), "inserted bytes: a new message is delivered");
    /* 60. a byte changed inside a body: the frame is withheld and reported, not delivered altered */
    snprintf(room, sizeof room, "%s/r60", base);
    sh("R=%s; IAC_FROM=A ./iac send $R bob -- intact-one; IAC_FROM=A ./iac send $R bob -- payload-body; IAC_FROM=A ./iac send $R bob -- intact-two; sed -i.bak 's/payload-body/pZyload-body/' $R/log; rm -f $R/log.bak", room);
    IS("intact-one\nintact-two\n", sh("./iac drain %s bob 2>%s/e", room, base), "damaged body: withheld, neighbours delivered");
    HAS("damaged", sh("cat %s/e", base), "damaged body: reported");
    /* 61. a changed sender name is caught the same way (the header is in the sum) */
    snprintf(room, sizeof room, "%s/r61", base);
    sh("R=%s; IAC_FROM=alice ./iac send $R bob -- real; IAC_FROM=alice ./iac send $R bob -- next; sed -i.bak '1s/^alice/mallo/' $R/log; rm -f $R/log.bak", room);
    IS("next\n", sh("./iac drain %s bob 2>/dev/null", room), "forged sender: the frame is not delivered");

    /* 62. a log written before frames had sums is read as before, and new frames join it */
    snprintf(room, sizeof room, "%s/r62", base);
    sh("R=%s; mkdir -p $R; printf 'old|bob|1700000000|3\\nabc\\nold|bob|1700000001|3\\ndef\\n' >$R/log; IAC_FROM=new ./iac send $R bob -- ghi", room);
    IS("abc\ndef\nghi\n", sh("./iac drain %s bob 2>/dev/null", room), "old four-field frames: delivered, then the new one");

    /* 63. the base line: a NUL in it, its first byte overwritten, and an absurd value all leave the room readable (log.end keeps a copy of the base) */
    snprintf(room, sizeof room, "%s/r63", base);
    sh("R=%s; for m in one two three; do IAC_FROM=x ./iac send $R a -- $m; done; ./iac recv $R a 1 >/dev/null 2>&1; ./iac compact $R >/dev/null; cp $R/log %s/l63", room, base);
    IS("two", sh("R=%s; printf '\\0' | dd of=$R/log bs=1 seek=3 conv=notrunc 2>/dev/null; ./iac recv $R a 1 2>/dev/null", room), "base line with a NUL: the next frame is delivered");
    IS("three", sh("R=%s; cp %s/l63 $R/log; printf '$' | dd of=$R/log bs=1 seek=0 conv=notrunc 2>/dev/null; ./iac recv $R a 1 2>/dev/null", room, base), "base line's first byte overwritten: still placed");
    sh("R=%s; cp %s/l63 $R/log; sed -i.bak '1s/.*/#base 9223372036854775807 00000000/' $R/log; rm -f $R/log.bak; IAC_FROM=x ./iac send $R a -- four", room, base);
    IS("four", sh("./iac recv %s a 1 2>/dev/null", room), "absurd base: refused, the room goes on");

    /* 64. readers scanning while senders append: nothing is lost and nothing is called damaged */
    snprintf(room, sizeof room, "%s/r64", base);
    sh("R=%s; ./iac join $R r; for s in 1 2 3 4; do (for i in $(seq 150); do IAC_FROM=s$s ./iac send $R r -- s$s-$i; done) & done;"
       " for k in $(seq 200); do ./iac drain $R r >>%s/o64 2>>%s/e64; done; wait; ./iac drain $R r >>%s/o64 2>>%s/e64", room, base, base, base, base);
    IS("600\n", sh("sort -u %s/o64 | grep -c .", base), "read under append: all 600 messages, each once");
    IS("0\n", sh("grep -c damaged %s/e64", base), "read under append: no frame mistaken for damage");

    /* 65. join while a frame is half written starts after the whole frames, not in the middle of one */
    snprintf(room, sizeof room, "%s/r65", base);
    sh("R=%s; IAC_FROM=A ./iac send $R B -- one; printf 'A|B|1|100\\nhalf' >>$R/log; ./iac join $R late; IAC_FROM=A ./iac send $R late -- for-late 2>/dev/null", room);
    IS("for-late", sh("./iac recv %s late 1 2>/dev/null", room), "join beside a torn tail: the next message is received");

    /* 66. an expired claim on my own task does not make my recv tick: it sleeps until something can change */
    snprintf(room, sizeof room, "%s/r66", base);
    IS("asleep\n", sh("R=%s; IAC_FROM=boss ./iac send $R '?' -- t; IAC_CLAIM_TTL=1 ./iac recv $R wk 1 >/dev/null 2>&1; sleep 2;"
                    " IAC_CLAIM_TTL=1 ./iac recv $R boss 5 >/dev/null 2>&1 & p=$!;"
                    " v() { awk '/^voluntary_ctxt_switches/{print $2}' /proc/$p/status 2>/dev/null; };"
                    " sleep 1; a=$(v); sleep 2; b=$(v); kill $p 2>/dev/null;"      /* count once it is parked: start-up has switches of its own */
                    " [ -z \"$b\" ] || [ $((b - a)) -lt 3 ] && echo asleep || echo \"woke $((b - a)) times\"", room),
       "wait: an unstealable expired claim costs no wakeups");

    /* 67. a write limit of zero leaves the roster entry as it was */
    snprintf(room, sizeof room, "%s/r67", base);
    sh("R=%s; ./iac join $R bob; cp $R/roster/bob %s/ro; (ulimit -f 0; ./iac recv $R bob 0 >/dev/null 2>&1)", room, base);
    IS("ok\n", sh("[ -s %s/roster/bob ] && echo ok || echo emptied", room), "full disk: the roster entry is not emptied");

    /* 68. compact removes what a killed compaction left, even when it has nothing to drop */
    snprintf(room, sizeof room, "%s/r68", base);
    sh("R=%s; IAC_FROM=x ./iac send $R a -- one; printf junk >$R/log.new; ./iac compact $R >/dev/null", room);
    IS("gone\n", sh("[ -e %s/log.new ] && echo left || echo gone", room), "leftover log.new: removed by the next compact");

    /* 69. a sender killed mid-append, then a compaction: the compaction cuts the half frame, so later messages are not appended behind it */
    snprintf(room, sizeof room, "%s/r69", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- b1; IAC_FROM=x ./iac send $R carol -- c1; ./iac recv $R bob 1 >/dev/null 2>&1; ./iac recv $R carol 1 >/dev/null 2>&1;"
       " cp $R/log.end $R/e; IAC_FROM=x ./iac send $R carol -- a-long-body-cut-short-by-a-kill; s=$(wc -c <$R/log); truncate -s $((s - 7)) $R/log; cp $R/e $R/log.end; rm $R/e;"
       " ./iac compact $R >/dev/null 2>&1; IAC_FROM=x ./iac send $R bob -- three; IAC_FROM=x ./iac send $R bob -- four", room);
    IS("three\nfour\n", sh("./iac drain %s bob 2>/dev/null", room), "kill, compact, send: nothing sent afterwards is lost");
    /* 70. damage at the very end with no newline after it: the next message still starts on its own line and is delivered */
    snprintf(room, sizeof room, "%s/r70", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- one; IAC_FROM=x ./iac send $R bob -- two; ./iac recv $R bob 1 >/dev/null 2>&1; s=$(wc -c <$R/log);"
       " head -c 20 /dev/zero | dd of=$R/log bs=1 seek=$((s - 20)) conv=notrunc 2>/dev/null; IAC_FROM=x ./iac send $R bob -- three", room);
    IS("three\n", sh("./iac drain %s bob 2>/dev/null", room), "junk tail without a newline: the next message is not swallowed by it");
    /* 71. a summed frame whose closing newline is damaged is still whole (the sum covers the body), and so is the frame after it */
    snprintf(room, sizeof room, "%s/r71", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- one; o=$(wc -c <$R/log); IAC_FROM=x ./iac send $R bob -- two; printf X | dd of=$R/log bs=1 seek=$((o - 1)) conv=notrunc 2>/dev/null", room);
    IS("one\ntwo\n", sh("./iac drain %s bob 2>/dev/null", room), "damaged closing newline: neither frame is lost");
    /* 72. every byte of a compacted log's base line, overwritten in turn (with X, a newline and a bar): the unread frame is always delivered */
    snprintf(room, sizeof room, "%s/r72", base);
    sh("R=%s; for m in one two; do IAC_FROM=x ./iac send $R a -- $m; done; ./iac recv $R a 1 >/dev/null 2>&1; ./iac compact $R >/dev/null; cp $R/log %s/l72; cp $R/a.cur %s/c72", room, base, base);
    IS("0\n", sh("R=%s; n=$(head -1 %s/l72 | wc -c); bad=0; for i in $(seq 0 $((n - 1))); do for b in X '\\n' '|'; do cp %s/l72 $R/log; cp %s/c72 $R/a.cur;"
                " printf \"$b\" | dd of=$R/log bs=1 seek=$i conv=notrunc 2>/dev/null; [ \"$(./iac recv $R a 0 2>/dev/null)\" = two ] || bad=$((bad + 1)); done; done; echo $bad", room, base, base, base),
       "base line: no single overwritten byte loses the unread frame");
    /* 73. a "?" task whose body is damaged is not claimed, and does not hold compaction back */
    snprintf(room, sizeof room, "%s/r73", base);
    sh("R=%s; IAC_FROM=hub ./iac send $R '?' -- taskbody; IAC_FROM=hub ./iac send $R wk -- note; sed -i.bak 's/taskbody/tXskbody/' $R/log; rm -f $R/log.bak; ./iac drain $R wk >/dev/null 2>&1; ./iac recv $R hub 0 >/dev/null 2>&1", room);
    IS("0\n", sh("ls %s/claims 2>/dev/null | wc -l | tr -d ' '", room), "damaged task: not claimed");
    HAS("dropped", sh("./iac compact %s", room), "damaged task: compaction is not pinned by it");
    /* 74. a cursor file that fails its sum: the log is read from its start, and that is said */
    snprintf(room, sizeof room, "%s/r74", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- one; IAC_FROM=x ./iac send $R bob -- two; ./iac recv $R bob 1 >/dev/null 2>&1; sed -i.bak 's/^./9/' $R/bob.cur; rm -f $R/bob.cur.bak", room);
    IS("one\ntwo\n", sh("./iac drain %s bob 2>%s/e", room, base), "damaged cursor: nothing is missed");
    HAS("cursor", sh("cat %s/e", base), "damaged cursor: reported");
    /* 75. a cursor written before cursors had sums is read as it is */
    snprintf(room, sizeof room, "%s/r75", base);
    sh("R=%s; IAC_FROM=x ./iac send $R bob -- one; s=$(wc -c <$R/log); IAC_FROM=x ./iac send $R bob -- two; echo $s >$R/bob.cur", room);
    IS("two\n", sh("./iac drain %s bob 2>/dev/null", room), "old plain cursor: honoured");
    /* 76. in a room that only ever held old four-field frames, damage costs one frame, as it did before sums existed */
    snprintf(room, sizeof room, "%s/r76", base);
    sh("R=%s; mkdir -p $R; for i in 1 2 3 4; do printf 'old|bob|1700000000|2\\nm%%s\\n' $i; done >$R/log; printf '####' | dd of=$R/log bs=1 seek=0 conv=notrunc 2>/dev/null", room);
    IS("m2\nm3\nm4\n", sh("./iac drain %s bob 2>/dev/null", room), "old room: damage in one frame leaves the rest");

    /* 77. damage over a body's last byte and its closing newline costs that frame only: the sound header says where the next begins */
    snprintf(room, sizeof room, "%s/r77", base);
    sh("R=%s; for m in one two three; do IAC_FROM=a ./iac send $R bob $m; done; printf XX | dd of=$R/log bs=1 seek=$(( $(head -1 $R/log | wc -c) + 2 )) conv=notrunc 2>/dev/null", room);
    IS("two\nthree\n", sh("./iac drain %s bob 2>/dev/null", room), "damaged body and newline: the next frame is delivered");
    /* 78. a damaged last frame with a killed sender's partial header after it: the cursor stops before that header, so the frame written over it is read */
    snprintf(room, sizeof room, "%s/r78", base);
    sh("R=%s; IAC_FROM=a ./iac send $R bob one; s=$(wc -c <$R/log); IAC_FROM=a ./iac send $R bob two; printf X | dd of=$R/log bs=1 seek=$((s+1)) conv=notrunc 2>/dev/null; printf 'a|bob|17968' >>$R/log; ./iac drain $R bob >/dev/null 2>&1; IAC_FROM=a ./iac send $R bob three 2>/dev/null", room);
    IS("three\n", sh("./iac drain %s bob 2>/dev/null", room), "partial header after damage: the next send is not skipped");
    /* 79. an empty claim file (a claim cut short by a kill) is not a finished task: it expires and the task is run */
    snprintf(room, sizeof room, "%s/r79", base);
    sh("R=%s; ./iac join $R w; IAC_FROM=a ./iac send $R '?' job; mkdir -p $R/claims; : >$R/claims/0; touch -t 200001010000 $R/claims/0", room);
    IS("job", sh("IAC_CLAIM_TTL=1 ./iac recv %s w 3 2>/dev/null", room), "empty claim file: the task is re-run after the TTL");
    IS("0\n", sh("./iac ack %s w 0 >/dev/null 2>&1; echo $?", room), "and can then be acked");
    /* 80. a claim id is a log offset and may pass 2^31 */
    snprintf(room, sizeof room, "%s/r80", base);
    sh("R=%s; mkdir -p $R; printf '#base 3000000000 eb55c3f5\\n' >$R/log; ./iac join $R w; IAC_FROM=a ./iac send $R '?' job; ./iac recv $R w 0 >/dev/null 2>&1", room);
    IS("0\n", sh("./iac ack %s w 3000000000 >/dev/null 2>&1; echo $?", room), "ack of a claim id above 2^31");
    /* 81. two readers on one name take turns: every message once, no cursor error */
    snprintf(room, sizeof room, "%s/r81", base);
    sh("R=%s; ./iac join $R bob; (for i in $(seq 200); do IAC_FROM=a ./iac send $R bob m$i; done) & "
       "for r in 1 2; do (for i in $(seq 150); do ./iac drain $R bob; done >$R.out$r 2>$R.err$r) & done; wait; ./iac drain $R bob >>$R.out1 2>>$R.err1", room);
    IS("200 200 0\n", sh("R=%s; echo $(cat $R.out1 $R.out2 | wc -l) $(cat $R.out1 $R.out2 | sort -u | wc -l) $(cat $R.err1 $R.err2 | grep -c cursor)", room), "two readers, one name: 200 delivered, 200 distinct, no cursor error");
    /* 82. an absurd IAC_CLAIM_TTL is bounded: a held claim does not make recv spin */
    snprintf(room, sizeof room, "%s/r82", base);
    sh("R=%s; ./iac join $R w; ./iac join $R w2; IAC_FROM=a ./iac send $R '?' job; ./iac recv $R w 0 >/dev/null 2>&1", room);
    IS("idle\n", sh("TIMEFORMAT=%%U; t=$( { time IAC_CLAIM_TTL=10000000000000000 ./iac recv %s w2 1 >/dev/null 2>&1; } 2>&1 ); awk -v t=$t 'BEGIN{print (t < 0.3) ? \"idle\" : \"spun \" t}'", room), "huge claim TTL: recv waits without spinning");
    /* 83. a "?" task that cannot be written to stdout is given back: exit 2, and the next recv gets it */
    snprintf(room, sizeof room, "%s/r83", base);
    sh("R=%s; ./iac join $R w; IAC_FROM=a ./iac send $R '?' job", room);
    IS("2\n", sh("./iac recv %s w 0 1</dev/null 2>/dev/null; echo $?", room), "task to a stdout that cannot be written: exit 2");
    IS("job", sh("./iac recv %s w 2 2>/dev/null", room), "the task is delivered to the next recv");
    /* 84. a closed pipe is a failed write and exit 2, not death by SIGPIPE */
    snprintf(room, sizeof room, "%s/r84", base);
    sh("R=%s; IAC_FROM=a ./iac send $R bob hello; { sleep 0.3; ./iac recv $R bob 0 2>/dev/null; echo $? >$R.rc; } | true", room);
    IS("2\n", sh("cat %s.rc", room), "recv into a closed pipe: exit 2");
    IS("hello", sh("./iac recv %s bob 0 2>/dev/null", room), "and the message stays unread");
    /* 85. compaction and cursor writes keep the room private whatever the umask */
    snprintf(room, sizeof room, "%s/r85", base);
    sh("R=%s; umask 002; ./iac join $R bob; for i in 1 2 3; do IAC_FROM=a ./iac send $R bob m$i; done; ./iac drain $R bob >/dev/null 2>&1; ./iac compact $R >/dev/null", room);
    IS("-rw------- -rw------- ", sh("ls -l %s/log %s/bob.cur | cut -c1-10 | tr '\\n' ' '", room, room), "after compact under umask 002: log and cursor are 0600");
    /* 86. log -n counts frames past a damaged one */
    snprintf(room, sizeof room, "%s/r86", base);
    sh("R=%s; for m in one two three; do IAC_FROM=a ./iac send $R bob $m; done; printf X | dd of=$R/log bs=1 seek=1 conv=notrunc 2>/dev/null", room);
    IS("1\n", sh("./iac log %s -n 1 2>/dev/null | grep -c -e two -e three", room), "log -n 1 after a damaged frame: the last frame only");
    /* 87. log in a room with members and no message yet prints nothing; a path that is no room is an error */
    snprintf(room, sizeof room, "%s/r87", base);
    IS("|0", sh("R=%s; ./iac join $R bob; ./iac log $R -n 5 2>&1; printf '|%%d' $?", room), "log in a joined room with no messages: empty, exit 0");
    IS("2", sh("./iac log %s/nowhere >/dev/null 2>&1; printf %%d $?", base), "log on a path that is no room: exit 2");
    /* 88. tasks lists each "?" with its state: pending, then claimed by its worker, then done */
    snprintf(room, sizeof room, "%s/r88", base);
    sh("R=%s; ./iac join $R w; IAC_FROM=boss ./iac send $R '?' 'build the thing'; IAC_FROM=boss ./iac send $R w 'not a task'", room);
    IS("pending - 0 boss: build the thing\n", sh("./iac tasks %s | cut -d' ' -f2,3,5-", room), "tasks: a fresh task is pending, mail is not listed");
    sh("./iac recv %s w 1 >/dev/null 2>%s.err", room, room);
    IS("claimed w 1 boss: build the thing\n", sh("./iac tasks %s | cut -d' ' -f2,3,5-", room), "tasks: claimed by its worker, one claim");
    sh("R=%s; ./iac ack $R w $(sed -n 's/.*claim //p' $R.err)", room);
    IS("done w 1\n", sh("./iac tasks %s | cut -d' ' -f2,3,5", room), "tasks: done after the ack");
    IS("|0", sh("R=%s/r88b; ./iac join $R w; ./iac tasks $R 2>&1; printf '|%%d' $?", base), "tasks in a room with no message: empty, exit 0");
    /* 89. a task whose holders never ack is delivered IAC_CLAIM_TRIES times, then dead: listed, not delivered, closed by any member's ack */
    snprintf(room, sizeof room, "%s/r89", base);
    sh("R=%s; ./iac join $R a; ./iac join $R b; IAC_FROM=boss ./iac send $R '?' poison; ./iac recv $R a 1 >/dev/null 2>&1", room);
    IS("poison", sh("R=%s; sleep 2; IAC_CLAIM_TTL=1 IAC_CLAIM_TRIES=2 ./iac recv $R b 1 2>$R.err", room), "an expired claim is delivered again: the second try");
    IS("try 2 of 2 claim 0\n", sh("cut -d' ' -f8- %s.err", room), "and recv says which try it is, the id still last");
    HAS("given up after 2 claims", sh("sleep 2; IAC_CLAIM_TTL=1 IAC_CLAIM_TRIES=2 ./iac recv %s a 1 2>&1 >/dev/null", room), "its tries used up: the task is given up, and says so");
    IS("dead 2\n", sh("./iac tasks %s | cut -d' ' -f2,5", room), "tasks: dead after two claims");
    IS("1", sh("sleep 2; IAC_CLAIM_TTL=1 IAC_CLAIM_TRIES=2 ./iac recv %s a 1 >/dev/null 2>&1; printf %%d $?", room), "a dead task is not delivered again");
    IS("0 done\n", sh("R=%s; ./iac ack $R a $(./iac tasks $R | cut -d' ' -f1); printf '%%d ' $?; ./iac tasks $R | cut -d' ' -f2", room), "any member's ack closes a dead task");
    /* 90. a claim file written before the count reads as one try */
    snprintf(room, sizeof room, "%s/r90", base);
    sh("R=%s; ./iac join $R w; IAC_FROM=boss ./iac send $R '?' old; ./iac recv $R w 1 >/dev/null 2>&1; f=$(ls $R/claims/*); printf 'claimed %%s w\\n' $(date +%%s) >$f", room);
    IS("claimed w 1\n", sh("./iac tasks %s | cut -d' ' -f2,3,5", room), "a claim line without a count: one try");
    /* 91. renew restarts the holder's clock: the task is not handed on, and the claim is not a failed try */
    snprintf(room, sizeof room, "%s/r91", base);
    sh("R=%s; ./iac join $R a; ./iac join $R b; IAC_FROM=boss ./iac send $R '?' long; ./iac recv $R a 1 >/dev/null 2>$R.err", room);
    IS("0|1", sh("R=%s; sleep 2; ./iac renew $R a $(sed -n 's/.*claim //p' $R.err); printf '%%d|' $?; IAC_CLAIM_TTL=1 ./iac recv $R b 0 >/dev/null 2>&1; printf %%d $?", room), "renew: the holder keeps a task whose TTL had passed");
    IS("claimed a 1\n", sh("IAC_CLAIM_TTL=1 ./iac tasks %s | cut -d' ' -f2,3,5", room), "renew: still its first claim");
    IS("2", sh("R=%s; ./iac renew $R b $(sed -n 's/.*claim //p' $R.err) 2>/dev/null; printf %%d $?", room), "renew by a member who does not hold it: exit 2");
    IS("2", sh("R=%s; id=$(sed -n 's/.*claim //p' $R.err); ./iac ack $R a $id; ./iac renew $R a $id 2>/dev/null; printf %%d $?", room), "renew of an acked task: exit 2");
    /* 92. with no setting, a task is dead after three claims */
    snprintf(room, sizeof room, "%s/r92", base);
    sh("R=%s; ./iac join $R a; ./iac join $R b; IAC_FROM=boss ./iac send $R '?' poison; ./iac recv $R a 1 >/dev/null 2>&1;"
       " for w in b a; do sleep 2; IAC_CLAIM_TTL=1 ./iac recv $R $w 1 >/dev/null 2>&1; done; sleep 2; IAC_CLAIM_TTL=1 ./iac recv $R b 1 >/dev/null 2>&1", room);
    IS("dead 3\n", sh("./iac tasks %s | cut -d' ' -f2,5", room), "the default: dead after three claims");
    /* 93. a claim that cannot be written is an error, and the task waits: it is not passed over as a peer's */
    snprintf(room, sizeof room, "%s/r93", base);
    sh("R=%s; ./iac join $R w; IAC_FROM=boss ./iac send $R '?' first; ./iac recv $R w 1 >/dev/null 2>&1; IAC_FROM=boss ./iac send $R '?' second; chmod 500 $R/claims", room);
    IS("2", sh("./iac recv %s w 1 >/dev/null 2>&1; printf %%d $?", room), "claims/ not writable: recv exits 2");
    IS("second", sh("R=%s; chmod 700 $R/claims; ./iac recv $R w 1 2>/dev/null", room), "and the task is delivered once claims/ can be written");
    IS("2", sh("R=%s; sleep 2; chmod 500 $R/claims; IAC_CLAIM_TTL=1 ./iac recv $R w 1 >/dev/null 2>&1; printf %%d $?; chmod 700 $R/claims", room), "an expired claim that cannot be taken over: exit 2, not a silent wait");
    /* 94. a claim given back after another worker finished the task leaves it done */
    snprintf(room, sizeof room, "%s/r94", base);
    sh("R=%s; ./iac join $R a; ./iac join $R b; head -c 200000 /dev/zero | tr '\\0' x | IAC_FROM=boss ./iac send $R '?';"
       " ( ./iac recv $R a 1 2>/dev/null | sleep 5 ) &"      /* a's delivery stalls on a pipe nobody reads, then fails */
       " sleep 2; IAC_CLAIM_TTL=1 ./iac recv $R b 1 >/dev/null 2>$R.err; ./iac ack $R b $(sed -n 's/.*claim //p' $R.err); wait", room);
    IS("done b\n", sh("./iac tasks %s | cut -d' ' -f2,3", room), "a stalled worker giving its claim back does not undo another's done");
    /* 95. a task past its last claim reads as dead before any recv marks it, and any member closes it */
    snprintf(room, sizeof room, "%s/r95", base);
    sh("R=%s; ./iac join $R a; ./iac join $R c; IAC_FROM=boss ./iac send $R '?' job; ./iac recv $R a 1 >/dev/null 2>&1; sleep 2", room);
    IS("dead\n", sh("IAC_CLAIM_TTL=1 IAC_CLAIM_TRIES=1 ./iac tasks %s | cut -d' ' -f2", room), "tasks: its only claim expired, so dead");
    IS("0 done c\n", sh("R=%s; IAC_CLAIM_TTL=1 IAC_CLAIM_TRIES=1 ./iac ack $R c $(./iac tasks $R | cut -d' ' -f1); printf '%%d ' $?; ./iac tasks $R | cut -d' ' -f2,3", room), "and a member who never held it closes it");
    /* 96. a claim given back shows no age of decades, and ack of a task another member finished says so */
    snprintf(room, sizeof room, "%s/r96", base);
    sh("R=%s; ./iac join $R a; ./iac join $R b; IAC_FROM=boss ./iac send $R '?' job; ./iac recv $R a 1 1</dev/null 2>/dev/null", room);
    IS("expired a 0s\n", sh("./iac tasks %s | cut -d' ' -f2-4", room), "tasks: a claim given back is expired, age 0");
    sh("R=%s; ./iac recv $R b 1 >/dev/null 2>$R.err; ./iac ack $R b $(sed -n 's/.*claim //p' $R.err)", room);
    HAS("already done", sh("R=%s; ./iac ack $R a $(sed -n 's/.*claim //p' $R.err) 2>&1", room), "ack of a task another member finished: already done");

    run("rm -rf %s", base);
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
