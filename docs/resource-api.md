# PrisonMP resource API

Every function on the `prisonmp` table and every event a resource can
listen to, by side. The list is checked against the runtime's registry by a
unit test, so a function missing here fails the build's tests. Start with
[resource-guide.md](resource-guide.md) for a walkthrough.

## Basics

- **Values.** Events, state, exports and storage carry nil, booleans,
  integers, numbers, strings and tables of them: up to 16 arguments,
  strings of 4096 bytes, tables nested 8 deep with 256 entries each, 1024
  values and 12 KB per message. Functions and userdata are refused.
- **Event names.** A resource's own events are `<resource>:<event>`. Any
  resource may listen to another's. Names whose event part starts with
  `__` belong to the runtime.
- **Sandbox.** Lua 5.4 with `string`, `table`, `math` and `utf8`
  (threads come from `prisonmp.thread`); no `io`, `os`, `debug` or code loading. 4 MiB of memory and
  100,000 instructions per invocation (each handler, timer run, thread
  resume or export call). 64 sends and 32 log lines per invocation.
- **Failure.** An error in a handler, timer or thread stops that resource
  only (`event=resource-failed`). An error inside an export goes back to
  the caller instead.
- **Answers.** Functions marked *answer* run on the simulator (the game
  that runs the prison). Pass a result event name or a
  `function(ok, ...)` as the last argument, or call them inside
  `prisonmp.thread` with no answer argument to get `ok, ...` back as
  results. Without a simulator they answer `false, "unavailable"`.
  A call made while the server checkpoints or sends the world to a joining
  player waits for that to finish (about a second on a large prison) and
  then runs; after 60 seconds of waiting it answers
  `false, "timed out waiting for a world transfer"`. An answer that takes
  longer than 10 seconds once sent is `false, "timed out"`, and
  `false, "simulator left"` when the simulating game left first.
- **Permissions.** Some server functions need a `permissions=` entry in
  resource.conf, noted below.

## resource.conf

| Key | Meaning |
|---|---|
| `manifest_version` | `1` |
| `name` | the folder name: 1 to 32 characters, first `a-z`, then `a-z`, `0-9` or `_` |
| `version` | a positive integer |
| `server`, `client` | required server script and optional client script, each a bare name with the same rules as `name` plus `.lua` |
| `ui_page`, `files` | an HTML page and the files it needs (`html/*`, `**`, `*.ext`) |
| `permissions` | `game.speed`, `players.admin`, `world.checkpoint`, `world.edit` |
| `dependencies` | resources that must start first, comma separated |
| `config` | typed settings `key:int`, `key:bool`, `key:string`, set in server.conf as `<resource>.<key>=value` |

## Server functions

### Lifecycle, logging and settings

| Function | Notes |
|---|---|
| `prisonmp.log(message)` | a line in the server log |
| `prisonmp.on(event, handler)` | listen to an event below or a resource event; 64 handlers |
| `prisonmp.getConfig(key)` | a setting declared in `config=` |

### Events

| Function | Notes |
|---|---|
| `prisonmp.triggerClient(event, target, ...)` | to one actor, or every ready player with `-1` |
| `prisonmp.trigger(event, ...)` | to every running server resource, after the current handler |
| `prisonmp.emit(event, value)` | the first event call: one boolean, integer or string to every player |

### State

| Function | Notes |
|---|---|
| `prisonmp.setGlobalState(key, value)`, `prisonmp.getGlobalState(key)` | bag 0, synced to every game; nil deletes; keys up to 63 bytes, 256 per bag; keys starting with `prisonmp:` belong to the server |
| `prisonmp.setPlayerState(actor, key, value)`, `prisonmp.getPlayerState(actor, key)` | one ready player's bag, cleared when they leave |
| `prisonmp.setObjectState(object, key, value)`, `prisonmp.getObjectState(object, key)` | per object id, also `Entity(id).state.key`; 4096 objects, 32 keys each |

### Players and the world store

| Function | Notes |
|---|---|
| `prisonmp.getPlayers()` | ready actors as a list |
| `prisonmp.getPlayerName(actor)` | the player's name, or nil |
| `prisonmp.worldInfo(key)` | `source`, `sha256`, `bytes`, `directories`, `contentMask`, `checkpoints` |
| `prisonmp.worldValue(path)`, `prisonmp.worldCount(path)` | read the last checkpoint by dotted path, such as `Finance.Balance` |
| `prisonmp.checkpoint()` | ask for a fresh checkpoint; `checkpoint_saved` follows. Needs `world.checkpoint` |
| `prisonmp.setGameSpeed(speed)` | 0 (paused), 1, 2 or 3, for everyone; the speed buttons and the line under the clock follow. False when it could not be set, such as 0 or 3 with a 0.2.0 game in the room. Needs `game.speed` |
| `prisonmp.getGameSpeed()` | the room's speed: 0 (paused), 1, 2 or 3 |

