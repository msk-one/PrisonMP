# Server query and master protocol

The contract between PrisonMP game servers, the launcher and the master server behind `hub.prison.mp`. The master is a separate private service. Anything that speaks this protocol can query a server or list itself. The reference implementation is `shared/src/server_query.cpp`.

## Transport

Plain UDP datagrams on the game server's own listen port (default 27150), next to ENet traffic. The server tells them apart by the magic and version in the first four bytes. All integers are little-endian. Every datagram starts with a 5-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 3 | magic `PMQ` (0x50 0x4D 0x51) |
| 3 | 1 | version, currently 1 |
| 4 | 1 | kind: 1 Query, 2 Reply, 3 Heartbeat, 4 Bye, 5 StatusQuery, 6 Status |

Query, StatusQuery, Heartbeat and Bye are always exactly 128 bytes, zero-padded after their fields. Receivers drop any of them with a different length or a nonzero padding byte, and any kind they do not know. A Reply or Status is never longer than 128 bytes. So no request can make a server or master send more bytes to a (possibly spoofed) source than it received.

These formats do not depend on PrisonMP's protocol version, so every launcher can ask every server.

## StatusQuery (asker to game server)

| Offset | Size | Field |
|---|---|---|
| 5 | 8 | challenge, random |
| 13 | 8 | token: 0, or for the master the token from the server's heartbeat |

With token 0 a server answers whether or not it is listed. The launcher queries a server that way before every join. With any other token it answers only if that is its own token of this run and `public_listing=1`.

## Status (game server to asker)

| Offset | Size | Field |
|---|---|---|
| 5 | 8 | challenge, copied from the query |
| 13 | 8 | token, copied from the query |
| 21 | 2 | PrisonMP protocol version |
| 23 | 4 | game build id |
| 27 | 1 | players in session |
| 28 | 1 | max players |
| 29 | 1 | flags: 1 join password required, 2 game speed is set by the server |
| 30 | 2 | name length, at most 63 |
| 32 | n | server name, UTF-8 |
| 32 + n | 2 | release length, 1 to 23 |
| 34 + n | r | PrisonMP release, such as `0.2.0`: letters, digits, dots, dashes and plus signs |
| 34 + n + r | 2 | from 0.3.1: the DLC a player needs (`required_dlc`), one bit each as in a [Hello](protocol.md#growing-without-a-bump), with bit 15 always set |

Later releases may add fields at the end. Askers skip what they do not know. A Status that ends after the release, from 0.3.0 or older, says nothing about DLC.

Flag 2 means no player's game controls the speed: the server sets it for everyone. Every server sets this flag.

Askers accept a Status only from the address and port they queried, only with their challenge, and never one with more players than max players. Servers answer at most 50 queries per second across all askers (burst 100) and drop the rest. A query with the server's own token does not count, so a flood of queries cannot push a server off the list.

## Query and Reply, the first format

Servers up to 0.1.2 know only these two, and so do launchers up to 0.1.2. They never change. A server answers both formats.

Query:

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge, random (the launcher never sends 0) |

Reply:

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge, copied from the query |
| 9 | 2 | PrisonMP protocol version |
| 11 | 4 | game build id |
| 15 | 1 | players in session |
| 16 | 1 | max players |
| 17 | 1 | flags, as in a Status |
| 18 | 2 | name length, at most 63 |
| 20 | n | server name, UTF-8 |

A Reply ends after the name. Its decoder rejects anything longer, which is why the release needed a second format.

The launcher makes up to three attempts, one second apart. Each sends a StatusQuery, and half a second later a Query if nothing came back. It refuses to join a server whose protocol version or build id differs from its own, names both releases and the download page, and refuses a full server too.

## Heartbeat (listed game server to master)

Sent from the game server's listen socket, so the source address and port are the ones players connect to. The first one goes out when the server starts, then one every 30 s. The server resolves the master's host name for the first heartbeat and again every 10 minutes.

| Offset | Size | Field |
|---|---|---|
| 5 | 2 | PrisonMP protocol version |
| 7 | 4 | game build id |
| 11 | 8 | token, random per server run |

## Bye (listed game server to master)

Sent once at shutdown. It carries the token of this run, which only the server, the master and whoever can read the traffic between them know.

| Offset | Size | Field |
|---|---|---|
| 5 | 8 | token from this run's heartbeats |

## Master behavior

On a Heartbeat, the master sends a StatusQuery with the heartbeat's token to the heartbeat's source address and port. It can come from another port than the one heartbeats go to, so the game port has to be reachable from the internet. The server logs `event=master-check` when the first one of a run arrived.

- **Somebody else's heartbeat does nothing.** A heartbeat with a forged source address brings a token the server does not have, so the server does not answer.
- **The master remembers nothing about an address until its server answered.** The challenge is a keyed hash of the address, the token and the time, so an answer proves itself and forged heartbeats fill no table.
- **The master lists the server only after a matching Status**, with the token that Status carries. Each one refreshes the entry. An entry without one for 90 s is dropped, and a Bye with that token from the listed address drops it at once.

Servers of protocol 13 and older cannot do this. For a heartbeat that names such a protocol the master sends a Query and accepts only a Reply that names one too. Their Byes are ignored, because nothing proves that the token is theirs, so they leave the list 90 s after they stop.

The master serves the list over HTTPS on `hub.prison.mp`. `/api/servers` returns a JSON object whose `servers` array has these fields for each server:

| Field | Meaning |
|---|---|
| `address`, `host`, `port` | where the server listens, `address` is `HOST:PORT` |
| `name`, `players`, `max_players` | from the reply |
| `password`, `server_speed` | flags 1 and 2 from the reply |
| `protocol`, `build` | from the reply |
| `release` | the server's PrisonMP release, null when it does not say (0.1.2 and older) |
| `required_dlc` | the names of the DLC a player needs, as in `server.conf`: an empty array for none, null when the server does not say (0.3.0 and older) |
| `compatible` | protocol and build are the ones the hub supports |
| `full` | no free slot |
| `joinable` | compatible and not full |
| `join` | the `prisonmp://HOST:PORT` link the launcher handles, null when not joinable |

Server settings: `public_listing=1` turns heartbeats on (default 0), and `master_server=hub.prison.mp:27160` is the default target.
