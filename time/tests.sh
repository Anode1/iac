#!/usr/bin/env bash
# tests.sh: end-to-end tests of time_bridge.sh, the script through the shell.
# Hermetic: the board, the task directory, the state directory and the systemd
# unit directory are all in one temp dir, and systemctl is a stub that logs its
# arguments, so a run never touches the user's timers or board.
#
# Usage:  bash time/tests.sh [path-to-iac]      (default ./iac)
# Exit:   0 all passed, 1 a test failed, 77 skipped (a tool this needs is absent)

IAC=${1:-./iac}
case $IAC in /*) ;; *) IAC=$(cd "$(dirname "$IAC")" && pwd)/$(basename "$IAC") ;; esac
TB=$(cd "$(dirname "$0")" && pwd)/time_bridge.sh
for tool in flock timeout systemd-analyze awk; do
    command -v "$tool" >/dev/null 2>&1 || { echo "SKIP time bridge: no $tool"; exit 77; }
done
[ -x "$IAC" ] || { echo "SKIP time bridge: no iac binary at $IAC"; exit 77; }

T=$(mktemp -d) || exit 1
trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$T"' EXIT
export IAC IAC_ROOM=$T/room IAC_TASKS=$T/tasks IAC_TIME_HOME=$T/state IAC_TIME_UNITS=$T/units
printf '#!/bin/sh\necho "$*" >>"%s"\n' "$T/systemctl.log" >"$T/systemctl"
printf '#!/bin/sh\necho "$*" >>"%s"; cat >>"%s"\n' "$T/mail.log" "$T/mail.body" >"$T/mailer"
printf '#!/bin/sh\nexit 1\n' >"$T/badmailer"
chmod +x "$T/systemctl" "$T/mailer" "$T/badmailer"
export TIME_SYSTEMCTL=$T/systemctl TIME_MAILER=$T/mailer
mkdir -p "$IAC_TASKS" "$T/proj dir"
"$IAC" join "$IAC_ROOM" hub

pass=0 fail=0
ok()      { if printf '%s' "$3" | grep -qF -- "$2"; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2' in: [$3]"; fi; }
no()      { if printf '%s' "$3" | grep -qF -- "$2"; then fail=$((fail+1)); echo "  FAIL $1: did not expect '$2' in: [$3]"; else pass=$((pass+1)); echo "  ok   $1"; fi; }
okeq()    { if [ "$2" = "$3" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected '$2', got '$3'"; fi; }
okempty() { if [ -z "$2" ]; then pass=$((pass+1)); echo "  ok   $1"; else fail=$((fail+1)); echo "  FAIL $1: expected empty, got: [$2]"; fi; }

task()   { local n=$1; shift; printf '%s\n' "$@" >"$IAC_TASKS/$n.task"; }    # task NAME LINE...
drain()  { "$IAC" drain "$IAC_ROOM" hub 2>/dev/null; }
logrow() { awk -F'\t' -v t="$1" '$2==t' "$IAC_TIME_HOME/runs.log" 2>/dev/null; }  # this task's log lines
resof()  { logrow "$1" | tail -1 | cut -f5; }                                # its latest result path
timer()  { cat "$IAC_TIME_UNITS/iac-time-$1.timer" 2>/dev/null; }

echo "schedules"
# every N unit becomes a repeating monotonic timer in systemd's own span letters
"$TB" add e1 "every 15m" hub x >/dev/null 2>&1;        ok "every 15m" "OnUnitActiveSec=15m" "$(timer e1)"
"$TB" add e2 "every 2 hours" hub x >/dev/null 2>&1;    ok "every 2 hours" "OnUnitActiveSec=2h" "$(timer e2)"
"$TB" add e3 "every 30 seconds" hub x >/dev/null 2>&1; ok "every 30 seconds" "OnUnitActiveSec=30s" "$(timer e3)"
"$TB" add e4 "every 1 day" hub x >/dev/null 2>&1;      ok "every 1 day" "OnUnitActiveSec=1d" "$(timer e4)"
# an interval timer has no Persistent line: there is no missed clock time to catch up
no "interval timer is not Persistent" "Persistent" "$(timer e1)"
# the plain-word clock forms map to calendar expressions
"$TB" add c1 "daily 08:00" hub x >/dev/null 2>&1;      ok "daily" "OnCalendar=*-*-* 08:00" "$(timer c1)"
"$TB" add c2 "weekdays 08:00" hub x >/dev/null 2>&1;   ok "weekdays" "OnCalendar=Mon..Fri 08:00" "$(timer c2)"
"$TB" add c3 "weekends 10:00" hub x >/dev/null 2>&1;   ok "weekends" "OnCalendar=Sat,Sun 10:00" "$(timer c3)"
# anything else is handed to systemd as written
"$TB" add c4 "Mon 09:00" hub x >/dev/null 2>&1;        ok "weekday name" "OnCalendar=Mon 09:00" "$(timer c4)"
"$TB" add c5 "hourly" hub x >/dev/null 2>&1;           ok "hourly" "OnCalendar=hourly" "$(timer c5)"
# a clock schedule catches up after downtime
ok "calendar timer is Persistent" "Persistent=true" "$(timer c1)"
# every generated timer is one systemd itself accepts
bad=''; for f in "$IAC_TIME_UNITS"/iac-time-*.timer; do
    sed -n 's/^OnCalendar=//p' "$f" | while IFS= read -r c; do systemd-analyze calendar "$c" >/dev/null 2>&1 || echo "$c"; done
done >"$T/badcal"; okempty "systemd accepts every calendar line" "$(cat "$T/badcal")"
# wording systemd cannot read is refused, and no task file is left behind
out=$("$TB" add x1 "every 3 months" hub x 2>&1); okeq "bad interval: exit 2" 2 $?
ok "bad interval: says so" "cannot read schedule" "$out"
out=$("$TB" add x2 "sometimes" hub x 2>&1);      okeq "nonsense schedule: exit 2" 2 $?
okeq "refused add writes no task file" "" "$(ls "$IAC_TASKS" | grep -E '^x[12]\.task' )"

echo "add, list, remove, install"
# add writes headers, a blank line, then the message
okeq "task file content" "when: daily 08:00|to: hub||x" "$(paste -sd'|' "$IAC_TASKS/c1.task")"
# add takes the message from stdin when no words are given
printf 'line one\nline two\n' | "$TB" add s1 hourly hub >/dev/null 2>&1
ok "message from stdin" "line two" "$(cat "$IAC_TASKS/s1.task")"
# the service template carries the room, task dir and state dir the timer needs
svc=$(cat "$IAC_TIME_UNITS/iac-time@.service")
ok "service: room" "IAC_ROOM=$IAC_ROOM" "$svc"; ok "service: tasks" "IAC_TASKS=$IAC_TASKS" "$svc"
ok "service: state" "IAC_TIME_HOME=$IAC_TIME_HOME" "$svc"; ok "service: runs the task" "run %i" "$svc"
# add enables and restarts the task's timer through systemctl
ok "systemctl enable" "enable --quiet iac-time-c1.timer" "$(cat "$T/systemctl.log")"
ok "systemctl restart" "restart iac-time-c1.timer" "$(cat "$T/systemctl.log")"
# list names each task with its schedule and recipient, and "never" before a firing
out=$("$TB" list); ok "list row" "c2" "$out"; ok "list schedule" "weekdays 08:00" "$out"; ok "list: never fired" "last fired: never" "$out"
# remove deletes the task file and its timer, and disables the timer
"$TB" remove c5 >/dev/null 2>&1
okeq "remove: task file gone" "" "$(ls "$IAC_TASKS" | grep '^c5\.')"
okeq "remove: timer gone" "" "$(ls "$IAC_TIME_UNITS" | grep 'c5')"
ok "remove: timer disabled" "disable --now iac-time-c5.timer" "$(cat "$T/systemctl.log")"
no "remove: other timers stay" "disable --now iac-time-c1.timer" "$(cat "$T/systemctl.log")"
# a hand-edited schedule reaches the timer on install
sed -i 's/^when: .*/when: daily 09:30/' "$IAC_TASKS/c1.task"; "$TB" install >/dev/null 2>&1
ok "install picks up an edit" "OnCalendar=*-*-* 09:30" "$(timer c1)"
# a second task directory is refused, so it cannot prune the first one's timers
out=$(IAC_TASKS=$T/other "$TB" install 2>&1); okeq "other task dir: exit 2" 2 $?
ok "other task dir: says whose" "another task directory" "$out"
ok "other task dir: timers intact" "OnCalendar" "$(timer c1)"
rm -f "$IAC_TASKS"/*.task; "$TB" install >/dev/null 2>&1; drain >/dev/null

echo "run: plain"
# a firing posts the message, tagged with the task name, from the name "time"
task p1 "when: hourly" "to: hub" "" "Prepare the brief." "Second line."
"$TB" run p1 2>/dev/null; okeq "run exits 0" 0 $?
out=$("$IAC" drain "$IAC_ROOM" hub 2>&1); ok "tagged message" "[time:p1] Prepare the brief." "$out"; ok "multi-line body kept" "Second line." "$out"
ok "sent as time" "from time to hub" "$out"
# the message names a result file, and the log records the firing as posted
res=$(resof p1); ok "message names the result file" "Write the result to: $res" "$out"
okeq "log: posted" "posted" "$(logrow p1 | cut -f3)"
ok "result path is in the task's own store" "$IAC_TIME_HOME/p1/" "$res"
# status shows posted until the agent writes the file, then done
ok "status: posted" "posted" "$("$TB" status | grep ' p1 ')"
echo "the brief" >"$res"; ok "status: done once the file exists" "done" "$("$TB" status | grep ' p1 ')"
# list shows that it fired
no "list: fired" "last fired: never" "$("$TB" list | grep '^p1')"
# a body that looks like an option is still sent as text
task p2 "when: hourly" "to: hub" "" "-n --not-an-option"
"$TB" run p2 2>/dev/null; ok "body starting with a dash" "[time:p2] -n --not-an-option" "$(drain)"
# comment lines among the headers are skipped
task p3 "# a note" "when: hourly" "to: hub" "" "commented"
"$TB" run p3 2>/dev/null; ok "header comment skipped" "[time:p3] commented" "$(drain)"

echo "run: check"
# exit 0 posts, with the check's output appended
task k0 "when: every 15m" "to: hub" 'check: echo "used 93%"' "" "Disk high."
"$TB" run k0 2>/dev/null; out=$(drain); ok "check 0: posts" "[time:k0] Disk high." "$out"; ok "check 0: output appended" "used 93%" "$out"
# exit 1 is silent: no message, no log line, but the firing is visible in list
task k1 "when: every 15m" "to: hub" "check: exit 1" "" "never"
"$TB" run k1 2>/dev/null; okeq "check 1: exit 0" 0 $?
okempty "check 1: no message" "$(drain)"; okempty "check 1: no log line" "$(logrow k1)"
no "check 1: still counted as fired" "last fired: never" "$("$TB" list | grep '^k1')"
# any other exit is a failure: notice on the board, output in the result file, non-zero exit
task k7 "when: every 15m" "to: hub" "check: echo boom >&2; exit 7" "" "x"
"$TB" run k7 2>/dev/null; okeq "check 7: exit 1" 1 $?
out=$(drain); ok "check 7: FAILED notice" "[time:k7] FAILED: check exited 7" "$out"; ok "check 7: stderr shown" "boom" "$out"
okeq "check 7: log failed" "failed" "$(logrow k7 | cut -f3)"; ok "check 7: result file holds output" "boom" "$(cat "$(resof k7)")"
# a check that hangs is cut off and reported as a failure
task kt "when: every 15m" "to: hub" "check: sleep 30" "" "x"
TIME_CHECK_TIMEOUT=1 "$TB" run kt 2>/dev/null; okeq "check timeout: exit 1" 1 $?
ok "check timeout: reported" "FAILED: check exited 124" "$(drain)"
# a colon inside a header value is part of the value
task kc "when: every 15m" "to: hub" 'check: echo "a: b"' "" "x"
"$TB" run kc 2>/dev/null; ok "colon in a header value" "a: b" "$(drain)"

echo "run: offline"
# with the recipient offline, the command runs instead and its output is the result
task o1 "when: hourly" "to: hub" 'offline: echo "saw $TIME_TASK: $TIME_MSG"' "" "Summarise."
"$TB" run o1 2>/dev/null; okeq "offline: exit 0" 0 $?
out=$(drain); ok "offline: done notice" "[time:o1] done while you were offline." "$out"; ok "offline: command got the message" "saw o1: [time:o1] Summarise." "$out"
okeq "offline: log running then done" "running done" "$(logrow o1 | cut -f3 | paste -sd' ')"
ok "offline: output in the result file" "saw o1" "$(cat "$(resof o1)")"; ok "offline: notice names the file" "Result: $(resof o1)" "$out"
# a command that writes $TIME_RESULT itself keeps what it wrote
task o2 "when: hourly" "to: hub" 'offline: echo "# report" >"$TIME_RESULT"; echo chatter' "" "x"
"$TB" run o2 2>/dev/null; drain >/dev/null; okeq "offline: own result kept" "# report" "$(cat "$(resof o2)")"
# a failing command is reported with its output and the original task text
task o3 "when: hourly" "to: hub" "offline: echo nope; exit 3" "" "Original task."
"$TB" run o3 2>/dev/null; okeq "offline fail: exit 1" 1 $?
out=$(drain); ok "offline fail: notice" "FAILED: offline command exited 3" "$out"; ok "offline fail: task text kept" "The task was: Original task." "$out"
okeq "offline fail: log" "failed" "$(logrow o3 | tail -1 | cut -f3)"
# with the recipient online the command does not run: the live agent gets the message
"$IAC" hold "$IAC_ROOM" hub & holdpid=$!; sleep 0.3
"$TB" run o1 2>/dev/null; out=$(drain)
ok "online: message delivered" "[time:o1] Summarise." "$out"; no "online: offline command not run" "saw o1" "$out"
okeq "online: log posted" "posted" "$(logrow o1 | tail -1 | cut -f3)"
kill $holdpid 2>/dev/null; wait $holdpid 2>/dev/null
# a broadcast or list recipient is never "offline": the message is posted
task o4 "when: hourly" "to: *" "offline: echo ran" "" "to all"
"$TB" run o4 2>/dev/null; ok "broadcast: posted, command not run" "[time:o4] to all" "$(drain)"

echo "run: dir and mail"
# dir runs the commands inside the project and puts the result under it
task d1 "when: hourly" "to: hub" "dir: $T/proj dir" "offline: pwd" "" "x"
"$TB" run d1 2>/dev/null; drain >/dev/null
ok "dir: result under the project" "$T/proj dir/time-results/" "$(resof d1)"; okeq "dir: command ran there" "$T/proj dir" "$(cat "$(resof d1)")"
# a missing dir is a failure notice, not a silent skip
task d2 "when: hourly" "to: hub" "dir: $T/nowhere" "" "x"
"$TB" run d2 2>/dev/null; okeq "missing dir: exit 1" 1 $?; ok "missing dir: notice" "FAILED: no such dir" "$(drain)"
# mail sends offline results and failures, with the task and outcome in the subject
task m1 "when: hourly" "to: hub" "mail: me@example.org" "offline: echo mailed-body" "" "x"
"$TB" run m1 2>/dev/null; drain >/dev/null
ok "mail: subject and address" "-s [time:m1] done me@example.org" "$(cat "$T/mail.log")"; ok "mail: body is the result" "mailed-body" "$(cat "$T/mail.body")"
task m2 "when: hourly" "to: hub" "mail: me@example.org" "check: exit 9" "" "x"
"$TB" run m2 2>/dev/null; drain >/dev/null; ok "mail: failures too" "[time:m2] FAILED" "$(cat "$T/mail.log")"
# a plain posted firing has nothing of the bridge's own to mail
: >"$T/mail.log"; task m3 "when: hourly" "to: hub" "mail: me@example.org" "" "x"
"$TB" run m3 2>/dev/null; drain >/dev/null; okempty "mail: nothing for a posted firing" "$(cat "$T/mail.log")"
# a mailer that fails does not fail the task; the result file says so
TIME_MAILER=$T/badmailer "$TB" run m1 2>"$T/err"; okeq "bad mailer: task still exits 0" 0 $?; drain >/dev/null
ok "bad mailer: noted in the result" "mail to me@example.org failed" "$(cat "$(resof m1)")"; ok "bad mailer: stderr" "mail to me@example.org failed" "$(cat "$T/err")"

echo "lock and status"
# a second firing of a task that is still running is skipped, after a short wait for the lock
task l1 "when: hourly" "to: hub" "offline: sleep 4; echo slow" "" "x"
"$TB" run l1 2>/dev/null & sleep 0.5
ok "status: running" "running" "$("$TB" status | grep ' l1 ')"
out=$("$TB" run l1 2>&1); okeq "overlap: exit 0" 0 $?; ok "overlap: says skipped" "still running, skipped" "$out"
wait; drain >/dev/null
okeq "overlap: one run recorded" "running done" "$(logrow l1 | cut -f3 | paste -sd' ')"
# a run marked running with nothing holding the task shows as died
printf '2026-01-01T00:00:00\tl1\trunning\thub\t%s\n' "$T/ghost.md" >>"$IAC_TIME_HOME/runs.log"
ok "status: died" "died" "$("$TB" status | grep ghost.md)"
# status N limits the rows; the header line is always there
okeq "status 2: two rows" 3 "$("$TB" status 2 | wc -l)"
ok "status header" "WHEN" "$("$TB" status 1 | head -1)"
# with no log yet, status says so and succeeds
out=$(IAC_TIME_HOME=$T/empty "$TB" status); okeq "empty status: exit 0" 0 $?; ok "empty status: says so" "no firings recorded" "$out"

echo "errors"
# each misuse exits 2 with a message naming the problem
out=$("$TB" run nosuch 2>&1);            okeq "unknown task: exit 2" 2 $?; ok "unknown task: message" "no such task" "$out"
out=$("$TB" add 'bad name' hourly hub x 2>&1); okeq "bad name: exit 2" 2 $?; ok "bad name: message" "task name must be letters" "$out"
out=$("$TB" add onlyname 2>&1);          okeq "add without args: exit 2" 2 $?; ok "add without args: usage" "usage: add" "$out"
out=$(env -u IAC_ROOM "$TB" run p1 2>&1); [ $? -ne 0 ]; okeq "no room: fails" 0 $?; ok "no room: message" "set IAC_ROOM" "$out"
task b1 "when: hourly" "" "x";           out=$("$TB" run b1 2>&1); okeq "missing to: exit 2" 2 $?; ok "missing to: message" "missing 'to:'" "$out"
task b2 "to: hub" "" "x";                out=$("$TB" run b2 2>&1); okeq "missing when: exit 2" 2 $?; ok "missing when: message" "missing 'when:'" "$out"
task b3 "when: hourly" "to: hub" "colour: red" "" "x"; out=$("$TB" run b3 2>&1); okeq "unknown header: exit 2" 2 $?; ok "unknown header: message" "unknown header line: colour: red" "$out"
# no verb, or an unknown one, prints the usage text and exits 2
out=$("$TB" 2>&1); okeq "no verb: exit 2" 2 $?; ok "no verb: short help" "time_bridge.sh add brief" "$out"
okeq "short help fits a screen" 1 "$([ "$(printf '%s\n' "$out" | wc -l)" -le 15 ] && echo 1)"
ok "short help: a wrapper shows its own name" "sched add brief" "$(TIME_CMD=sched "$TB" 2>&1)"
out=$("$TB" frobnicate 2>&1); okeq "unknown verb: exit 2" 2 $?
# a board that cannot be written is an error exit, not a silent success
chmod -R a-w "$IAC_ROOM"; "$TB" run p1 >/dev/null 2>&1; rc=$?; chmod -R u+w "$IAC_ROOM"
[ $rc -ne 0 ]; okeq "unwritable board: non-zero exit" 0 $?

reset() { rm -f "$IAC_TASKS"/*.task "$IAC_TASKS"/*.done "$IAC_TIME_UNITS"/* ; : >"$T/systemctl.log"; drain >/dev/null; }
reset

echo "add: arguments"
# add does not overwrite an existing task, so its other headers survive a slip
"$TB" add --check 'exit 1' w1 "every 10m" hub "watch" >/dev/null 2>&1
out=$("$TB" add w1 "every 5m" hub "new" 2>&1); okeq "add existing: exit 2" 2 $?; ok "add existing: points to set" "set w1" "$out"
ok "add existing: file untouched" "check: exit 1" "$(cat "$IAC_TASKS/w1.task")"
# the options become headers
"$TB" add --check 'true' --offline 'echo hi' --dir "$T/proj dir" --mail a@b.c --repeat no w2 hourly hub "m" >/dev/null 2>&1
okeq "add options -> headers" "when: hourly|to: hub|check: true|repeat: no|offline: echo hi|dir: $T/proj dir|mail: a@b.c||m" "$(paste -sd'|' "$IAC_TASKS/w2.task")"
# wrong shapes are refused before anything is written
out=$("$TB" add w3 daily 08:00 hub "x" 2>&1);          okeq "unquoted schedule: exit 2" 2 $?; ok "unquoted schedule: names <to>" "<to> must be a board name" "$out"
out=$("$TB" add w3 "daily 08:00" "Prepare brief" 2>&1); okeq "message in place of <to>: exit 2" 2 $?
out=$("$TB" add w3 hourly hub --check 'x' 2>&1);        okeq "option after <to>: exit 2" 2 $?; ok "option after <to>: says where" "options go before the task name" "$out"
out=$("$TB" add --colour red w3 hourly hub x 2>&1);     okeq "unknown option: exit 2" 2 $?; ok "unknown option: named" "unknown option: --colour" "$out"
out=$("$TB" add w3 hourly hub "" 2>&1);                 okeq "empty message: exit 2" 2 $?
out=$("$TB" add --check $'a\nto: evil' w3 hourly hub x 2>&1); okeq "newline in a header value: exit 2" 2 $?
out=$("$TB" add -x hourly hub x 2>&1);                  okeq "name starting with a dash: exit 2" 2 $?
out=$("$TB" add über hourly hub x 2>&1);                okeq "non-ASCII name: exit 2" 2 $?
okeq "refused adds wrote nothing" "" "$(ls "$IAC_TASKS" | grep -E '^(w3|über|-x)')"
# without the room variable add and remove change nothing
out=$(env -u IAC_ROOM "$TB" add w4 hourly hub x 2>&1); okeq "add without room: no task file" "" "$(ls "$IAC_TASKS" | grep '^w4')"
env -u IAC_ROOM "$TB" remove w1 >/dev/null 2>&1;       ok "remove without room: task kept" "watch" "$(cat "$IAC_TASKS/w1.task" 2>/dev/null)"
# removing a task that does not exist is an error
out=$("$TB" remove nosuch 2>&1); okeq "remove unknown: exit 2" 2 $?; ok "remove unknown: message" "no such task" "$out"

echo "set, pause, show"
# set changes one field and keeps the others
"$TB" set w1 when "every 5m" >/dev/null 2>&1
ok "set when: applied" "when: every 5m" "$(cat "$IAC_TASKS/w1.task")"; ok "set when: check kept" "check: exit 1" "$(cat "$IAC_TASKS/w1.task")"
ok "set when: timer follows" "OnUnitActiveSec=5m" "$(timer w1)"
"$TB" set w1 message "new text" >/dev/null 2>&1; okeq "set message" "new text" "$(tail -1 "$IAC_TASKS/w1.task")"
"$TB" set w1 check >/dev/null 2>&1;              no "set with no value clears" "check:" "$(cat "$IAC_TASKS/w1.task")"
out=$("$TB" set w1 colour red 2>&1);             okeq "set unknown field: exit 2" 2 $?
out=$("$TB" set w1 when "sometimes" 2>&1);       okeq "set bad schedule: exit 2" 2 $?; ok "set bad schedule: file kept" "every 5m" "$(cat "$IAC_TASKS/w1.task")"
# pause keeps the task and drops its timer; resume brings the timer back
"$TB" pause w1 >/dev/null 2>&1
okeq "pause: timer gone" "" "$(timer w1)"; ok "pause: file kept" "paused: yes" "$(cat "$IAC_TASKS/w1.task")"; ok "pause: shown in list" "PAUSED" "$("$TB" list | grep '^w1')"
"$TB" resume w1 >/dev/null 2>&1
ok "resume: timer back" "OnUnitActiveSec=5m" "$(timer w1)"; no "resume: header gone" "paused" "$(cat "$IAC_TASKS/w1.task")"
# show prints the task file
ok "show" "new text" "$("$TB" show w1)"
out=$("$TB" show nosuch 2>&1); okeq "show unknown: exit 2" 2 $?

echo "schedules: plain words"
sched() { "$TB" add "$1" "$2" hub x >/dev/null 2>&1 && sed -n 's/^when: //p' "$IAC_TASKS/$1.task"; }
# everyday wordings are stored in one canonical form
okeq "weekdays 8am"         "weekdays 08:00" "$(sched s1 'weekdays 8am')"
okeq "every weekday at 8"   "weekdays 08:00" "$(sched s2 'every weekday at 8')"
okeq "daily 5:30pm"         "daily 17:30"    "$(sched s3 'daily 5:30pm')"
okeq "every day at noon"    "daily 12:00"    "$(sched s4 'every day at noon')"
okeq "every hour"           "hourly"         "$(sched s5 'every hour')"
okeq "every Friday 5pm"     "friday 17:00"   "$(sched s6 'every Friday 5pm')"
okeq "every 10 minutes"     "every 10m"      "$(sched s7 'every 10 minutes')"
okeq "12am is midnight"     "daily 00:00"    "$(sched s8 'daily 12am')"
ok "every Friday: timer" "OnCalendar=friday 17:00" "$(timer s6)"
# an expression in systemd's own syntax keeps its spelling
okeq "OnCalendar passes through" "Mon..Fri 08:00 Europe/Paris" "$(sched s9 'Mon..Fri 08:00 Europe/Paris')"
# an interval of zero, or one systemd cannot hold, is refused
out=$("$TB" add z1 "every 0m" hub x 2>&1);  okeq "every 0m: exit 2" 2 $?; ok "every 0m: says why" "above zero" "$out"
out=$("$TB" add z2 "every 99999999999999999999d" hub x 2>&1); okeq "absurd interval: exit 2" 2 $?
out=$("$TB" add z3 "daily 13pm" hub x 2>&1); okeq "13pm: exit 2" 2 $?
# a refused schedule lists the accepted forms
ok "schedule error lists the forms" "tomorrow 9am" "$("$TB" add z4 "whenever" hub x 2>&1)"

echo "one-time tasks"
# a relative time is stored as a date, and the timer fires once at it
w=$(sched q1 'in 20m'); ok "in 20m: stored as a date" "at 20" "$w"; ok "in 20m: one calendar firing" "OnCalendar=${w#at }" "$(timer q1)"
okeq "tomorrow 9am" "at $(date -d 'tomorrow 09:00' '+%Y-%m-%d %H:%M:%S')" "$(sched q2 'tomorrow 9am')"
okeq "explicit date" "at 2099-12-24 18:00:00" "$(sched q3 'at 2099-12-24 18:00')"
# a time already past is refused
out=$("$TB" add q4 "at 2001-01-01 00:00" hub x 2>&1); okeq "past time: exit 2" 2 $?; ok "past time: says so" "has passed" "$out"
# a relative time written into a task file by hand is refused: it has no fixed meaning
task q5 "when: in 20m" "to: hub" "" "x"; out=$("$TB" run q5 2>&1); okeq "relative time in a file: exit 2" 2 $?; ok "relative time in a file: explains" "relative to now" "$out"
drain >/dev/null; rm -f "$IAC_TASKS/q5.task"
# a one-time task that has reached its time retires after firing: file kept as .done, timer gone
task q6 "when: at 2001-01-01 00:00:00" "to: hub" "" "once"; "$TB" install >/dev/null 2>&1
"$TB" run q6 2>/dev/null; ok "one-time: fired" "[time:q6] once" "$(drain)"
okeq "one-time: task retired" "q6.task.done" "$(ls "$IAC_TASKS" | grep '^q6')"; okeq "one-time: timer gone" "" "$(timer q6)"
# fired by hand before its time, it stays scheduled
"$TB" run q3 2>/dev/null; drain >/dev/null; okeq "one-time fired early: kept" "q3.task" "$(ls "$IAC_TASKS" | grep '^q3')"
reset

echo "broken task files"
"$TB" add g1 hourly hub good >/dev/null 2>&1
task a0 "when: hourly" "To : hub" "" "x"
# one broken file does not hide or block the others
out=$("$TB" list 2>&1); ok "list: broken marked" "BROKEN" "$(printf '%s' "$out" | grep '^a0')"; ok "list: others shown" "g1" "$out"
sed -i 's/^when: .*/when: daily 21:00/' "$IAC_TASKS/g1.task"
out=$("$TB" install 2>&1); okeq "install with a broken file: exit 1" 1 $?; ok "install: names the file" "a0.task" "$out"
ok "install: others still synced" "OnCalendar=*-*-* 21:00" "$(timer g1)"
"$TB" add g2 hourly hub also >/dev/null 2>&1; ok "add still works" "OnCalendar=hourly" "$(timer g2)"
"$TB" remove g2 >/dev/null 2>&1; okeq "remove still prunes" "" "$(timer g2)"
# a broken task that fires reports itself on the board when its recipient is readable
task a1 "when: hourly" "to: hub" "colour: red" "" "x"
"$TB" run a1 >/dev/null 2>&1; okeq "broken task firing: exit 2" 2 $?
ok "broken task firing: FAILED on the board" "[time:a1] FAILED" "$(drain)"; ok "broken task firing: in status" "failed" "$("$TB" status a1)"
# a header with no colon, a bad recipient and a missing message are named
task a2 "when" "to: hub" "" "x";              ok "header without a colon" "without a colon" "$("$TB" run a2 2>&1)"
task a3 "when: hourly" "to: a, b" "" "x";     ok "recipient with a space" "'to:' must be" "$("$TB" run a3 2>&1)"
task a4 "when: hourly" "to: hub" "";          ok "no message" "no message" "$("$TB" run a4 2>&1)"
# Windows line ends and trailing spaces in a header are tolerated
printf 'when: hourly\r\nto: hub  \r\n\r\ncrlf body\r\n' >"$IAC_TASKS/a5.task"
drain >/dev/null; "$TB" run a5 2>/dev/null; okeq "CRLF file: runs" 0 $?; ok "CRLF file: delivered" "[time:a5] crlf body" "$(drain)"
reset

