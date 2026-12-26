#!/bin/sh
# Builds out/<name>.tar.gz for Linux from a Release build in build/.
#   tools/package.sh [name] [path/to/pops_api.dll]
# The proxy DLL is the Windows build (the game runs through Proton); without
# it the archive has the server only.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
name=${1:-PrisonMP-$(git -C "$root" rev-parse --short HEAD)-linux-x64}
proxy=${2:-}
stage="$root/out/$name"
rm -rf "$stage"
mkdir -p "$stage/bin" "$stage/resources"
install -m 755 "$root/build/bin/prisonmp_server" "$stage/bin/"
install -m 755 "$root/build/bin/prisonmp-launcher" "$stage/"
if [ -n "$proxy" ]; then
    mkdir -p "$stage/proxy"
    install -m 644 "$proxy" "$stage/proxy/pops_api.dll"
fi
cp -R "$root/resources/world_rules" "$root/resources/admin_tools" "$root/resources/resource-kit" "$stage/resources/"
cp -R "$root/worlds" "$stage/"
install -m 644 "$root/server.conf.example" "$root/LICENSE" "$root/NOTICE" "$root/THIRD_PARTY_NOTICES.md" "$stage/"
install -m 644 "$root/package/linux/README.txt" "$stage/"
install -m 755 "$root/package/linux/start-server.sh" "$stage/"
tar -C "$root/out" -czf "$root/out/$name.tar.gz" "$name"
echo "$root/out/$name.tar.gz"
