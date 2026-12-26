# launchd.sh: the macOS half of time_bridge.sh, which sources it on Darwin.
#
# launchd agents hold the schedule in place of systemd timers, and the GNU tools
# that stock macOS lacks (date -d, readlink -m, flock, timeout, tac) are replaced
# by the functions below. Needs nothing beyond what macOS ships.
#
#   launchd agent  ->  time_bridge.sh run <task>  ->  iac send  ->  agent on recv
#
# One agent per task, $UNITS/iac-time-<task>.plist (default ~/Library/LaunchAgents),
# and one file with the environment of them all, $UNITS/iac-time.env.
#
# What differs from systemd:
#   - A schedule is one the wording in `help` produces, or weekday names with a
#     time (Mon..Fri 08:00, sat,sun 10:00). Other OnCalendar expressions are refused.
#   - A clock schedule missed while the Mac slept fires on wake. One missed while
#     it was off is lost, except a one-time task, which fires at the next login.
#   - Agents run while you are logged in to the desktop.
#
# Tests point IAC_TIME_UNITS and TIME_LAUNCHCTL elsewhere.

FIRED=${IAC_TIME_FIRED:-}; unset IAC_TIME_FIRED          # set in iac-time.env: this run was started by launchd
DOMAIN=gui/$(id -u)
lc() { ${TIME_LAUNCHCTL:-launchctl} "$@"; }
units_dir()   { echo "$HOME/Library/LaunchAgents"; }
timer_when()  { sed -n 's/^<!-- when: \(.*\) -->$/\1/p' "$UNITS/iac-time-$1.plist" 2>/dev/null; }
timers_show() { lc list 2>/dev/null | grep 'iac-time-' || true; }
installed()   { [ -e "$UNITS/iac-time.env" ]; }
login_note()  { echo "time_bridge: tasks fire while you are logged in to the desktop" >&2; }

# ---- the GNU tools, each replaced only where it is absent ----

