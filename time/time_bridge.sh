#!/usr/bin/env bash
# time_bridge.sh: the clock as a name on the board (a reference bridge).
#
# A task is a mail-like file: when to fire, whom to tell, and the message. At
# each firing the bridge posts the message to the board, where it wakes an agent
# parked on `iac recv` or waits in the log for the next `iac drain`. systemd
# user timers hold the schedule; this script runs for a moment per firing and
# exits, so an idle schedule costs no process and no tokens.
#
#   systemd timer  ->  time_bridge.sh run <task>  ->  iac send  ->  agent on recv
#
# Deps: bash, awk, GNU date and readlink, systemd (user instance), flock, timeout.
# On macOS launchd.sh stands in for systemd and the GNU tools, with stock tools only.
#
#   export IAC_ROOM=~/iac/room
#   time_bridge.sh add brief "weekdays 08:00" hub "Prepare my morning brief."
#   time_bridge.sh add --check 'grep -q ERROR app.log' watch "every 10m" hub "Errors in app.log."
#   time_bridge.sh add call "tomorrow 9am" hub "Remind me to call the garage."
#
# Verbs:
#   add [options] <name> <when> <to> [message]   new task (message from stdin if omitted)
#                 options: --check C  --offline C  --dir D  --mail A  --tell NAME  --repeat no
#   set <name> <field> [value]   change one field, keep the rest; fields: when to
#                                message check offline dir mail tell repeat (no value clears)
#   pause <name> | resume <name> stop and restart a task's schedule, keeping the task
#   remove <name>                delete the task and its timer
#   list                         tasks, schedules, last firing
#   show <name>                  the task file and its recent firings
#   status [name] [N]            the last N firings (default 20) and their results
#   result <name>                print the task's latest result file
#   prune [days]                 forget firings older than DAYS (default 30): their log
#                                lines and the result files in the bridge's own store
#   run <name>                   fire one task now
#   install                      re-sync timers after editing task files by hand
#   help
#
# when:  every 15m | every 2 hours | hourly | daily 08:00 | weekdays 8am |
#        weekends 10:00 | every Friday 17:00 | Mon 09:00 | any systemd OnCalendar
#        expression. Once only: in 20m | today 17:00 | tomorrow 9am |
#        at 2026-12-24 18:00. A one-time task retires itself after it fires.
#        Clock schedules catch up once after the machine was off or asleep.
#
# A task file, $IAC_TASKS/<name>.task (headers, a blank line, the message):
#
#   when: every 15m
#   to: hub
#   check: [ "$(df --output=pcent / | tail -1 | tr -dc 0-9)" -gt 90 ]
#   offline: claude -p "$TIME_MSG" --allowedTools Read
#
#   Root disk is above 90%. Find what grew.
#
# when, to and a message are required. Optional headers:
#
# check   a shell command that decides whether to post: exit 0 posts (its output
#         is appended to the message), exit 1 stays silent, any other exit posts
#         a failure notice. Without it every firing posts.
# repeat  "no": a check that stays true posts once, and again only after it has
#         been false. Without it a true check posts at every firing.
# offline a shell command run when `to` is not online, with the message in
#         $TIME_MSG and the result path in $TIME_RESULT. Its output is posted to
#         `to` for later reading. Any agent CLI fits here. Without it the
#         message waits in the log.
# dir     a project directory. check and offline run inside it and results go
#         to <dir>/time-results/ instead of the bridge's own store.
# mail    an address that receives each result the bridge itself writes (offline
#         output, failures), through $TIME_MAILER (default: mail).
# tell    a second board name that gets the outcome: the result of an offline
#         command, and every failure. A live agent that takes the task is asked
#         to report there too. With a phone bridge on the board this is how a
#         result reaches your phone: --tell phone.
# paused  "yes": written by `pause`. The task keeps its file and has no timer.
#
# Results. Every firing that posts gets a result file, and the message names it
# ("Write the result to: <path>") so the agent that does the work leaves it
# there. Command output longer than 4000 bytes is cut on the board and whole in
# the result file. One log lists every firing, its status and its result file:
#
#   $IAC_TIME_HOME/runs.log            (default ~/.local/state/iac-time)
#
#   posted   handed to an agent, no result file yet
#   running  an offline command is working
#   done     the result file is written
#   failed   a check, an offline command or the post itself broke
#   died     marked running, but the run ended without saying so
#
# From plain cron instead of systemd, call `run` yourself:
#   */15 * * * * IAC_ROOM=/path/room /path/time_bridge.sh run disk
set -euo pipefail

