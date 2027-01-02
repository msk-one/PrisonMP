# Changelog

## Unreleased

Players:
- The game's "Mods Updated" box could write the wrong prison over your autosave. It appears when Steam has updated one of your Workshop mods, and its Accept button saves whatever prison is on screen to `autosave.prison`. In a game that PrisonMP started, that was the prison behind the main menu or the server's. Accept now only closes the box there. With your own prison on screen it works as before.
- The prison behind the main menu moves again while the game waits for a server.
- The chat stays out of sight while the game loads into a server.
- If you change the game's mods or pick a language pack from the Workshop while on a server, the game reloads and that leaves the server. It used to happen without a word and left you in the game's own main menu. Now the chat says what happened and how to come back.
- An old copy of the launcher that finds a newer PrisonMP on the PC starts that one. It used to show a note and stop, so you never got the question about an update.

Server owners:
- `/ib` is now instant building as a mode, like the game's own cheat: while you have it on, what is placed is built at once. `/ib` again switches it off. The Build now button is gone, and `/build` still finishes a plan that is already there.
- The line that says the server list cannot reach your server (`event=master-unreachable`) now names the address your PC has on your network at that moment. A port forward that points to another address is the usual cause: the address changes when the PC moves from cable to Wi-Fi.

## 0.3.6

Players:
- A game that PrisonMP started for a server which then did not answer kept the prison you then loaded or made standing still. And when that server came back minutes later, the game joined it on its own, over the prison you had opened in the meantime. Now the prison you open is yours: it runs, and the game no longer joins by itself. Press Join on the server list to join. A game that waits in the main menu still joins when its server answers.
- After an update the launcher opens again by itself and carries on: it joins the server you had pressed Join on, or opens the server list. You used to have to open PrisonMP or press Join a second time.
- The installer speaks plainly and shows pictures of the game instead of a drawing.

Server owners:
- A server that the server list cannot reach says so after a minute (`event=master-unreachable`), with the port to forward. It used to stay silent and simply not appear on hub.prison.mp.
- What the server saves has a folder of its own. The `worlds` folder filled up with `.checkpoint`, `.prev`, `.speed` and `.before-reset` files beside the prisons, and nobody could tell what they were. Now `worlds` holds your prisons, and `saves` holds one folder for each prison: `live.checkpoint`, `previous.checkpoint`, `speed.txt`, `resources.data` and `kept`, where the prison from before a reset, a load or a map import lies under its date and time. `saves/README.txt` explains each. The server moves the old files there by itself at its first start and lists them in the log. Nothing is deleted.

## 0.3.5

Players:
- On some big prisons the game wrote the same warning into its `debug.txt` about a thousand times a second. The game opens and closes that file for every line, which took about a quarter of each frame on the player whose game runs the prison. PrisonMP now lets three of a line through in each second and writes how many it left out.

Server owners:
- `world map NAME` on the console, and `/world map NAME` for admins in the game, brings in only the map of a prison from the worlds folder and starts it as a new prison. What was built comes over: terrain, walls, floors, rooms, objects, cables, pipes, planning, security zones and patrol points. Prisoners, staff, vehicles and loose items stay behind, and money, research, regime and intake are a new prison's. The save's cheats, unlimited funds and other options do not come along. `world load NAME` still takes the whole save. The server does the work itself, so it makes no difference which release the players have.

## 0.3.4

Players:
- A launcher that finds itself without its proxy file, as happened to one player after an update, now says so and offers the installer. It used to say it was ready and then fail on Join with "Reinstall PrisonMP".
- The installer that the launcher runs for an update writes a log, `installer.log`, next to the launcher's own. **Collect logs for a report** takes it along.
- Release notes are short enough to be read in one go, and Discord shows them in full. How to install, join, host and uninstall, and the known limits, moved to [docs/install.md](docs/install.md).

## 0.3.3

