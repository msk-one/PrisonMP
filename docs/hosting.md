# Hosting a PrisonMP server

A PrisonMP server owns one prison. Players' games join it; one of them
simulates the prison while the server keeps the world, checkpoints it,
relays the game, runs resources and enforces the rules. The server itself
runs no game, so it can run on any Windows PC (a Linux build is available
from source).

## Quick start (Windows)

1. Run the installer and tick **I also want to run a server on this PC**. Or
   unpack the zip somewhere it can stay.
2. Press **Set up my server** at the end of the installer, or open **Set up
   and start my server** in the Start menu under PrisonMP. With the zip, run
   `start-server.bat`. The first time it asks whether players need a password
   (the default, it makes one up) or anyone can join, and writes `server.conf`.
3. Keep the window open. It prints the join password if there is one.
4. Forward UDP port 27150 on your router to this PC, or play over a LAN or
   VPN.
5. To appear on the server list at hub.prison.mp, set `public_listing=1`
   and restart the server.
6. Join your own server like everyone else: open **Join my server** in the
   Start menu. With the zip, run `PrisonMP Launcher.exe` once, then press
   Windows+R and enter `prisonmp://127.0.0.1:27150`.

The window is the server console (commands below). **My server's admin
panel** in the Start menu, or `admin-panel.bat`, opens the web admin panel
([server-admin.md](server-admin.md)).

**My server's folder** in the Start menu opens the folder with
`server.conf`, the `worlds` and the `resources`:
`%LOCALAPPDATA%\Programs\PrisonMP`. A newer installer keeps your
`server.conf`, saves, bans and your own resources and worlds. It updates the
samples, except those you changed: they stay as they are and miss the update,
so better change a copy under another name. Unpacking a newer zip over the old
folder replaces every sample. Uninstalling leaves your server's own files
there, and the samples you changed.

## Updating

Players can only join a server whose PrisonMP plays together with theirs, so
update when a release says that everyone has to. Type `quit` in the server's
window, run the new installer or unpack the new zip over the old folder, and
start the server again. `server.conf`, the prison and its checkpoints, bans and
identities stay. Players on the old version read which version the server runs
and where to get it.

## Password or open

A public server has a join password, or it is open and anyone can join with
one click. To switch, edit `server.conf` and restart the server:

- **To open it,** delete the `join_password=` line and add `open_server=1`.
- **To close it,** delete the `open_server=1` line and add
  `join_password=` with a password of your choice.

