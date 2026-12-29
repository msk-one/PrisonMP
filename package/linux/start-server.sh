#!/bin/sh
# Starts the PrisonMP server in this terminal. Type status or quit here.
# The first run asks whether players need a password and writes server.conf.
# Without a terminal to ask in it takes a password.
set -eu
root=$(cd "$(dirname "$0")" && pwd)
conf="$root/server.conf"

secret() {
    LC_ALL=C tr -dc 'abcdefghjkmnpqrstuvwxyz23456789' </dev/urandom | head -c 16
}

if [ ! -f "$conf" ]; then
    answer=
    if [ -t 0 ]; then
        printf 'Should players need a password, or can anyone join? [p/o, Enter for password] '
        read -r answer || answer=
    fi
    case "$answer" in
    [oO]*) access='s|^# open_server=1$|open_server=1|' ;;
    *) access="s|^# join_password=$|join_password=$(secret)|" ;;
    esac
    mkdir -p "$root/logs"
    umask 077
    sed -e "$access" \
        -e "s|^log_path=.*|log_path=$root/logs/server.log|" \
        -e "s|^resource_root=.*|resource_root=$root/resources|" \
        -e "s|^world=.*|world=$root/worlds/default.prison|" \
        "$root/server.conf.example" >"$conf"
    echo "Wrote $conf"
fi

port=$(sed -n 's/^listen_port=//p' "$conf")
echo "PrisonMP server on UDP port $port. Open that port in your firewall and router for friends outside your network."
password=$(sed -n 's/^join_password=//p' "$conf")
if [ -n "$password" ]; then
    echo "Join password: $password"
elif grep -q '^open_server=1' "$conf"; then
    echo "No join password: anyone can join."
fi
# "restart" on the console or in the admin panel ends the server with code 75: start it again.
# A signal to this script goes on to the server, which saves the prison and stops.
child=
trap 'if [ -n "$child" ]; then kill -TERM "$child" 2>/dev/null || true; fi' TERM INT HUP
while :; do
    "$root/bin/prisonmp_server" --config "$conf" <&0 &
    child=$!
    code=0
    wait "$child" || code=$?
    # A signal ends the wait early: wait for the server itself.
    while kill -0 "$child" 2>/dev/null; do
        code=0
        wait "$child" || code=$?
    done
    [ "$code" -eq 75 ] || exit "$code"
    echo "Restarting the server..."
done