Players:
- Escape opens the Server Menu whenever you are in a session. It used to depend on how the prison on screen had been loaded, and after a land purchase the game's own main menu came up instead.
- The Server Menu has "Other servers...": it opens the server list in your browser. Press Join there and the launcher offers to close the game and start it into the other server.
- `/cleanup map` takes an imported prison down to its map: everyone in it leaves, and the objects of mods the server does not run go. `/cleanup people` and `/cleanup unknown` do the halves. The player whose game runs the prison needs 0.3.3.
- With `admin_tools`, players who may use `/build` get a "Build now" button in the game.

Server owners:
- A very big prison gets still more time to load, 100 seconds for each megabyte it has compressed: a second player on one PC needed 71 seconds for a prison of 17 MB.
- `restart` on the console and a Restart button in the admin panel: the server saves the prison, stops, and `start-server.bat`, `start-server.sh` or your service starts it again. Players rejoin on their own.

## 0.3.2

Players:
- The launcher tells you when a newer PrisonMP is out and can install it for you: it downloads the installer of that release, checks it against the release's checksums and runs it. Say no and it asks again the next day. With the zip it opens the download page instead.
- On a server that runs a newer release than yours, the server tells you once in the chat where to get it. This reaches the launchers that cannot look for themselves, 0.3.1 and older.
- A very big prison could end the game a few seconds after it had loaded. The server gave every game 30 seconds to load a prison; one of 15 MB and more takes longer, so the server sent it again and the game loaded the second copy into the running session. A big prison now gets more time, 40 seconds for each megabyte it has compressed, and a game drops a prison it is not waiting for. The second half needs the new release on the player's side.
- Buying land no longer reloads the mods of the player whose game runs the prison. That took 3 seconds on an empty prison and far longer on a big one with many mods.
- After a land purchase the game of the player who runs the prison wrote the server's prison over that player's own `autosave.prison`, every few minutes until they left. It keeps its hands off it now.
- After a land purchase the player whose game runs the prison could not join that server again without restarting the game: "Your mods do not match the server's", on a server without mods too. The game switched to its own mods while it made the prison bigger.

Server owners:
- You are an admin of your own server without copying an identifier: `host_admin=1` in `server.conf` makes the player on the server's own PC an admin, and `start-server.bat` writes that line into a new `server.conf`. Add it yourself to an older one. The server tells you so when you join, and `/help` lists what you can type.
- The admin panel has buttons to save the prison and to stop the server, and `start-server.bat` says where the panel is.
- A prison made with other mods than your server runs no longer throws out the players who have those mods. Their game used to switch to the mods the save named, close the prison and leave them in a paused copy of their own. The prison the server serves now names the server's own mods, whatever the save said.
- `update_notice=0` in `server.conf` stops the server from telling players on an older release that a newer one is out.

## 0.3.1

Players:
- A server can ask for DLC. Your game tells it which DLC it has, and a server whose prison needs one you do not have says which, instead of letting you into a prison your game cannot show. The hub lists what each server needs.
- Players who joined hear the prison now: deliveries, building, doors, fights, alarms and money. Until now only the player whose game runs the prison did. That player needs this release too.
- A big `/build` no longer gets the player whose game runs the prison removed from the server. The server took 2,000 changes at once from that game and a plan of 800 jobs is 2,400; it now takes ten times that.
- Removed by the server for sending too much at once, the game says so: "The server cut your game off".
- A game that a server refused for its mods waits a minute before it asks again by itself, instead of every second. Rejoin still asks at once.
- After a land purchase on a big prison the other players' games could be refused with "world load failed": the game that bought the land is busy for ten seconds and more, and the server gave it five to answer, three times. It now waits fifteen.

