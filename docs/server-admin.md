# Running a PrisonMP server: admins, kicks, bans and game speed

Permissions are access control entries (ACEs): rules in server.conf
allow or deny named objects to players and groups, and resources ask
`prisonmp.isAllowed` before doing something powerful.

## Who is who

Every player has identifiers. The `players` console command lists them:

```
ts=2026-03-01T18:04:05.123Z event=player actor=2 role=client ready=1 name=Warden identifiers=license:3f9c...,steam:7656119...
```

- `license:<40 hex>` is proven. Each player's PC keeps a random key
  (`%LOCALAPPDATA%\PrisonMP\identity.key`); the game proves it holds the key
  without sending it, and the result is different on every server. It
  survives reinstalls of PrisonMP as long as that file stays, and changes if
  the server's `server.identity` file is lost.
- `steam:<SteamID64>` is read by the launcher from Steam's login file. It
  is handy for bans and lists, but anyone could claim it, so never grant
  admin rights to a `steam:` identifier.
- `ip:<40 hex>` is the player's internet address, hashed with a secret
  key only this server has (`ip.key`, `ip_key_path=`). The same address
  always gives the same `ip:` on your server, so it works for bans and
  for spotting who flooded you, while the log never holds the address.
  Everyone behind one router shares it, so never grant rights to it.

The address itself is shown only live: in the `players` command's output
in the server window (not in the log file) and in the admin panel's
player list.

## Admins

### The host is an admin

```
host_admin=1
```

With this line in server.conf the player on the PC that runs the server is
an admin, with nothing to copy: the server reads that PC's identity key
(`%LOCALAPPDATA%\PrisonMP\identity.key` of the Windows user who runs it)
and knows the player by it. `start-server.bat` writes the line into a new
server.conf; add it yourself to one from before 0.3.2. The host is told so in
the chat on joining, sees the Admin stamp in the Server Menu, and makes
others admins with `/op`.

- If nobody wrote a rule for `group.admin`, the server gives it `command`,
  as the first line of the next section does. With rules of your own for
  that group, a deny alone too, nothing is added: the host then has what
  your rules give the group.
- A server on another machine than you play on, such as a rented Linux
  server, has no such file. Copy your `identity.key` next to its
  server.conf and name it with `host_key_path=identity.key`, or use the
  lines below. Treat the file like a password: whoever has it is you.
- The log says what came of it: `event=host-admin state=on` or `state=off`
  with the reason.

### By hand

In server.conf, one rule per line:

```
add_ace group.admin command allow
add_ace group.admin command.quit deny
add_principal identifier.license:3f9c... group.admin
```

- `add_ace PRINCIPAL OBJECT allow|deny`: principals are
  `identifier.<identifier>`, `group.<name>` and `builtin.everyone`.
  Objects are dotted names; a rule on `command` covers `command.kick`.
- `add_principal CHILD GROUP` puts a player or a group in a group.
- The most specific object with any rule decides, and there deny beats
  allow. Nothing matching is a deny.

The same lines work on the console (plus `remove_ace` and
`remove_principal`) and last until the server stops; `aces` lists them.

### Admins from inside the game

An admin makes another player an admin in the game's chat, and the console
does the same without the slash:

```
/op Warden Alpha
/op 2
/deop Warden Alpha
```

- Players pick their own names, so a name does not prove who someone is.
  `/op` with a name makes nobody an admin: it answers with the player's number
  and the end of their `license:` identifier. When you are sure it is them,
  type `/op` with the number.
- `deop` takes a number or the exact name (upper and lower case count). Both
  take a whole `license:` identifier too, which someone who is not in the room
  needs.
- `op` puts the player's `license:` identifier in `group.admin`, just as an
  `add_principal` line does. What an admin may do still comes from the
  `add_ace group.admin ...` lines in server.conf, and without one `op`
  refuses.
- The server keeps these admins in `ops.txt` (`ops_path=`), next to
  `bans.txt`, and loads them at every start. Your server.conf is not changed.
  `aces` lists them with `source=op`.
- `deop` takes back only what `op` gave. An admin from an `add_principal`
  line stays one until you take the line out of server.conf. Nobody can
  `deop` themselves in the game. The console can take back any `op`.
- Every admin with `command` may use both, on each other too. To keep that to
  the console: `add_ace group.admin command.op deny` and
  `add_ace group.admin command.deop deny`.
- A ban does not take the rights away. `deop` the player too if an unban
  should not bring back an admin.

## Kicks and bans

On the console:

```
players
kick 2 calm down
ban 3 griefing the yard
ban ip:5d0c... flooding
bans
unban steam:76561197960287930
```