SELF=$(readlink -f "${BASH_SOURCE[0]}" 2>/dev/null) || SELF=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)/$(basename "${BASH_SOURCE[0]}")

# Every systemd and GNU call is one function here; on macOS launchd.sh redefines them.
canon()       { readlink -m "$1"; }                                            # absolute path, symlinks resolved
d_parse()     { date -d "$1" '+%Y-%m-%d %H:%M:%S' 2>/dev/null; }               # date wording -> a stamp
d_in()        { date -d "+$1 $2" '+%Y-%m-%d %H:%M:%S'; }                       # N seconds|minutes|hours|days from now
d_epoch()     { date -d "$1" +%s; }
d_ago()       { date -d "-$1 days" +%Y-%m-%dT%H:%M:%S; }
d_file()      { date -r "$1" '+%Y-%m-%d %H:%M'; }                              # when a file was last written
rev()         { tac; }
limit()       { local s=$1; shift; timeout -k 5 "$s" "$@"; }                   # exit 124 when cut off
lock_take()   { exec 9>"$IAC_TASKS/.$1.lock"; flock -w 2 9; }
lock_idle()   { (exec 9>"$IAC_TASKS/.$1.lock"; flock -n 9) 2>/dev/null; }      # no run holds the task
cal_ok()      { systemd-analyze calendar "$1" >/dev/null 2>&1; }
units_dir()   { echo "${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"; }
timer_when()  { sed -n '1s/^# when: //p' "$UNITS/iac-time-$1.timer" 2>/dev/null; }   # the schedule the installed timer holds
timers_show() { sc list-timers 'iac-time-*' --all --no-pager 2>/dev/null || true; }
installed()   { [ -e "$UNITS/iac-time@.service" ]; }
early()       { return 1; }                                                    # is this firing ahead of a one-time task's date?
case ${IAC_TIME_BACKEND:-$(uname -s)} in
    Darwin|launchd) BACKEND=launchd; . "$(dirname "$SELF")/launchd.sh" ;;
    *) BACKEND=systemd ;;
esac

IAC=${IAC:-iac}
command -v "$IAC" >/dev/null 2>&1 || IAC=$(dirname "$SELF")/../iac
IAC=$(canon "$(command -v "$IAC")") || { echo "time_bridge: iac binary not found (set IAC)" >&2; exit 2; }
IAC_TASKS=$(canon "${IAC_TASKS:-$HOME/.config/iac/tasks}")
FROM=${IAC_FROM:-time}                          # the name the clock holds on the board
CHECK_TIMEOUT=${TIME_CHECK_TIMEOUT:-60}         # seconds before a check counts as failed
TIME_HOME=$(canon "${IAC_TIME_HOME:-${XDG_STATE_HOME:-$HOME/.local/state}/iac-time}")
LOG=$TIME_HOME/runs.log
MAILER=${TIME_MAILER:-mail}                     # called as: $MAILER -s <subject> <address> < result
UNITS=${IAC_TIME_UNITS:-$(units_dir)}
sc() { ${TIME_SYSTEMCTL:-systemctl --user} "$@"; }   # tests point both elsewhere
VERBS="add set pause resume remove list show status result prune run install help"
CMD=${TIME_CMD:-time_bridge.sh}                 # the name shown in the short help; a wrapper sets its own
FIELDS="when to check repeat offline dir mail tell paused"
WHEN_HELP="Schedules: every 15m | every 2 hours | hourly | daily 08:00 | weekdays 8am |
weekends 10:00 | every Friday 17:00 | Mon 09:00. Once: in 20m | today 17:00 |
tomorrow 9am | at 2026-12-24 18:00."
CLIP=4000                                       # bytes of command output shown on the board
BODY_MAX=100000                                 # a message must fit one argument and one env string

die() { echo "time_bridge: $*" >&2; exit 2; }
need_room() { : "${IAC_ROOM:?set IAC_ROOM (the board directory)}"; IAC_ROOM=$(canon "$IAC_ROOM"); }
is_name() { local LC_ALL=C; [[ $1 =~ ^[A-Za-z0-9][A-Za-z0-9_-]*$ ]]; }
is_rcpt() { local LC_ALL=C; [[ $1 =~ ^(\*|\?|[A-Za-z0-9_-]+(,[A-Za-z0-9_-]+)*)$ ]]; }
valid_name() { is_name "$1" || die "task name must be letters, digits, _ or -, starting with a letter or digit: $1"; }

