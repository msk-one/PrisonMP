# Troubleshooting

What first-time players and hosts run into, and what to do. If yours is not
here or the steps do not help, [tell us](#tell-us).

These steps are for the installer, `PrisonMP-Setup-<version>.exe`. Where the zip
differs, it says so.

## Windows warns when I start the installer or the launcher

The programs are not code signed yet, so SmartScreen may say "Windows
protected your PC". Choose **More info**, then **Run anyway**. Only do that
with a file from the
[releases page](https://github.com/msk-one/PrisonMP/releases). To check
yours against `SHA256SUMS` from the same release, run this in PowerShell in
the folder with the files. It prints a line for every file that matches:

```powershell
Get-FileHash PrisonMP-* | ForEach-Object { Select-String $_.Hash SHA256SUMS }
```

## My antivirus blocks or deletes pops_api.dll

PrisonMP runs as a DLL inside the game, and some antivirus programs distrust
that. The launcher then says that PrisonMP is not complete on this PC.

1. Check your download as above.
2. Restore the file from the antivirus's quarantine and allow it, in the
   PrisonMP folder (`%LOCALAPPDATA%\Programs\PrisonMP\proxy\pops_api.dll`, or
   `proxy\pops_api.dll` where you unpacked the zip) and in the game folder.
3. If the file is gone from the PrisonMP folder, run the installer again, or
   unpack the zip again.
4. Press Join again.

If the game itself no longer starts, [uninstall PrisonMP](#how-do-i-uninstall-it),
or let Steam verify the game files (Properties, Installed Files).

## "This Prison Architect build is not the one PrisonMP supports"

PrisonMP supports one game build, 10630057 on Steam for 64-bit Windows.
After a Steam update PrisonMP stays off and the game plays stock.

1. In Steam, open the game's Properties, then Updates, and compare the
   Build ID.
2. If yours is older, update the game.
3. If yours is newer, get the
   [latest PrisonMP](https://github.com/msk-one/PrisonMP/releases/latest).
   If that does not support it yet, all there is to do is wait for a release
   that does.
4. If it is the same number, verify the game files in Steam. A changed game
   EXE counts as another build.

## "This server runs PrisonMP ..., you have PrisonMP ..."

You and the server need releases that play together. Everything from 0.1.x
plays together, and so does everything from 0.2.x, but not one with the other.

- **"Update to join"**: get the
  [latest installer](https://github.com/msk-one/PrisonMP/releases/latest) and
  run it over your version, with the game closed. With the zip, unpack the new
  one over the old folder and run `PrisonMP Launcher.exe` once. If you joined
  through `install.bat`, run that again too. Your identity and settings stay.
- **You did update and still read this?** An older copy of PrisonMP is still on
  your PC, for example in the folder of a zip, and it opened the link. Open
  **PrisonMP** on your desktop or in the Start menu, press Join again and
  delete the old folder. From 0.2.1 on, older copies no longer take the links.
- **"Its owner has to update it"**: the server is the older one. Pick another
  on [hub.prison.mp](https://hub.prison.mp), or tell its owner.

A launcher from 0.1.x words it differently: "This server runs a different
PrisonMP version (protocol 14)". The answer is the same: update.

## "This server needs DLC your game does not have"

The server's prison was built with DLC, and its owner lets in only games
that have them. The message names the ones yours lacks.

- **You own it?** Check that it is installed: in Steam, right-click Prison
  Architect, Properties, DLC, and tick it. The two free ones, Cleared For
  Transfer and Free For Life, also have to be added on their Steam pages
  first. Then start the game again.
- **"Your game could not ask Steam"**: start Steam, sign in, and start the
  game again.
- **"PrisonMP ... cannot tell a server which DLC you have"**: your PrisonMP
  is older than 0.3.1. Get the
  [latest installer](https://github.com/msk-one/PrisonMP/releases/latest).
- Otherwise pick a server on [hub.prison.mp](https://hub.prison.mp) that
  needs no DLC: the list says what each one needs.

## I press Join and nothing happens

1. Open **PrisonMP** on your desktop or in the Start menu, then press Join
   again. That sets up the links. With the zip, run `PrisonMP Launcher.exe`
   once instead, and again whenever you move the folder.
2. When the browser asks whether to open PrisonMP, allow it.
3. Start Steam. If Prison Architect is open, the launcher asks before it closes
   it and joins.
4. Look for a PrisonMP window behind the browser, such as the password
   prompt.

Without the browser: press Windows+R and enter `prisonmp://` and the server's
address, for example `prisonmp://203.0.113.7:27150`.

The zip also has `install.bat`: choose **j**, enter the address and password
(just press Enter if the server has none), then start the game from Steam. From
then on the game joins that server every time it starts, until you run
`uninstall.bat`.

## The game starts but does not join

- Give it a minute. The server's prison, resources and mods load first.
- If you used `install.bat`, check the address and password by running it
  again. A wrong password is the usual cause.
- If the server has no password and your PrisonMP is 0.1.1 or older,
  `install.bat` needs something typed at the password question. Anything
  will do.
- If your PrisonMP is 0.1.2 or older and the server is newer, the game stays in
  its menu and tries again and again. The reason shows at the lower left.
  [Update PrisonMP](#this-server-runs-prisonmp--you-have-prisonmp-).

## The bottom of the game's interface is cut off

This is the game's own, with or without PrisonMP, and depends on two of your
settings. Try borderless first, in the game's graphics options:

- **Windowed at the full size of your screen.** The title bar takes space the
  game still draws for, so the toolbar loses the top of its buttons and the
  ends of long names. Borderless looks the same without the title bar and cuts
  none of that. Fullscreen or a smaller window works too.
- **Windows display scaling of 150% or more.** The second line of "Walls &
  Doors" and "Quick Build" does not fit, in fullscreen too. At 125% it does.

## "The server did not answer"

The server is off, or something between you and it blocks UDP.

- Check the address and port with the host. The port is 27150 unless they
  changed it.
- Try another server on [hub.prison.mp](https://hub.prison.mp). If that one
  works, the problem is on the host's side.
- If none works, a firewall or VPN on your PC or network may block UDP.

## I was removed, or lost the server

The panel over the prison says what happened.

- **The server is restarting** or **Lost the connection**: leave the game
  open. It joins again by itself and keeps trying for fifteen minutes.
- Removed or kicked, or the wait ran out: press **Rejoin**. There is no need
  to close the game or press Join on the website again.
- Banned, or the server runs another version: only **Quit game** is offered.
- If a join failed, for example on a wrong password, press Join again. The
  launcher offers to close the open game first.

## The game shows "Mods Updated", or I am back in the game's main menu

Both come from the game's own mod handling, not from the server.

**"Mods Updated"** appears when Steam has updated one of your Workshop mods
while the game runs. Press Accept. On a server, and in the main menu of a
game that PrisonMP started, Accept only closes the box: the server's mods
stay, and your autosave is not touched. The game takes the update the next
time it starts.

**Back in the main menu** with a line in the chat about mods or a language
pack: you changed the game's mods, or picked a language pack from the
Workshop in Options, while you were on a server. The game reloads for
that, and the reload leaves the server. Press Join on the server list to
come back. Change mods and language packs before you join.

## I host, and friends cannot join

Work from the inside out:

1. **The server runs.** Keep the server's window open. If it
   closes or shows an error, the last lines say why. "public listen_host
   requires join_password" means `server.conf` has neither a password nor
   `open_server=1` ([password or open](hosting.md#password-or-open)).
2. **You can join** from the same PC, with **Join my server** in the Start
   menu. With the zip, press Windows+R and enter
   `prisonmp://127.0.0.1:27150`.
3. **Windows Firewall lets it through.** Allow `prisonmp_server.exe` when
   Windows asks. If you once said no, allow it under "Allow an app through
   Windows Firewall".
4. **Someone in your home network can join** with your PC's local address.
   The server's window prints it.
5. **The router forwards the port.** Forward **UDP** 27150, not TCP, to that
   local address. If your PC gets a new local address later, the forward
   points nowhere: give the PC a fixed one in the router.
6. **Friends outside use your public address**, not the local one. Ask one to
   try: many routers do not let you join your own public address from
   inside.

If the router's own internet address differs from the one a "what is my IP"
site shows, your provider shares one address between customers, and a port
forward cannot work. Ask the provider for a public address, or play over a
VPN that puts you all in one network.

A server that friends can reach but that is missing from hub.prison.mp needs
`public_listing=1` in `server.conf` and a restart. With that set, the
server's window shows `event=master-check` once the list has reached it. If
the list has not reached it after a minute, the window says
`event=master-unreachable`: the port is not reachable from the internet.
Check the port forward first. It has to point to the local address your PC
has now. A PC gets a new one when it moves from cable to Wi-Fi or back, and
the router may hand out another after a few days. The line names the
address the PC has right now, so compare it with the one in the router. Then check that Windows
Firewall allows `prisonmp_server.exe`: after an update Windows may ask
again, and closing that question counts as no. Everything else about
running a server is in [hosting.md](hosting.md).

## What does PrisonMP change on my PC?

**In the game folder:** nothing until you join a server. Then PrisonMP replaces
one file, `pops_api.dll`, and keeps the original next to it as
`pops_api_original.dll`. A normal start from Steam still plays stock. The
game's EXE is never modified.

**Outside the game folder:** PrisonMP installs into
`%LOCALAPPDATA%\Programs\PrisonMP` for your Windows user only, without
administrator rights. It registers `prisonmp://` links, adds a PrisonMP folder
to the Start menu and an icon to the desktop, and keeps its data in
`%LOCALAPPDATA%\PrisonMP`.

**Looking for updates:** each time the launcher starts it asks github.com
which PrisonMP release is the newest, and nothing else. When there is a newer
one it offers to install it: it downloads the installer of that release from
GitHub, compares it with the release's checksums and runs it. Say no and it
asks again the next day.

**Your mods:** a server can bring its own. One of yours that would clash is set
aside while you play there and comes back when you leave
([more on mods](mods.md#what-players-see)).

[Uninstalling](#how-do-i-uninstall-it) undoes all of it. Only your player
identity and logs stay, in `%LOCALAPPDATA%\PrisonMP`, and your own server's
settings and saves if you hosted.

PrisonMP is an unofficial community project, not affiliated with or endorsed by
Introversion Software or Paradox Interactive.

## How do I change my name?

Type a new one on [hub.prison.mp](https://hub.prison.mp) and press Join.
PrisonMP asks whether to play as that name and remembers it, also for links
from friends. Without the hub, open **Change my player name** in the Start menu
under PrisonMP, or run `change-name.bat` in the folder of the zip. Leave the
name empty there to go back to your Steam name.

A name has up to 32 letters or numbers in any language, fewer with accents or
in other alphabets. Invisible characters, `"`, `\`, `<` and `>` are not
allowed, and neither is a name that reads like the server or an admin.

- **I am "Player 3"**: your name is not allowed, or there is none. Pick one.
- **I am "Name (2)"**: another player on that server has the same name.
- **The hub has no name field**: it says that names need PrisonMP 0.2.1. If you
  have that or a newer one, press "I have it".
- **I join through `install.bat`**: run it again after you change your name.
- **PrisonMP asks "Play as ...?" and that is not me**: the link came with
  somebody else's name. Choose No and you join under your own.

## How do I uninstall it?

Close the game and uninstall PrisonMP in the Windows settings, under Apps. That
puts the original game files back, removes the `prisonmp://` links and returns
any of your own mods that were set aside for a server. Your logs and player
identity stay in `%LOCALAPPDATA%\PrisonMP` until you delete that folder. If you
hosted, your server's settings and saves stay in
`%LOCALAPPDATA%\Programs\PrisonMP`.

With the zip, close the game, run `uninstall.bat` and delete the folder.

If you no longer have the PrisonMP folder, delete `prisonmp.ini` from the
game folder and let Steam verify the game files.

## Tell us

1. Open **Collect logs for a report** in the Start menu under PrisonMP, soon
   after the problem. With the zip, run `collect-logs.bat` in its folder.
   It puts one zip on your Desktop and sends nothing.
2. [Open a report](https://github.com/msk-one/PrisonMP/issues/new/choose),
   say what happened, and drag the zip in.

For a quick question, ask on [Discord](https://discord.gg/e93jUHJXWt).

The zip holds the logs of your last five game sessions and a short text file:
your PrisonMP version, whether the game build and DLL are the right ones, your
Windows version, and a few server settings if you host. Passwords, keys, IP
addresses, server names, Steam IDs and your Windows user name are taken out.
Reports are public, so have a look inside before you attach it.

If you host, the server's own log is not in the zip, because it has your
players' chat and names. When we need it, copy out the lines around the
problem and remove what is private.