A kicked player keeps the prison on screen under a panel with your reason
and two buttons, **Rejoin** and **Quit game**. A banned one only gets
**Quit game**.

A ban covers every identifier the player had, the `ip:` one included, so
it also stops a new identity from the same address. If that hits
someone else behind the same router, `unban ip:...` lifts just that
part. For someone who is not in the room, ban an identifier from the log
instead of an actor: every connection that has it ends at once, and an `ip:`
ban refuses new ones as soon as they connect. Bans are kept in
`bans.txt` (`bans_path=` in server.conf), one
`IDENTIFIER UNIX_SECONDS REASON` line each, and a banned player is refused
with the reason. The server's id is kept in `server.identity`
(`identity_path=`); keep it with your backups, because players' license
identifiers depend on it.

## What players may do in the prison

By default every player may do everything in the prison. Rules about `play`
change that: as soon as server.conf has one, a player may only do what a
rule allows.

```
add_ace builtin.everyone play.build allow
add_ace builtin.everyone play.deployment allow
add_ace builtin.everyone play.orders allow
add_ace group.admin play allow
```

With these four lines everybody builds, deploys guards and gives orders,
and only admins hire and dismiss staff, change the policy and the regime,
spend money or buy land. A player who tries something else sees "This
server does not let you hire staff." and nothing happens in the prison.

| Object | What it covers |
|---|---|
| `play.build` | everything placed with the building tools. Narrower: `play.build.objects`, `play.build.rooms`, `play.build.planning`, and one name for each other tool, as the log shows it (`event=play-denied ... object=play.build.foundation`) |
| `play.staff` | `play.staff.hire`, `play.staff.fire`, `play.staff.pay`, `play.staff.rank`, `play.staff.rules` |
| `play.deployment` | sectors, guard deployment, patrols and schedules |
| `play.orders` | sending staff and emergency units somewhere, switching things by hand |
| `play.emergency` | calling and dismissing fire engines, riot police and paramedics |
| `play.prisoners` | categories, punishments, informants, transfers, single prisoners |
| `play.regime`, `play.policy`, `play.intake`, `play.programs` | the reports of the same names |
| `play.research`, `play.finance`, `play.land` | research, grants loans and shares, buying land |
| `play.wiring`, `play.logistics` | wires and switches, deliveries, crops and labour |

- The usual rule applies: the most specific object with a rule for the
  player decides. `add_ace group.builders play.build allow` and
  `add_principal identifier.license:3f9c... group.builders` make a group of
  your own.
- It is the server that refuses, so it works for every release of PrisonMP
  a player may have.
- One player is never limited: the one whose game runs the prison, the first
  who came in. That game acts by itself and asks nobody. On your own server
  that is you. When that player leaves, the next one in line runs the
  prison and is not limited either, until they leave.

## Game speed

The speed is the same for everyone and starts at normal. Players allowed
`command.speed` have the game's own buttons under the clock: pause, normal,
fast and fastest (three times normal). Pressing one sets it for the whole
room.

```
add_ace group.admin command.speed allow
```

Everyone else sees the speed and the number of players there, like
"1x - 3 players" or "Paused - 3 players". Someone you `/op`, or give the
right with a rule on the console, gets the buttons at once, without joining
again. The speed and pause keys do nothing in a
session.

The other ways do the same, with 0 for paused, 1 for normal, 2 for fast and 3
for fastest: `speed 0` on the console, the buttons in the web panel, and
`/speed 0` in the game's chat for players allowed `command.speed`. Everyone
sees the change and who made it in chat. Resources can set it too
(`prisonmp.setGameSpeed`, permission `game.speed`), and the buttons and the
line under the clock follow. While a player is joining, a change is refused
with a message; try again a few seconds later.

A player who joins gets the room's speed and never changes it. The
`world_rules` sample sets its `speed` once, when the first player after a
server start is in, and leaves the room alone when it is paused or at another
speed than normal by then.

### A paused server

A pause holds until someone sets another speed. It outlasts the admin who
paused it, a new simulator, an empty room and a restart of the server, so a
public server that an admin paused and left is paused for everyone who comes
after. `status` on the console and the top of the web panel say "paused
since" when and by whom, and `speed 1` or the panel's 1x resumes it.

### Players on PrisonMP 0.2.0

A 0.2.0 game knows normal and fast only. With one in the room, pause and
fastest are refused, and the message names who has to update. A room that is
paused or at 3x turns such a game away and tells its player why. The buttons
need 0.2.1 or newer on both sides; `/speed 1` and `/speed 2` work in every
mix.

## Commands in the game

