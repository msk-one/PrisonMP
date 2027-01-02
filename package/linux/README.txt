PrisonMP for Prison Architect (Linux)
=====================================

Multiplayer for Prison Architect through a PrisonMP server. Everyone needs
the same Prison Architect build from Steam (PrisonMP checks it). On Linux
the game runs as its Windows build through Proton: in Steam, open the game's
Properties, Compatibility, and force a Proton version.

Join from the server list
1. Unpack this folder somewhere it can stay and run ./prisonmp-launcher
   once. It registers prisonmp:// links for your user (a desktop entry).
2. Open hub.prison.mp, pick a server and press Join. The launcher asks for
   the password if the server has one (zenity or kdialog), finds the game in
   your Steam libraries (or asks where it is), installs PrisonMP into it and
   starts it through Steam.
If you move this folder, run ./prisonmp-launcher again.

Host (runs the server and the world)
1. Run ./start-server.sh and keep that terminal open. The first run asks
   whether players need a password or anyone can join, creates server.conf
   and prints the password if there is one. To switch later, keep exactly one
   of join_password=PASSWORD and open_server=1 in server.conf.
2. Open UDP port 27150 in your firewall and router (or use a LAN or VPN).
3. To appear in the server list, set public_listing=1 in server.conf and
   restart the server.
The server runs headless, so it also fits a VPS. It runs the prison itself:
every game joins it, the host's too, and nobody hosts in the game. It starts
with a clean Medium prison (worlds/default.prison), saves it every 5 minutes
and when it stops, and continues from that save on the next start. To play
another prison, set world= in server.conf to its .prison file. What the
server saves lies in the saves folder, one folder for each prison.

In game: press Enter to chat, Enter again to send, Esc to cancel. Your name
is the one you pick on hub.prison.mp or with ./prisonmp-launcher --name, and
your Steam name until you pick one. In the server terminal, "players" lists who is on and
"say TEXT" talks to everyone, and "checkpoint" saves the prison now.

Play stock again: ./prisonmp-launcher --uninstall restores the game files and
turns off prisonmp:// links.

Notes
- Logs: the server's are in the logs folder here, the launcher's in
  ~/.local/state/prisonmp/logs.