if ! readlink -m / >/dev/null 2>&1; then
canon() {                                        # the part of the path that exists is resolved, the rest appended
    local p=$1 rest='' d
    [ -n "$p" ] || return 1
    case $p in /*) ;; *) p=$PWD/$p ;; esac
    while [ -L "$p" ]; do d=$(readlink "$p"); case $d in /*) p=$d ;; *) p=$(dirname "$p")/$d ;; esac; done
    while [ ! -d "$p" ]; do rest=/$(basename "$p")$rest; p=$(dirname "$p"); done
    p=$(cd -P "$p" && pwd -P) || return 1
    printf '%s\n' "${p%/}$rest"
}
fi

if ! date --version >/dev/null 2>&1; then        # BSD date
d_parse() {                                      # today|tomorrow HH:MM, or YYYY-MM-DD[ HH:MM[:SS]]
    local s=$1 out re='^([0-9]{4}-[0-9]{2}-[0-9]{2})([ tT]([0-9]{1,2}):([0-9]{2})(:([0-9]{2}))?)?$'
    case $s in
        today\ *)    s="$(date +%Y-%m-%d) ${s#today }" ;;
        tomorrow\ *) s="$(date -v+1d +%Y-%m-%d) ${s#tomorrow }" ;;
    esac
    [[ $s =~ $re ]] || return 1
    s=$(printf '%s %02d:%s:%s' "${BASH_REMATCH[1]}" "$((10#${BASH_REMATCH[3]:-0}))" "${BASH_REMATCH[4]:-00}" "${BASH_REMATCH[6]:-00}")
    out=$(date -j -f '%Y-%m-%d %H:%M:%S' "$s" '+%Y-%m-%d %H:%M:%S' 2>/dev/null) || return 1
    [ "$out" = "$s" ] && printf '%s\n' "$out"    # date rolls 02-31 over into March: refuse what it changed
}
d_in() {
    local u
    case $2 in seconds) u=S ;; minutes) u=M ;; hours) u=H ;; days) u=d ;; *) return 1 ;; esac
    date -v+"$1$u" '+%Y-%m-%d %H:%M:%S'
}
d_epoch() { date -j -f '%Y-%m-%d %H:%M:%S' "$1" +%s; }
d_ago()   { date -v-"$1"d +%Y-%m-%dT%H:%M:%S; }
d_file()  { date -r "$(stat -f %m "$1")" '+%Y-%m-%d %H:%M'; }
fi

command -v tac >/dev/null 2>&1 || rev() { tail -r; }

if ! command -v timeout >/dev/null 2>&1; then
limit() {                                        # TERM after $1 seconds, KILL 5 s later
    local s=$1 pid dog rc; shift
    "$@" & pid=$!
    ( set +e; sleep "$s"; pkill -TERM -P "$pid"; kill -TERM "$pid"
      sleep 5;    pkill -KILL -P "$pid"; kill -KILL "$pid" ) >/dev/null 2>&1 & dog=$!
    { wait "$pid"; } 2>/dev/null && rc=0 || rc=$?
    kill "$dog" 2>/dev/null; { wait "$dog"; } 2>/dev/null || true
    [ "$rc" != 143 ] || rc=124
    return "$rc"
}
fi

if ! command -v flock >/dev/null 2>&1; then      # the same flock(2) by perl: the kernel frees it when its holder ends, however it ends
flock() {                                        # -w SECONDS FD, or -n FD
    local s=0; [ "$1" = -n ] || { s=$2; shift; }
    LC_ALL=C perl -e 'use Fcntl ":flock"; open my $f, ">&=", $ARGV[1] or exit 1; my $end = time + $ARGV[0];
        until (flock $f, LOCK_EX | LOCK_NB) { exit 1 if time >= $end; select undef, undef, undef, 0.1 }' "$s" "$2"
}
# until 2026-12-26 the lock was a directory: one left behind goes (IAC_TASKS has no default yet here)
for d in "${IAC_TASKS:-$HOME/.config/iac/tasks}"/.*.lock/; do
    [ ! -d "$d" ] || { rm -f "${d}pid"; rmdir "$d"; }
done
fi

# ---- schedules ----

dow() {                                          # a day name -> launchd's number
    case $1 in
        sun|sunday) echo 0 ;; mon|monday) echo 1 ;; tue|tuesday) echo 2 ;; wed|wednesday) echo 3 ;;
        thu|thursday) echo 4 ;; fri|friday) echo 5 ;; sat|saturday) echo 6 ;; *) return 1 ;;
    esac
}
entry() {                                        # KEY N ... -> one calendar dict
    printf '<dict>'
    while [ $# -gt 0 ]; do printf '<key>%s</key><integer>%s</integer>' "$1" "$2"; shift 2; done
    printf '</dict>\n'
}

# calendar CAL: the systemd calendar line that schedule() builds, as launchd
# calendar dicts. Returns 1 for an expression launchd cannot hold.
calendar() {
    local c days part a b H M re
    c=$(printf '%s' "$1" | tr 'A-Z' 'a-z')
    case $c in
        hourly)  entry Minute 0; return ;;
        daily)   entry Hour 0 Minute 0; return ;;
        weekly)  entry Weekday 1 Hour 0 Minute 0; return ;;
        monthly) entry Day 1 Hour 0 Minute 0; return ;;
    esac
    re='^[0-9]{4}-([0-9]{2})-([0-9]{2}) ([0-9]{2}):([0-9]{2}):[0-9]{2}$'       # once: launchd has no year and no seconds
    if [[ $c =~ $re ]]; then
        entry Month "$((10#${BASH_REMATCH[1]}))" Day "$((10#${BASH_REMATCH[2]}))" Hour "$((10#${BASH_REMATCH[3]}))" Minute "$((10#${BASH_REMATCH[4]}))"
        return
    fi
    re='^([^ ]+) ([0-9]{1,2}):([0-9]{2})$'
    [[ $c =~ $re ]] || return 1
    days=${BASH_REMATCH[1]} H=$((10#${BASH_REMATCH[2]})) M=$((10#${BASH_REMATCH[3]}))
    [ "$H" -le 23 ] && [ "$M" -le 59 ] || return 1
    [ "$days" != '*-*-*' ] || { entry Hour "$H" Minute "$M"; return; }
    re='^[a-z.,]+$'
    [[ $days =~ $re ]] || return 1
    for part in ${days//,/ }; do                 # mon | mon..fri, a range may wrap past Saturday
        a=$(dow "${part%%..*}") && b=$(dow "${part##*..}") || return 1
        while :; do
            entry Weekday "$a" Hour "$H" Minute "$M"
            [ "$a" != "$b" ] || break
            a=$(( (a + 1) % 7 ))
        done
    done
}
cal_ok() { calendar "$1" >/dev/null; }

start_keys() {                                   # the [Timer] lines of schedule() -> launchd keys
    local line n
    while IFS= read -r line; do
        case $line in
            OnUnitActiveSec=*)
                n=${line#*=}
                case $n in *s) n=${n%s} ;; *m) n=$((${n%m} * 60)) ;; *h) n=$((${n%h} * 3600)) ;; *d) n=$((${n%d} * 86400)) ;; esac
                printf '<key>StartInterval</key><integer>%s</integer>\n' "$n" ;;
            OnCalendar=*)
                printf '<key>StartCalendarInterval</key><array>\n%s\n</array>\n' "$(calendar "${line#*=}")" ;;
        esac
    done <<<"$1"
}

# A one-time task also starts at login, which catches up a date missed while the
# Mac was off. So launchd can start it before its date: at login, and a year early.
# early: true for such a firing; the last minute before the date is waited out.
early() {
    [ -n "$FIRED" ] && [[ $when == at\ * ]] || return 1
    local left=$(( $(d_epoch "${when#at }") - $(date +%s) ))
    [ "$left" -gt 0 ] || return 1
    [ "$left" -le 60 ] || return 0
    sleep "$left"; return 1
}

# ---- agents ----

xml() { printf '%s' "$1" | sed 's/&/\&amp;/g; s/</\&lt;/g; s/>/\&gt;/g'; }
sq()  { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }           # one single-quoted shell word

plist() {                                        # $1 = task name; from WHEN and TIMER
    local atlogin=''
    case $WHEN in at\ *) atlogin='<key>RunAtLoad</key><true/>' ;; esac
    cat <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<!-- when: $WHEN -->
<dict>
<key>Label</key><string>iac-time-$1</string>
<key>ProgramArguments</key><array>
<string>/bin/sh</string><string>-c</string><string>. "\$1"; exec "\$2" run "\$3"</string><string>sh</string>
<string>$(xml "$UNITS/iac-time.env")</string><string>$(xml "$SELF")</string><string>$1</string>
</array>
$(start_keys "$TIMER")
$atlogin
<key>StandardErrorPath</key><string>$(xml "$TIME_HOME/launchd.log")</string>
</dict>
</plist>
EOF
}

# Make the agents match the task files: the launchd counterpart of sync_units.
sync_agents() {
    [ -n "${TIME_LAUNCHCTL:-}" ] || command -v launchctl >/dev/null || die "launchctl not found; call 'run' from cron instead"
    mkdir -p "$UNITS" "$IAC_TASKS" "$TIME_HOME"
    local envf=$UNITS/iac-time.env f n unit keep=' ' fresh=' ' broken=0 self=''
    # One task directory per user, as with systemd: the prune below would erase another directory's agents.
    if [ -e "$envf" ] && ! grep -qxF "export IAC_TASKS=$(sq "$IAC_TASKS")" "$envf"; then
        die "the installed agents belong to another task directory: $(grep '^export IAC_TASKS=' "$envf"); set IAC_TASKS to it"
    fi
    cat >"$envf" <<EOF
# The environment of every iac-time agent. Written by time_bridge.sh.
export PATH=$(sq "$PATH")
export IAC=$(sq "$IAC") IAC_ROOM=$(sq "$IAC_ROOM")
export IAC_TASKS=$(sq "$IAC_TASKS")
export IAC_FROM=$(sq "$FROM") IAC_TIME_HOME=$(sq "$TIME_HOME") TIME_MAILER=$(sq "$MAILER")
export IAC_TIME_UNITS=$(sq "$UNITS") IAC_TIME_FIRED=1
EOF
    for f in "$IAC_TASKS"/*.task; do
        [ -e "$f" ] || continue
        n=$(basename "$f" .task)
        if ! is_name "$n" || ! load "$n"; then
            is_name "$n" || LOAD_ERR="$f: bad task name"
            echo "time_bridge: skipped ${LOAD_ERR%%$'\n'*}" >&2; broken=1
            if is_name "$n" && [ -e "$UNITS/iac-time-$n.plist" ]; then keep+="$n "; fi   # it still fires, and reports itself
            continue
        fi
        [ "$paused" = yes ] && continue
        keep+="$n "
        unit=$(plist "$n")
        [ "$unit" = "$(cat "$UNITS/iac-time-$n.plist" 2>/dev/null)" ] && continue
        printf '%s\n' "$unit" >"$UNITS/iac-time-$n.plist"; fresh+="$n "
    done
    for f in "$UNITS"/iac-time-*.plist; do       # agents whose task is gone or paused
        [ -e "$f" ] || continue
        n=$(basename "$f" .plist); n=${n#iac-time-}
        case $keep in *" $n "*) continue ;; esac
        rm -f "$f"
        if [ -n "$FIRED" ] && [ "$n" = "${name:-}" ]; then self=$n; else lc bootout "$DOMAIN/iac-time-$n" 2>/dev/null || true; fi
    done
    for n in $fresh; do                          # only a new or changed agent is reloaded
        lc bootout "$DOMAIN/iac-time-$n" 2>/dev/null || true
        lc bootstrap "$DOMAIN" "$UNITS/iac-time-$n.plist" 2>/dev/null || { sleep 1; lc bootstrap "$DOMAIN" "$UNITS/iac-time-$n.plist"; } ||
            echo "time_bridge: launchd did not load $n (are you logged in to the desktop?)" >&2
    done
    # Last, and not waited for: launchd ends this very run to unload its agent, and bootout returns only after that.
    [ -z "$self" ] || { lc bootout "$DOMAIN/iac-time-$self" >/dev/null & sleep 1; }
    return "$broken"
}