echo "sync details"
"$TB" add n1 "every 15m" hub x >/dev/null 2>&1; : >"$T/systemctl.log"
# adding a task does not restart the timers of the others
"$TB" add n2 hourly hub x >/dev/null 2>&1
no "unchanged timer not restarted" "restart iac-time-n1.timer" "$(cat "$T/systemctl.log")"; ok "new timer started" "restart iac-time-n2.timer" "$(cat "$T/systemctl.log")"
# list flags a schedule edited by hand until install applies it
sed -i 's/^when: .*/when: every 30m/' "$IAC_TASKS/n1.task"
ok "list: edited flagged" "EDITED: run install" "$("$TB" list | grep '^n1')"
"$TB" install >/dev/null 2>&1; no "list: flag cleared by install" "EDITED" "$("$TB" list | grep '^n1')"
# the task directory is compared by its real path
out=$(IAC_TASKS=$IAC_TASKS/ "$TB" install 2>&1); okeq "trailing slash is the same directory" 0 $?
# paths with a quote, a backslash or a percent sign are quoted for systemd
mkdir -p "$T/u2"; od='a"b\c%d'
IAC_TIME_UNITS=$T/u2 IAC_TIME_HOME="$T/$od" "$TB" install >/dev/null 2>&1
ok "unit quoting" 'a\"b\\c%%d' "$(cat "$T/u2/iac-time@.service")"
# with the mail bridge configured and no TIME_MAILER, results go through the bridge
mkdir -p "$T/u3"; : >"$T/mailconf"
(unset TIME_MAILER; MAIL_CONF=$T/mailconf IAC_TIME_UNITS=$T/u3 "$TB" install >/dev/null 2>&1)
ok "mailer: the configured mail bridge is the default" "examples/mail_bridge.py" "$(cat "$T/u3/iac-time@.service")"
# the scheduler wrapper written by setup keeps a room path with shell characters as one word
mkdir -p "$T/h1/.local/bin" "$T/ro\$(touch $T/PWNED)'om"
HOME=$T/h1 sh "$(dirname "$TB")/../scripts/setup.sh" "$T/ro\$(touch $T/PWNED)'om" >/dev/null 2>&1
out=$(env -u IAC_ROOM IAC_TASKS=$T/none "$T/h1/.local/bin/sched" list 2>&1)
okeq "setup: a room path is not evaluated by the wrapper" no "$([ -e "$T/PWNED" ] && echo yes || echo no)"; ok "setup: the wrapper works" "no tasks" "$out"
# a mail field that would be an option for the mailer is not passed to it
printf 'when: hourly\nto: nobody\noffline: echo hi\nmail: -oProxyCommand=x\n\nm\n' >"$IAC_TASKS/optmail.task"
"$TB" run optmail >/dev/null 2>"$T/err"; ok "mail field that is an option: refused" "not a mail address" "$(cat "$T/err")"; rm -f "$IAC_TASKS/optmail.task"
# with no tasks list says so
okeq "empty list" "no tasks in $T/none" "$(IAC_TASKS=$T/none "$TB" list)"
reset

