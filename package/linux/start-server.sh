#!/bin/sh
# Starts the PrisonMP server in this terminal. Type status or quit here.
# The first run writes server.conf with a fresh join password and host key.
set -eu
root=$(cd "$(dirname "$0")" && pwd)
conf="$root/server.conf"

secret() {
    LC_ALL=C tr -dc 'abcdefghjkmnpqrstuvwxyz23456789' </dev/urandom | head -c 16
}

if [ ! -f "$conf" ]; then
    mkdir -p "$root/logs"
    umask 077
    sed -e "s|^# join_password=$|join_password=$(secret)|" \
        -e "s|^# host_key=$|host_key=$(secret)|" \
        -e "s|^log_path=.*|log_path=$root/logs/server.log|" \
        -e "s|^resource_root=.*|resource_root=$root/resources|" \
        -e "s|^world=.*|world=$root/worlds/default.prison|" \
        "$root/server.conf.example" >"$conf"
    echo "Wrote $conf"
fi

port=$(sed -n 's/^listen_port=//p' "$conf")
echo "PrisonMP server on UDP port $port. Open that port in your firewall and router for friends outside your network."
echo "Join password: $(sed -n 's/^join_password=//p' "$conf")"
exec "$root/bin/prisonmp_server" --config "$conf"
