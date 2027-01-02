PrisonMP for Prison Architect
=============================

Multiplayer for Prison Architect through a PrisonMP server. Everyone needs
the same Prison Architect build from Steam (PrisonMP checks it).

Installed with PrisonMP-Setup? Then join links and HTML pages are ready, and
what you need is in the Start menu under PrisonMP. Skip step 1 below and the
part about HTML pages. install.bat and uninstall.bat are only in the zip:
uninstall in the Windows settings, under Apps.

Join from the server list
1. Unpack this folder somewhere it can stay and run "PrisonMP Launcher.exe"
   once. It sets up prisonmp:// links for your Windows user.
2. Open the server list, pick a server and press Join. The launcher asks
   for the password if the server has one, finds the game (or asks you
   where it is), installs PrisonMP into it and starts the game straight
   into the session.
If you move this folder, run "PrisonMP Launcher.exe" again.

Host (runs the server and the world)
1. Run start-server.bat ("Set up and start my server" in the Start menu).
   The first time it asks whether players need a password or anyone can join,
   and creates server.conf. To switch later, see "Password or open" in
   docs\hosting.md.
2. Keep that window open. It prints the password if there is one.
3. Forward UDP port 27150 on your router to this PC (or use a LAN or VPN).
4. To appear in the server list, set public_listing=1 in server.conf and
   restart the server.
5. Join it yourself: "Join my server" in the Start menu, or Windows+R and
   prisonmp://127.0.0.1:27150. Your game joins the server's prison like
   everyone else's; nobody hosts in the game. The server starts with
   a clean Medium prison (worlds\default.prison), saves it every 5 minutes
   and when it stops, and continues from that save on the next start.
   To play another prison, set world= in server.conf to its .prison file.
   What the server saves lies in the saves folder, one folder for each
   prison. The prison cannot fail:
   the server switches the game's failure conditions off
   (failure_conditions=1 in server.conf keeps the prison's own setting).
6. Game modes and tools are resources. To make your own, open PowerShell
   here and run .\bin\prisonmp_server.exe --new-resource night_shift
   See docs\resource-guide.md to try it without starting the game.
   A zip update replaces sample files, so edit your own folder. Samples:
   admin_tools (chat commands for admins),
   coop_architect (co-op: speed by vote, a status panel), empty_shell (a
   welcome and house rules, the smallest mode to start your own from),
   quiet_shift (co-op: keep the prison calm), warden_duel (two teams),
   warden_tablet (a tablet page on F6; players with the zip need the NUI
   download),
   world_rules and hello (the one docs\resource-guide.md builds). Turn them
   on in server.conf, for example resources=quiet_shift,warden_tablet, and
   restart the server. To write your own, start with
   docs\resource-guide.md; docs\resource-api.md lists every function.
   Resources keep their saved data next to the world, in a .data folder.
7. Admins, kicks and bans: the server console takes players, kick N,
   ban N, unban and bans. You are an admin of your own server when you
   play from this PC (host_admin=1 in server.conf; add that line to a
   server.conf from before 0.3.2). Type /help in the game's chat for the
   commands, and /op with a player's number to make others admins; op N
   on the console does the same. docs\server-admin.md has the rest. Keep
   server.identity, bans.txt and ops.txt with your backups.
8. The admin panel: while the server runs, double-click admin-panel.bat.
   It opens players, kicks, bans, resources, the server log and a console
   in your browser. It only listens on this PC (127.0.0.1:40120).

Friends without the server list
Press Windows+R and enter prisonmp:// and the host's address, for example
prisonmp://203.0.113.7:27150. The launcher asks for the password if there is
one. Or, with the zip:
1. Run install.bat, choose j, and enter the host's address and password.
   If the server has no password, just press Enter.
2. Launch Prison Architect from Steam after the host's server is running.
   The game joins on its own, every time, until you run uninstall.bat.

HTML pages (optional, only for the zip)
Some servers show HTML pages (a tablet, menus). They need the separate
PrisonMP NUI download (the -nui.zip from the same release, about
175 MB). Unpack it into this folder so its prisonmp_nui folder sits next
to "PrisonMP Launcher.exe", then run the launcher or install.bat again.
Both say whether HTML pages are on.

In game
- While an HTML page has the keyboard, the game ignores your keys; Esc or the
  page's own Close button gives them back.
- Press Enter to chat, Enter again to send, Esc to cancel. Chat and join
  and leave notices show at the left edge of the game window.
- Your name is the one you pick on hub.prison.mp or with change-name.bat.
  Until you pick one it is your Steam name. The server shows "Name (2)" when
  two players share one, and Player N when there is none or it reads like the
  server or an admin. After changing it, run install.bat again if you use that.
- Game speed is the same for everyone, and the speed and pause keys do
  nothing. The host sets it with "speed 0" (paused), "speed 1" (normal),
  "speed 2" (fast) or "speed 3" (fastest) in the server window or the admin
  panel. Admins have the speed buttons under the clock, or type /speed 2 in
  the chat. Everyone else sees the speed and the number of players there.
- Host: type "players", "say TEXT", "speed 2" or "checkpoint" (save the
  prison now) in the server window.

Docs (the docs folder)
- troubleshooting.md: what to do when something does not work.
- hosting.md: worlds and checkpoints, console commands and every
  server.conf setting.
- server-admin.md: admins, permissions, kicks, bans and the admin panel.
- mods.md: requiring game mods and Steam Workshop items.
- security.md: what a server on a public address protects against and
  what it does not. Read it before you open your server to the internet.
  SECURITY.md says how to report a vulnerability.
- resource-guide.md and resource-api.md: writing your own resources.

Something not working?
- docs\troubleshooting.md has the usual causes: Windows and antivirus
  warnings, the game build, Join doing nothing, servers that do not answer,
  port forwarding.
- To report a problem, run collect-logs.bat ("Collect logs for a report" in
  the Start menu). It puts one zip with your last
  logs on your Desktop, without passwords, keys or addresses, and sends
  nothing. Attach it at https://github.com/msk-one/PrisonMP/issues

Play stock again: close the game and uninstall PrisonMP in the Windows
settings, or run uninstall.bat if you use the zip. That restores the
game files, removes prisonmp.ini, turns off prisonmp:// links and puts
back any of your own mods a crashed session left set aside.

Notes
- The programs are not code signed, so Windows may warn when you start them
  (More info, then Run anyway). SHA256SUMS in the release has the checksums
  of the downloads.
- Logs: the server's are in the logs folder here, the game's and the
  launcher's in %LOCALAPPDATA%\PrisonMP\logs.