echo "run: details"
# repeat: no posts once while the condition holds, and again after it has cleared
echo ERROR >"$T/watch"
"$TB" add --check "grep -q ERROR '$T/watch'" --repeat no r1 "every 10m" hub "errors" >/dev/null 2>&1
"$TB" run r1 2>/dev/null; ok "repeat no: first true posts" "[time:r1]" "$(drain)"
"$TB" run r1 2>/dev/null; okempty "repeat no: still true is silent" "$(drain)"
: >"$T/watch"; "$TB" run r1 2>/dev/null; okempty "repeat no: false is silent" "$(drain)"
echo ERROR >"$T/watch"; "$TB" run r1 2>/dev/null; ok "repeat no: true again posts" "[time:r1]" "$(drain)"
# firings within one second get separate result files
task r2 "when: hourly" "to: hub" 'offline: echo "$TIME_RESULT"' "" "x"
"$TB" run r2 2>/dev/null; "$TB" run r2 2>/dev/null; "$TB" run r2 2>/dev/null; drain >/dev/null
okeq "same-second firings: three result files" 3 "$(logrow r2 | cut -f5 | sort -u | wc -l)"
okeq "same-second firings: three status rows" 3 "$("$TB" status r2 | grep -c ' done ')"
okeq "each file holds its own run" 3 "$(cat "$IAC_TIME_HOME"/r2/*.md | sort -u | wc -l)"
# a dir result file carries the task name
task r3 "when: hourly" "to: hub" "dir: $T/proj dir" "" "x"
"$TB" run r3 2>/dev/null; drain >/dev/null; ok "dir result named after the task" "/time-results/r3-" "$(resof r3)"
# ~user is not rewritten into a path under the home directory
task r4 "when: hourly" "to: hub" "dir: ~nobodyhere" "" "x"
"$TB" run r4 2>/dev/null; ok "~user left alone" "no such dir: ~nobodyhere" "$(drain)"
# two failures with no result file are two rows
"$TB" run r4 2>/dev/null; drain >/dev/null; okeq "failures without a result do not collapse" 2 "$("$TB" status r4 | grep -c failed)"
# long command output is cut on the board and whole in the result file
task r5 "when: hourly" "to: hub" 'offline: head -c 200000 /dev/zero | tr "\0" x' "" "x"
"$TB" run r5 2>/dev/null; okeq "200 KB output: exit 0" 0 $?
out=$(drain); ok "long output: cut note" "cut at 4000 bytes" "$out"; okeq "long output: whole in the file" 200001 "$(wc -c <"$(resof r5)")"
okeq "long output: recorded done" "done" "$(logrow r5 | tail -1 | cut -f3)"
# a background child of an offline command does not keep the task locked
task r6 "when: hourly" "to: hub" 'offline: (sleep 5 >/dev/null 2>&1 &); echo started' "" "x"
"$TB" run r6 2>/dev/null; out=$("$TB" run r6 2>&1); no "background child does not block the next firing" "still running" "$out"; drain >/dev/null
# a check that ignores the stop signal is still ended
task r7 "when: hourly" "to: hub" 'check: trap "" TERM; sleep 20' "" "x"
s0=$(date +%s); TIME_CHECK_TIMEOUT=1 "$TB" run r7 2>/dev/null; [ $(( $(date +%s) - s0 )) -lt 12 ]; okeq "stubborn check is killed" 0 $?; drain >/dev/null
# status takes a task name, and marks an old running row with a later firing as died
ok "status <task>: only that task" "r5" "$("$TB" status r5)"; no "status <task>: no others" " r2 " "$("$TB" status r5)"
printf '2026-01-01T00:00:00\tr2\trunning\thub\t%s\n' "$T/old.md" >>"$IAC_TIME_HOME/runs.log"; "$TB" run r2 2>/dev/null; drain >/dev/null
ok "stale running row with a later firing: died" "died" "$("$TB" status r2 | grep old.md)"

