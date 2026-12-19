#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# kqapp install --service on this machine's service manager (launchd, systemd, Windows), end
# to end: a program registered, started, killed and started again, installed again, moved to a
# newer version and rolled back, removed;
# a program that ends with status 0, started again under --restart always only.
#
#   tests/kqapp/service/run.sh [--system] [--account <name>]
#
# kqapp, koloq and kqvm come from the PATH. --system registers services of the machine: run it
# as root (sudo), under Windows from an administrator's prompt (always: Windows has services of
# the machine only). It registers the services svcapp and quitapp: none of that name may be
# registered already. Each check prints `service: ok: <what>`; the first failure prints
# `service: FAILED: <what>`, removes what the test registered, and the status is 1.
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LEVEL=()
while [ $# -gt 0 ]; do
    case "$1" in
        --system) LEVEL+=(--system) ;;
        --account) LEVEL+=(--account "$2"); shift ;;
        *) echo "usage: $0 [--system] [--account <name>]" >&2; exit 2 ;;
    esac
    shift
done

WINDOWS=0
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) WINDOWS=1 ;; esac
if [ "$WINDOWS" = 1 ] && [ "${#LEVEL[@]}" = 0 ]; then
    LEVEL=(--system)
fi

W="$(mktemp -d)"
# The service may run as another account (--account): it writes its notes here.
chmod 755 "$W"
native() {
    if [ "$WINDOWS" = 1 ]; then cygpath -m "$1"; else printf '%s\n' "$1"; fi
}
R="$(native "$W/root")"
NOTES="$W/notes"
touch "$NOTES"
chmod 666 "$NOTES"

cleanup() {
    kqapp uninstall svcapp --root "$R" >/dev/null 2>&1
    kqapp uninstall quitapp --root "$R" >/dev/null 2>&1
    rm -rf "$W"
}
fail() {
    echo "service: FAILED: $*"
    echo "--- notes:"; cat "$NOTES"
    for log in "$W"/root/logs/*.log; do
        [ -f "$log" ] && { echo "--- $log:"; tail -20 "$log"; }
    done
    kqapp list --root "$R"
    if [ "$WINDOWS" = 1 ]; then
        # How the service manager saw the services end: a crash, or the status they reported.
        for app in svcapp quitapp; do
            sc.exe queryex "koloq-$app"
            sc.exe qfailure "koloq-$app"
        done
        MSYS_NO_PATHCONV=1 wevtutil qe System "/q:*[System[Provider[@Name='Service Control Manager']]]" /c:12 /rd:true /f:text
        MSYS_NO_PATHCONV=1 wevtutil qe Application "/q:*[System[Provider[@Name='Application Error']]]" /c:4 /rd:true /f:text
    fi
    cleanup
    exit 1
}
ok() {
    echo "service: ok: $*"
}

# The lines of `app` in the notes, its last process.
starts() {
    grep -c "^$1 " "$NOTES"
}
last_pid() {
    sed -n "s/^$1 .*pid \([0-9]*\).*/\1/p" "$NOTES" | tail -1
}
# Waits until `app` has started `n` times or more, 30 seconds at most.
wait_starts() {
    local i=0
    while [ "$(starts "$1")" -lt "$2" ]; do
        i=$((i + 1))
        [ "$i" -le 60 ] || return 1
        sleep 0.5
    done
}
# The state kqapp list gives the service of the only package with one.
state() {
    kqapp list --root "$R" --json | sed -n 's/.*"state": "\([^"]*\)".*/\1/p' | head -1
}
alive() {
    if [ "$WINDOWS" = 1 ]; then
        tasklist //FI "PID eq $1" //NH 2>/dev/null | grep -qw "$1"
    else
        kill -0 "$1" 2>/dev/null
    fi
}
kill_hard() {
    if [ "$WINDOWS" = 1 ]; then
        taskkill //F //PID "$1" >/dev/null
    else
        kill -9 "$1" 2>/dev/null || sudo -n kill -9 "$1"
    fi
}
# What the service manager itself says: 0 when the service `app` is registered.
registered() {
    if [ "$WINDOWS" = 1 ]; then
        sc.exe query "koloq-$1" >/dev/null 2>&1
    elif [ "$(uname -s)" = Darwin ]; then
        local domain="gui/$(id -u)"
        [ "${LEVEL[0]:-}" = --system ] && domain=system
        launchctl print "$domain/org.koloq.app.$1" >/dev/null 2>&1
    else
        local user=--user
        [ "${LEVEL[0]:-}" = --system ] && user=
        # shellcheck disable=SC2086
        ! systemctl $user show "koloq-$1.service" --property=LoadState | grep -q not-found
    fi
}

for app in svcapp quitapp; do
    cp -R "$HERE/$app" "$W/$app"
    (cd "$W/$app" && koloq pack >"$W/$app.pack.log" 2>&1) || { cat "$W/$app.pack.log"; fail "koloq pack $app"; }
done
# svcapp 0.2.0, for the update and the rollback.
cp -R "$HERE/svcapp" "$W/svcapp2"
sed 's/^version = "0.1.0"/version = "0.2.0"/' "$HERE/svcapp/koloq.toml" >"$W/svcapp2/koloq.toml"
(cd "$W/svcapp2" && koloq pack >"$W/svcapp2.pack.log" 2>&1) || { cat "$W/svcapp2.pack.log"; fail "koloq pack svcapp 0.2.0"; }
SVC="$(native "$W/svcapp/target/pack/svcapp-0.1.0.kqp")"
SVC2="$(native "$W/svcapp2/target/pack/svcapp-0.2.0.kqp")"
QUIT="$(native "$W/quitapp/target/pack/quitapp-0.1.0.kqp")"
NOTES_ENV="SVC_NOTES=$(native "$NOTES")"

