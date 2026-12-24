# Changelog

## Unreleased

Multiplayer:
- A full room of 8 survives its simulator leaving. Before, a room of six or more could be left with no simulator: the server refused rejoining players with "snapshot queue full" once more than four waited.
- A game no longer drops its own world load because another player left, was kicked or timed out at that moment.
- When the first player back fails or stalls its load, the server hands the world over again and the next one takes over. A player whose load fails joins again on its own, up to three attempts in a row.
- Restart the server with players connected and they come back on their own, after `quit` and after a crash. The game keeps its prison on screen, says in the chat area that it is rejoining, and tries for five minutes before it shows the failure dialog.
- Chat typed while a game rejoins is sent once it is back in, and never ends that game's session.
- A game in a PrisonMP session never starts the game's own online client: no stock online connection, socket or thread exists from game start to close. That ends a crash some window closes hit while that client shut down and a memory leak of one copy of every game message sent.
- `--prisonmp-stock-compat` is gone and the game refuses it with a clear message.
- A game no longer crashes when its session ends or restarts while client resources run, for example when the simulator leaves.
- Loading or starting another prison leaves the server: the others see you go, the world is handed over if your game simulated it, the server's resources stop in your game, and the server's world no longer reaches your own prison.
- A join over a slow link waits for the server's resources as long as they keep arriving, instead of giving up after 15 s and leaving the game on its waiting screen while the server counts the player as in.

Downloads:
- Each release has the NUI download (the `-nui.zip`) next to the main zip, and `SHA256SUMS` covers both.
- The zips hold only the files they list, never logs or other files left behind by a run.

Players:
- A game in a server's world no longer autosaves it over your own `saves\autosave.prison`, and the game's Continue keeps pointing at your own prison. Autosaves start again once you load or start a prison of your own.
- Your own mods come back after a game was killed or crashed while it ran a server's mods: at the next game start, and when you uninstall PrisonMP.

Resources (Lua):
- `weapons_free_changed` fires whoever turns Freefire on or off, including the player whose game simulates.
- `prisoner_released` and `prisoner_escaped` carry the prisoner's last position instead of -1, -1.
- World natives called while the server checkpoints or sends the world to a joining player wait for it to finish and then run, instead of answering "unavailable".
- `World.GetCell` in `gameEval` no longer calls the game's `StaffDir` and `PrisonDir` getters, which fail on every cell and took about 55 ms each to do so on a large prison. Both fields are `nil`, and a cell costs what its other fields cost.
- An HTML page with focus is drawn in front of the native panels instead of behind them.
- Object ids keep working when another game takes over the simulation and after a server restart. `getObject`, `getObjectProperty`, `setObjectProperty`, `moveObject`, `navigateObject`, `deleteObject` and `findObjects` reach any object in the world by its id, whoever spawned it. Server and games need this version together.

Server owners:
- One address can no longer block a server. New per-address limits on open connections without a session (`address_pending_max`), connection attempts (`address_connects_per_minute`) and joins (`address_joins_per_minute`), and a deadline for connections that never start a session (`session_deadline_seconds`), which waits while mod files and resources download. The defaults leave room for a full room behind one router, and the log names the address's `ip:` identifier when a limit trips.
- `ban IDENTIFIER [REASON]` on the console, in the panel and in chat bans someone who is not in the room. An `ip:` ban now refuses a connection as it is made.
- Every line of the server log and of a game's log starts with `ts=` and the UTC time to the millisecond, so logs from the server and several PCs sort into one timeline.
- The server console accepts piped input that starts with a UTF-8 byte order mark.
- The server log is no longer emptied at start: each start adds an `event=server-start` line and goes on at the end of the file.
- The game's failure conditions are off in the prison a server serves, so an unmanaged riot no longer ends it for everyone, and a world or checkpoint that had already failed starts playable again, without the CEO's waiting call that the contract is revoked. `failure_conditions=1` keeps the save's own setting.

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
