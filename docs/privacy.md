# Privacy

PrisonMP has no accounts, telemetry, ads or update check. This program will not
transfer any information to other networked systems unless specifically
requested by the user or the person installing or operating it. This page lists
what happens when you do ask.

## When you join a server

The server you chose receives:

- your Steam name and SteamID, which the launcher reads from Steam's login file
  on your PC
- an identifier proven with a random key kept on your PC, different on every
  server
- your IP address, as with any connection
- the server's password, if you type one
- what you do in the game and write in chat
- the prison itself, while your game is the one that simulates it

Other players see your name, your chat and what you build. The server's owner
runs the server and its resources, and decides what is kept and for how long.
The server's log holds names, identifiers and a keyed hash of each address
rather than the address ([who is who](server-admin.md#who-is-who)). Traffic is
not encrypted.

A server can show HTML pages in your game. They run in a built-in Chromium and,
like any web page, can load content from other web addresses, which then see
your IP address.

A server can require game mods. Your game downloads them from that server, or
from Steam for Workshop items.

## When you host a server

A server is listed on [hub.prison.mp](https://hub.prison.mp) only if you set
`public_listing=1`, which is off by default. It then sends the list its name,
port, player count, version and whether it asks for a password, and the list
shows these with the server's address. If you name Workshop items in `mods`,
the server asks Steam for them.

The server list page uses no cookies and no analytics.

## What stays on your PC

Your identity key, logs and downloaded mods are in
`%LOCALAPPDATA%\PrisonMP`. **Collect logs for a report** puts a zip on your
Desktop and sends nothing: you decide whether to attach it to a report.

## Other services

Steam, GitHub and Prison Architect itself have their own privacy policies, which
still apply.