echo "tell"
"$IAC" join "$IAC_ROOM" phone
# an offline result goes to the recipient and to the name in tell
"$TB" add --offline 'echo the-answer' --tell phone t1 hourly nobody "work" >/dev/null 2>&1
ok "add --tell: header written" "tell: phone" "$(cat "$IAC_TASKS/t1.task")"
"$TB" run t1 2>/dev/null; ok "tell: the result reaches the second name" "the-answer" "$("$IAC" drain "$IAC_ROOM" phone 2>/dev/null)"
# a failure goes there too
task t2 "when: hourly" "to: nobody" "tell: phone" "check: exit 5" "" "x"
"$TB" run t2 2>/dev/null; ok "tell: failures too" "[time:t2] FAILED" "$("$IAC" drain "$IAC_ROOM" phone 2>/dev/null)"
# a task taken by a live agent asks that agent to report there, and sends the second name nothing itself
task t3 "when: hourly" "to: hub" "tell: phone" "" "do it"
"$TB" run t3 2>/dev/null; ok "tell: a live agent is asked to report" "report to phone" "$(drain)"
okempty "tell: the firing itself is not copied" "$("$IAC" drain "$IAC_ROOM" phone 2>/dev/null)"
# a tell that is not a board name is refused
out=$("$TB" add --tell 'my phone' t4 hourly hub x 2>&1); okeq "bad --tell: exit 2" 2 $?
drain >/dev/null

