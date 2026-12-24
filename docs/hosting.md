# Hosting a PrisonMP server

A PrisonMP server owns one prison. Players' games join it; one of them
simulates the prison while the server keeps the world, checkpoints it,
relays the game, runs resources and enforces the rules. The server itself
runs no game, so it can run on any Windows PC (a Linux build is available
from source).

## Quick start (Windows package)

1. Unpack the release somewhere it can stay.
2. Run `install.bat` and choose **h**. It writes `server.conf` with a
   random join password and host key.
3. Run `start-server.bat` and keep the window open. It prints the join
   password.
4. Forward UDP port 27150 on your router to this PC, or play over a LAN or
   VPN.
5. To appear on the server list at hub.prison.mp, set `public_listing=1`
   and restart the server.
6. Launch Prison Architect. Your own game joins the server like everyone
   else's.

The window is the server console (commands below). `admin-panel.bat`
opens the web admin panel ([server-admin.md](server-admin.md)).

## The world

- `world=` names a `.prison` save. The package ships a clean Medium prison
  in `worlds/default.prison`. Any save from your game works.
- The first player to join loads the world from the server and becomes the
  simulator. Later players load the simulator's live prison.
- The server checkpoints the live prison every `checkpoint_seconds`
  (default 300), when you type `checkpoint`, and when it stops. The file is
  the world path plus `.checkpoint` unless `checkpoint_path=` says
  otherwise; the previous one is kept as `.prev`.
- At start a readable checkpoint wins over `world=`. To start over from
  the world file, delete the checkpoint.
- The game's failure conditions are off in the prison the server serves,
  whatever the save says, so a riot, deaths or bankruptcy cannot end it.
  A world or checkpoint that has already failed starts playable again: the
  server drops the failure the game recorded and the CEO's calls about it
  that were still waiting (the log says `event=world-failure-cleared`).
  The prison's own riots and debts stay as they were. Set `failure_conditions=1` to keep the save's
  own setting, failed prisons included.
- `world save PATH` on the console writes the current world as a normal
  `.prison` file you can open in single player.
- If the simulator leaves, the other players rejoin automatically and the
  first one back simulates from the last checkpoint.
- You can restart the server with players connected. `quit` writes a final
  checkpoint; start the server again and the connected games join again on
  their own and carry on from it. The same happens after a crash, from the
  last checkpoint. A game keeps trying for five minutes, says so in the
  chat area, and shows the game's failure dialog only when it gives up.

## Game speed

Speed is the same for everyone. Players' own speed and pause buttons are
removed in a session. Set it with `speed 1` or `speed 2` on the console,
the 1x and 2x buttons in the panel, or `/speed` in chat for players with
the `command.speed` permission.

## Resources and mods

- `resources=a,b` turns on resources from `resource_root` (the package's
  `resources` folder). The package includes samples: `hello`,
  `quiet_shift` (co-op), `warden_duel` (two teams), `warden_tablet` (an
  HTML tablet; players need the NUI download) and `world_rules`.
  Writing your own: [resource-guide.md](resource-guide.md).
- `mods=` lists game mods every player runs, by folder name or Steam
  Workshop id. Players download what they are missing when they join. See
  [mods.md](mods.md).

## Console commands

| Command | Does |
|---|---|
| `status` | server summary |
| `players` | players with their identifiers; addresses print to this window only |
| `say TEXT` | a chat line from the server |
| `speed 1` / `speed 2` | normal or fast game speed |
| `checkpoint` | save the live prison now |
| `world` / `world save PATH` | describe the world / write it to a `.prison` file |
| `start NAME`, `stop NAME`, `restart NAME` | control a resource |
| `kick ACTOR [REASON]`, `ban ACTOR [REASON]`, `unban IDENTIFIER`, `bans` | player administration |
| `add_ace`, `remove_ace`, `add_principal`, `remove_principal`, `aces` | permissions until restart |
| `quit` | final checkpoint and stop |

Any other line runs a server resource command of that name.

## server.conf reference

One `key=value` per line; `#` starts a comment. Unknown keys are errors,
so a typo stops the server instead of being ignored.

