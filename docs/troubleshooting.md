# Troubleshooting

What first-time players and hosts run into, and what to do. If yours is not
here or the steps do not help, [tell us](#tell-us).

## Windows warns when I start the launcher or a .bat file

The programs are not code signed yet, so SmartScreen may say "Windows
protected your PC". Choose **More info**, then **Run anyway**. Only do that
with a zip from the
[releases page](https://github.com/msk-one/PrisonMP/releases). To check
yours against `SHA256SUMS` from the same release, run this in PowerShell in
the folder with the files. It prints a line for every zip that matches:

```powershell
Get-FileHash PrisonMP-*.zip | ForEach-Object { Select-String $_.Hash SHA256SUMS }
```

## My antivirus blocks or deletes pops_api.dll

PrisonMP runs as a DLL inside the game, and some antivirus programs distrust
that.

1. Check the zip as above.
2. Restore the file from the antivirus's quarantine and allow it, in the
   PrisonMP folder (`proxy\pops_api.dll`) and in the game folder.
3. If the file is gone from the PrisonMP folder, unpack the zip again.
4. Press Join again, or run `install.bat` again.

If the game itself no longer starts, run `uninstall.bat`, or let Steam
verify the game files (Properties, Installed Files).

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

## I press Join and nothing happens

1. Run `PrisonMP Launcher.exe` once, then press Join again. That sets up
   the links. Do it again whenever you move the PrisonMP folder.
2. When the browser asks whether to open PrisonMP, allow it.
3. Close Prison Architect if it is running, and start Steam.
4. Look for a PrisonMP window behind the browser, such as the password
   prompt.

Without the browser: run `install.bat`, choose **j**, enter the address and
password (just press Enter if the server has none), then start the game from Steam. From then on the game joins that
server every time it starts, until you run `uninstall.bat`.

## The game starts but does not join

- Give it a minute. The server's prison, resources and mods load first.
- If you used `install.bat`, check the address and password by running it
  again. A wrong password is the usual cause.
- If the server has no password and your PrisonMP is 0.1.1 or older,
  `install.bat` needs something typed at the password question. Anything
  will do.
- Everyone needs the same PrisonMP release as the server.

## "The server did not answer"

The server is off, or something between you and it blocks UDP.

- Check the address and port with the host. The port is 27150 unless they
  changed it.
- Try another server on [hub.prison.mp](https://hub.prison.mp). If that one
  works, the problem is on the host's side.
- If none works, a firewall or VPN on your PC or network may block UDP.

## I host, and friends cannot join

Work from the inside out:

1. **The server runs.** Keep the `start-server.bat` window open. If it
   closes or shows an error, the last lines say why. "public listen_host
   requires join_password" means `server.conf` has neither a password nor
   `open_server=1` ([password or open](hosting.md#password-or-open)).
2. **You can join** from the same PC. `install.bat` with **h** sets that up.
3. **Windows Firewall lets it through.** Allow `prisonmp_server.exe` when
   Windows asks. If you once said no, allow it under "Allow an app through
   Windows Firewall".
4. **Someone in your home network can join** with your PC's local address.
   `start-server.bat` prints it.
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
`public_listing=1` in `server.conf` and a restart. Everything else about
running a server is in [hosting.md](hosting.md).

## How do I uninstall it?

Close the game and run `uninstall.bat`. It puts the original game files
back, removes the `prisonmp://` links and returns any of your own mods that
were set aside for a server. Then delete the PrisonMP folder. Your logs,
downloaded mods and player identity stay in `%LOCALAPPDATA%\PrisonMP` until
you delete that too.

If you no longer have the PrisonMP folder, delete `prisonmp.ini` from the
game folder and let Steam verify the game files.

## Tell us

1. Run `collect-logs.bat` in your PrisonMP folder, soon after the problem.
   It puts one zip on your Desktop and sends nothing.
2. [Open a report](https://github.com/msk-one/PrisonMP/issues/new/choose),
   say what happened, and drag the zip in.

The zip holds the logs of your last five game sessions and a short text file:
your PrisonMP version, whether the game build and DLL are the right ones, your
Windows version, and a few server settings if you host. Passwords, keys, IP
addresses, server names, Steam IDs and your Windows user name are taken out.
Reports are public, so have a look inside before you attach it.

If you host, the server's own log is not in the zip, because it has your
players' chat and names. When we need it, copy out the lines around the
problem and remove what is private.
