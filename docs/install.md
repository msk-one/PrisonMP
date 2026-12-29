# Install, join and host

How to install PrisonMP, join a server, host one and take it off your PC again. The files are on the [latest release](https://github.com/msk-one/PrisonMP/releases/latest); `X.Y.Z` below is its number. What PrisonMP is: [prison.mp](https://prison.mp).

## What you need

- Prison Architect on Steam, build 10630057. The launcher checks it and tells you when it does not match.
- 64-bit Windows.
- A PrisonMP release that plays together with the server's. The launcher says so when it does not, and the server tells you where to get the right one.

## Downloads

| File | What it is |
|---|---|
| `PrisonMP-Setup-vX.Y.Z.exe` | **Start here.** The installer, with everything to play, HTML pages included. Hosting is a choice in it |
| `PrisonMP-vX.Y.Z-windows-x64.zip` | The same without an installer, for server owners and anyone who prefers a zip: launcher, server, sample resources, docs |
| `PrisonMP-vX.Y.Z-windows-x64-nui.zip` | Only with the zip, and only to play on servers that show HTML pages. Unpack it so its `prisonmp_nui` folder sits next to `PrisonMP Launcher.exe`, then run the launcher again |
| `SHA256SUMS` | Checksums of the three files |

**The binaries are not code signed, so Windows may warn you.** If SmartScreen says "Windows protected your PC", choose More info, then Run anyway. An antivirus may also object, because PrisonMP runs as a DLL inside the game. To check your download, run this in PowerShell in the folder with the files. It prints a line for every file that matches:

```powershell
Get-FileHash PrisonMP-* | ForEach-Object { Select-String $_.Hash SHA256SUMS }
```

## Join a server

1. Run `PrisonMP-Setup-vX.Y.Z.exe`. It needs no administrator rights.
2. Open [hub.prison.mp](https://hub.prison.mp), pick a server and press Join.
3. PrisonMP asks for the password if there is one, sets up the game and starts it straight into the prison.

Joining a friend who is not on the list: press Windows+R and enter `prisonmp://` and the address, for example `prisonmp://203.0.113.7:27150`.

With the zip: unpack it somewhere it can stay and run `PrisonMP Launcher.exe` once instead of step 1.

Going from the zip to the installer? Run `uninstall.bat` in the old folder first. Your player identity stays.

## Host a server

1. Choose **Play and host a server** in the installer, then open **Set up and start my server** in the Start menu. With the zip, run `start-server.bat`. It asks whether players need a password, and prints it.
2. Forward UDP port 27150 on your router to that PC.
3. To show up on hub.prison.mp, set `public_listing=1` in `server.conf` (**My server's folder** in the Start menu) and restart the server.

The [hosting guide](hosting.md) covers worlds, checkpoints, mods and every setting.

## What it changes, and how to uninstall

The installer changes nothing in the game folder. When you join a server, PrisonMP replaces one file there, `pops_api.dll`, and keeps the original next to it as `pops_api_original.dll`. A normal start from Steam still plays stock. The game's EXE is never modified. Outside the game folder it installs into `%LOCALAPPDATA%\Programs\PrisonMP`, registers `prisonmp://` links for your Windows user and keeps its data in `%LOCALAPPDATA%\PrisonMP`.

To uninstall, close the game and uninstall PrisonMP in the Windows settings, under Apps. It puts the original `pops_api.dll` back, removes the links, and returns any of your own mods that were set aside for a server. Your player identity and logs stay in `%LOCALAPPDATA%\PrisonMP`; delete that folder if you want them gone too. If you hosted, your server's settings and saves stay in `%LOCALAPPDATA%\Programs\PrisonMP`.

With the zip, `uninstall.bat` does the same, and downloaded mods stay in `%LOCALAPPDATA%\PrisonMP` too. `install.bat`, which only the zip has, also writes `prisonmp.ini` into the game folder, and from then on the game joins that server every time it starts.

## Known limits

- One game build. When Steam updates the game, PrisonMP stays off and the game plays stock until a PrisonMP release supports the new build.
- Windows only. The server builds on Linux from source, but there is no Linux download.
- 8 players per server at most.
- The prison is simulated by one player's game, so a slow PC or connection there slows it down for everyone. When that player leaves, the others rejoin on their own from the last checkpoint, by default at most 5 minutes old.
- Hosting needs a UDP port reachable from outside. There is no relay.
- Traffic is not encrypted, like the stock game's. The [security model](security.md) says what a public server is protected against and what it is not: one address cannot block it, a flood from many addresses still can.
- Full rooms of 8 are tested on one PC, not yet over the internet.
- The official servers are in the United States. From Europe, a number changed by a player whose game does not run the prison (the intake, a slider) can show the old value once more before it settles.
- `/cleanup buildings` leaves the room zones. One drag with Rooms, Remove Room clears them.
- A server asks for DLC by its owner's word in `required_dlc`. PrisonMP does not look into a prison for DLC content, and it takes each game's word for the DLC it has.
- A foundation without an entrance stays a frame after `/build`, as it does for workmen: the game wants a door first.
- The launcher's update runs the new installer, which is not code signed either: Windows may warn you once more.
- Knives, batons and other things a prisoner carries are not objects the game can spawn, so `/spawn` cannot make them.

## Something broke

Open **Collect logs for a report** in the Start menu under PrisonMP and [tell us](https://github.com/msk-one/PrisonMP/issues/new/choose). [Troubleshooting](troubleshooting.md) has the usual causes. For a quick question, ask on [Discord](https://discord.gg/e93jUHJXWt).

PrisonMP is an unofficial community project, not affiliated with or endorsed by Introversion Software or Paradox Interactive. You need your own copy of the game.
