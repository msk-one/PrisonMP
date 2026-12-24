# PrisonMP

Multiplayer servers for Prison Architect. Up to 8 players share one
prison on a dedicated server that keeps the world, runs scripted game
modes and rules, and gives its owner admin tools. The game's own simulation
and sync run unchanged; PrisonMP replaces its online transport with a
server you host yourself.

- **Dedicated server.** The server owns the prison, checkpoints it and
  serves it to everyone who joins. If the player whose game runs the
  simulation leaves, another takes over from the last checkpoint.
- **Resources.** Lua scripts on the server and in every player's game:
  events, commands, panels, key bindings, HTML pages, storage, exports and
  world access through the simulating game.
- **Mods.** A server can require game mods and Steam Workshop items;
  players download them on join and get their own mods back afterwards.
- **Admin.** Player identities, permission rules, kicks, bans, in-game
  admin commands, server-set game speed and a web admin panel.
- **Server list.** Public servers appear at [hub.prison.mp](https://hub.prison.mp);
  `prisonmp://` links join straight from the browser.

Status: 0.1.1, an early release. See [CHANGELOG.md](CHANGELOG.md).

## Download

Get the [latest release](https://github.com/msk-one/PrisonMP/releases/latest):

- `PrisonMP-<version>-windows-x64.zip` is all you need to play and host.
- `PrisonMP-<version>-windows-x64-nui.zip` is optional, for servers that show
  HTML pages. Unpack it next to the launcher.

To check the zips against `SHA256SUMS` from the same release, run
`Get-FileHash PrisonMP-*.zip | ForEach-Object { Select-String $_.Hash SHA256SUMS }`
in PowerShell: it prints a line for every zip that matches. The binaries are
not code signed, so Windows may warn when you start them.

## Playing

1. [Download](#download) the main zip and unpack it somewhere it can stay.
2. Run `PrisonMP Launcher.exe` once. It registers `prisonmp://` links.
3. Pick a server on [hub.prison.mp](https://hub.prison.mp) and press Join.

The launcher finds the game, checks it is the supported build, installs
PrisonMP into it and starts the game straight into the session.
`uninstall.bat` (or `--uninstall`) restores the stock files and your own
mods.

Something not working? [Troubleshooting](docs/troubleshooting.md) covers what
first-time players and hosts run into.

## Feedback

PrisonMP is young, and what you run into decides what we work on next. Tell
us what broke, what confused you and what you miss:
[open a report or a suggestion](https://github.com/msk-one/PrisonMP/issues/new/choose).

For a problem, run `collect-logs.bat` in your PrisonMP folder first. It puts
one zip with the logs of your last sessions on your Desktop, without
passwords, keys or addresses, and sends nothing. Attach it to the report.
Security problems go [here](SECURITY.md) instead.

## Hosting

Run `install.bat`, choose **h** and whether players need a password, then run
`start-server.bat` and forward UDP port 27150. You can
[switch](docs/hosting.md#password-or-open) between a password and an open
server later. Everything else, from worlds and checkpoints to mods,
resources, admins and the full `server.conf` reference, is in
[docs/hosting.md](docs/hosting.md).

## Writing resources

Start with [docs/resource-guide.md](docs/resource-guide.md); the full API
is in [docs/resource-api.md](docs/resource-api.md). The release's
`resources` folder has working samples.

## Documentation

All guides are indexed in [docs/README.md](docs/README.md), including
[how PrisonMP works](docs/architecture.md) and the protocols.

## Building

CMake 3.24+ and a C++17 compiler. Dependencies (ENet, Lua, zlib, MinHook)
are fetched at pinned commits.

Windows (Visual Studio 2022 Build Tools):

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release -LE slow -j 6 --output-on-failure
```

`tools/package.ps1 -Name NAME` builds the release zip in `out/`, and
`NAME-nui.zip` next to it when the optional HTML page host is built. That
host needs CEF: `tools/fetch_cef.ps1`, then configure `build-nui` with
`-DPRISONMP_CEF_ROOT=...` and build `prisonmp_nui`. CI builds both zips on
every push and pull request. The version is set once, in `CMakeLists.txt`.
Pushing the tag `v` plus that version publishes both zips and `SHA256SUMS`
as a release, with `docs/releases/<tag>.md` as its text.

Linux builds the server, launcher, test client and unit tests (the game
proxy is Windows only):

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

See [CONTRIBUTING.md](CONTRIBUTING.md) before sending changes.

## Supported game build

PrisonMP supports one Prison Architect build (Steam, 64-bit Windows),
identified by SHA-256, and verifies every function it hooks by byte
signature before touching the game. Any other build fails closed and plays
stock.

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).
Third-party code is listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

PrisonMP is an unofficial community project. It is not affiliated with or
endorsed by Introversion Software or Paradox Interactive. Prison Architect
is their trademark. This repository contains no game code or assets; you
need your own copy of the game.
