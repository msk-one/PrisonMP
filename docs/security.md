# Security model

This covers a PrisonMP server on a public address, the proxy in each
player's game and the resources a server runs. Report vulnerabilities
privately as described in [SECURITY.md](../SECURITY.md).

## Trust boundaries

1. The internet to the server's UDP port.
2. Players to other players, through the server (game messages, chat,
   script events).
3. The simulating game to everyone else (its live world).
4. The server to players (resource code, HTML pages, server messages).
5. Resource code to the server and games (the Lua sandbox).
6. Operators to the server (console and web panel).
7. Logs and crash dumps to whoever they are shared with.

The server listens on `127.0.0.1` unless configured otherwise. Off
loopback it refuses to start without a join password, a host key and
`stock_rpc_policy=enforce`.

## Controls in place

| Area | Control |
|---|---|
| Malformed or oversized packets | 64 KiB packet cap, per-type channel checks, nothing accepted before Hello, server-only messages refused from clients, one canonical encoding per message checked by seeded fuzzing. |
| Joining | Join password and host key compared in constant time and never logged. Bans checked before any resource is sent. |
| Identity | `license:` ids from a per-PC key the game proves without sending, different on every server. `steam:` ids are claimed, so never grant rights to them. |
| Game messages | Unregistered message ids are rejected. Per-message size bounds and role rules (what a non-simulating game may send) are enforced by default. |
| Floods | Token buckets per player for game messages (simulator 1000/s and 2 MiB/s, others 300/s and 256 KiB/s), chat and script events; queued data capped. |
| Reconnects | 64-bit random reconnect tokens bound to the player's role, valid only for 30 s after a drop, never logged. |
| Resources | Lua sandbox (no io, os, debug or module loading), instruction limit per invocation, memory cap, bounded sends. Clients may only read the game's world; world changes go through the server. |
| HTML pages | Rendered in a separate process from files the joined server delivered; popups blocked. |
| Logs | Control characters escaped, so names cannot forge log lines. No secrets, tokens or player addresses (`ip:` hashes only). |
| Admin panel | Token required on every request (constant-time check), loopback Host header pinned, strict CSP and no framing. Plain HTTP: keep it on 127.0.0.1. |
| Console | Local stdin only, bounded line length. |

## Trust assumptions

- **Players trust the server.** Joining a server means running its client
  resources (inside the sandbox) and its HTML pages, and receiving the
  game messages it forwards.
- **Everyone trusts the simulating game's world.** Its game builds the save
  others load, as in stock multiplayer. A modified game could send a
  crafted world.
- **Traffic is not encrypted**, as in the stock game. Someone who can read
  the traffic between a player and the server could copy that player's
  proof for that server or read the join password. Use a VPN when that
  matters.
- **Crash dumps** the game writes can contain proxy memory, including a
  reconnect token (useful for 30 s) and the server address. Do not post
  them publicly.

## Known gaps

These matter for servers listed publicly and are the next security work:

- **Slot squatting.** A peer that says hello but never asks for a session
  holds one of 16 connection slots. A per-address peer cap and a deadline
  for sessionless peers will close it.
- **Connection floods.** There is no per-address rate limit on connection
  attempts yet.
- **Download amplification.** Each session request receives the resource
  manifest and chunks; repeated connect and request cycles are limited only
  by slots. A per-address session-request rate will close it.
- **Payload contents.** Game messages within their size and role bounds
  still reach the game's own parsers unvalidated.