# 1. Registered and started, with the installation's environment.
kqapp install "$SVC" --service ${LEVEL[@]+"${LEVEL[@]}"} --env SVC_GREETING=bonjour --env "$NOTES_ENV" --root "$R" \
    >"$W/install.log" 2>&1 || { cat "$W/install.log"; fail "kqapp install --service"; }
grep -q "Service svcapp (" "$W/install.log" || { cat "$W/install.log"; fail "install names the service"; }
wait_starts svcapp 1 || fail "svcapp started by the service manager"
grep -q "^svcapp started, pid [0-9]*, bonjour$" "$NOTES" || fail "svcapp has its --env"
p1="$(last_pid svcapp)"
[ "$(state)" = running ] || fail "kqapp list: running (it says $(state))"
ok "registered, started (pid $p1), its environment, kqapp list says running"
# Its output, as it is written (systemd: the journal).
if [ -f "$W/root/logs/svcapp.log" ]; then
    grep -q "svcapp started, pid $p1" "$W/root/logs/svcapp.log" || fail "the line in logs/svcapp.log while it runs"
    ok "its output in logs/svcapp.log while it runs"
fi

# 2. Killed: started again.
kill_hard "$p1"
wait_starts svcapp 2 || fail "svcapp started again after kill"
p2="$(last_pid svcapp)"
[ "$p2" != "$p1" ] || fail "a new process"
ok "killed, started again (pid $p2)"

# 3. Installed again: the service restarted on it.
kqapp install "$SVC" --service ${LEVEL[@]+"${LEVEL[@]}"} --env SVC_GREETING=again --env "$NOTES_ENV" --root "$R" --force \
    >"$W/install.log" 2>&1 || { cat "$W/install.log"; fail "kqapp install --service --force"; }
wait_starts svcapp 3 || fail "svcapp restarted by install --force"
grep -q "^svcapp started, pid [0-9]*, again$" "$NOTES" || fail "svcapp restarted with its new --env"
p3="$(last_pid svcapp)"
sleep 1
alive "$p2" && fail "the former process ended"
ok "installed again: restarted with the new configuration (pid $p3)"

# 3b. A newer version: restarted on it; rolled back: restarted on the former, with its configuration.
kqapp install "$SVC2" --service ${LEVEL[@]+"${LEVEL[@]}"} --env SVC_GREETING=deux --env "$NOTES_ENV" --root "$R" \
    >"$W/install.log" 2>&1 || { cat "$W/install.log"; fail "kqapp install svcapp 0.2.0 --service"; }
wait_starts svcapp 4 || fail "svcapp restarted on 0.2.0"
grep -q "^svcapp started, pid [0-9]*, deux$" "$NOTES" || fail "svcapp 0.2.0 runs with its --env"
p4="$(last_pid svcapp)"
kqapp rollback svcapp --root "$R" >"$W/rollback.log" 2>&1 || { cat "$W/rollback.log"; fail "kqapp rollback svcapp"; }
grep -q "Rolled back svcapp 0.2.0 -> 0.1.0" "$W/rollback.log" || { cat "$W/rollback.log"; fail "rollback names the versions"; }
grep -q "Service svcapp restarted on 0.1.0" "$W/rollback.log" || { cat "$W/rollback.log"; fail "rollback names the service"; }
wait_starts svcapp 5 || fail "svcapp restarted by the rollback"
[ "$(sed -n 's/^svcapp started, pid [0-9]*, //p' "$NOTES" | tail -1)" = again ] || fail "svcapp 0.1.0 back with its --env"
p3="$(last_pid svcapp)"
sleep 1
alive "$p4" && fail "the process of 0.2.0 ended"
kqapp list --root "$R" | grep -q "^svcapp 0.1.0 " || { kqapp list --root "$R"; fail "kqapp list: svcapp 0.1.0"; }
[ "$(state)" = running ] || fail "kqapp list after the rollback: running (it says $(state))"
ok "0.2.0 installed, rolled back: restarted on 0.1.0 with its configuration (pid $p3)"

# 4. Uninstalled: stopped, removed from the system.
kqapp uninstall svcapp --root "$R" >"$W/uninstall.log" 2>&1 || { cat "$W/uninstall.log"; fail "kqapp uninstall"; }
sleep 1
registered svcapp && fail "the service removed from the service manager"
alive "$p3" && fail "the program stopped"
ok "uninstalled: stopped, no longer registered"

# 5. Ends with status 0: not started again (on-failure).
kqapp install "$QUIT" --service ${LEVEL[@]+"${LEVEL[@]}"} --env "$NOTES_ENV" --root "$R" >"$W/install.log" 2>&1 ||
    { cat "$W/install.log"; fail "kqapp install quitapp --service"; }
wait_starts quitapp 1 || fail "quitapp started"
sleep 6
[ "$(starts quitapp)" = 1 ] || fail "quitapp, status 0, not started again under on-failure ($(starts quitapp) starts)"
ok "status 0 under on-failure: ran once"

# 6. --restart always: started again after status 0 too.
kqapp install "$QUIT" --service ${LEVEL[@]+"${LEVEL[@]}"} --restart always --env "$NOTES_ENV" --root "$R" --force \
    >"$W/install.log" 2>&1 || { cat "$W/install.log"; fail "kqapp install quitapp --restart always"; }
wait_starts quitapp 4 || fail "quitapp started again under always ($(starts quitapp) starts)"
ok "status 0 under always: started again ($(starts quitapp) starts)"
kqapp uninstall quitapp --root "$R" >/dev/null 2>&1 || fail "kqapp uninstall quitapp"
registered quitapp && fail "quitapp removed from the service manager"

cleanup
echo "service: all passed (${LEVEL[*]:-user})"