echo "board failures"
# when the post fails the firing is recorded as failed and the exit is non-zero
task f1 "when: hourly" "to: hub" "" "x"; task f2 "when: hourly" "to: nobody" "offline: echo out" "mail: me@example.org" "" "x"
: >"$T/mail.log"; chmod -R a-w "$IAC_ROOM"
"$TB" run f1 >/dev/null 2>&1; rc1=$?; "$TB" run f2 >/dev/null 2>&1; rc2=$?
chmod -R u+w "$IAC_ROOM"
[ $rc1 -ne 0 ]; okeq "post failed: non-zero exit" 0 $?; okeq "post failed: row says failed" "failed" "$(logrow f1 | tail -1 | cut -f3)"
[ $rc2 -ne 0 ]; okeq "offline post failed: non-zero exit" 0 $?; okeq "offline post failed: row says failed" "failed" "$(logrow f2 | tail -1 | cut -f3)"
ok "offline post failed: result still mailed" "[time:f2] done" "$(cat "$T/mail.log")"
# a room path whose parent does not exist is an error with a message
out=$(IAC_ROOM=/nonexistent/x/room "$TB" run f1 2>&1); [ $? -ne 0 ]; okeq "unreachable room: fails" 0 $?; ok "unreachable room: says so" "could not post" "$out"