### Permissions and player administration

| Function | Notes |
|---|---|
| `prisonmp.getPlayerIdentifiers(actor)` | the player's identifiers: `license:<40 hex>` (proven) and `steam:<id>` (claimed) |
| `prisonmp.isAllowed(actor, object)` | whether the server's `add_ace` rules allow an object such as `command.kick`; actor 0 (the console) is always allowed |
| `prisonmp.kickPlayer(actor, reason)` | remove a player; needs `players.admin` |
| `prisonmp.banPlayer(actor, reason)` | ban every identifier of a player, then remove them; needs `players.admin` |

Rules live in server.conf; see [server-admin.md](server-admin.md).

### The server menu

The page Escape opens in the game ([hosting.md](hosting.md#the-server-menu)).

| Function | Notes |
|---|---|
| `prisonmp.setMenuName(name)` | the name on it, up to 63 bytes on one line. The server list keeps `server_name` |
| `prisonmp.setMenuMessage(message)` | the owner's message, up to 300 bytes on up to 6 lines |

`nil` brings back the text from server.conf, and so does stopping the
resource that set it. When two resources set the same one, the last call
counts. Both are plain text; control characters are an error.

### Timers, threads and commands

| Function | Notes |
|---|---|
| `prisonmp.setTimeout(ms, fn)`, `prisonmp.setInterval(ms, fn)` | return an id; intervals of at least 10 ms; 128 timers and threads |
| `prisonmp.clearTimer(id)` | |
| `prisonmp.thread(fn)`, `prisonmp.wait(ms)` | a coroutine; `wait` only inside one |
| `prisonmp.now()` | milliseconds |
| `prisonmp.registerCommand(name, handler, restricted, description)` | `handler(source, args, raw)`; source 0 is the console; 32 commands. A restricted command only runs for players allowed `command.<name>`. `description` is one line of up to 120 bytes for `/help`. The last two may be left out |

### World natives

All need `world.edit` and take an *answer*. Objects are named by the game's
unique id, which an object keeps for its whole life and which is saved with
the world. An id works for any object in the world, whoever spawned it and
whichever game simulates: it stays good when another game takes over the
simulation and after a server restart from a checkpoint, so a resource may
keep ids in state or storage. A native given an id the world does not have
answers `false, "unknown object <id>"`.

| Function | Answer |
|---|---|
| `prisonmp.simulatorEval(source, answer)` | the chunk's results; source up to 8 KB |
| `prisonmp.spawnObject(type, x, y, answer)` | the new object's id |
| `prisonmp.deleteObject(id, answer)` | true, or false when the world has no such object |
| `prisonmp.getObject(id, answer)` | type, x, y |
| `prisonmp.getObjectProperty(id, name, answer)`, `prisonmp.setObjectProperty(id, name, value, answer)` | |
| `prisonmp.getObjectPosition(id, answer)` | x, y of any object |
| `prisonmp.moveObject(id, x, y, answer)`, `prisonmp.navigateObject(id, x, y, answer)` | place it, or make it walk |
| `prisonmp.findObjects(id, type, radius, answer)` | a list of ids near an object, usable with every function above |
| `prisonmp.getCell(x, y, answer)`, `prisonmp.setCellMaterial(x, y, material, answer)` | Mat, Con, Ind |
| `prisonmp.getMoney(answer)`, `prisonmp.setMoney(amount, answer)` | the prison's balance |
| `prisonmp.getGameTime(answer)` | game minutes |
| `prisonmp.getResearch(answer)` | a list of the research items: `name`, `progress` (0 to 1), `done`, `queued`, and `requires` when another item comes first |
| `prisonmp.completeResearch(name, answer)` | finishes one item and everything it requires; a list of the names it finished, empty when it was done |
| `prisonmp.completeAllResearch(answer)` | finishes every item; a list of the names it finished |
| `prisonmp.findObjectsAt(x, y, radius, answer)` | the objects within 16 cells or less of a point, nearest first, 32 at most: `id`, `type`, and `person` for prisoners and staff |
| `prisonmp.setTimeOfDay(hour, minute, answer)` | runs the clock ahead to the next time it shows this, over a few seconds |
| `prisonmp.setLockdown(on, answer)` | starts a lockdown in every sector, or ends it |
| `prisonmp.calmRiot(answer)` | every rioting prisoner gives up; how many did |
| `prisonmp.startRiot(count, answer)` | that many prisoners start a riot at once, everyone for `0`; how many did |
| `prisonmp.removePrisoners(answer)` | up to 300 prisoners leave the prison; how many, and `true` when there are more |
| `prisonmp.autoWire(answer)` | lays up to 300 cells of cable towards everything that uses power, from the nearest power station and with an area for each station; cells laid, cells still to lay, power stations, objects that use power, and how many of them could not be reached. Call it again after half a second while cells are left. The simulating game needs 0.3.3 |
| `prisonmp.autoWater(answer)` | the same for water: large pipe from the pump stations as the trunk, small pipe for the last cells to each toilet, shower and sink. The simulating game needs 0.3.3 |
| `prisonmp.removePeople(answer)` | up to 300 people leave the prison: prisoners, staff, visitors and dogs; how many, and `true` when there are more. The simulating game needs 0.3.3 |
| `prisonmp.removeUnknownObjects(answer)` | up to 300 objects the game has no type for are removed, such as those of mods the server does not run; how many, and `true` when there are more. The simulating game needs 0.3.3 |
| `prisonmp.removeObjects(answer)` | up to 300 objects that are not a person, an animal, a vehicle or a tree are removed; how many, and `true` when there are more |
| `prisonmp.clearGround(x0, y0, x1, y1, answer)` | the built cells of a box of up to 900 cells become dirt under the open sky, while ground, water and roads stay; how many changed |
| `prisonmp.cancelDeliveries(answer)` | what was ordered for building and is no longer needed is called off: the concrete, bricks and steel on the prison's order and the stacks of them still on a truck, and for each object `finishBuilding` put in place the one ordered for it, on the order, on a truck or in its box. Up to 300 a call. How many stacks and boxes, `true` when there are more, and how much came off the order. The order and the objects need a simulating game of 0.3.1 or newer |
| `prisonmp.getWorldSize(answer)` | the prison's width and height in cells |
| `prisonmp.reloadPlayers()` | every player other than the one whose game runs the prison loads the prison again in place, as after a land purchase; `false` without such a game. Needs `world.edit` |
| `prisonmp.finishBuilding(answer)` | what waits to be built, installed or dismantled is done at once, up to 100 jobs a call; how many jobs. Call it again, with a pause, until it answers 0: what a finished job uncovers waits a moment later |

Research names are the game's own, such as `Cctv` or `GuardTowers`, exactly
as `getResearch` spells them; any other answers
`false, "unknown research <name>"`. The list has what the simulating game's
research window shows, so an item of a DLC its player does not have is not in it. An item finished this way is unlocked as if an administrator
had done the work, in every game and in the saved world, only without the
Steam achievement for finishing them all. Finished items stay finished: the
game has no way back.

The clock only runs forward, and the game does the work of every hour it
passes. In a paused game `setTimeOfDay` answers `false, "the game is paused"`.
`removePrisoners` and `removeObjects` take 300 at a time on purpose: the
simulating game reports every object that goes, and a game that sends too
much at once is turned away by the server. With `true` as the second answer,
`prisonmp.wait(500)` and call again, as the admin tools sample does.
The game passes a changed cell on to the other players, but not thousands of
them in a few seconds: after clearing a whole prison with `clearGround`, call
`reloadPlayers`, or the other players keep seeing the old walls.
`calmRiot` also cools the prison down, so nobody joins in again at once.
`startRiot` picks prisoners all over the prison and leaves out those the
game itself keeps out of a riot, so it can start fewer than you asked for.
From there it is a riot like any other: guards put it down, others may join
if the prison is hot, and `calmRiot` ends it at once.
Whatever caused the riot is still there, and it can start again.

The simulating game does the work, so it must be a PrisonMP release that
knows the function. An older one answers
`false, "the simulating game needs a newer PrisonMP"`: the player whose game
runs the prison has to update. The other players need nothing.

With a function or inside a thread, `findObjects`, `findObjectsAt` and the
research functions give lists. A result event gets the plain text they are made from.

### Exports

| Function | Notes |
|---|---|
| `prisonmp.export(name, fn)` | offer `fn` to other resources; 64 per resource |
| `prisonmp.callExport(resource, name, ...)` | call one; also `exports.<resource>:<name>(...)` or `exports.<resource>.<name>(...)` |

Arguments and results are copied. Errors come back as Lua errors prefixed
with the resource name. Calls nest up to 8 deep, and a call into a resource
that is already running a call is refused.

### Storage

| Function | Notes |
|---|---|
| `prisonmp.setKvp(key, value)` | nil deletes; keys of letters, digits, `_ - . : /` up to 128 bytes |
| `prisonmp.getKvp(key)` | the value, or nil |
| `prisonmp.deleteKvp(key)` | true when the key existed |
| `prisonmp.getKvpKeys(prefix)` | sorted keys, all of them without a prefix |

Per resource: 1024 keys and 1 MiB. Saved to `<world>.data/<resource>.kvp`
(or `resource_data=`) on checkpoints, on stop and every 30 seconds.

## Server events

| Event | Arguments |
|---|---|
| `resource_start`, `resource_stop` | |
| `player_ready`, `player_left` | actor |
| `simulator_elected`, `simulator_left` | actor |
| `checkpoint_saved` | trigger (`timer`, `console`, `script`, ...) |
| `chat_message` | actor, text; return false to cancel the message |
| `day_changed` | day |
| `hour_changed` | day, hour |
| `misconduct` | prisoner, type, quantity, x, y |
| `deaths_changed` | total |
| `lockdown_changed`, `weapons_free_changed`, `bangup_changed` | active |
| `riot_changed` | active, prisoners |
| `prisoner_died`, `staff_died`, `prisoner_released`, `prisoner_escaped` | id, x, y |
| `<resource>:<event>` from a client | actor, then the client's values |

Positions are in cells. A released or escaped prisoner has left the world
by the time the event is sent, so x, y is the last place it was seen, at
most about half a second earlier. Any position the game no longer has is
-1, -1.

## Client functions

| Function | Notes |
|---|---|
| `prisonmp.log(message)`, `prisonmp.on(event, handler)` | as on the server |
| `prisonmp.triggerServer(event, ...)` | to the server; 30 events a second per player |
| `prisonmp.trigger(event, ...)` | to this game's resources |
| `prisonmp.getGlobalState(key)`, `prisonmp.getPlayerState(actor, key)`, `prisonmp.getObjectState(object, key)` | read only |
| `prisonmp.getLocalActor()` | this game's actor |
| `prisonmp.gameEval(source, answer)` | run read-only Lua in the game's own scripting; an *answer* |
| `prisonmp.setTimeout`, `prisonmp.setInterval`, `prisonmp.clearTimer`, `prisonmp.thread`, `prisonmp.wait`, `prisonmp.now` | as on the server |
| `prisonmp.registerCommand(name, handler, false, description)` | `handler(args, raw)`; a `/name` chat line runs it here. The last two may be left out |
| `prisonmp.getCamera()`, `prisonmp.getCursor()` | `{x, y, zoom}` and `{x, y}` in cells, nil without a world |
| `prisonmp.setCamera(x, y)` | |
| `prisonmp.bindKey(key, command)` | F1-F12, A-Z, 0-9; 16 per resource |
| `prisonmp.uiPanel(id, spec)`, `prisonmp.uiRemove(id)` | a native panel: `title`, `lines`, `buttons` (`{id, label}`), `anchor`, `x`, `y`, `width`, `event` |
| `prisonmp.notify(text, seconds)` | a notice, 5 s by default, 30 at most |
| `prisonmp.sendNuiMessage(message)` | a table to the page as `window` `message` |
| `prisonmp.setNuiFocus(focus, cursor)` | give the page the keyboard (and the mouse); a page with focus is drawn in front of the native panels |
| `prisonmp.registerNuiCallback(name, handler)` | `handler(data, cb)` for `fetch('https://<resource>/<name>')` |
| `prisonmp.export(name, fn)`, `prisonmp.callExport(resource, name, ...)` | exports between this game's resources |

`gameEval` code reads the world through `World.GetCell`,
`Object.GetProperty`, `Object.GetMaterial` and `Object.GetNearbyObjects`,
each returning plain copies. `World.GetCell(x, y)` gives the cell's values, `x`, `y`, `Room`,
`LinkedObj` and `ObjectIds`. `StaffDir` and `PrisonDir` are always `nil`:
the game's own getters for them fail on every cell. The code runs on the
game's own thread: reading many cells in one call holds that game up.

## Client events

| Event | Arguments |
|---|---|
| `resource_start`, `resource_stop` | |
| `state_changed` | bag (0 global, 1-8 a player), key, value |
| `object_state_changed` | object, key, value |
| `<resource>:<event>` from the server | the server's values |
