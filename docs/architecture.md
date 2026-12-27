# How PrisonMP works

PrisonMP turns Prison Architect's built-in multiplayer into a client and
server system. The game's own simulation and sync code run unchanged; a
proxy DLL in each game replaces the online transport with a connection to a
dedicated PrisonMP server, which owns the world, the players and the rules.

## Components

| Component | Where | Role |
|---|---|---|
| Game proxy (`pops_api.dll`) | `client/` | Loaded by the game in place of its online DLL. Hooks the game's network manager, carries stock game messages over ENet, runs client resources, draws chat, panels and HTML pages. |
| Server (`prisonmp_server`) | `server/` | Holds the world, elects the simulating game, relays game messages, checkpoints the prison, runs server resources, admin, the console and the web panel. Runs no game. |
| Launcher (`PrisonMP Launcher.exe`) | `launcher/` | Handles `prisonmp://` links, checks the game build, installs the proxy and starts the game into a session. |
| NUI host (`prisonmp_nui.exe`) | `nui/` | Optional. Renders resources' HTML pages with an embedded Chromium in its own process. |
| Shared library | `shared/` | Wire protocol, config, session registry, snapshot coordinator, world format, mod sync, permissions, crypto. |
| Resource runtime | `resources/src/` | The Lua 5.4 sandbox both sides run resources in. |
| Tools | `tools/`, `client/src/main.cpp` | Packaging, signature check, RPC policy generator, `prisonmp_world` (inspect and pack worlds) and `prisonmp_connector` (a headless test client). |

The server list at hub.prison.mp is a separate service. Servers list
themselves there, and the launcher asks a server for its info before a
join, through [the server query protocol](server-query-protocol.md).

## A session

```mermaid
sequenceDiagram
  participant G as Game (proxy)
  participant S as Server
  G->>S: Hello (protocol, game build, name)
  S->>G: HelloAccepted (server id)
  S->>G: Mod manifest
  G->>S: Missing mod files requested, then ModsInstalled
  G->>S: SessionRequest (password, identity proof)
  S->>G: Resource manifest and chunks
  G->>S: ResourceReady
  S->>G: SessionAccepted (actor 1-8)
  S->>G: World snapshot (stock save stream)
  G->>S: SessionReady
  Note over G,S: Play: stock events relayed, chat, script events, state bags
```

1. **Hello.** Protocol version, game build and the game's SHA-256 must
   match. The server answers with its id, which the identity proof uses.
2. **Mods.** The server sends its mod set. The game downloads what it is
   missing, enables exactly that set for this run and reports it active
   ([mods.md](mods.md)). The server holds the session until then.
3. **Session request.** Join password, the
   player's `license:` proof and claimed SteamID. Bans are checked here
   (`ip:` bans already when the game connects).
4. **Resources.** Client scripts and HTML files arrive in hashed chunks;
   the game verifies the set before it says ready.
5. **World.** The game receives the prison through the stock save stream,
   exactly as a stock joiner would, then reports ready.

## The world and the simulator

Prison Architect's multiplayer is host-simulates: one game runs the
prison as stock actor 1 and every other game sends requests to it and
applies the results it streams back. Object and room creation must happen
in the same order everywhere, so exactly one game simulates at a time.

PrisonMP keeps that model and moves ownership to the server:

- **World store.** The server loads `world=` (a `.prison` save) at boot
  with a parser that mirrors the game's own, and keeps the world as the
  game's `Directory` tree. No player hosts.
- **Served join.** The first player loads the world from the server, which
  produces the stock save stream itself (chunk count, content mask token
  and compressed chunks, all sent at once).
- **Simulator election.** The first ready player is promoted to actor 1
  (`RoleChanged`); its game now simulates. Later players load the
  simulator's live world: the server pauses only the simulator, asks for
  its save and resumes it as soon as the save is cut. The save then streams
  to the joiner (a coordinated snapshot) while the room plays on, and what
  happens meanwhile is held and delivered once the joiner has loaded.
- **Relay.** Every stock game message goes through the server, which
  checks it against the per-message rules in [rpc-catalog.md](rpc-catalog.md)
  (`stock_rpc_policy`), rate limits it and forwards it to its targets.
  Game speed and pause changes from games are dropped; the server sets the
  speed for everyone. Players allowed `command.speed` keep the game's speed
  buttons, which send the server `/speed`. The simulator holds itself to
  the room's speed, the other games follow it, and a paused world does not
  advance.
- **Checkpoints.** Every `checkpoint_seconds`, on the console's
  `checkpoint` and at shutdown, the server pulls the simulator's save the
  way a joiner would, but without a pause, replaces its copy and writes it
  to disk (the previous file kept as `.prev`). When the simulator quits cleanly its game uploads
  a final save before the map closes. At boot a readable checkpoint wins
  over `world=`.
- **Handover.** When the simulator leaves, the other players' sessions end
  with `SimulatorChanged` and their games rejoin in place: the first one
  back loads the last checkpoint and becomes the simulator, and the rest
  wait their turn for its world, a full room included. A clean exit loses
  nothing; a crash loses play since the last checkpoint.