# Read a task file into when, to, check, repeat, offline, dir, mail, paused,
# body. Returns 1 with the reason in LOAD_ERR; fields read so far stay set.
load() {
    local file=$IAC_TASKS/$1.task line key val inhdr=1
    when='' to='' check='' repeat='' offline='' dir='' mail='' tell='' paused='' body='' LOAD_ERR=''
    [ -f "$file" ] || { LOAD_ERR="no such task: $1"; return 1; }
    while IFS= read -r line || [ -n "$line" ]; do
        line=${line%$'\r'}
        if [ "$inhdr" = 1 ]; then
            [ -z "$line" ] && { inhdr=0; continue; }
            case $line in \#*) continue ;; esac
            key=${line%%:*} val=${line#*:}
            val=${val#"${val%%[![:space:]]*}"}; val=${val%"${val##*[![:space:]]}"}
            case " $FIELDS " in
                *" $key "*) [ "$line" != "$key" ] || { LOAD_ERR="$file: header without a colon: $line"; return 1; }
                            printf -v "$key" %s "$val" ;;
                *) LOAD_ERR="$file: unknown header line: $line (headers: $FIELDS; a blank line ends them)"; return 1 ;;
            esac
        else
            body+=$line$'\n'
        fi
    done <"$file"
    body=${body%$'\n'}
    [ -n "$when" ] || { LOAD_ERR="$file: missing 'when:'"; return 1; }
    [ -n "$to" ]   || { LOAD_ERR="$file: missing 'to:'"; return 1; }
    is_rcpt "$to"  || { LOAD_ERR="$file: 'to:' must be a board name, a,b,c, * or ?: $to"; return 1; }
    [ -z "$tell" ] || is_rcpt "$tell" || { LOAD_ERR="$file: 'tell:' must be a board name, a,b,c or *: $tell"; return 1; }
    [ -n "${body//[[:space:]]/}" ] || { LOAD_ERR="$file: no message after the headers"; return 1; }
    [ "${#body}" -le "$BODY_MAX" ] || { LOAD_ERR="$file: message over $BODY_MAX bytes; put the text in a file and name it"; return 1; }
    schedule "$when" file || { LOAD_ERR="$file: $SCHED_ERR"; return 1; }
}
need_load() { valid_name "$1"; load "$1" || die "$LOAD_ERR"; }

write_task() {                                   # $1 = name; from the loaded fields
    local k
    for k in $FIELDS; do case ${!k} in *$'\n'*) die "$k: must be one line" ;; esac; done
    [ "${#body}" -le "$BODY_MAX" ] || die "message over $BODY_MAX bytes; put the text in a file and name it"
    { for k in $FIELDS; do [ -z "${!k}" ] || printf '%s: %s\n' "$k" "${!k}"; done
      printf '\n%s\n' "$body"; } >"$IAC_TASKS/$1.task"
}