It must be exactly one of the two. With neither, or with a blank password, the
server does not start, so it is never open by mistake. Players in the room
when you add a password need it to come back after the restart. Read
[what an open server gives up](security.md#open-servers) before you open one.

If your own game joins through `install.bat`, run it again after a switch.

## The world

- `world=` names a `.prison` save. The package ships a clean Medium prison
  in `worlds/default.prison`. Any save from your game works.
- A public server (`listen_host` off loopback) needs `world=` for anyone to
  play on it: every game joins the server's prison and none brings its own.
  Without it the server starts, logs `event=world-missing` and turns games
  away.
- The first player to join loads the world from the server and becomes the
  simulator. Later players load the simulator's live prison.
- The server checkpoints the live prison every `checkpoint_seconds`
  (default 300), when you type `checkpoint`, and when it stops. What it
  saves lies in a folder of its own, `saves`, beside the `worlds` folder,
  with one folder for each prison: `saves/default` for
  `world=worlds/default.prison`. In it:
  - `live.checkpoint` is the prison as it runs.
  - `previous.checkpoint` is the save before that one.
  - `speed.txt` is the game speed, so a paused prison stays paused.
  - `resources.data` is what the server's resources store.
  - `kept` holds the prison as it was before a `world reset`, `world load`
    or `world map`, named by date and time.

  `saves/README.txt` says the same. The `worlds` folder holds only the
  prisons you put there. A server that comes from 0.3.5 or older moves its
  files there by itself at the first start and lists them in the log
  (`event=saves-moved`). With `checkpoint_path=` the checkpoint is the file
  you name, and the other files lie beside it as before. With
  `resource_data=` the data of the resources stays in the folder you name.
- At start a readable checkpoint wins over `world=`. To start over from
  the world file, use `world reset`. The game speed stays what it was.
- The game's failure conditions are off in the prison the server serves,
  whatever the save says, so a riot, deaths or bankruptcy cannot end it.
  A world or checkpoint that has already failed starts playable again: the
  server drops the failure the game recorded and the CEO's calls about it
  that were still waiting (the log says `event=world-failure-cleared`).
  The prison's own riots and debts stay as they were. Set `failure_conditions=1` to keep the save's
  own setting, failed prisons included.
- `world save PATH` on the console writes the current world as a normal
  `.prison` file you can open in single player.
- `world reset` on the console, or `/world reset` from an admin in the game,
  starts the prison over from the world file. The chat says so five seconds
  before. Nobody has to leave: every game loads the fresh prison in place.
  The server saves the prison first and keeps that save in the prison's
  `kept` folder, named by date and time; if the save fails, nothing is
  reset. To go back to the old prison, stop the server and copy that file
  over `live.checkpoint`.
- `world load NAME` on the console, or `/world load NAME` from an admin in
  the game, changes the server to another prison of the worlds folder: the
  folder your `world=` file is in. `world list` names what is there. This is
  how you bring your own map: build the prison in the game with the plot,
  warden and options you want, save it, copy the `.prison` file from the
  game's saves folder (`%LOCALAPPDATA%\Introversion\Prison Architect\saves`)
  into the worlds folder, and load it by its name. It works like `world
  reset`: said in the chat five seconds before, the prison that was running
  is saved and kept aside first, nobody has to leave. The server carries on
  with the loaded prison after a restart too. `world reset` goes back to the
  prison of `server.conf`. A prison that uses DLC content needs every player
  to have that DLC: name it in [`required_dlc`](#dlc).
- `world map NAME` on the console, or `/world map NAME` from an admin in the
  game, takes only the map of that prison and starts it as a new prison. Use
  it for a prison somebody else played: you get what was built and none of
  its history.
  - Comes over: terrain, walls, floors, rooms, the objects that were built,
    cables, pipes, planning, security zones such as Staff Only, and patrol
    points.
  - Stays behind: prisoners, staff, visitors, dogs, vehicles, loose items
    such as food, laundry and mail, objects whose type the save does not
    name, and the guards that were posted to zones and patrols.
  - A new prison's: money, research, regime, intake, policies, grants, and
    the options a prison is created with. Cheats and unlimited funds of the
    save are off. `server.conf` still sets the [options](#prison-options)
    you name there.

  The prison starts without staff, so hire workmen first. The zones are
  there from the start, but the game shows them in the Deployment view, and
  that opens once Deployment is researched and a Chief is hired. With
  `admin_tools`, `/research all` does the research. The game stocks the
  rooms of a big prison at once and charges for it, library books most of
  all, so expect less than the starting money after the first minutes;
  `/money` from `admin_tools` helps. The rest works like `world load`: said
  in the chat first, the running prison kept aside, nobody has to leave. The
  log line `event=world-map` counts what came over and what stayed behind.
- If the simulator leaves, the other players rejoin automatically and the
  first one back simulates from the last checkpoint.
- Host near your players. What a player who does not simulate changes
  goes to the server, on to the simulator and all the way back, so with a
  server on another continent a number they set (the intake, a slider) can
  show the old value once more before it settles.
- You can restart the server with players connected. `quit` writes a final
  checkpoint; start the server again and the connected games join again on
  their own and carry on from it. The same happens after a crash, from the
  last checkpoint. A game keeps trying for five minutes, says so in the
  chat area, and shows the game's failure dialog only when it gives up.

### Prison options

The game asks for these before it creates a prison. On a server you set them
in `server.conf`, `0` or `1` each, for the prison the server owns:

| Key | In the game |
|---|---|
| `gangs` | Gangs: some prisoners arrive as members and fight rivals |
| `staff_needs` | Staff Needs: guards need food, rest and breaks |
| `escape_plans` | Escape Plans: prisoners also climb over walls |
| `events` | Events |
| `continuous_intake` | Continuous Intake: new prisoners every day without asking |
| `fog_of_war` | Fog of War: you see only what guards and cameras see |
| `weather` | Weather and Temperature |
| `unlimited_funds` | Unlimited Funds |
| `cheats` | Cheats: the Spawn menu and everything unlocked, for every player |

- A key you leave out keeps what the prison says. The default prison has all
  of them off.
- They apply when the server starts, to the world file and to a checkpoint
  alike, and win over what was changed in the game. Players do not need an
  update.
- `event=world-options` in the log lists what the prison has. `gangs` and
  `weather` are modes there: `1` is the base game's, and a prison that already
  has another mode keeps it when you set `1`.

### DLC

A prison built with DLC content needs that DLC in every player's game. Say
which in `server.conf`, and the server lets in only games that have them:

```
required_dlc=island-bound,gangs
```

| Name | DLC |
|---|---|
| `psych-ward` | Psych Ward: Warden's Edition |
| `island-bound` | Island Bound |
| `going-green` | Going Green |
| `second-chances` | Second Chances |
| `perfect-storm` | Perfect Storm |
| `gangs` | Gangs |
| `undead` | Undead |
| `future-tech` | Future Tech Pack |
| `jungle` | Jungle Pack |
| `cleared-for-transfer`, `free-for-life` | the two free ones, which a player still has to add on Steam |

- A game says which DLC it has when it joins, the answer Steam gave it. A
  player without one of yours reads which one is missing and is not let in.
  More DLC than you ask for is fine.
- Players need PrisonMP 0.3.1 or newer on such a server. An older one cannot
  say which DLC it has and is told to update.
- The hub shows what a server needs, and `event=required-dlc` in the log
  repeats it at the start. `event=client-dlc` is what each game reported.
- It is the game's own word, not a proof of purchase: PrisonMP cannot ask
  Steam about somebody else's account. It keeps honest players out of a
  prison their game cannot show, and does not stop someone who changes
  their game to lie.
- Leave it out, or write `none`, and everybody gets in as before. Keep it
  that way for a prison built with the base game.

## Game speed

Speed is the same for everyone: paused, normal, fast or fastest. Set it with
`speed 0` to `speed 3` on the console or the buttons in the panel. Players
with the `command.speed` permission have the game's own buttons under the
clock, and `/speed` in chat; everyone else sees the speed and the number of
players there. To give yourself the buttons, see
[server-admin.md](server-admin.md#game-speed).

A paused prison stays paused, also when everyone has left and after a
restart. `status` and the panel say since when and by whom.

## The server menu

Escape opens the server menu instead of the game's main menu while a player
is in your prison. It shows your server's name, a message from you, who is
online, which of them are admins, and when the prison was last saved. It does
not pause the prison.

- The name is `server_name`. The message is `server_message`, up to 300
  bytes on up to 6 lines; write `\n` where a new line starts:

  ```
  server_name=Northbank Prison
  server_message=We are building a new infirmary.\nKeep the east yard clear for now.
  ```

  Restart the server after a change. A resource can change both while the
  server runs ([setMenuName and setMenuMessage](resource-api.md#the-server-menu)).
- The Admin stamp goes to players allowed `command`, such as everyone made
  an admin with `op`.
- Players allowed `command.checkpoint` also get **Save checkpoint**, which
  does what `/checkpoint` does. Rights are in
  [server-admin.md](server-admin.md#admins).
- **Other servers** opens [hub.prison.mp](https://hub.prison.mp) in the
  player's browser. Join there, and the launcher offers to close the game
  and start it into the other server.
- **Disconnect** leads to loading or creating a prison of the player's own,
  or to closing the game. Saving your prison to a file on the player's PC is
  not on the menu.

Players on 0.2.1 or older keep the game's own menu.

## Resources and mods

- To make your own resource, open PowerShell in the server folder and run
  `.\bin\prisonmp_server.exe --new-resource night_shift`. Edit the new
  folder, not a sample. [Try it locally](resource-guide.md).
- `resources=a,b` turns on resources from `resource_root` (the package's
  `resources` folder). The package includes samples: `hello`,
  `admin_tools` (chat commands for admins), `coop_architect` (co-op with
  speed votes and a status panel), `empty_shell` (a welcome and house
  rules, the smallest mode to start from), `quiet_shift`
  (co-op), `warden_duel` (two teams), `warden_tablet` (an HTML tablet;
  players who use the zip need the NUI download) and `world_rules`.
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
| `speed 0`, `speed 1`, `speed 2`, `speed 3` | paused, normal, fast or fastest game speed |
| `checkpoint` | save the live prison now |
| `world` / `world save PATH` / `world reset` | describe the world / write it to a `.prison` file / start the prison over from the world file |
| `world list` / `world load NAME` / `world map NAME` | the prisons in the worlds folder / change the server to one of them / change to its map only, as a new prison |
| `start NAME`, `stop NAME`, `restart NAME` | control a resource using the code loaded at server startup. Restart the server to pick up edits |
| `kick ACTOR [REASON]`, `ban ACTOR [REASON]`, `ban IDENTIFIER [REASON]`, `unban IDENTIFIER`, `bans` | player administration |
| `op PLAYER`, `deop PLAYER` | make a player an admin or take it back, kept across restarts ([server-admin.md](server-admin.md#admins-from-inside-the-game)) |
| `add_ace`, `remove_ace`, `add_principal`, `remove_principal` | permissions until restart |
| `aces` | every permission line and every admin made with `op` |
| `quit` | final checkpoint and stop |
| `restart` | as `quit`, and `start-server.bat`, `start-server.sh` or a service unit starts the server again (it leaves with exit code 75). Players rejoin on their own. Started any other way, the server only stops |

Any other line runs a server resource command of that name.

## server.conf reference

One `key=value` per line; `#` starts a comment. Unknown keys are errors,
so a typo stops the server instead of being ignored.

| Key | Default | Meaning |
|---|---|---|
| `config_version` | required | `1` |
| `server_name` | `PrisonMP` | shown in the server list and on [the server menu](#the-server-menu), up to 63 bytes |
| `server_message` | none | your words on [the server menu](#the-server-menu), up to 300 bytes on up to 6 lines, `\n` starts a new one |
| `listen_host`, `listen_port` | `127.0.0.1`, `27150` | UDP address to listen on; use `0.0.0.0` for the internet |
| `max_players` | `8` | 1-8 |
| `join_password` | none | what players type to join; 1-64 printable characters, no spaces. A public server needs this or `open_server=1` |
| `open_server` | `0` | `1` lets anyone join without a password ([password or open](#password-or-open)) |
| `mode` | `standalone` | `standalone` is the only mode; `stock_compat` is no longer supported and fails at startup |
| `stock_rpc_policy` | `enforce` | `enforce` refuses game messages a player's role may not send ([what happens then](security.md#game-messages-the-server-refuses)); `observe` only logs (loopback only) |
| `sync_check_seconds` | `15` | desync probe interval, 0-3600, 0 off |
| `public_listing` | `0` | `1` lists the server on the hub |
| `master_server` | `hub.prison.mp:27160` | the list server |
| `address_pending_max`, `address_connects_per_minute`, `address_joins_per_minute`, `session_deadline_seconds` | `16`, `120`, `8`, `120` | what one address may do before it holds a session ([connection limits](#connection-limits)) |
| `world` | none | the `.prison` the server owns; a public server needs it ([the world](#the-world)) |
| `content_mask` | `0` | DLC content a joiner must enable, a 15-bit mask |
| `required_dlc` | none | the DLC a player's game must have to join, by name and separated by commas ([DLC](#dlc)). Players need 0.3.1 or later for it |
| `failure_conditions` | `0` | `1` keeps the world's own failure conditions; `0` switches them off and brings a failed prison back |
| `update_notice` | `1` | the server tells a player whose PrisonMP is older than its own, once in the chat, that a newer release is out; `0` says nothing |
| `staff_budget_limit` | `1` | `0` lets players hire staff the daily cashflow does not cover yet; the game itself asks for an accountant first. Players need 0.2.2 or later for it |
| `gangs`, `staff_needs`, `escape_plans`, `events`, `continuous_intake`, `fog_of_war`, `weather`, `unlimited_funds`, `cheats` | the prison's own | `0` or `1`: what the game asks before it creates a prison ([prison options](#prison-options)) |
| `checkpoint_seconds` | `300` | 0-86400, 0 keeps only console and shutdown checkpoints |
| `checkpoint_path` | `saves/NAME/live.checkpoint` | the checkpoint file, if you want it elsewhere ([the world](#the-world)) |
| `log_path` | none | server log file |
| `resource_root` | none | folder of resources |
| `resources` | none | resources to run, comma separated, in start order |
| `<resource>.<key>` | | a resource's own settings ([resource-api.md](resource-api.md)) |
| `resource_data` | `saves/NAME/resources.data` | where resources keep saved data |
| `mod_root` | `mods` | folder of mods |
| `mods` | none | mods every player runs ([mods.md](mods.md)) |
| `workshop_fetch` | `1` | `0` stops Steam Workshop lookups |
| `workshop_mirror` | none | read Workshop items from a local folder instead |
| `identity_path` | `server.identity` | the server's id; players' `license:` ids depend on it |
| `bans_path` | `bans.txt` | the ban list |
| `host_admin` | `0` | `1` makes the player on the server's own PC an admin ([server-admin.md](server-admin.md#the-host-is-an-admin)). The Windows setup writes `1` |
| `host_key_path` | `%LOCALAPPDATA%\PrisonMP\identity.key` | the identity key of the player `host_admin` means |
| `ops_path` | `ops.txt` next to the ban list | admins made with [`op`](server-admin.md#admins-from-inside-the-game) |
| `ip_key_path` | `ip.key` | secret for `ip:` identifiers |
| `admin_web` | off | `HOST:PORT` of the web panel, such as `127.0.0.1:40120` |
| `admin_token_path` | `admin.token` | the panel's login token |
| `add_ace`, `add_principal` | | permission lines ([server-admin.md](server-admin.md)) |

## Connection limits

These keep one address from blocking a public server. Players who are in the
room never count, and a full room of eight behind one router stays far
below every default, also when all eight rejoin at once after a restart.
Leave them alone unless the log tells you otherwise.

| Key | Default | Range | Limits, for one address |
|---|---|---|---|
| `address_pending_max` | `16` | 8-64 | open connections without a session: games starting up, downloading mods or back in their own prison |
| `address_connects_per_minute` | `120` | 30-6000 | connection attempts; a minute's worth may come at once |
| `address_joins_per_minute` | `8` | 2-600 | joins, each of which sends the resources and the world, or mod files; five minutes' worth (40) may come at once |
| `session_deadline_seconds` | `120` | 10-3600 | how long a connection may stay without a session; downloading mod files or resources from the server stops the clock, and a game that finished loading its mods gets the whole time once more |

Chat has its own limit for each player: `chat_lines_per_minute` (default
`60`, 6-600) and `chat_burst` (default `5`, 1-30), the lines a player may
send at once after a quiet while. A line over the limit is not sent and the
player is told once; commands typed in the chat count too. Twenty refused
lines in a row end that player's session.

`0` turns a limit off. The server prints the values it runs with at start
(`event=connection-limits`). A handover, or a world load that failed, makes
the server ask games to join again; those joins are free.

If all your players reach the server through one tunnel or proxy, it sees a
single address for everyone. Eight players still fit; raise the limits if
the log shows them being refused.

What a limit looks like in the log:

```
event=address-limited ip=ip:5d0c... limit=address_pending_max max=16 refused=24
event=session-deadline transport=31 ip=ip:5d0c...
event=handshakes-expired count=60 addresses=1 most=ip:5d0c...
```

- `address-limited`: that address hit the limit named by its key, and
  `refused` connections were turned away since the last such line. There is
  at most one line per address and limit every 10 seconds. The refused
  game is told "server full" for `address_pending_max` and "rate limited"
  for the other two.
- `session-deadline`: a connection was dropped because it held no session
  for too long. One of these every two minutes from an address is normal:
  a game that left for its own prison stays connected and comes back. So
  does a game that is slow to start; it joins once it is ready.
- `handshakes-expired`: connection attempts that never finished. Their
  address can be forged, so do not ban on this line alone.

To keep an address out, copy its `ip:` identifier from the line and type
`ban ip:5d0c... flooding` on the console. Its connections end at once and new
ones are refused as they connect. A banned address is not told apart from
someone else behind the same router.

## Files to back up

Keep these with the server: the `saves` folder (the live prison, its
earlier saves and the resource data), the `worlds` folder, `server.identity`
(players' `license:` ids depend on it), `bans.txt`, `ops.txt`, `ip.key` and
`server.conf`.

## Logs

The server log (`log_path`) has one line per happening: `ts=` with the UTC
time to the millisecond, then `event=...` and its values.

```
ts=2026-03-01T18:04:05.123Z event=server-listen host=0.0.0.0 port=27150
```

The file is never emptied: each start adds to the end, beginning with an
`event=server-start` line (process id, protocol, game build and PrisonMP
version), so the log of a run that crashed or was restarted is still there. Most of what
it grows by is one line per game message the server relays: three
players on a large prison in a riot wrote about 24 MB an hour. Move or
delete the file while the server is stopped when you want a fresh one;
the next start creates it again.

The server window and the admin panel show the same lines. The log never
contains secrets, tokens or players' addresses, but it does have players'
names, their chat, and the reasons for kicks and bans. When you ask for help
in public, share the lines around the problem and remove those. Games and
the launcher log to `%LOCALAPPDATA%\PrisonMP\logs`; a game's log (`prisonmp-<pid>.log`) starts
every line with the same `ts=`, so the server's and the players' lines sort
into one timeline. To find things, search for the key, for example
`event=checkpoint-saved`.

## Linux

`prisonmp_server` builds on Linux from source (the repository's README has
the steps); configuration and behavior are the same. Release packages are
Windows only for now.

## Security checklist

- Off loopback the server requires `stock_rpc_policy=enforce` and either a
  join password or `open_server=1`, and refuses to start otherwise.
- An open server lets everyone in. [What that means](security.md#open-servers).
- Keep the admin panel on `127.0.0.1`; reach it remotely through a VPN or
  an SSH tunnel.
- Traffic is not encrypted. See [security.md](security.md).