| Key | Default | Meaning |
|---|---|---|
| `config_version` | required | `1` |
| `server_name` | `PrisonMP` | shown in the server list, up to 63 bytes |
| `listen_host`, `listen_port` | `127.0.0.1`, `27150` | UDP address to listen on; use `0.0.0.0` for the internet |
| `max_players` | `8` | 1-8 |
| `join_password` | none | required off loopback; 1-64 printable characters, no spaces |
| `host_key` | none | required off loopback; keep it on the server PC |
| `mode` | `standalone` | `standalone`; `stock_compat` is for development only |
| `stock_rpc_policy` | `enforce` | `enforce` drops players who send game messages their role may not; `observe` only logs (loopback only) |
| `sync_check_seconds` | `15` | desync probe interval, 0-3600, 0 off |
| `public_listing` | `0` | `1` lists the server on the hub |
| `master_server` | `hub.prison.mp:27160` | the list server |
| `world` | none | the `.prison` the server owns |
| `content_mask` | `0` | DLC content a joiner must enable, a 15-bit mask |
| `failure_conditions` | `0` | `1` keeps the world's own failure conditions; `0` switches them off and brings a failed prison back |
| `checkpoint_seconds` | `300` | 0-86400, 0 keeps only console and shutdown checkpoints |
| `checkpoint_path` | world path plus `.checkpoint` | where checkpoints go |
| `log_path` | none | server log file |
| `resource_root` | none | folder of resources |
| `resources` | none | resources to run, comma separated, in start order |
| `<resource>.<key>` | | a resource's own settings ([resource-api.md](resource-api.md)) |
| `resource_data` | world path plus `.data` | where resources keep saved data |
| `mod_root` | `mods` | folder of mods |
| `mods` | none | mods every player runs ([mods.md](mods.md)) |
| `workshop_fetch` | `1` | `0` stops Steam Workshop lookups |
| `workshop_mirror` | none | read Workshop items from a local folder instead |
| `identity_path` | `server.identity` | the server's id; players' `license:` ids depend on it |
| `bans_path` | `bans.txt` | the ban list |
| `ip_key_path` | `ip.key` | secret for `ip:` identifiers |
| `admin_web` | off | `HOST:PORT` of the web panel, such as `127.0.0.1:40120` |
| `admin_token_path` | `admin.token` | the panel's login token |
| `add_ace`, `add_principal` | | permission lines ([server-admin.md](server-admin.md)) |

## Files to back up

Keep these with the server: the world and its checkpoint, the resource
data folder, `server.identity` (players' `license:` ids depend on it),
`bans.txt`, `ip.key` and `server.conf`.

## Logs

The server log (`log_path`) has one line per happening: `ts=` with the UTC
time to the millisecond, then `event=...` and its values.

```
ts=2026-03-01T18:04:05.123Z event=server-listen host=0.0.0.0 port=27150
```

The file is never emptied: each start adds to the end, beginning with an
`event=server-start` line (process id, protocol and game build), so the
log of a run that crashed or was restarted is still there. Most of what
it grows by is one line per game message the server relays: three
players on a large prison in a riot wrote about 24 MB an hour. Move or
delete the file while the server is stopped when you want a fresh one;
the next start creates it again.

The server window and the admin panel show the same lines. The log never
contains secrets, tokens or players' addresses, so it is safe to share when
asking for help. Games and the launcher log to
`%LOCALAPPDATA%\PrisonMP\logs`; a game's log (`prisonmp-<pid>.log`) starts
every line with the same `ts=`, so the server's and the players' lines sort
into one timeline. To find things, search for the key, for example
`event=checkpoint-saved`.

## Linux

`prisonmp_server` builds on Linux from source (the repository's README has
the steps); configuration and behavior are the same. Release packages are
Windows only for now.

## Security checklist

- Off loopback the server requires a join password, a host key and
  `stock_rpc_policy=enforce`, and refuses to start otherwise.
- Keep the admin panel on `127.0.0.1`; reach it remotely through a VPN or
  an SSH tunnel.
- Traffic is not encrypted. See [security.md](security.md).
