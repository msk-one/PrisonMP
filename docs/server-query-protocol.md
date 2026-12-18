# Server query and master protocol

The contract between PrisonMP game servers, the launcher and the master server behind `hub.prison.mp`. The master is a separate private service. Anything that speaks this protocol can query a server or list itself. The reference implementation is `shared/src/server_query.cpp`.

## Transport

Plain UDP datagrams on the game server's own listen port (default 27150), next to ENet traffic. The server tells them apart by the magic and version in the first four bytes. All integers are little-endian. Every datagram starts with a 5-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 3 | magic `PMQ` (0x50 0x4D 0x51) |
| 3 | 1 | version, currently 1 |
| 4 | 1 | kind: 1 Query, 2 Reply, 3 Heartbeat, 4 Bye |

Query, Heartbeat and Bye are always exactly 128 bytes, zero-padded after their fields. Receivers drop any of them with a different length or a nonzero padding byte. A Reply is never longer than 128 bytes. So no request can make a server or master send more bytes to a (possibly spoofed) source than it received.

## Query (asker to game server)

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge, random (the launcher never sends 0) |

A server answers queries whether or not it is listed. The launcher queries a server before every join.

## Reply (game server to asker)

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge, copied from the query |
| 9 | 2 | PrisonMP protocol version |
| 11 | 4 | game build id |
| 15 | 1 | players in session |
| 16 | 1 | max players |
| 17 | 1 | flags: 1 join password required, 2 game speed is set by the server |
| 18 | 2 | name length, at most 63 |
| 20 | n | server name, UTF-8 |

Flag 2 means no player's game controls the speed: the server sets it for everyone. Every server sets this flag.

A Reply is exactly 20 bytes plus the name, so at most 83 bytes. The decoder rejects a Reply with a name longer than 63 bytes, with any bytes after the name, or with more players than max players.

Askers accept a Reply only from the address and port they queried, and only with their challenge. Servers answer at most 50 queries per second across all askers (burst 100) and drop the rest. The launcher sends its Query up to three times, one second apart, and refuses to join a server whose protocol version or build id differs from its own or that is full.

## Heartbeat (listed game server to master)

Sent from the game server's listen socket, so the source address and port are the ones players connect to. The first one goes out when the server starts, then one every 30 s. The server resolves the master's host name for the first heartbeat and again every 10 minutes.

| Offset | Size | Field |
|---|---|---|
| 5 | 2 | PrisonMP protocol version |
| 7 | 4 | game build id |
| 11 | 8 | token, random per server run |

## Bye (listed game server to master)

Sent once at shutdown. A Bye is not signed. It carries the 64-bit token from this run's heartbeats, which only the server and whoever can read its heartbeats know.

| Offset | Size | Field |
|---|---|---|
| 5 | 8 | token from this run's heartbeats |

## Master behavior

On a Heartbeat, the master sends a Query to the heartbeat's source address and port. The Query can come from another port than the one heartbeats go to, so the game port has to be reachable from the internet. The master lists the server only after a matching Reply. Each heartbeat refreshes the entry. An entry without a Reply for 90 s is dropped, and a Bye with the right token from the listed address drops it at once.

The master serves the list over HTTPS on `hub.prison.mp`. `/api/servers` returns a JSON object whose `servers` array has these fields for each server:

| Field | Meaning |
|---|---|
| `address`, `host`, `port` | where the server listens, `address` is `HOST:PORT` |
| `name`, `players`, `max_players` | from the Reply |
| `password`, `server_speed` | flags 1 and 2 from the Reply |
| `protocol`, `build` | from the Reply |
| `compatible` | protocol and build are the ones the hub supports |
| `full` | no free slot |
| `joinable` | compatible and not full |
| `join` | the `prisonmp://HOST:PORT` link the launcher handles, null when not joinable |

Server settings: `public_listing=1` turns heartbeats on (default 0), and `master_server=hub.prison.mp:27160` is the default target.