# schedule WORDING MODE: understand a `when`. Sets WHEN (the form kept in the
# task file) and TIMER (the [Timer] lines), or returns 1 with SCHED_ERR. MODE
# "new" also resolves times relative to now (in 20m, tomorrow 9am) into a date.
schedule() {
    local w h m u cal now=$2 LC_ALL=C
    w=$(printf '%s' "$1" | tr 'A-Z' 'a-z' | sed -E 's/[[:space:]]+/ /g; s/^ //; s/ $//; s/ at / /g')
    SCHED_ERR="cannot read schedule: '$1'"$'\n'"$WHEN_HELP" WHEN='' TIMER=''
    case $1 in *$'\n'*) return 1 ;; esac
    w=${w/%noon/12:00}; w=${w/%midnight/00:00}
    if [[ $w =~ ^(.*[^0-9:])([0-9]{1,2})(:([0-9]{2}))?\ ?(am|pm)$ ]]; then      # 8am, 5:30 pm
        h=$((10#${BASH_REMATCH[2]})) m=${BASH_REMATCH[4]:-00}
        { [ "$h" -ge 1 ] && [ "$h" -le 12 ]; } || return 1
        case ${BASH_REMATCH[5]}$h in am12) h=0 ;; pm12) ;; pm*) h=$((h + 12)) ;; esac
        w=${BASH_REMATCH[1]}$(printf '%02d:%s' "$h" "$m")
    elif [[ ! $w =~ ^(every|in)\ [0-9] && $w =~ ^([a-z].*[a-z])\ ([0-9]{1,2})$ ]]; then   # daily 8
        w="${BASH_REMATCH[1]} $(printf '%02d:00' "$((10#${BASH_REMATCH[2]}))")"
    fi
    case $w in
        "every hour") w=hourly ;; "every day") w=daily ;; "every week") w=weekly ;; "every month") w=monthly ;;
        "every minute") w="every 1m" ;;
        "every day "*) w="daily ${w#every day }" ;;
        "every weekday "*) w="weekdays ${w#every weekday }" ;;
        "every weekend "*) w="weekends ${w#every weekend }" ;;
        every\ [a-z]*) w=${w#every } ;;                                         # every friday 17:00
    esac

    if [[ $w =~ ^(every|in)\ ([0-9]{1,6})\ ?(s|secs?|seconds?|m|mins?|minutes?|h|hours?|d|days?)$ ]]; then
        m=$((10#${BASH_REMATCH[2]})) u=${BASH_REMATCH[3]:0:1}
        [ "$m" -gt 0 ] || { SCHED_ERR="the interval must be above zero: '$1'"; return 1; }
        if [ "${BASH_REMATCH[1]}" = every ]; then
            WHEN="every $m$u"
            # First firing one minute after the timer starts (install or login), then every span.
            TIMER="OnActiveSec=1min"$'\n'"OnUnitActiveSec=$m$u"$'\n'"AccuracySec=1s"
            return 0
        fi
        [ "$now" = new ] || { SCHED_ERR="'$1' is relative to now: use add or set, which store the date"; return 1; }
        case $u in s) u=seconds ;; m) u=minutes ;; h) u=hours ;; d) u=days ;; esac
        w="at $(d_in "$m" "$u")" || return 1
    elif [[ $w =~ ^(today|tomorrow)\ ([0-9]{1,2}:[0-9]{2})$ ]]; then
        [ "$now" = new ] || { SCHED_ERR="'$1' is relative to now: use add or set, which store the date"; return 1; }
        w="at $(d_parse "${BASH_REMATCH[1]} ${BASH_REMATCH[2]}")" || return 1
    fi

    if [[ $w =~ ^at\ (.+)$ ]]; then                                             # once
        cal=$(d_parse "${BASH_REMATCH[1]}") || return 1
        if [ "$now" = new ] && [ "$(d_epoch "$cal")" -le "$(date +%s)" ]; then
            SCHED_ERR="that time has passed: $cal"; return 1
        fi
        WHEN="at $cal" TIMER="OnCalendar=$cal"$'\n'"Persistent=true"
        return 0
    elif [[ $w =~ ^daily\ ([0-9]{1,2}:[0-9]{2})$ ]];    then WHEN=$w cal="*-*-* ${BASH_REMATCH[1]}"
    elif [[ $w =~ ^weekdays\ ([0-9]{1,2}:[0-9]{2})$ ]]; then WHEN=$w cal="Mon..Fri ${BASH_REMATCH[1]}"
    elif [[ $w =~ ^weekends\ ([0-9]{1,2}:[0-9]{2})$ ]]; then WHEN=$w cal="Sat,Sun ${BASH_REMATCH[1]}"
    elif [ "$w" = "$(printf '%s' "$1" | tr 'A-Z' 'a-z')" ]; then WHEN=$1 cal=$1     # untouched: keep the user's case
    else WHEN=$w cal=$w
    fi
    cal_ok "$cal" || return 1
    TIMER="OnCalendar=$cal"$'\n'"Persistent=true"
}

post() { printf '%s' "$2" | IAC_FROM=$FROM "$IAC" send "$IAC_ROOM" "$1"; }      # stdin: no argument-size limit
tell() {                                         # post to the task's recipient; a failed post fails the run
    post "$to" "$1" && return 0
    echo "time_bridge: $name: could not post to the board at $IAC_ROOM" >&2; POSTFAIL=1
}
report() {                                       # an outcome: to the recipient, and to `tell` if set
    tell "$1"
    [ -z "$tell" ] || [ "$tell" = "$to" ] || post "$tell" "$1" || POSTFAIL=1
}
clip() {                                         # long command output: head on the board, all of it in the file
    if [ "${#1}" -le "$CLIP" ]; then printf '%s' "$1"
    else printf '%s\n(cut at %s bytes; the whole output is in the result file)' "${1:0:CLIP}" "$CLIP"; fi
}

online() {                                       # is this single name parked or held?
    is_name "$1" || return 0                     # * ? and lists: just post
    [ "$("$IAC" who "$IAC_ROOM" 2>/dev/null | awk -v n="$1" '$1==n{print $2}')" = online ]
}

record() { printf '%s\t%s\t%s\t%s\t%s\n' "$(date +%Y-%m-%dT%H:%M:%S)" "$name" "$1" "$to" "$res" >>"$LOG"; }

