# Write your first PrisonMP resource

A resource is a folder of Lua and, if you like, HTML. The server runs the
server script and sends the client script and page files to each player.

## Try a command without opening the game

Unpack a fresh server zip for local work. Open PowerShell in the folder
with `server.conf.example` and run:

```powershell
.\bin\prisonmp_server.exe --new-resource night_shift
```

That makes `resources/night_shift` and leaves `server.conf` alone. On Linux
use `./bin/prisonmp_server --new-resource night_shift`. Pick a new name:
start with a lowercase letter, use `a-z`, `0-9` and `_`, up to 29 characters
so `hi_` and the name fit in a command. The starter refuses an existing
folder. **Keep your work under its own name.** Replacing files with a
newer zip overwrites edits to the samples and `resource-kit`. The 0.2.0
installer also replaces sample files when you install Play and host again.
See [hosting.md](hosting.md) for the installer update rules. Neither
removes a separate resource folder whose name does not clash with a
shipped one.

Save this as `dev.conf` next to `server.conf.example`:

```
config_version=1
listen_host=127.0.0.1
listen_port=39473
world=worlds/default.prison
resource_root=resources
resources=night_shift
```

Run `.\bin\prisonmp_server.exe --config dev.conf`. Only this PC can join.
If the port is busy, pick another one. Look for `event=resource-started
resource=night_shift`, then type **`hi_night_shift`** in that window.
You should see `message=Hello from night_shift!`. No game needed. In a
connected game (`prisonmp://127.0.0.1:39473`), the same greeting appears
on join and on `/hi_night_shift`.

**Try an edit.** Change `greeting` in `server.lua` and save. Type `quit`
in the server window, then press Up and Enter in PowerShell to run the
server again. Try `hi_night_shift` again. The console, chat and panel
**Restart** actions restart a resource with the code loaded at server
startup. They do not read edits, even if you change `version`.

On an existing server, open **My server's folder** or the unpacked zip
and run the same creation command there. Add the name to the existing
`resources=` line, for example `resources=hello,night_shift`, and restart
the server. If you use a different `resource_root`, move the new folder
there first. If you run the executable directly with a `log_path`, create
its parent folder first. The packaged start script does this for `logs`.

## Editor completion

With Lua Language Server (LuaLS), open `resources/night_shift` as the
workspace, not just `server.lua`. Type `prisonmp.` and hover a function
for its arguments, side and permissions. Both sides appear in the same
list. The starter's `.luarc.json` selects Lua 5.4 and points to
`../resource-kit/editor`. Copy that file into an existing resource
to get the same help, or add the library path to `workspace.library` in
your own settings. Adjust the path if you moved the folder. The definitions
are for the editor only. Never load them in a script.

## How the hello sample works

Follow along in `resources/hello` without editing the shipped files. It greets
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

`name` must match the folder name. `server` is required; `client`
runs in every player's game and can be left out. `version` is a
number you raise with each release of the resource.

## 2. Run it

In the server's `server.conf`:

```
resource_root=resources
resources=hello
```

Once both scripts are in place, start the server. The log shows `event=resource-started resource=hello`.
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

`/help` lists only what the player may use, seven at a time, and `/help 2`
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
`setGameSpeed`. Before a resource sets a speed by itself, `getGameSpeed`
says what the room is at: a pause or a speed an admin chose is not its to
change.

## 10. Words on the server menu

Escape opens the server menu, with a message from the owner. server.conf sets
it with `server_message`, and a resource can change it while people play:

```lua
prisonmp.on('day_changed', function(day)
  prisonmp.setMenuMessage('Day ' .. day .. '\nVisits are open until 18:00.')
end)
```

An open menu shows the new text at once. `prisonmp.setMenuMessage(nil)`, or
stopping the resource, brings back the one from server.conf.
`prisonmp.setMenuName` does the same for the name at the top.

## 11. A command for admins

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

## 12. When things go wrong

- Each resource runs in its own Lua 5.4 sandbox with 4 MiB of memory and
  100,000 instructions per call. A handler that loops forever ends with
  "instruction limit exceeded".
- An error in a handler, timer or thread stops that resource only and logs
  `event=resource-failed`; the server and the other resources carry on.
  If your command says `unknown command`, look earlier in the console or
  panel log for that event. `night_shift/server.lua:5` points to line 5.
  Fix the script and restart the server. A missing required setting instead
  stops the whole server before it starts and names the missing key.
- Long waits belong in `prisonmp.thread`: inside a thread,
  `prisonmp.wait(ms)` and the world natives pause the thread instead of
  blocking.

## Preview an HTML page

The installer includes the page host. Players using the zip also need
the matching `-nui.zip` (see `README.txt`). The server does not.
In `warden_tablet`, `ui_page=html/index.html` picks the page and
`files=html/*` includes its assets. Client Lua calls `sendNuiMessage`;
JavaScript listens for `message` on `window`. To call Lua back, the page
uses `GetParentResourceName()` to build `https://<resource>/<callback>`,
POSTs JSON and waits for the registered handler to call `cb` with a reply.
On close or Escape, return focus with `prisonmp.setNuiFocus(false, false)`.

For a layout check, copy the tablet's `html` folder outside the resource.
In **that copy only**, replace `const resource = GetParentResourceName();`
in `tablet.js` with `const resource = 'warden_tablet';` and replace the
body of `post` with `console.log(name, data); return Promise.resolve({ok: true});`.
Open `index.html` in a browser. In its developer console run:

```js
window.postMessage({type: 'show', show: true}, '*')
window.postMessage({type: 'state', actor: 1, camera: {x: 20, y: 30}}, '*')
```

Inspect styles, look for script errors and watch the console when you
press Send. This tests the page, not Lua, focus or delivery. Close only
logs a request here. For the real round trip, enable `warden_tablet`,
restart the server, join and press F6.

## Next steps

Read the samples in `resources/`:

| Resource | Shows |
|---|---|
| `hello` | this guide: events, state, panels, keys, storage, an export |
| `world_rules` | the speed a server starts with: typed config and a permission (`game.speed`) |
| `admin_tools` | restricted commands for admins: natives, private answers, asking a player's game for its mouse and camera |
| `quiet_shift` | a co-op game mode: game events, money natives, threads |
| `warden_duel` | a competitive mode split across the map |
| `warden_tablet` | an HTML page (NUI) with callbacks |
