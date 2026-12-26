#!/usr/bin/env bash
# tests_launchd.sh: tests of launchd.sh, the macOS half of time_bridge.sh.
# Hermetic like tests.sh: board, tasks, state and agents are in one temp dir and
# launchctl is a stub that logs its arguments. On Linux this checks the agents
# with the GNU tools; on macOS it also checks the replacements for those tools,
# and the last section loads one real agent when a desktop session is there.
#
# Usage:  bash time/tests_launchd.sh [path-to-iac]      (default ./iac)
# Exit:   0 all passed, 1 a test failed, 77 skipped (no iac binary)

IAC=${1:-./iac}
case $IAC in /*) ;; *) IAC=$(cd "$(dirname "$IAC")" && pwd)/$(basename "$IAC") ;; esac
TB=$(cd "$(dirname "$0")" && pwd)/time_bridge.sh
[ -x "$IAC" ] || { echo "SKIP launchd: no iac binary at $IAC"; exit 77; }

T=$(cd "$(mktemp -d)" && pwd -P) || exit 1
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$T"' EXIT
export IAC IAC_ROOM=$T/room IAC_TASKS=$T/tasks IAC_TIME_HOME=$T/state IAC_TIME_UNITS=$T/agents IAC_TIME_BACKEND=launchd
printf '#!/bin/sh\necho "$*" >>"%s"\n' "$T/lc.log" >"$T/launchctl"; chmod +x "$T/launchctl"
export TIME_LAUNCHCTL=$T/launchctl
mkdir -p "$IAC_TASKS"
"$IAC" join "$IAC_ROOM" hub
D=gui/$(id -u)

pass=0 fail=0
ok()      { if printf '%s' "$3" | grep -qF -- "$2"; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2' in: [$3]"; fi; }
no()      { if printf '%s' "$3" | grep -qF -- "$2"; then fail=$((fail+1)); echo "  FAIL $1: did not expect '$2' in: [$3]"; else pass=$((pass+1)); echo "  ok   $1"; fi; }
okeq()    { if [ "$2" = "$3" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2', got '$3'"; fi; }
okempty() { if [ -z "$2" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected empty, got: [$2]"; fi; }

task()   { local n=$1; shift; printf '%s\n' "$@" >"$IAC_TASKS/$n.task"; }    # task NAME LINE...
add()    { "$TB" add "$1" "$2" hub x >/dev/null 2>&1; }
drain()  { "$IAC" drain "$IAC_ROOM" hub 2>/dev/null; }
logrow() { awk -F'\t' -v t="$1" '$2==t' "$IAC_TIME_HOME/runs.log" 2>/dev/null; }
resof()  { logrow "$1" | tail -1 | cut -f5; }
agent()  { cat "$IAC_TIME_UNITS/iac-time-$1.plist" 2>/dev/null; }
count()  { printf '%s\n' "$2" | grep -c -- "$1"; }
cal()    { local d='<dict>'; while [ $# -gt 0 ]; do d+="<key>$1</key><integer>$2</integer>"; shift 2; done; printf '%s</dict>' "$d"; }
stamp()  { if date -v+1d +%s >/dev/null 2>&1; then date -v+1d "+$1"; else date -d tomorrow "+$1"; fi; }

echo "launchd: schedules"
# an interval becomes StartInterval in seconds
add e1 "every 15m";        ok "every 15m" "<key>StartInterval</key><integer>900</integer>" "$(agent e1)"
add e2 "every 2 hours";    ok "every 2 hours" "<integer>7200</integer>" "$(agent e2)"
add e3 "every 30 seconds"; ok "every 30 seconds" "<integer>30</integer>" "$(agent e3)"
add e4 "every 1 day";      ok "every 1 day" "<integer>86400</integer>" "$(agent e4)"
# a clock schedule becomes calendar entries, one per day it names
add c1 "daily 08:00";      ok "daily" "$(cal Hour 8 Minute 0)" "$(agent c1)"
add c2 "weekdays 08:00";   okeq "weekdays: five entries" 5 "$(count '<key>Weekday</key>' "$(agent c2)")"
ok "weekdays: Monday" "$(cal Weekday 1 Hour 8 Minute 0)" "$(agent c2)"; ok "weekdays: Friday" "$(cal Weekday 5 Hour 8 Minute 0)" "$(agent c2)"
add c3 "weekends 10:00";   ok "weekends: Saturday" "$(cal Weekday 6 Hour 10 Minute 0)" "$(agent c3)"; ok "weekends: Sunday" "$(cal Weekday 0 Hour 10 Minute 0)" "$(agent c3)"
add c4 "Mon 09:00";        ok "weekday name" "$(cal Weekday 1 Hour 9 Minute 0)" "$(agent c4)"
add c5 "hourly";           ok "hourly" "$(cal Minute 0)" "$(agent c5)"
add c6 "every Friday 5pm"; ok "every Friday 5pm" "$(cal Weekday 5 Hour 17 Minute 0)" "$(agent c6)"
add c7 "weekly";           ok "weekly" "$(cal Weekday 1 Hour 0 Minute 0)" "$(agent c7)"
add c8 "monthly";          ok "monthly" "$(cal Day 1 Hour 0 Minute 0)" "$(agent c8)"
# a range of day names may wrap past Saturday
add c9 "sat..mon 07:30";   okeq "day range: three entries" 3 "$(count '<key>Weekday</key>' "$(agent c9)")"; ok "day range wraps to Monday" "$(cal Weekday 1 Hour 7 Minute 30)" "$(agent c9)"
# what launchd cannot hold is refused, and no task file is left behind
out=$("$TB" add x1 "Mon..Fri 08:00 Europe/Paris" hub x 2>&1); okeq "time zone: exit 2" 2 $?; ok "time zone: says so" "cannot read schedule" "$out"
out=$("$TB" add x2 "*-*-01 08:00" hub x 2>&1);  okeq "systemd date pattern: exit 2" 2 $?
out=$("$TB" add x3 "daily 25:00" hub x 2>&1);   okeq "hour 25: exit 2" 2 $?
out=$("$TB" add x4 "funday 08:00" hub x 2>&1);  okeq "unknown day: exit 2" 2 $?
out=$("$TB" add x5 "sometimes" hub x 2>&1);     okeq "nonsense: exit 2" 2 $?
okeq "refused add writes no task file" "" "$(ls "$IAC_TASKS" | grep '^x')"
# macOS itself accepts every generated agent
if command -v plutil >/dev/null 2>&1; then
    bad=''; for f in "$IAC_TIME_UNITS"/*.plist; do plutil -lint "$f" >/dev/null 2>&1 || bad+="$f "; done
    okempty "plutil accepts every agent" "$bad"
fi

echo "launchd: add, remove, install"
# the agent runs the task through the shared environment file
ok "agent: label" "<key>Label</key><string>iac-time-c1</string>" "$(agent c1)"
ok "agent: runs the task" "<string>$TB</string><string>c1</string>" "$(agent c1)"
envf=$IAC_TIME_UNITS/iac-time.env
okeq "env file: room" "$IAC_ROOM" "$(sh -c '. "$1"; printf %s "$IAC_ROOM"' sh "$envf")"
okeq "env file: tasks" "$IAC_TASKS" "$(sh -c '. "$1"; printf %s "$IAC_TASKS"' sh "$envf")"
okeq "env file: state" "$IAC_TIME_HOME" "$(sh -c '. "$1"; printf %s "$IAC_TIME_HOME"' sh "$envf")"
# add loads the agent
ok "launchctl bootstrap" "bootstrap $D $IAC_TIME_UNITS/iac-time-c1.plist" "$(cat "$T/lc.log")"
# remove deletes the task file and its agent, and unloads it
"$TB" remove c5 >/dev/null 2>&1
okeq "remove: task file gone" "" "$(ls "$IAC_TASKS" | grep '^c5\.')"; okeq "remove: agent gone" "" "$(agent c5)"
: >"$T/lc.log"; "$TB" remove c4 >/dev/null 2>&1
okeq "remove: unloads that agent only" "bootout $D/iac-time-c4" "$(cat "$T/lc.log")"
# adding a task does not reload the others
: >"$T/lc.log"; add n1 hourly
no "unchanged agent not reloaded" "iac-time-c1" "$(cat "$T/lc.log")"; ok "new agent loaded" "bootstrap $D $IAC_TIME_UNITS/iac-time-n1.plist" "$(cat "$T/lc.log")"
# a hand-edited schedule is flagged by list and reaches the agent on install
task c1 "when: daily 09:30" "to: hub" "" "x"
ok "list: edited flagged" "EDITED: run install" "$("$TB" list | grep '^c1')"
"$TB" install >/dev/null 2>&1
ok "install picks up an edit" "$(cal Hour 9 Minute 30)" "$(agent c1)"; no "list: flag cleared" "EDITED" "$("$TB" list | grep '^c1')"
# a second task directory is refused, so it cannot prune the first one's agents
out=$(IAC_TASKS=$T/other "$TB" install 2>&1); okeq "other task dir: exit 2" 2 $?; ok "other task dir: says whose" "another task directory" "$out"
ok "other task dir: agents intact" "StartCalendarInterval" "$(agent c1)"
out=$(IAC_TASKS=$IAC_TASKS/ "$TB" install 2>&1); okeq "trailing slash is the same directory" 0 $?
# pause drops the agent and keeps the task; resume brings it back
"$TB" pause c1 >/dev/null 2>&1;  okeq "pause: agent gone" "" "$(agent c1)"; ok "pause: shown in list" "PAUSED" "$("$TB" list | grep '^c1')"
"$TB" resume c1 >/dev/null 2>&1; ok "resume: agent back" "$(cal Hour 9 Minute 30)" "$(agent c1)"
# set changes the agent
"$TB" set e1 when "every 5m" >/dev/null 2>&1; ok "set when: agent follows" "<integer>300</integer>" "$(agent e1)"
# a path with a quote and XML characters survives the env file and the agent
mkdir -p "$T/u2"; od="a'b&c<d"
IAC_TIME_UNITS=$T/u2 IAC_TIME_HOME="$T/$od" "$TB" install >/dev/null 2>&1
okeq "env file quoting" "$T/$od" "$(sh -c '. "$1"; printf %s "$IAC_TIME_HOME"' sh "$T/u2/iac-time.env")"
ok "agent quoting" "a'b&amp;c&lt;d/launchd.log" "$(cat "$T/u2/iac-time-c1.plist")"
if command -v plutil >/dev/null 2>&1; then plutil -lint "$T/u2/iac-time-c1.plist" >/dev/null 2>&1; okeq "plutil accepts the quoted agent" 0 $?; fi
rm -f "$IAC_TASKS"/*.task; "$TB" install >/dev/null 2>&1; drain >/dev/null
okeq "install with no tasks: no agents left" "" "$(ls "$IAC_TIME_UNITS" | grep plist)"

echo "launchd: run"
# a firing posts the message and names a result file in the task's store
task p1 "when: hourly" "to: hub" "" "Prepare the brief."
"$TB" run p1 2>/dev/null; okeq "run exits 0" 0 $?
out=$(drain); ok "tagged message" "[time:p1] Prepare the brief." "$out"
res=$(resof p1); ok "message names the result file" "Write the result to: $res" "$out"; ok "result path is in the store" "$IAC_TIME_HOME/p1/" "$res"
ok "status: posted" "posted" "$("$TB" status | grep ' p1 ')"
echo "the brief" >"$res"; ok "status: done once the file exists" "done" "$("$TB" status | grep ' p1 ')"
ok "list: fired today" "last fired: $(date +%Y-%m-%d)" "$("$TB" list | grep '^p1')"
# a check decides: 0 posts, 1 is silent, another exit is a failure
task k0 "when: every 15m" "to: hub" 'check: echo "used 93%"' "" "Disk high."
"$TB" run k0 2>/dev/null; ok "check 0: output appended" "used 93%" "$(drain)"
task k1 "when: every 15m" "to: hub" "check: exit 1" "" "never"
"$TB" run k1 2>/dev/null; okeq "check 1: exit 0" 0 $?; okempty "check 1: no message" "$(drain)"
task k7 "when: every 15m" "to: hub" "check: echo boom >&2; exit 7" "" "x"
"$TB" run k7 2>/dev/null; okeq "check 7: exit 1" 1 $?; out=$(drain); ok "check 7: FAILED notice" "FAILED: check exited 7" "$out"; ok "check 7: stderr shown" "boom" "$out"
# a check that hangs is cut off, also when it ignores the stop signal
task kt "when: every 15m" "to: hub" "check: sleep 30" "" "x"
TIME_CHECK_TIMEOUT=1 "$TB" run kt 2>/dev/null; okeq "check timeout: exit 1" 1 $?
out=$(drain); ok "check timeout: reported" "FAILED: check exited 124" "$out"; no "check timeout: no shell noise" "Terminated" "$out"
task ks "when: every 15m" "to: hub" 'check: trap "" TERM; sleep 20' "" "x"
s0=$(date +%s); TIME_CHECK_TIMEOUT=1 "$TB" run ks 2>/dev/null; [ $(( $(date +%s) - s0 )) -lt 12 ]; okeq "stubborn check is ended" 0 $?; drain >/dev/null
# with the recipient offline the command runs and its output is the result
task o1 "when: hourly" "to: hub" 'offline: echo "saw $TIME_TASK"' "" "Summarise."
"$TB" run o1 2>/dev/null; out=$(drain); ok "offline: done notice" "[time:o1] done while you were offline." "$out"
okeq "offline: log running then done" "running done" "$(logrow o1 | cut -f3 | paste -sd' ' -)"; ok "offline: output in the result file" "saw o1" "$(cat "$(resof o1)")"
# result prints the newest result of a task
task o1 "when: hourly" "to: hub" 'offline: echo second' "" "x"; "$TB" run o1 2>/dev/null; drain >/dev/null
out=$("$TB" result o1); ok "result: latest content" "second" "$out"; no "result: not an older one" "saw o1" "$out"

echo "launchd: lock"
# a second firing of a task that is still running is skipped
task l1 "when: hourly" "to: hub" "offline: sleep 4; echo slow" "" "x"
"$TB" run l1 2>/dev/null & sleep 0.5
ok "status: running" "running" "$("$TB" status | grep ' l1 ')"
out=$("$TB" run l1 2>&1); okeq "overlap: exit 0" 0 $?; ok "overlap: says skipped" "still running, skipped" "$out"
wait; drain >/dev/null
okeq "overlap: one run recorded" "running done" "$(logrow l1 | cut -f3 | paste -sd' ' -)"
# the lock is free again, and a run marked running with nothing holding the task shows as died
"$TB" run l1 >/dev/null 2>&1 & sleep 0.5; out=$("$TB" run p1 2>&1); no "another task is not locked" "still running" "$out"; wait; drain >/dev/null
printf '2026-01-01T00:00:00\tl1\trunning\thub\t%s\n' "$T/ghost.md" >>"$IAC_TIME_HOME/runs.log"
ok "status: died" "died" "$("$TB" status | grep ghost.md)"
# a background child of an offline command does not keep the task locked
task l2 "when: hourly" "to: hub" 'offline: (sleep 5 >/dev/null 2>&1 &); echo started' "" "x"
"$TB" run l2 2>/dev/null; out=$("$TB" run l2 2>&1); no "background child does not block the next firing" "still running" "$out"; drain >/dev/null
# a lock directory left by an older version, its pid now another process's, does not block the task
if ! command -v flock >/dev/null 2>&1; then
    rm -f "$IAC_TASKS/.l2.lock"; mkdir "$IAC_TASKS/.l2.lock"; echo $$ >"$IAC_TASKS/.l2.lock/pid"
    out=$("$TB" run l2 2>&1); no "an old lock directory does not block" "still running" "$out"; drain >/dev/null
fi
# remove clears the task's lock with it
"$TB" remove l1 >/dev/null 2>&1; okeq "remove: no lock left" "" "$(ls -a "$IAC_TASKS" | grep 'l1')"

echo "launchd: one-time tasks"
sched() { "$TB" add "$1" "$2" hub x >/dev/null 2>&1 && sed -n 's/^when: //p' "$IAC_TASKS/$1.task"; }
# a relative time is stored as a date; the agent holds its month, day, hour and minute, and also starts at login
w=$(sched q1 'in 20m'); ok "in 20m: stored as a date" "at 20" "$w"
ok "one-time: calendar entry" "<key>Month</key>" "$(agent q1)"; ok "one-time: starts at login too" "<key>RunAtLoad</key><true/>" "$(agent q1)"
no "repeating task does not start at login" "RunAtLoad" "$(agent p1)$(add rr hourly; agent rr)"
okeq "tomorrow 9am" "at $(stamp %Y-%m-%d) 09:00:00" "$(sched q2 'tomorrow 9am')"
okeq "explicit date" "at 2099-12-24 18:00:00" "$(sched q3 'at 2099-12-24 18:00')"
ok "explicit date: entry" "$(cal Month 12 Day 24 Hour 18 Minute 0)" "$(agent q3)"
okeq "date alone is midnight" "at 2099-12-24 00:00:00" "$(sched q3b 'at 2099-12-24')"
# a time already past, or a date that does not exist, is refused
out=$("$TB" add q4 "at 2001-01-01 00:00" hub x 2>&1); okeq "past time: exit 2" 2 $?; ok "past time: says so" "has passed" "$out"
out=$("$TB" add q4 "at 2099-02-31 10:00" hub x 2>&1); okeq "February 31: exit 2" 2 $?
# a task that has reached its time retires after firing: file kept as .done, agent gone
task q6 "when: at 2001-01-01 00:00:00" "to: hub" "" "once"; "$TB" install >/dev/null 2>&1
"$TB" run q6 2>/dev/null; ok "one-time: fired" "[time:q6] once" "$(drain)"
okeq "one-time: task retired" "q6.task.done" "$(ls "$IAC_TASKS" | grep '^q6')"; okeq "one-time: agent gone" "" "$(agent q6)"
# fired by hand before its date it posts and stays scheduled
"$TB" run q3 2>/dev/null; ok "by hand before the date: posts" "[time:q3]" "$(drain)"; okeq "by hand before the date: kept" "q3.task" "$(ls "$IAC_TASKS" | grep '^q3\.')"
# started by launchd before its date (at login, or a year early) it stays silent and scheduled
IAC_TIME_FIRED=1 "$TB" run q3 2>/dev/null; okeq "launchd before the date: exit 0" 0 $?
okempty "launchd before the date: silent" "$(drain)"; okeq "launchd before the date: kept" "q3.task" "$(ls "$IAC_TASKS" | grep '^q3\.')"
# started by launchd within the last minute it waits for the date, fires and retires; its own agent is unloaded last
add q7 "in 3s"; : >"$T/lc.log"; s0=$(date +%s)
IAC_TIME_FIRED=1 "$TB" run q7 2>/dev/null; ok "last minute: fires" "[time:q7]" "$(drain)"
[ $(( $(date +%s) - s0 )) -ge 1 ]; okeq "last minute: waited for the date" 0 $?
okeq "last minute: retired" "q7.task.done" "$(ls "$IAC_TASKS" | grep '^q7')"; okeq "retired task unloads itself" "bootout $D/iac-time-q7" "$(tail -1 "$T/lc.log")"

echo "launchd: prune and help"
mkdir -p "$IAC_TIME_HOME/old"; echo o >"$IAC_TIME_HOME/old/20200101-000000.md"; touch -t 202001010000 "$IAC_TIME_HOME/old/20200101-000000.md"
printf '2020-01-01T00:00:00\told\tdone\thub\t%s\n' "$IAC_TIME_HOME/old/20200101-000000.md" >>"$IAC_TIME_HOME/runs.log"
out=$("$TB" prune 30); ok "prune: reports" "1 result file(s)" "$out"
okeq "prune: the old log line is gone" 0 "$(grep -c '^2020' "$IAC_TIME_HOME/runs.log")"; ok "prune: today's log lines stay" "o1" "$(cat "$IAC_TIME_HOME/runs.log")"
okeq "prune: the old result file is gone" "" "$(ls "$IAC_TIME_HOME/old")"
out=$("$TB" help 2>&1); okeq "help: exit 0" 0 $?; ok "help: full reference" "A task file" "$out"

# One real agent, where a desktop session can load it: launchd starts the task, which posts and unloads itself.
if [ "$(uname -s)" = Darwin ] && launchctl print "$D" >/dev/null 2>&1; then
    echo "launchd: a real agent"
    n=iactest$$
    export IAC_TASKS=$T/rtasks IAC_TIME_UNITS=$T/ragents             # its own, so no other test task is loaded
    env -u TIME_LAUNCHCTL "$TB" add "$n" "in 5s" hub "from launchd" >/dev/null 2>"$T/real.err"
    out=$("$IAC" recv "$IAC_ROOM" hub 40 2>&1); ok "real agent: fired by launchd" "[time:$n] from launchd" "$out"
    i=0; while launchctl print "$D/iac-time-$n" >/dev/null 2>&1 && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
    okeq "real agent: retired" "$n.task.done" "$(ls "$IAC_TASKS" | grep "^$n")"
    [ $i -lt 10 ]; okeq "real agent: unloaded within 10 s" 0 $?
    if [ "$fail" -ne 0 ]; then
        echo "  launchd said: $(cat "$T/real.err" "$IAC_TIME_HOME/launchd.log" 2>/dev/null)"
        echo "  state: $(launchctl print "$D/iac-time-$n" 2>&1 | grep -E 'state|pid|runs|last exit|path' | tr -s '\t\n' '  ')"
        echo "  agents dir: $(ls "$IAC_TIME_UNITS")"
        echo "  bootout by hand: $(launchctl bootout "$D/iac-time-$n" 2>&1; echo "exit $?")"
        sleep 1; echo "  after: $(launchctl print "$D/iac-time-$n" 2>&1 | head -1)"
    fi
    launchctl bootout "$D/iac-time-$n" 2>/dev/null
fi

echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