mail_result() {                                  # $1 = subject suffix
    [ -n "$mail" ] && [ -s "$res" ] || return 0
    case $mail in -*|*[!A-Za-z0-9@._+-]*)            # an address, never an option for the mailer
        echo "(mail not sent: not an address: $mail)" >>"$res"; echo "time_bridge: $name: not a mail address: $mail" >&2; return 0 ;;
    esac
    $MAILER -s "[time:$name] $1" "$mail" <"$res" && return 0
    echo "(mail to $mail failed)" >>"$res"
    echo "time_bridge: $name: mail to $mail failed" >&2
}

cmd_run() {
    need_room; valid_name "$1"
    name=$1 res='' POSTFAIL=0
    local msg out rc resdir base n=1
    mkdir -p "$TIME_HOME/ticks"
    if ! load "$name"; then                      # a broken task says so on the board when it can
        is_rcpt "$tell" || tell=''
        if [ -e "$IAC_TASKS/$name.task" ] && is_rcpt "$to"; then record failed; report "[time:$name] FAILED: $LOAD_ERR"; fi
        die "$LOAD_ERR"
    fi
    # Wait a moment for the lock: `status` holds it for an instant to tell a
    # dead run from a live one. Commands below close fd 9 so a background child
    # of a check or offline command cannot keep the task locked.
    lock_take "$name" || { echo "time_bridge: $name is still running, skipped" >&2; exit 0; }
    early && exit 0
    : >"$TIME_HOME/ticks/$name"                  # proof the schedule fired, quiet or not

    resdir=$TIME_HOME/$name base=$(date +%Y%m%d-%H%M%S)
    if [ -n "$dir" ]; then
        case $dir in "~") dir=$HOME ;; "~/"*) dir=$HOME/${dir#"~/"} ;; esac
        cd "$dir" 2>/dev/null || { record failed; report "[time:$name] FAILED: no such dir: $dir"; exit 1; }
        resdir=$PWD/time-results base=$name-$base
    fi
    mkdir -p "$resdir" 2>/dev/null || { record failed; report "[time:$name] FAILED: cannot write results in $resdir"; exit 1; }
    res=$resdir/$base.md                         # a second firing in the same second gets its own file
    while [ -e "$res" ] || grep -qF "	$res" "$LOG" 2>/dev/null; do n=$((n + 1)); res=$resdir/$base-$n.md; done

    msg="[time:$name] $body"
    if [ -n "$check" ]; then
        out=$(limit "$CHECK_TIMEOUT" bash -c "$check" 2>&1 9>&-) && rc=0 || rc=$?
        case $rc in
            0) if [ "$repeat" = no ]; then
                   [ -e "$TIME_HOME/ticks/$name.true" ] && exit 0
                   : >"$TIME_HOME/ticks/$name.true"
               fi
               [ -n "$out" ] && msg+=$'\n'$(clip "$out") ;;
            1) rm -f "$TIME_HOME/ticks/$name.true"; exit 0 ;;
            *) printf 'check exited %s\n%s\n' "$rc" "$out" >"$res"; record failed
               report "[time:$name] FAILED: check exited $rc${out:+$'\n'$(clip "$out")}"$'\n'"Result: $res"
               mail_result "FAILED"; exit 1 ;;
        esac
    fi
    msg+=$'\n'"Write the result to: $res"

    if [ -n "$offline" ] && ! online "$to"; then
        record running
        out=$(TIME_MSG=$msg TIME_TASK=$name TIME_RESULT=$res IAC_ROOM=$IAC_ROOM bash -c "$offline" 2>&1 9>&-) && rc=0 || rc=$?
        [ -s "$res" ] || printf '%s\n' "$out" >"$res"   # the command may have written it itself
        if [ "$rc" = 0 ]; then
            report "[time:$name] done while you were offline. Result: $res"$'\n'"$(clip "$out")"
            if [ "$POSTFAIL" = 0 ]; then record done; else record failed; fi
            mail_result "done"
        else
            record failed
            report "[time:$name] FAILED: offline command exited $rc. Result: $res"$'\n'"$(clip "$out")"$'\n'"The task was: $body"
            mail_result "FAILED"; POSTFAIL=1
        fi
    else
        [ -z "$tell" ] || [ "$tell" = "$to" ] || msg+=$'\n'"When done, report to $tell: iac send $IAC_ROOM $tell \"[time:$name] <the outcome>\""
        tell "$msg"
        if [ "$POSTFAIL" = 0 ]; then record posted; else record failed; fi
    fi
    # A one-time task that has reached its time retires: the file is kept as .done.
    if [[ $when == at\ * ]] && [ "$(date +%s)" -ge "$(d_epoch "${when#at }")" ]; then
        mv "$IAC_TASKS/$name.task" "$IAC_TASKS/$name.task.done"
        sync_units || true
    fi
    exit "$POSTFAIL"
}

cmd_status() {
    local n=20 only='' a t task st rcpt res
    for a in "$@"; do if [[ $a =~ ^[0-9]+$ ]]; then n=$a; elif [ -n "$a" ]; then only=$a; fi; done
    [ -s "$LOG" ] || { echo "no firings recorded in $LOG"; return 0; }
    printf '%-19s  %-14s %-8s %-10s %s\n' WHEN TASK STATUS TO RESULT
    # One row per firing: a firing is a task plus its result file, or its own
    # log line when it failed before it had one. A running row that is not its task's
    # latest firing ended without a closing line.
    awk -F'\t' -v n="$n" -v only="$only" '
        only != "" && $2 != only { next }
        { k = $2 FS ($5 == "" ? "@" NR : $5)
          if (!(k in s)) { order[++c] = k; t[k] = $1; task[k] = $2; r[k] = $5 }
          s[k] = $3; to[k] = $4; last[$2] = k }
        END { for (i = (c > n ? c - n + 1 : 1); i <= c; i++) { k = order[i]
                  st = s[k]; if (st == "running" && last[task[k]] != k) st = "died"
                  print t[k] FS task[k] FS st FS to[k] FS r[k] } }' "$LOG" |
    while IFS=$'\t' read -r t task st rcpt res; do
        case $st in
            posted)  [ -s "$res" ] && st=done ;;
            running) lock_idle "$task" && st=died ;;
        esac
        printf '%-19s  %-14s %-8s %-10s %s\n' "$t" "$task" "$st" "$rcpt" "$res"
    done
}

