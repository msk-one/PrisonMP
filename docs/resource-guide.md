# Write your first PrisonMP resource

A resource is a folder of Lua (and optionally HTML) that a PrisonMP server
runs and pushes to every player who joins.
This guide builds `hello`, which ships in `resources/hello`: it greets
each player, counts visits across server restarts, shows the count in a
panel, lets players wave with F9 and offers the count to other resources.

The full list of functions and events is in [resource-api.md](resource-api.md).

## 1. The folder

```
resources/
  hello/
    resource.conf
    server.lua
    client.lua
```

`resource.conf`:

```
manifest_version=1
name=hello
version=1
server=server.lua
client=client.lua
```

`name` must match the folder name. `server` runs on the server, `client`
runs in every player's game. Either may be left out. `version` is a
number you raise with each release of the resource.

## 2. Run it

In the server's `server.conf`:

```
resource_root=resources
resources=hello
```

Start the server. The log shows `event=resource-started resource=hello`.
The operator console takes `stop hello`, `start hello` and
`restart hello`; a restart reuses the files loaded at startup, so a change
to the Lua needs a server restart.

## 3. Server side: events and players

```lua
local visits = prisonmp.getKvp('visits') or 0

local function nameOf(actor)
  return prisonmp.getPlayerName(actor) or ('Player ' .. actor)
end

prisonmp.on('player_ready', function(actor)
  visits = visits + 1
  prisonmp.setKvp('visits', visits)
  prisonmp.setGlobalState('hello.visits', visits)
  prisonmp.triggerClient('hello:greet', actor, 'Welcome, ' .. nameOf(actor))
end)
```

- Players are numbered by actor (1 to 8). `player_ready` fires once a
  player's game has the world and the resources.
- `triggerClient(event, target, ...)` sends to one actor, or to everyone
  with `-1`. Your own events are named `<resource>:<event>`.
- Values are nil, booleans, numbers, strings and tables of them. Functions
  never cross a boundary.

## 4. Client side: notices, panels and keys

```lua
local function show()
  prisonmp.uiPanel('hello', {
    title = 'Hello',
    anchor = 'left', x = 20, y = 0, width = 300,
    lines = { 'Visits: ' .. (prisonmp.getGlobalState('hello.visits') or 0) },
  })
end

prisonmp.on('resource_start', show)

prisonmp.on('state_changed', function(bag, key)
  if bag == 0 and key == 'hello.visits' then show() end
end)

prisonmp.on('hello:greet', function(text)
  prisonmp.notify(text, 6)
end)

prisonmp.registerCommand('wave', function()
  prisonmp.triggerServer('hello:wave')
end)
prisonmp.bindKey('F9', 'wave')
```

- Client scripts read the game and draw UI. They never change the world;
  ask the server with `triggerServer` instead.
- Global state (bag 0) is written by the server and synced to every game,
  late joiners included. `state_changed` tells clients when it moves.
- `registerCommand` makes `/wave` work in chat; `bindKey` puts it on F9.

Back on the server, a client event arrives with the sender's actor first:

```lua
prisonmp.on('hello:wave', function(source)
  prisonmp.triggerClient('hello:greet', -1, nameOf(source) .. ' waves')
end)
```

Never trust what a client sends: check types and lengths in the server
handler before you act on it.

## 5. Storage that survives a restart

`setKvp`, `getKvp`, `deleteKvp` and `getKvpKeys` keep per-resource
values on the server. They live in memory and are written to
`<world>.data/<resource>.kvp` on every checkpoint, when the resource
stops and every 30 seconds (`resource_data=` in server.conf picks another
folder). Each resource sees only its own keys: up to 1024 keys and 1 MiB.

## 6. Commands for players and the console

```lua
prisonmp.registerCommand('visits', function(source)
  local text = 'Visits so far: ' .. visits
  if source == 0 then
    prisonmp.log(text)
  else
    prisonmp.triggerClient('hello:greet', source, text)
  end
end)
```

