<p align="center"><img src="docs/assets/logo.png" alt="PrisonMP" width="520"></p>
<p align="center"><b>Multiplayer Framework for Prison Architect</b></p>
<p align="center"><a href="https://prison.mp">prison.mp</a> &middot; <a href="https://hub.prison.mp">Servers</a> &middot; <a href="https://discord.gg/e93jUHJXWt">Discord</a></p>

# PrisonMP

PrisonMP is a multiplayer framework for Prison Architect. Up to 8 players share one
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

Status: 0.3.4, an early release. See [CHANGELOG.md](CHANGELOG.md).

## Download

Get the [latest release](https://github.com/msk-one/PrisonMP/releases/latest):

**`PrisonMP-Setup-<version>.exe` is all you need.** It installs for your
Windows user, without administrator rights, and sets up join links and HTML
pages. Tick "I also want to run a server on this PC" in it to host too.
[What it changes on your PC](docs/troubleshooting.md#what-does-prisonmp-change-on-my-pc)
is one file of the game, and uninstalling puts that back.

Without an installer, for example for a server PC:

- `PrisonMP-<version>-windows-x64.zip` has everything to play and host.
- `PrisonMP-<version>-windows-x64-nui.zip` adds HTML pages for players, for
  servers that show them. Unpack it next to the launcher.

To check a download against `SHA256SUMS` from the same release, run
`Get-FileHash PrisonMP-* | ForEach-Object { Select-String $_.Hash SHA256SUMS }`
in PowerShell: it prints a line for every file that matches. The binaries are
not code signed, so Windows may warn when you start the installer or the
launcher.

## Playing

1. [Download](#download) the installer and run it.
2. Pick a server on [hub.prison.mp](https://hub.prison.mp) and press Join. Next
   time, **PrisonMP** on your desktop or in the Start menu takes you there.

PrisonMP finds the game, checks it is the supported build, installs itself
into it and starts the game straight into the session. Uninstalling it in the
Windows settings restores the stock files and your own mods.

Type the name you want to play under on [hub.prison.mp](https://hub.prison.mp).
PrisonMP remembers it; until you pick one, others see your Steam name.
[Changing it](docs/troubleshooting.md#how-do-i-change-my-name) works without
the hub too.

Press **Enter** to chat. While typing, scroll over the messages or use
Page Up and Page Down to read back through the last 50 lines. Home shows
the oldest line and End returns to the latest. Drag across text and press
Ctrl+C to copy it. Enter sends your message and Esc cancels it.

Players and server need releases that play together. When they do not,
PrisonMP names both and offers the download page. To update, run the new
installer over the old version.

With the zip: unpack it somewhere it can stay and run `PrisonMP Launcher.exe`
once, which registers the join links. `uninstall.bat` takes it all out again.

Something not working? [Troubleshooting](docs/troubleshooting.md) covers what
first-time players and hosts run into.

## Feedback

PrisonMP is young, and what you run into decides what we work on next. Tell
us what broke, what confused you and what you miss:
[open a report or a suggestion](https://github.com/msk-one/PrisonMP/issues/new/choose),
or come and talk to us on [Discord](https://discord.gg/e93jUHJXWt).

For a problem, open **Collect logs for a report** in the Start menu first
(`collect-logs.bat` in the zip). It puts one zip with the logs of your last sessions on your Desktop, without
passwords, keys or addresses, and sends nothing. Attach it to the report.
Security problems go [here](SECURITY.md) instead.

## Hosting

Tick "I also want to run a server on this PC" in the installer, press **Set up
my server** at its end and forward UDP port 27150. With the zip, run
`start-server.bat`. It asks whether players need a password. You can
[switch](docs/hosting.md#password-or-open) between a password and an open
server later. Everything else, from worlds and checkpoints to mods,
resources, admins and the full `server.conf` reference, is in
[docs/hosting.md](docs/hosting.md).

## Writing resources

Run `.\bin\prisonmp_server.exe --new-resource night_shift` from the server
folder. [Try your first command without the game](docs/resource-guide.md)
and get completion in LuaLS. The full API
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
`-DPRISONMP_CEF_ROOT=...` and build `prisonmp_nui`. With the host built and
[Inno Setup 6.7](https://jrsoftware.org/isinfo.php) or later on the PC it builds the
installer too, from `package/installer/PrisonMP.iss`. CI builds all three on
every push and pull request. The version is set once, in `CMakeLists.txt`.
Pushing the tag `v` plus that version publishes the installer, both zips and
`SHA256SUMS` as a release, with `docs/releases/<tag>.md` as its text.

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