# Quote a value for a double-quoted word in a unit file: systemd reads % as a
# specifier and \ and " as quoting. escx also doubles $ for ExecStart.
esc()  { local v=${1//\\/\\\\}; v=${v//\"/\\\"}; printf '%s' "${v//%/%%}"; }
escx() { local v; v=$(esc "$1"); printf '%s' "${v//\$/\$\$}"; }

# Make the timers match the task files. Returns 1 if a task file is broken;
# the other tasks are still synced. Only a new or changed timer is restarted,
# so adding one task does not re-arm the interval of every other.
sync_units() {
    need_room
    if [ "$BACKEND" = launchd ]; then sync_agents; return; fi
    [ -n "${TIME_SYSTEMCTL:-}" ] || command -v systemctl >/dev/null || die "systemctl not found; call 'run' from cron instead"
    mkdir -p "$UNITS" "$IAC_TASKS"
    # One task directory per user: the service template names it, and the prune
    # below removes timers with no task file, so a second directory would erase
    # the first one's schedule.
    if [ -e "$UNITS/iac-time@.service" ] && ! grep -qF "\"IAC_TASKS=$(esc "$IAC_TASKS")\"" "$UNITS/iac-time@.service"; then
        die "the installed timers belong to another task directory: $(grep -o '"IAC_TASKS=[^"]*"' "$UNITS/iac-time@.service"); set IAC_TASKS to it"
    fi
    cat >"$UNITS/iac-time@.service" <<EOF
[Unit]
Description=iac time bridge task %i

[Service]
Type=oneshot
Environment="PATH=$(esc "$PATH")"
Environment="IAC=$(esc "$IAC")" "IAC_ROOM=$(esc "$IAC_ROOM")"
Environment="IAC_TASKS=$(esc "$IAC_TASKS")" "IAC_FROM=$(esc "$FROM")"
Environment="IAC_TIME_HOME=$(esc "$TIME_HOME")" "TIME_MAILER=$(esc "$MAILER")"
ExecStart="$(escx "$SELF")" run %i
EOF
    local f name unit keep=' ' fresh=' ' broken=0
    for f in "$IAC_TASKS"/*.task; do
        [ -e "$f" ] || continue
        name=$(basename "$f" .task)
        if ! is_name "$name" || ! load "$name"; then
            is_name "$name" || LOAD_ERR="$f: bad task name"
            echo "time_bridge: skipped ${LOAD_ERR%%$'\n'*}" >&2; broken=1
            if is_name "$name" && [ -e "$UNITS/iac-time-$name.timer" ]; then keep+="$name "; fi   # it still fires, and reports itself
            continue
        fi
        [ "$paused" = yes ] && continue
        keep+="$name "
        unit="# when: $WHEN
[Unit]
Description=iac time bridge: $name ($(esc "$WHEN"))

[Timer]
Unit=iac-time@$name.service
$TIMER

[Install]
WantedBy=timers.target"
        [ "$unit" = "$(cat "$UNITS/iac-time-$name.timer" 2>/dev/null)" ] && continue
        printf '%s\n' "$unit" >"$UNITS/iac-time-$name.timer"; fresh+="$name "
    done
    for f in "$UNITS"/iac-time-*.timer; do        # timers whose task is gone or paused
        [ -e "$f" ] || continue
        name=$(basename "$f" .timer); name=${name#iac-time-}
        case $keep in *" $name "*) ;; *) sc disable --now "iac-time-$name.timer" 2>/dev/null || true; rm -f "$f" ;; esac
    done
    sc daemon-reload
    for name in $fresh; do
        sc enable --quiet "iac-time-$name.timer"
        sc restart "iac-time-$name.timer"
    done
    return "$broken"
}

linger_note() {
    if [ "$BACKEND" = launchd ]; then login_note; return; fi
    [ "$(loginctl show-user "${USER:-$(id -un)}" -p Linger --value 2>/dev/null)" = yes ] ||
        echo "time_bridge: timers run while you are logged in; for boot to shutdown run: loginctl enable-linger" >&2
}

cmd_add() {
    local usage="usage: add [--check C] [--offline C] [--dir D] [--mail A] [--tell NAME] [--repeat no] <name> <when> <to> [message]"
    when='' to='' check='' repeat='' offline='' dir='' mail='' tell='' paused='' body=''
    while [ $# -gt 0 ]; do
        case $1 in
            --check|--offline|--dir|--mail|--tell|--repeat) [ $# -ge 2 ] || die "$1 needs a value"; printf -v "${1#--}" %s "$2"; shift 2 ;;
            --*) die "unknown option: $1"$'\n'"$usage" ;;
            *) break ;;
        esac
    done
    [ $# -ge 3 ] || die "$usage"
    local name=$1 first said; when=$2 to=$3; shift 3
    need_room; valid_name "$name"
    [ ! -e "$IAC_TASKS/$name.task" ] || die "task '$name' exists: change it with 'set $name <field> <value>', or remove it first"
    is_rcpt "$to" || die "<to> must be a board name, a,b,c, * or ?: '$to'"$'\n'"$usage"
    [ -z "$tell" ] || is_rcpt "$tell" || die "--tell must be a board name, a,b,c or *: '$tell'"
    schedule "$when" new || die "$SCHED_ERR"
    when=$WHEN
    case ${1:-} in --*) die "options go before the task name: $1 (to send a message starting with --, pipe it on stdin)" ;; esac
    if [ $# -gt 0 ]; then body=$*; else body=$(cat); fi
    [ -n "${body//[[:space:]]/}" ] || die "empty message"$'\n'"$usage"
    first=1; installed && first=0
    mkdir -p "$IAC_TASKS"; write_task "$name"
    said="added $name: $when -> $to   ($IAC_TASKS/$name.task)"      # sync_units loads every task into these fields
    sync_units || true
    echo "$said"
    [ "$first" = 0 ] || linger_note
}

cmd_set() {
    [ $# -ge 2 ] || die "usage: set <name> <field> [value]   fields: when to message check offline dir mail tell repeat"
    local name=$1 field=$2; shift 2
    need_room; need_load "$name"
    case $field in
        when)    schedule "$*" new || die "$SCHED_ERR"; when=$WHEN ;;
        to)      is_rcpt "$*" || die "<to> must be a board name, a,b,c, * or ?: '$*'"; to=$* ;;
        message) [ -n "${*//[[:space:]]/}" ] || die "empty message"; body=$* ;;
        tell)    [ -z "$*" ] || is_rcpt "$*" || die "tell must be a board name, a,b,c or *: '$*'"; tell=$* ;;
        check|offline|dir|mail|repeat) printf -v "$field" %s "$*" ;;
        *) die "unknown field: $field   fields: when to message check offline dir mail tell repeat" ;;
    esac
    write_task "$name"; sync_units || true
    echo "set $name $field"
}