Server owners:
- `required_dlc=island-bound,gangs` in `server.conf` lets in only games that have those DLC ([hosting.md](docs/hosting.md#dlc)). It is what each game says about itself, not a proof of purchase. Players need 0.3.1 or newer on such a server; an older PrisonMP is told to update. Without the line nothing changes.
- `chat_lines_per_minute` and `chat_burst` in `server.conf` set how much one player may chat (60 a minute and 5 at once, as before). A player over the limit is now told that the line was not sent.
- `/build` finishes a big plan in rounds of 100 jobs and goes on until nothing is left, also what the first jobs uncover, such as the lights of a room whose walls just went up. One `/build` does what took several. `/ib` is its short name.
- `/spawn fire` works: a name typed without its capital is tried with it, and a name the game does not know is answered with how the game writes them (`Bed`, `Fire`, `Prisoner`, `Knife`).
- `/build` calls off what was ordered for what it built: the concrete, bricks and steel on the order and on the trucks, and the boxed object for each object it put in place. The trucks used to keep coming and held up the prisoners' bus, and the prison filled with things to sell.
- `prisonmp.finishBuilding` finishes at most 100 jobs a call when the game that runs the prison is 0.3.1 or newer. `prisonmp.cancelDeliveries` is new.

## 0.3.0

Server owners:
- Bring your own map: `world load NAME` on the console, and `/world load NAME` for admins in the game, changes the server to another prison of its worlds folder without anyone leaving, and `world list` names what is there. Build a prison in the game with the plot, warden and options you want, copy the save into the worlds folder and load it.
- `/cleanup prisoners` and `/cleanup buildings` in the admin tools sample: every prisoner leaves, or everything built goes (objects, walls and floors, while people, vehicles, trees and roads stay). Room zones and the pipes and cables under the ground stay: drag Rooms, Remove Room over the prison to clear the zones. `/world reset` is still the way to start over completely. A big prison takes about half a minute, and the other players load the cleared prison again at the end. Resources get `prisonmp.removePrisoners`, `prisonmp.removeObjects`, `prisonmp.clearGround`, `prisonmp.getWorldSize` and `prisonmp.reloadPlayers`.
- Rules about what players may do in the prison: `add_ace` lines on `play` objects such as `play.build`, `play.staff.hire`, `play.policy` or `play.finance` ([server-admin.md](docs/server-admin.md#what-players-may-do-in-the-prison)). Without any such rule everybody may do everything, as before. The player whose game runs the prison is never limited.

## 0.2.3

Players:
- Escape opens the server menu while you are in a server's prison: the server's name and message, who is online and who is an admin, and when the prison was last saved. Disconnect has its own page, with loading or creating a prison of your own. It does not pause the prison. The game's own menu is back as soon as you play a prison of your own.

Server owners:
- `server_message` in `server.conf` is your message on the [server menu](docs/hosting.md#the-server-menu). Players allowed `command.checkpoint` can save the prison from it. Resources set the name and message with `prisonmp.setMenuName` and `prisonmp.setMenuMessage`.
- `/riot` in the admin tools sample starts a riot with every prisoner who is free to join, `/riot 30` with that many, and `/calm` ends it. Resources get it as `prisonmp.startRiot(count)`.
- `cheats=1` in `server.conf` turns the game's own cheats on for the prison, as the Cheats switch does when the game creates one: every player gets the Spawn menu and everything unlocked. What one player spawns, the others see at once.
- `/build` in the admin tools sample finishes everything that waits to be built, installed or dismantled, without workmen or deliveries. Resources get it as `prisonmp.finishBuilding()`.
- The admin tools sample tells the other players who changed the prison and how: the balance, research, a lockdown, a riot started or ended, the clock, `/build`. Only the admin saw an answer before.
- `world reset` on the console, and `/world reset` for admins in the game, starts the prison over from the server's world file without anyone leaving. The chat says so five seconds before, and the prison as it was is kept on the server next to the checkpoint.

## 0.2.2

Players:
- When the player whose game runs the prison buys land, everyone else loads the bigger prison by themselves. They used to wait on "loading land expansion" until they restarted the game.
- The chat line can be edited anywhere with Left, Right, Home, End and Delete, and Ctrl+V pastes into it. Selecting text with the mouse works when Windows scales the game. Ctrl+Home and Ctrl+End jump through the history.
- A big prison on a slow connection is no longer cut off after 30 seconds of downloading.
- `/help` lists the commands you may use, each with what it does, the game's own and the server's together.
- Removed from a server, or cut off from it, the game now says why in a panel that stays until you answer it, with **Rejoin** and **Quit game**. It no longer shows "Failed to join game" for a session you were already in.
- While a server restarts, a panel says the game joins again by itself, and it waits fifteen minutes instead of five.
- A refused join says why in plain words, with the admin's reason for a kick or ban. A banned player used to get nothing at all.
- With Prison Architect already running, Join now offers to close it and join, instead of only asking you to close it.
- A panel's title is no longer cut off when it is the widest line in it, in server panels too.

Server owners:
- Two more sample game modes: `coop_architect` (everyone builds one prison, the speed is set by wardens or by a `/vote`, with a status panel and a report each day) and `empty_shell` (a welcome and house rules on `/rules`, the smallest mode to grow your own from).
- More commands in the admin tools sample, each behind its own permission and listed by `/help`: `/spawn TYPE` and `/remove` under your mouse, `/goto PLAYER`, `/lockdown on|off`, `/calm` to end a riot and `/time HH:MM` to run the clock ahead. Resources get the same as `findObjectsAt`, `setLockdown`, `calmRiot` and `setTimeOfDay`.
- `/op` no longer promotes by name alone, since players pick their names. `/op NAME` says who that is, with the player number and the end of the license, and `/op NUMBER` promotes. The console works the same way.
- `hour_changed` and `day_changed` reach resources for every hour the clock passes, also when it runs ahead at 3x or with `/time`.
- `staff_budget_limit=0` in `server.conf` lifts the game's rule that staff wages may not take the daily cashflow below zero before the prison has an accountant, so a warden or chief can be hired right away. Players need this release for it.
- The options the game asks for before it creates a prison are now settings in `server.conf`: `gangs`, `staff_needs`, `escape_plans`, `events`, `continuous_intake`, `fog_of_war`, `weather` and `unlimited_funds`. They work on a prison that is already running, after a restart. [Prison options](docs/hosting.md#prison-options).
- The log says which of them the prison has, as `event=world-options`.

## 0.2.1

Players:
- Players other than the one whose game runs the prison are no longer removed from the server for using ordinary parts of the game: Utilities, the intake time, loans, staff pay, parole and visitation, and about twenty more controls. The fix is on the server, so a 0.2.1 server cures it for players still on 0.2.0.
- Chat scrolls back through the last 50 messages with the mouse wheel and Page Up, and selected text can be copied with Ctrl+C.
- The server's regular saves no longer stop the prison, and another player joining stops it only for a moment instead of until they have loaded.
- When the player whose game runs the prison leaves, the others are back in it sooner.
- The space under the clock is back in use in a session: it shows the game speed, or that the game is paused, and how many players are in the room.
- In your own prison, after you leave a server, the clock has its speed and pause buttons again, and the speed and pause keys work.
- The installer welcomes you: one page about what PrisonMP is, one button to install, then straight to the server list. What it changes on your PC is one line, with the [details](docs/troubleshooting.md#what-does-prisonmp-change-on-my-pc) a click away, also in the Start menu.
- **PrisonMP** on your desktop and in the Start menu opens the server list. It is there when the installer is done, and it takes the place of the Start menu entry "PrisonMP server list". Delete the icon and it stays away.
- Join always starts the newest PrisonMP. An older copy, like one from a zip, took the join links back whenever you opened it, and servers then said that your version does not match. That no longer happens, also with copies of 0.1.x and 0.2.0 you still have.
- Running a newer installer over your version greets you as an update: it says which version you have, what is new and that your settings stay.
- PrisonMP has its logo: on the installer, and as the icon of the launcher and its entries. The installer and the uninstaller have the dark look of hub.prison.mp and stay sharp at every display scale.
- [Reporting a problem](https://github.com/msk-one/PrisonMP/issues/new/choose) takes one box, what happened, and a place to drop the log zip. Suggestions are one box too.
- Pick your name for the game on [hub.prison.mp](https://hub.prison.mp). Join takes it along, PrisonMP asks once whether to play as that name, and remembers it. Chat, join and leave notices, the player list and the server's log and admin panel all show it. Your Steam name is only used until you pick one.
- Change it without the hub: **Change my player name** in the Start menu, or `change-name.bat` with the zip.
- [What a name can be](docs/troubleshooting.md#how-do-i-change-my-name): up to 32 letters in any language, no invisible characters, nothing that reads like the server or an admin.
- `install.bat` uses the name you picked as well.
- The launcher refuses a join link that is followed by launcher options.

Server owners:
- `/op NAME` and `/deop NAME` make a player an admin, and take it back, from inside the game. The rights are kept in `ops.txt` over a restart.
- The admin tools sample: `/money` shows and changes the balance, `/research all` finishes the research at once. Resources get `getResearch`, `completeResearch` and `completeAllResearch`.
- A message the server drops or refuses is logged with its number and name, as `event=stock-rpc-refused`.
- Admins have speed buttons in the game. Players allowed `command.speed` get the game's own buttons under the clock, and pressing one sets the speed for everyone, like `/speed`. [How to allow it](docs/server-admin.md#game-speed).
- Two new speeds for the whole room: paused and 3x, from the buttons, the console (`speed 0` to `speed 3`), the web panel, `/speed` and resources.
- A pause holds until someone sets another speed, also after the admin left and after a restart. `status` and the panel say since when and by whom. The other speeds are kept over a restart too.
- Resources can read the speed with `prisonmp.getGameSpeed()`.
- A joining player no longer resets the speed on servers with the `world_rules` sample. It sets its speed once after a server start and leaves a pause or a speed an admin chose alone. Update your copy if you use it.
- Games and servers from 0.2.0 still play together with this release at normal and fast speed. A 0.2.0 game cannot follow a pause or 3x: with one in the room they are refused, and a room that is paused or at 3x turns it away with the reason. The buttons need this release on both sides.
- A newer installer no longer replaces a sample resource or the default prison you changed. It leaves them as they are and tells you at the end, and still updates the samples you never touched. Uninstalling leaves your changed ones too. It does not matter which version you come from.
- Hosting is a checkbox on the installer's first page. When it is done, one button sets up your server, or starts it if you already have one.
- The server applies the same rules to every name. It leaves out what is not allowed, and a player whose name reads like the server or an admin shows as Player N.

Resource authors:
- Start a Lua resource with `prisonmp_server --new-resource night_shift`.
  Open its folder in LuaLS for completion and hover help. The resource
  guide shows how to try a command without the game and preview an HTML page.
- The console, admin panel and chat now explain that restarting a resource
  uses the code loaded at server startup. Restart the server to pick up edits.

## 0.2.0

**Everyone has to update.** Games and servers from 0.1.x and 0.2.0 cannot play together, because this release changes the messages between them. Run the new installer over the old version; settings, player identity and a server's prison stay.

Players:
- When the versions of a player and a server do not match, PrisonMP says which release each of them runs, who has to update and where to get it: in the launcher, which offers to open the download page, and in the game. A game that is refused no longer tries again without a word.
- The join password no longer goes over the network. The game proves that it knows it, and a recorded answer does not work a second time.
- The launcher's `--dry-run` changes nothing any more. It used to install PrisonMP into the game folder and only left out starting the game.
- The game tells the server which PrisonMP release it is, which release the launcher has, whether it came with the installer or the zip, and whether it runs on Windows or Wine. That helps with problem reports.

Server owners:
- A game from 0.1.x that tries to join is refused, and its player reads in the chat area which version the server runs and where to get it.
- The log has a `event=client-info` line for every game with its release, and `event=version-refused` for every one that was turned away.
- Nobody can put a server on hub.prison.mp or take it off by sending packets in its name. Your server only answers the list when it asked to be on it, and the log says `event=master-check` once the list has reached it.
- A flood of info queries no longer takes a server off the list.
- The list shows which PrisonMP release a server runs.
- `server.conf` did not change.

Protocol 14:
- Hello, HelloAccepted and SessionRequest can carry new fields without breaking older releases of the same protocol. [What may be added, and what needs a new protocol](docs/protocol.md#growing-without-a-bump).
- The old stock hello message, the unused flags in HelloAccepted and the host key in SessionRequest are gone.

## 0.1.2

Players:
- An installer, `PrisonMP-Setup-v0.1.2.exe`: one download that sets up join links and HTML pages, with no second download and no administrator rights. It shows up in the Windows settings and uninstalls there, which puts the game's own files and your own mods back. A newer one installs over it and keeps your player identity and settings.
- It adds the server list, troubleshooting and the log collector to the Start menu. The zips are still there for servers and for anyone who wants no installer.
- The launcher's `--uninstall` also removes `prisonmp.ini`, as `uninstall.bat` does.
- Join a server that has no password with one click: nothing is asked, also with 0.1.0 and 0.1.1.
- `install.bat` accepts an empty password for a server that has none.

Server owners:
- A public server can run without a password: set `open_server=1` and remove `join_password`. A server with neither, or with a blank password, still refuses to start. [What an open server gives up](docs/security.md#open-servers) and what still protects it.
- The first start of the server asks whether players need a password or anyone can join, and so does `install.bat`. Password is the default.
- The installer can set up a server too, with its scripts, sample resources and the default prison. That is off unless you choose it.
- Hosting works from a folder with any name. `start-server.bat` could not find its prison and resources when the folder or the Windows user name had letters such as ł or é. An existing `server.conf` keeps working. If yours has a `?` in its paths, delete it and start the server again.
- The server keeps `ip.key` in its own folder, wherever you start `start-server.bat` from.
- `--listen-host` on the command line follows the same rules as `listen_host`: a public address needs a password or `open_server=1`.

## 0.1.1

Multiplayer:
- PrisonMP now provides the game's network interface itself, so none of the game's online client code is built in a session. A game started without PrisonMP keeps its stock online client.
- A game that takes more than two minutes to start joins the server. It could end up connected but without a prison until you restarted it.
- Game messages that arrived just before you left a server are dropped instead of reaching the prison you load next.

Players:
- `collect-logs.bat` puts the logs of your last sessions and a short description of your setup into one zip on your Desktop, for a problem report. Passwords, keys and addresses are taken out, and nothing is sent.
- A [troubleshooting page](docs/troubleshooting.md) for the problems first-time players and hosts run into, also in the package's docs folder.
- `install.bat` and the other scripts work when you start them from a PowerShell 7 window.
- `mode=host` in prisonmp.ini, `--prisonmp-host` and `--prisonmp-host-key` are no longer supported: every game joins a server with `mode=connect`, as `install.bat` and the launcher already set up. An old file or flag fails with a message that says so, and the game plays stock.

Server owners:
- `mode=stock_compat` in server.conf and `--mode stock_compat` are no longer supported, and the server stops with an error that says so. Remove the line or set `mode=standalone`.
- A public server needs `world=` in server.conf for anyone to play on it. The package and server.conf.example set it. Without it the server starts, says so in the log (`event=world-missing`) and refuses games that ask to host.
- `host_key` in server.conf is no longer used, and a public server no longer asks for it. A server.conf that has the line still works: the server ignores it and says so in the log. You can delete the line.
- A game that asks to host on a server with a world is told to join it, also when it sends no password. It used to get a password error.
- Several servers started at once in one folder no longer fail with "malformed secret file": the first one creates each secret file and the others use it.

## 0.1.0

The first public release.

Multiplayer:
- Up to 8 players share one prison through a dedicated server. The game's own simulation and sync code runs unchanged; PrisonMP replaces its online transport, and the game's own online client never starts in a session.
- The server keeps the world, checkpoints it (on a timer, on the console and at shutdown) and serves it to each joining game. The first ready player's game simulates.
- When the simulating player leaves, everyone rejoins on their own and another game takes over from the last checkpoint, also in a full room. A game whose world load fails tries again, up to three times in a row.
- Restart the server with players connected and they come back on their own, after `quit` and after a crash. A game keeps trying for five minutes and says so in the chat area.
- Loading or starting another prison leaves the server: the others see you go, another game takes over if yours simulated, and nothing from the server reaches your own prison.
- A join over a slow link waits as long as the server's mods and resources keep arriving.
- Chat (Enter), join and leave notices. Chat typed while a game rejoins is sent once it is back in.

Players:
- Server list on hub.prison.mp, `prisonmp://` join links and a launcher that checks the game build, installs PrisonMP and starts the game straight into the session.
- A server's world is never autosaved over your own prison, and the game's Continue keeps pointing at your own.
- Game mods and Steam Workshop items a server requires are downloaded and turned on for the session. Your own mods come back afterwards, also after a crash.
- The launcher and `uninstall.bat` put the stock game files back.

Resources (Lua):
- Server and client scripts with events, commands, timers, state bags, exports between resources, dependencies and saved key-value storage.
- Game events: day and hour, misconduct, deaths, riots, lockdown, bang up, freefire, releases and escapes with their position, and more.
- World reads and edits through the simulating game. Object ids stay valid when another game takes over and after a server restart, and calls made during a checkpoint or a join wait for it to finish.
- `gameEval` reads the live world in a player's own game. A cell gives its values, room, linked object and object ids; `StaffDir` and `PrisonDir` are always `nil`, because the game cannot read them.
- Native UI widgets and HTML pages (NUI, optional download).
- Samples: hello, world_rules, quiet_shift (co-op score), warden_duel (two teams), warden_tablet (HTML tablet).

Server owners:
- Identities (`license:` proven per server, `steam:` claimed, `ip:` a keyed hash of the address), ACE permissions, kicks and bans kept in bans.txt. `ban IDENTIFIER` bans someone who is not in the room, and an `ip:` ban refuses connections as they are made.
- One address cannot block a server: limits on open connections without a session (`address_pending_max`), connection attempts (`address_connects_per_minute`) and joins (`address_joins_per_minute`), and a deadline for connections that never start a session (`session_deadline_seconds`). The defaults fit a full room behind one router, and the log names the `ip:` identifier that hit a limit.
- Stock game messages are checked against what each role may send, and enforced by default.
- Game speed set by the server (1x or 2x) from the console, the admin panel or `/speed` for admins; players' own speed and pause buttons are off.
- The game's failure conditions are off, so a riot cannot end the prison for everyone, and a prison that had already failed starts playable again. `failure_conditions=1` keeps the save's own setting.
- Admin commands in the game's chat for allowed players: `/speed`, `/say`, `/kick`, `/ban`, `/unban`, `/checkpoint`, `/start`, `/stop`, `/restart`.
- A web admin panel inside the server (players, bans, resources, live log, console), token protected, on 127.0.0.1 by default.
- Server and game logs start every line with the UTC time, so they sort into one timeline. Server logs never hold players' addresses; the server window and admin panel show them live.

Known limits:
- One supported game build (Steam, 64-bit Windows), checked by hash; other builds play stock.
- Traffic is not encrypted, like the stock game's. Use a VPN when that matters.
- Windows only for now. The Linux server builds from source but is not in releases.
- The programs are not code signed, so Windows may warn when you start them.
