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
loopback it refuses to start without `stock_rpc_policy=enforce` and either a
join password or `open_server=1` ([open servers](#open-servers)), and it
takes no game as the host.

## Controls in place

| Area | Control |
|---|---|
| Malformed or oversized packets | 64 KiB packet cap, per-type channel checks, nothing accepted before Hello, server-only messages refused from clients, one canonical encoding per message checked by seeded fuzzing. |
| Connecting | Per address: at most 16 connections without a session, 120 connection attempts a minute and 8 joins a minute (40 at once). A connection without a session is dropped after 120 s, an unfinished handshake after about 5 s. Players in a session never count, and the rejoins a handover asks for are free. Defaults, see [hosting.md](hosting.md#connection-limits). |
| Joining | The join password never goes over the network: a game answers a random challenge, new for every connection, with a keyed hash ([protocol.md](protocol.md#join-password)). Compared in constant time and never logged. Bans checked before any resource is sent, `ip:` bans as soon as a connection is made. |
| Identity | `license:` ids from a per-PC key the game proves without sending, different on every server. `steam:` ids are claimed, so never grant rights to them. |
| Game messages | Every message is checked against size bounds and role rules (what a non-simulating game may send), enforced by default. A message that breaks them is dropped or ends the connection ([below](#game-messages-the-server-refuses)). |
| Floods | Token buckets per player for game messages (simulator 2000/s and 2 MiB/s, with ten seconds of it saved up, others 300/s and 256 KiB/s), chat and script events; queued data capped. |
| Reconnects | 64-bit random reconnect tokens bound to the player's role, valid only for 30 s after a drop, never logged. |
| Resources | Lua sandbox (no io, os, debug or module loading), instruction limit per invocation, memory cap, bounded sends. Clients may only read the game's world; world changes go through the server. |
| HTML pages | Rendered in a separate process from files the joined server delivered; popups blocked. |
| Logs | Control characters escaped, so names cannot forge log lines. No secrets, tokens or player addresses (`ip:` hashes only). |
| Admin panel | Token required on every request (constant-time check), loopback Host header pinned, strict CSP and no framing. Plain HTTP: keep it on 127.0.0.1. |
| Console | Local stdin only, bounded line length. |

## Game messages the server refuses

The game has 141 messages of its own. A player whose game does not simulate
may send the 113 that the game sends without simulating: the buttons, tools,
reports and views, and the sounds. [rpc-catalog.md](rpc-catalog.md) lists who
sends what. The rest depends on what the message could do:

| The message | The server |
|---|---|
| A world update from a player who does not simulate (22 messages: objects, rooms, cables, pipes, trees, markers, speech, transactions, lightning, fog of war, finished land purchases and objectives) | drops it, and the player stays. Let through, it would change the prison in the other games but not in the simulating one |
| The simulating game's side of a join from anyone else (6 messages: the four of the save transfer, `KickPlayer` and `IncorrectPassword`) | disconnects. These could hand a joining player a forged world or throw players out |
| An id the game does not have, a message larger than its type allows, one sent in another player's name or to a player number that cannot exist | disconnects. An unmodified game does not send these |
| More messages than the rate limit allows, dropped ones included | disconnects |
| One for a player who has just left | drops it |

Each refusal is one line in the server log, with the message, its size and
what was done:

```
event=stock-rpc-refused transport=5 actor=2 role=client rpc=13 name=ObjectAdded size=8 limit=24 verdict=unexpected-role action=dropped
```

Before a disconnect the player reads the reason in the chat area. A message
too damaged to read has no name to log: that one is only an `event=reject`
line.

## Open servers

`open_server=1` lets anyone who finds the server join without a password. A
forgotten or blank password never does that: the server then refuses to
start.

What you give up:

- **Who plays.** Anyone can take one of the 8 places, build, sell and
  demolish, spend the prison's money, and chat. The game gives every player
  the same tools, and there is no read-only visitor.
- **Whose game simulates.** The first one into an empty server runs the
  prison for everyone, and its world becomes the next checkpoint. With a
  password that is a friend; here it can be a stranger with a modified game.
- **Who downloads from you.** The server sends its resources, mod files and
  world to anyone who asks.

What still protects you:

- The connection limits, the rate limits and the message rules are the same as
  with a password. One address cannot block the server. Many together can.
- Kicks and bans. A ban takes a player's `license:` id and address at once.
  Someone set on coming back can get a new id and a new address.
- Admin rights go to `license:` ids you name, never to whoever joins. The admin
  panel has its own token.
- Checkpoints: the last one and the one before (`.prev`). A wrecked prison is
  in both after two checkpoints (10 minutes by default), so they do not
  replace a backup. Copy the world somewhere else now and then, for example with
  `world save PATH`, and stop the server before you put an old one back.

For friends only, use a password. For everyone, start with a prison you can
afford to lose, and look in from time to time.

## Trust assumptions

- **Players trust the server.** Joining a server means running its client
  resources (inside the sandbox) and its HTML pages, and receiving the
  game messages it forwards.
- **Everyone trusts the simulating game's world.** Its game builds the save
  others load, as in stock multiplayer. A modified game could send a
  crafted world.
- **Traffic is not encrypted**, as in the stock game. Someone who can read
  the traffic between a player and the server sees the game and the chat, and
  could copy that player's identity proof for that server. The join password
  is not in it, but a recorded join lets them try passwords on their own PC as
  fast as it can, so a short or common one can be found. The passwords
  `start-server.bat` makes up are long enough. Use a VPN when that
  matters.
- **Crash dumps** the game writes can contain proxy memory, including a
  reconnect token (useful for 30 s) and the server address. Do not post
  them publicly.

## Known gaps

One address can no longer use up the connection slots, sit on a connection
without a session, or make the server send its resources, mod files and
world over and over (see Connecting above). What is left:

- **Many addresses at once.** The limits are per address. The server has
  256 connection slots and one address gets at most 32 of them (the default
  16, eight sessions and eight being refused), so eight addresses working
  together, or a stream of connection requests with forged addresses, can
  still fill them and keep new players out until it stops. Players in the
  room stay. Block such a flood in front of the server.
- **Idle players.** Someone who has the join password, or anyone on an open
  server, can take a player slot and never load the world. The first player into an empty world is
  handed over after 20 s; the others stay until you kick them.
- **Slow downloads.** The session deadline waits while mod files and
  resources are moving, so a client that takes them very slowly keeps its connection. It
  still counts toward its address's 16.
- **Query floods.** The server answers 50 info queries a second for
  everyone together. One sender can use that up, and the launcher then says
  the server did not answer. Players in it play on, and it stays on the
  server list, whose check does not count.
- **Raw floods.** Someone who sends enough packets fills the server's line or
  that of the server list, whatever the packets say. While the list gets more
  than 1000 heartbeats a second from unknown addresses, a new server may wait
  minutes for its turn. Servers that are already listed stay, as long as the
  line holds.
- **Payload contents.** Game messages within their size and role bounds
  still reach the game's own parsers unvalidated.