cmd_pause() {                                    # $1 = name, $2 = yes | ''
    need_room; need_load "$1"
    paused=$2; write_task "$1"; sync_units || true
    if [ -n "$2" ]; then echo "paused $1"; else echo "resumed $1"; fi
}

cmd_remove() {
    need_room; valid_name "$1"
    [ -e "$IAC_TASKS/$1.task" ] || die "no such task: $1"
    rm -rf "$IAC_TASKS/$1.task" "$IAC_TASKS/.$1.lock" "$TIME_HOME/ticks/$1.true"
    sync_units || true
    echo "removed $1"
}

cmd_list() {
    local f name last note any=0
    for f in "$IAC_TASKS"/*.task; do
        [ -e "$f" ] || continue
        any=1; name=$(basename "$f" .task)
        if ! is_name "$name"; then printf '%-16s BROKEN: bad task name\n' "$name"; continue; fi
        if ! load "$name"; then printf '%-16s BROKEN: %s\n' "$name" "${LOAD_ERR%%$'\n'*}"; continue; fi
        last=never; [ -e "$TIME_HOME/ticks/$name" ] && last=$(d_file "$TIME_HOME/ticks/$name")
        note=''
        if [ "$paused" = yes ]; then note='  PAUSED'
        elif [ "$(timer_when "$name")" != "$WHEN" ]; then note='  EDITED: run install'
        fi
        printf '%-16s %-24s -> %-10s last fired: %s%s%s\n' "$name" "$when" "$to" "$last" "${check:+  (checked)}" "$note"
    done
    [ "$any" = 1 ] || { echo "no tasks in $IAC_TASKS"; return 0; }
    timers_show
}

cmd_show() {
    valid_name "$1"; [ -e "$IAC_TASKS/$1.task" ] || die "no such task: $1"
    cat "$IAC_TASKS/$1.task"; echo
    load "$1" || echo "BROKEN: $LOAD_ERR"
    cmd_status "$1" 5
}

cmd_result() {                                   # the newest result file that exists for the task
    valid_name "$1"
    local res
    res=$(awk -F'\t' -v t="$1" '$2 == t && $5 != "" { print $5 }' "$LOG" 2>/dev/null | rev | while IFS= read -r f; do
              [ -s "$f" ] && { printf '%s' "$f"; break; }; done) || true
    [ -n "$res" ] || die "no result yet for task: $1"
    echo "== $res"; cat "$res"
}

# Forget old firings. Result files under a task's project dir are the project's
# and stay; so does a line that cannot be dated.
cmd_prune() {
    local days=${1:-30} cutoff tmp n=0 f
    [[ $days =~ ^[0-9]+$ ]] || die "usage: prune [days]"
    cutoff=$(d_ago "$days")
    if [ -s "$LOG" ]; then
        tmp=$LOG.tmp
        awk -F'\t' -v c="$cutoff" '$1 !~ /^[0-9][0-9][0-9][0-9]-/ || $1 >= c' "$LOG" >"$tmp" && mv "$tmp" "$LOG"
    fi
    while IFS= read -r f; do rm -f "$f"; n=$((n + 1)); done < <(find "$TIME_HOME" -mindepth 2 -name '*.md' -mtime "+$days" 2>/dev/null)
    echo "pruned: firings before $cutoff, $n result file(s)"
}

brief() { cat <<EOF
$CMD: schedule messages and work for agents. Room: ${IAC_ROOM:-not set (export IAC_ROOM)}

  $CMD add brief "weekdays 8am" hub "Prepare my morning brief."    a repeating task
  $CMD add call "tomorrow 9am" hub "Remind me to call the garage."   once
  $CMD add --check 'CMD' --repeat no watch "every 10m" hub "MSG"   only when CMD succeeds
  $CMD list                    what is scheduled, and when each last fired
  $CMD status                  recent firings: posted, running, done, failed
  $CMD result brief            the latest result of a task
  $CMD set brief when "daily 7:30"      change one field (when, to, message, check, ...)
  $CMD pause brief | resume brief | remove brief
  $CMD help                    everything: schedule wording, task files, results
EOF
}

usage() { sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//;p;}' "$SELF"; }

case ${1:-} in
    run)     [ $# -eq 2 ] || die "usage: run <name>"; cmd_run "$2" ;;
    add)     shift; cmd_add "$@" ;;
    set)     shift; cmd_set "$@" ;;
    pause)   [ $# -eq 2 ] || die "usage: pause <name>"; cmd_pause "$2" yes ;;
    resume)  [ $# -eq 2 ] || die "usage: resume <name>"; cmd_pause "$2" '' ;;
    remove)  [ $# -eq 2 ] || die "usage: remove <name>"; cmd_remove "$2" ;;
    install) rc=0; sync_units || rc=1; linger_note; exit "$rc" ;;
    list)    cmd_list ;;
    show)    [ $# -eq 2 ] || die "usage: show <name>"; cmd_show "$2" ;;
    status)  shift; cmd_status "$@" ;;
    result)  [ $# -eq 2 ] || die "usage: result <name>"; cmd_result "$2" ;;
    prune)   cmd_prune "${2:-}" ;;
    help|-h|--help) usage ;;
    '')      brief; exit 2 ;;
    *)       die "unknown verb: $1   (verbs: $VERBS)" ;;
esac
