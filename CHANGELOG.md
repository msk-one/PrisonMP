# Changelog

## 0.1.0 (first public test release)

Multiplayer:
- Up to 8 players share one prison through a dedicated server. The game's own multiplayer code runs unchanged; PrisonMP replaces its online transport.
- The server keeps the world, checkpoints it (on a timer, on the console and at shutdown) and serves it to each joining game. The first ready player's game simulates; when it leaves, another takes over.
- Server list on hub.prison.mp, `prisonmp://` join links and a launcher that checks the game build and installs the proxy.
- Steam Workshop mods listed by the server are downloaded and turned on for the session, and your own mods come back afterwards.
- Chat (Enter), join and leave notices.

Resources (Lua):
- Server and client scripts with events, commands, timers, state bags, exports between resources, dependencies and saved key-value storage.
- Game events: day and hour, misconduct, deaths, riots, lockdown, bang up and more; world reads and edits through the simulating game.
- Native UI widgets and HTML pages (NUI, optional download).
- Samples: hello, world_rules, quiet_shift (co-op score), warden_duel (two teams), warden_tablet (HTML tablet).

Server owners:
- Identities (`license:` proven per server, `steam:` claimed, `ip:` a keyed hash of the address), ACE permissions, kicks and bans kept in bans.txt. Server logs never hold players' addresses; the server window and admin panel show them live.
- Stock game messages are checked against what each role may send, and enforced by default.
- Game speed set by the server (1x or 2x) from the console, the admin panel or `/speed` for admins; players' own speed and pause buttons are off.
- Admin commands in the game's chat for allowed players: `/speed`, `/say`, `/kick`, `/ban`, `/unban`, `/checkpoint`, `/start`, `/stop`, `/restart`.
- A web admin panel inside the server (players, bans, resources, live log, console), token protected, on 127.0.0.1 by default.

Known limits:
- One supported game build (Steam, 64-bit Windows), checked by hash; other builds play stock.
- Traffic is not encrypted, like the stock game's. Use a VPN when that matters.
- Windows only for now. The Linux server builds from source but is not in releases.
