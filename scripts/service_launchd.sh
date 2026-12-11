# service_launchd.sh: the macOS half of service.sh, which sources it on Darwin.
#
# The bridge runs as a launchd agent, ~/Library/LaunchAgents/iac-<bridge>.plist,
# restarted 30 s after any exit, while you are logged in to the desktop. Its
# output goes to ~/Library/Logs/iac-<bridge>.log.
#
# Tests point IAC_UNITS and IAC_LAUNCHCTL elsewhere.
units=${IAC_UNITS:-$HOME/Library/LaunchAgents}
domain=gui/$(id -u)
lc() { ${IAC_LAUNCHCTL:-launchctl} "$@"; }
xml() { printf '%s' "$1" | sed 's/&/\&amp;/g; s/</\&lt;/g; s/>/\&gt;/g'; }

remove_unit() {
    lc bootout "$domain/$name" 2>/dev/null || true
    rm -f "$units/$name.plist"
    echo "removed $name"
}
install_unit() {
    log=$HOME/Library/Logs/$name.log
    mkdir -p "$units" "$HOME/Library/Logs"
    cat >"$units/$name.plist" <<UNIT
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
<key>Label</key><string>$name</string>
<key>ProgramArguments</key><array><string>$(xml "$prog")</string></array>
<key>EnvironmentVariables</key><dict>
<key>PATH</key><string>$(xml "$PATH")</string>
<key>IAC</key><string>$(xml "$root/iac")</string>
</dict>
<key>RunAtLoad</key><true/>
<key>KeepAlive</key><true/>
<key>ThrottleInterval</key><integer>30</integer>
<key>StandardOutPath</key><string>$(xml "$log")</string>
<key>StandardErrorPath</key><string>$(xml "$log")</string>
</dict>
</plist>
UNIT
    lc bootout "$domain/$name" 2>/dev/null || true
    lc bootstrap "$domain" "$units/$name.plist" || { sleep 1; lc bootstrap "$domain" "$units/$name.plist"; }
    echo "running $name   (log: $log)"
    echo "note    it runs while you are logged in to the desktop"
}