A server command runs for `/visits` in chat (source is the player's actor)
and for `visits` on the operator console (source 0). A client command of
the same name wins on that player's game.

Players find commands with `/help`. Give yours a line there: the fourth
argument of `registerCommand`, on the server and on the client. The third
says whether the command is restricted, which section 10 explains.

```lua
prisonmp.registerCommand('visits', showVisits, false, 'how often players came by')
```

`/help` lists only what the player may use, five at a time, and `/help 2`
goes on. A resource that registers `help` itself answers instead.

## 7. Talking to other resources

```lua
prisonmp.export('visits', function()
  return visits
end)
```

Another resource declares `dependencies=hello` in its resource.conf and
calls:

```lua
local count = exports.hello:visits()
```

- Dependencies start first. A resource whose dependency is not running
  refuses to start, and stopping or restarting `hello` stops or restarts
  its dependents with it.
- Arguments and results are copied, like event values. An error in the
  export comes back to the caller as a Lua error (`pcall` catches it), and
  the exporting resource keeps running.
- A call back into a resource that is already running a call is refused
  ("export call cycle").

## 8. Settings from server.conf

Declare typed settings in resource.conf and read them with `getConfig`:

```
config=greeting:string,max_waves:int
```

```
hello.greeting=Good morning
hello.max_waves=3
```

A declared setting missing from server.conf stops the server at startup,
so operators find out before players do.

## 9. Permissions

Most functions need nothing. Server functions that change the game ask for
a permission in resource.conf, so an operator can see what a resource may
do before running it:

```
permissions=world.edit
```

`world.edit` covers the world natives and `simulatorEval`,
`world.checkpoint` covers `checkpoint`, `game.speed` covers
`setGameSpeed`.

## 10. A command for admins

`admin_tools` in `resources/` gives admins `/money` and `/research`. The
heart of it is a restricted command, a world native and a private answer:

```lua
prisonmp.registerCommand('finish', function(source, args)
  prisonmp.thread(function()
    local ok, finished = prisonmp.completeResearch(args[1] or '')
    local text = ok and 'Researched ' .. #finished .. ' items' or 'Failed: ' .. tostring(finished)
    if source == 0 then
      prisonmp.log(text)
    else
      prisonmp.triggerClient('my_tools:notice', source, text)
    end
  end)
end, true, 'finish one research item')
```

- `true` makes the command restricted. Only the console and players allowed
  `command.finish` can run it, and only they see it in `/help`. `add_ace`
  in server.conf decides who that is, see [server-admin.md](server-admin.md).
- World natives need `permissions=world.edit` in resource.conf. Inside
  `prisonmp.thread` they wait for the answer of the game that runs the
  prison.
- Always look at `ok`. When it is false, the next value says why: nobody is
  playing, the name is wrong, or that game needs a newer PrisonMP.
- Send the answer to `source`, not to `-1`, and only that player sees it.

## 11. When things go wrong

- Each resource runs in its own Lua 5.4 sandbox with 4 MiB of memory and
  100,000 instructions per call. A handler that loops forever ends with
  "instruction limit exceeded".
- An error in a handler, timer or thread stops that resource only and logs
  `event=resource-failed`; the server and the other resources carry on.
  Fix the script and restart the server.
- Long waits belong in `prisonmp.thread`: inside a thread,
  `prisonmp.wait(ms)` and the world natives pause the thread instead of
  blocking.

## Next steps

Read the samples in `resources/`:

| Resource | Shows |
|---|---|
| `hello` | this guide: events, state, panels, keys, storage, an export |
| `world_rules` | typed config and a permission (`game.speed`) |
| `admin_tools` | restricted commands for admins: the money and research natives, private answers |
| `quiet_shift` | a co-op game mode: game events, money natives, threads |
| `warden_duel` | a competitive mode split across the map |
| `warden_tablet` | an HTML page (NUI) with callbacks |