echo "verbs"
# result prints the newest result file of a task, and says when there is none
task v1 "when: hourly" "to: hub" "offline: echo first" "" "x"; "$TB" run v1 2>/dev/null
task v1 "when: hourly" "to: hub" "offline: echo second" "" "x"; "$TB" run v1 2>/dev/null; drain >/dev/null
out=$("$TB" result v1); ok "result: latest content" "second" "$out"; no "result: not an older one" "first" "$out"; ok "result: names the file" "== $(resof v1)" "$out"
task v2 "when: hourly" "to: hub" "" "x"; "$TB" run v2 2>/dev/null; drain >/dev/null
out=$("$TB" result v2 2>&1); okeq "result with none written: exit 2" 2 $?; ok "result with none written: message" "no result yet" "$out"
# prune forgets firings older than the given days: log lines and the store's result files; newer ones and project results stay
mkdir -p "$IAC_TIME_HOME/old" "$T/proj dir/time-results"
echo o >"$IAC_TIME_HOME/old/20200101-000000.md"; touch -d '2020-01-01' "$IAC_TIME_HOME/old/20200101-000000.md"
echo p >"$T/proj dir/time-results/old-20200101-000000.md"; touch -d '2020-01-01' "$T/proj dir/time-results/old-20200101-000000.md"
printf '2020-01-01T00:00:00\told\tdone\thub\t%s\n' "$IAC_TIME_HOME/old/20200101-000000.md" >>"$IAC_TIME_HOME/runs.log"
out=$("$TB" prune 30); ok "prune: reports" "1 result file(s)" "$out"
okeq "prune: the old log line is gone" 0 "$(grep -c '^2020' "$IAC_TIME_HOME/runs.log")"
ok "prune: today's log lines stay" "v1" "$(cat "$IAC_TIME_HOME/runs.log")"
okeq "prune: the old result file is gone" "" "$(ls "$IAC_TIME_HOME/old")"
ok "prune: recent results stay" "second" "$("$TB" result v1)"
okeq "prune: a project's results are not touched" "p" "$(cat "$T/proj dir/time-results/old-20200101-000000.md")"
out=$("$TB" prune soon 2>&1); okeq "prune: days must be a number" 2 $?
# help prints the full reference
ok "help: full reference" "A task file" "$("$TB" help)"
# help succeeds; an unknown verb is named with the list of verbs
"$TB" help >/dev/null 2>&1; okeq "help: exit 0" 0 $?
out=$("$TB" frobnicate 2>&1); ok "unknown verb: named" "unknown verb: frobnicate" "$out"; ok "unknown verb: lists verbs" "pause resume" "$out"

echo "---- $pass passed, $fail failed"
[ "$fail" -eq 0 ]
