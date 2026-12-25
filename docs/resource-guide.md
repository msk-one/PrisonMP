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

Try it immediately:

```powershell
.\bin\prisonmp_server.exe --try-resource night_shift --chat /hi_night_shift
```

Look for `delivered target=1 event=night_shift:greet "Hello from night_shift!"`
twice: once on join and once for the command. This runs real server Lua
with a simulated player. It does not open a network port or write saves.
See [recipes](#recipes) for more. To run the server itself, follow the
steps below.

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

**Try an edit.** Change `greeting` in `server.lua` and save. Type
`reload night_shift` in the server window, then `hi_night_shift` again.
Players stay connected. You can also click **Reload** in the admin panel
or type `/reload night_shift` in chat with `command.reload`.

## Reload or restart?

- `reload night_shift` reads the server Lua file from disk. It also starts
  a stopped or failed resource. There is no need to change `version`.
- `restart night_shift` resets a running resource with the last code it
  loaded successfully. It does not read files.
- Changes to `resource.conf`, the server config, a client script or page
  files need a server restart. Type `quit`, then press Up and Enter in
  PowerShell to run the server again. The new client files go to every
  player when they join.

Reload checks the files and compiles the server script before stopping
anything. A syntax error leaves the old script running. If the new code
throws on startup, the server tries to start the previous code again and
reports the result. This does **not** undo changes the script made, such
as spending money, writing a saved value or sending a message.

Both commands reset Lua on both sides, including running resources that
depend on this one. Timers, threads, handlers, commands and exports start
fresh. Saved values and state bags stay. The server calls `player_ready`
again for everyone already ready, so a visit counter may advance. If
you only want to count a player once per session, check a player state
key before incrementing it and set that key the first time.

On an existing server, open **My server's folder** or the unpacked zip
and run the same creation command there. Add the name to the existing
`resources=` line, for example `resources=hello,night_shift`, and restart
the server. If you use a different `resource_root`, move the new folder
there first. If you run the executable directly with a `log_path`, create
its parent folder first. The packaged start script does this for `logs`.

## Reload on save

Add `developer_mode=1` to `dev.conf`, then start the server again. It
watches each server Lua entry. Save `server.lua`, wait about a second,
then try `hi_night_shift`. A stopped resource stays stopped. A failed
one gets another chance when you save a change.

Try a syntax error. Look for `night_shift/server.lua:` and the line
number in the console, the admin panel log if enabled, or chat in a
connected local game. Fix it and save. A bad edit leaves the working
version running. The same [reload rules](#reload-or-restart) apply.
The watcher does not reload client scripts or pages.

This is for your own PC only. Use `listen_host=127.0.0.1`, keep
`public_listing=0` and leave `admin_web` off or bind it to `127.0.0.1`.
Every game connected to this local server sees server script errors,
which can include values from your script. Keep secrets out of errors.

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

See [the API reference](resource-api.md) for functions, events and
[what stays compatible when you update](resource-api.md#compatibility).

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
`restart hello`. Use `reload hello` for server Lua edits.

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

## 10. When things go wrong

- Each resource runs in its own Lua 5.4 sandbox with 4 MiB of memory and
  100,000 instructions per call. A handler that loops forever ends with
  "instruction limit exceeded".
- An error in a handler, timer or thread stops that resource only and logs
  `event=resource-failed`; the server and the other resources carry on.
  If your command says `unknown command`, look earlier in the console or
  panel log for that event. `night_shift/server.lua:5` points to line 5.
  Fix server Lua and type `reload night_shift`. A missing required setting instead
  stops the whole server before it starts and names the missing key.
- Long waits belong in `prisonmp.thread`: inside a thread,
  `prisonmp.wait(ms)` and the world natives pause the thread instead of
  blocking.

## Recipes

Use `--try-resource NAME` for a single folder under `resources`. Use
`--try-config dev.conf` instead to load the selected resources together
with their settings and dependencies. The runner starts them in order,
brings 1 to 8 players to `player_ready`, sends each `--chat` as actor 1,
then leaves and stops. An unknown command, load error or script failure
gives a nonzero exit code. Saved keys live only for that run.

This checks server handlers, not client Lua, built-in admin commands,
permissions, the network or the simulation. No prison is loaded.
Only timers already due at each step can run. `delivered` means the
target was ready, not that anyone saw the message.

### Count players before handling a command

```powershell
.\bin\prisonmp_server.exe --try-resource hello --players 2 --chat /visits
```

Look for `Welcome, Ada`, `Welcome, Bo`, then `Visits so far: 2`.
Run it again: the count is still 2.

### Stop a chat message

Add this to your own `night_shift/server.lua`:

```lua
prisonmp.on('chat_message', function(actor, text)
  if text == 'spoiler' then
    prisonmp.log('Hidden message from ' .. actor)
    return false
  end
end)
```

Run `.\bin\prisonmp_server.exe --try-resource night_shift --chat spoiler --chat hello`.
Expect `Hidden message from 1`, `event=chat-cancelled actor=1`, then `event=chat actor=1`.

### Greet a player with a setting

In `night_shift/resource.conf` add `config=rule:string`. In `dev.conf`
add `night_shift.rule=Ask before borrowing money`. Add this to `server.lua`:

```lua
prisonmp.on('player_ready', function(actor)
  prisonmp.triggerClient('night_shift:greet', actor, prisonmp.getConfig('rule'))
end)
```

Run `.\bin\prisonmp_server.exe --try-config dev.conf`. Expect a greeting
followed by `delivered target=1 event=night_shift:greet "Ask before borrowing money"`.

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
| `world_rules` | typed config and a permission (`game.speed`) |
| `quiet_shift` | a co-op game mode: game events, money natives, threads |
| `warden_duel` | a competitive mode split across the map |
| `warden_tablet` | an HTML page (NUI) with callbacks |
