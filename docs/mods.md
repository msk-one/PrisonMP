# Mod support

A server can require game mods. Every player then runs exactly the
server's set for the session: missing files download when they join, and
their own mods come back when they leave. Nobody installs anything by hand.

## For server owners

List mods in `server.conf`, in the order the game should enable them:

```
mod_root=mods
mods=MyTiles,1234567890
```

- A **name** is a folder under `mod_root`. It needs a `manifest.txt` with a
  `Name` line, as any Prison Architect mod has.
- A **number** is a Steam Workshop item id. At start the server looks the
  item up on Steam, downloads it into `mod_root/<id>/` and updates it when
  the item changes. Players then fetch it from Steam's CDN rather than from
  your server. A Workshop folder you placed yourself (without the server's
  fetch stamp) is used as it is.
- `workshop_fetch=0` turns Steam lookups off; `workshop_mirror=DIR` reads
  items from a local folder (`details.json` and the item zips) instead.
- The server checks the set at start: every folder and manifest must exist,
  every `Name` must be unique and free of commas and quotes. Anything wrong
  stops the server with a message.
- Limits: 64 mods, 8192 files, 512 MB per file, 4 GB per set.

## What players see

1. On joining, the game receives the server's mod list with every file's
   size and SHA-256.
2. Files it does not have are downloaded (Workshop items from Steam's CDN,
   the rest from the server) into a shared cache under
   `%LOCALAPPDATA%\PrisonMP`, so the next join and other servers reuse
   them.
3. The game enables exactly the server's set for this run, without touching
   the player's saved mod list. A player's own mod that would clash is set
   aside for the session.
4. When the player leaves the server (loads or starts another prison, or
   quits), their own folders and mod list come back. If the game was
   killed or crashed first, they come back the next time the game starts
   with PrisonMP installed, or when PrisonMP is uninstalled
   (in the Windows settings, with `uninstall.bat` or with the launcher's
   `--uninstall`).

If a player's game is already running with a different set, the game
reloads its data with the server's set before the world loads; when that is
not possible it asks for a restart and the join is refused with a clear
reason.

## For modders

Nothing changes in how mods are made. A mod is a folder with
`manifest.txt` and the usual `data`, `scripts` and graphics, and the
game applies it as in single player. Things to keep in mind:

- Players get your files byte for byte, so the version the server has is
  the version everyone runs.
- The game matches mods by their manifest `Name`, so keep it stable and
  unique.
- Scripted objects run on the simulating game; their effects reach other
  players through the game's normal sync.
- For server-side rules, panels, commands and game modes, write a PrisonMP
  resource instead ([resource-guide.md](resource-guide.md)); a server can
  run both.