Admins can type these in the game's chat; each needs `command.<name>`
(`add_ace group.admin command allow` covers them all):

```
/speed 0|1|2|3
/say TEXT
/kick ACTOR [REASON]
/ban ACTOR [REASON], /ban IDENTIFIER [REASON]
/unban IDENTIFIER
/checkpoint
/world reset
/world list, /world load NAME
/start NAME, /stop NAME, /restart NAME
/op PLAYER, /deop PLAYER
```

`/checkpoint` is also on the server menu (Escape) for players who may use it,
and that menu marks everyone allowed `command` as an admin
([hosting.md](hosting.md#the-server-menu)).

The result, or why it failed, comes back as a chat line only the admin
sees. A player without the permission gets "You are not allowed to use
/kick." Commands that only print to the server log (`players`, `bans`,
`aces`) and `quit`, `world save` and the ACE lines stay on the console
and the panel. A resource command with the same name as one of these never
runs from the game's chat.

`/help` lists the commands a player may use, the resources' and the
server's, so a player without rights sees none of these.

The sample resource `admin_tools` adds more. Turn it on with
`resources=admin_tools`:

```
/money, /money AMOUNT, /money +AMOUNT, /money -AMOUNT
/research, /research NAME, /research all
/spawn TYPE           an object under your mouse, such as /spawn Bed; also Fire, Prisoner, Knife
/remove               the object under your mouse, never a person
/goto PLAYER          look where that player looks
/lockdown on|off
/calm                 every rioting prisoner gives up
/riot, /riot NUMBER   every prisoner starts a riot, or that many
/build, /ib           finish everything that waits to be built
/auto wire            cables from the power stations to everything that uses power
/auto water           pipes from the pump stations to everything that uses water
/cleanup prisoners    every prisoner leaves the prison
/cleanup people       everyone leaves: prisoners, staff, visitors, dogs
/cleanup unknown      objects of mods this server does not run go
/cleanup map          both of these: an imported prison down to its map
/cleanup buildings    everything built goes: objects, walls and floors
/time HH, /time HH:MM run the clock ahead to that time
```

`/auto wire` lays cables to what has no power yet. It gives each power
station an area of its own, because two stations on one cable network trip
each other, and leaves the cables that are there. It does not make a power
station stronger: one that is overloaded stays off. `/auto water` lays large pipe as the trunk and small pipe for the
last cells to each toilet, shower and sink. Both are free and know the
objects of the game itself, not those of mods.

To bring in only the map of a prison someone built elsewhere, with mods
or without: `/world load NAME`, then `/cleanup map`. Walls, rooms, objects,
cables and pipes stay; the people and whatever came from mods the server
does not run go.

Players who may use `/build` also get a **Build now** button at the bottom
right of the game. It does what the command does.

`/cleanup buildings` leaves the room zones and the pipes and cables under
the ground: one drag with Rooms, Remove Room clears the zones. `/world reset`
starts the whole prison over.

Each needs its own `command.<name>`, such as `command.money`, and
`add_ace group.admin command allow` covers them all. The game of the player who
runs the prison does the work, so that player needs a PrisonMP release that
has it: the command says so when it is too old.

## The web panel

With `admin_web=127.0.0.1:40120` in server.conf (the Windows package sets
it), the server also serves a small admin panel in the browser: players
with Kick and Ban, the game speed, resources with Start, Stop and Restart,
Save the prison now, Restart the server and Stop the server, bans with
Unban, the live server log, and a command box that takes anything the
console takes. Restart is the console's `restart`: it needs the server to
have been started by `start-server.bat`, `start-server.sh` or a service. On
Windows, `admin-panel.bat` opens the panel signed in.

- The login token is in `admin.token` (`admin_token_path=`), created on
  the first start. Anyone with the token is an operator; delete the file
  and restart the server to make a new one.
- Every request needs the token, and on 127.0.0.1 the browser must ask for
  127.0.0.1 or localhost by name, so other websites cannot reach it.
- The panel speaks plain HTTP. Binding it to another address works but
  the server warns about it; for remote use, reach the PC over a VPN or an
  SSH tunnel instead.

## In resources

```lua
prisonmp.registerCommand('warp', function(source, args)
  -- only runs for the console or players allowed command.warp
end, true)

if prisonmp.isAllowed(source, 'shift.award') then ... end
```

`kickPlayer` and `banPlayer` need `permissions=players.admin` in the
resource's resource.conf. See [resource-api.md](resource-api.md).

## Trust

The join password, the license proof and every other message travel
without encryption, like the stock game's own traffic. Someone who can read
the traffic between a player and the server could copy that player's proof
for that server. Use a VPN when that matters.