- **Recovery.** A room is never left waiting on one game. If the first
  player back fails its load, or holds actor 1 for 20 s without asking for
  the world, the server hands the world over again and the next one back
  takes over. A player whose load fails is told to join again the same
  way; three failed loads in a row end with a refusal, so one game cannot
  pause the room over and over. A game that was in the room and loses its
  session to a server restart, a lost link or a refused reclaim keeps its
  prison on screen and joins again on its own once the server answers,
  for up to fifteen minutes, with a panel saying so. Removed by a kick or
  anything else that is not retried, or after those fifteen minutes, it
  says why in a panel with **Rejoin** and **Quit game** that stays until
  the player answers.
- **Desync probes.** Every `sync_check_seconds` each game reports a digest
  of the stream it received, its game speed and object count; persistent
  differences are logged as `desync-suspect`.

### World format

A `.prison` file is the game's text form of a `Directory`: nested
`BEGIN` / `END` blocks of key and value pairs. The network form is a
binary serialization of the same tree (names, typed values, nested
directories), compressed with zlib and followed by its uncompressed length.
`shared/src/world_directory.cpp` implements the text parser and writer,
the binary codec and the stock compression framing, and
`prisonmp_world` uses them to inspect and convert worlds.

## Scripting

Resources are folders of Lua and optional HTML
([resource-guide.md](resource-guide.md), [resource-api.md](resource-api.md)):

- **Server side** runs in the server's Lua 5.4 sandbox: events, players,
  state bags, timers and threads, commands, exports, key-value storage,
  permissions and the world store.
- **Client side** runs in every game's proxy, in the same sandbox:
  notices, native panels, key bindings, the camera, and read-only access to
  the game's own Lua world tables.
- **World changes** go through the simulator: server natives
  (`spawnObject`, `setCellMaterial` and others) and
  `simulatorEval` run fixed or sandboxed chunks on the simulating game,
  and the game's own sync carries the result to everyone.
- **Game events** (day and hour changes, misconduct, deaths, riots,
  lockdown, bang up, escapes and releases) are read by the simulator's
  proxy and raised on the server.
- **HTML pages (NUI).** A resource's `ui_page` renders in
  `prisonmp_nui.exe` (Chromium, windowless, in its own process tied to
  the game) and is drawn over the game. Pages and Lua exchange JSON
  messages and callbacks.

Every invocation runs under an instruction limit and a memory cap, the
standard library is trimmed (no io, os, debug or module loading), and
resources are limited in what they may send per second.

## Identity, permissions and admin

Each PC keeps a random key; the game proves it to each server without
sending it, which the server turns into a stable `license:` identifier.
Players also carry a claimed `steam:` id and an `ip:` identifier (their
address hashed with a server secret). Permissions are rules on named
objects for players and groups; the console, the web panel and in-game
commands share one command path. See [server-admin.md](server-admin.md).

## The game side

The proxy is built against one pinned game build (Steam, 64-bit Windows,
checked by SHA-256). Every function it hooks is found through a byte
signature in `shared/include/prisonmp/game_signatures.h`, verified when
the game starts; any mismatch leaves PrisonMP off and the game plays
stock. The main hooks:

- the network interface. The game's network manager builds one interface
  object and reaches the network only through it. In a PrisonMP session
  the proxy builds its own interface in that place, so the game's online
  client is never constructed and no stock online connection, socket or
  thread exists from game start to close. PrisonMP's interface keeps the
  game's message handlers, hands every outgoing game message to the
  server connection and delivers incoming ones on the game thread in
  arrival order. Messages still waiting when the game leaves a session are
  dropped. A game started without PrisonMP keeps the stock interface. The
  online library's static data is still set up when the game starts, since
  the game executable is never modified;
- the network manager's join and leave. A join goes through the manager's
  own join entry, which records the player and room names, resets the
  session state and opens the joining screen; the room request it makes
  reaches PrisonMP's interface, and the server's answer completes it;
- the save build, load and map close, for snapshots and checkpoints;
- the mod scan, so the server's mod set is enabled for the session only;
- the frame (SwapBuffers), where chat, panels and HTML pages are drawn;
- the main menu. In a server's prison its entries, title and left page are
  the server menu's, drawn and clicked by the game's own folder, so they
  scale with it. What the page shows comes from the server as state bag keys
  starting with `prisonmp:`, which resources neither see nor set. Outside a
  server's prison only the stock online entries are removed.

## Repository layout

| Path | What |
|---|---|
| `client/src/` | proxy DLL, game session driver, overlays, NUI bridge, test connector |
| `server/src/` | server, resource manager, operator console, admin web panel |
| `shared/` | protocol, config, registry, snapshots, world format, mods, permissions |
| `resources/` | Lua runtime (`src/`) and sample resources |
| `launcher/` | launcher and its install logic |
| `nui/` | the Chromium host for HTML pages |
| `tests/` | unit tests and integration suites that run real servers and connectors |
| `package/`, `tools/` | packaging, signature and policy tools |
| `docs/` | this documentation |
