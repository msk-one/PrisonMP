# Server query and master protocol

The contract between PrisonMP game servers, the launcher and the master server behind `hub.prison.mp`. The master is a separate private service. Anything that speaks this protocol can query a server or list itself. The reference implementation is `shared/src/server_query.cpp`.

## Transport

Plain UDP datagrams on the game server's own listen port (default 27150), next to ENet traffic. The server tells them apart by the first three bytes. All integers are little-endian. Every datagram starts with a 5-byte header:

| Offset | Size | Field |
|---|---|---|
| 0 | 3 | magic `PMQ` (0x50 0x4D 0x51) |
| 3 | 1 | version, currently 1 |
| 4 | 1 | kind: 1 Query, 2 Reply, 3 Heartbeat, 4 Bye |

Query, Heartbeat and Bye are always exactly 128 bytes, zero-padded after their fields. Receivers drop any of them with a different length or a nonzero padding byte. A Reply is never longer than 128 bytes. So no request can make a server or master send more bytes to a (possibly spoofed) source than it received.

## Query (asker to game server)

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge (nonzero, random) |

## Reply (game server to asker)

| Offset | Size | Field |
|---|---|---|
| 5 | 4 | challenge, copied from the query |
| 9 | 2 | PrisonMP protocol version |
| 11 | 4 | game build id |
| 15 | 1 | players in session |
| 16 | 1 | max players |
| 17 | 1 | flags: 1 join password required, 2 only the host controls speed |
| 18 | 2 | name length, at most 63 |
| 20 | n | server name, UTF-8 |

Askers accept a Reply only from the address and port they queried, and only with their challenge. Servers answer at most 50 queries per second (burst 100).

## Heartbeat (listed game server to master)

Sent every 30 s from the game server's listen socket, so the source address and port are the ones players connect to.

| Offset | Size | Field |
|---|---|---|
| 5 | 2 | PrisonMP protocol version |
| 7 | 4 | game build id |
| 11 | 8 | token, random per server run |

## Bye (listed game server to master)

Sent once at shutdown.

| Offset | Size | Field |
|---|---|---|
| 5 | 8 | token from this run's heartbeats |

## Master behavior

On a Heartbeat, the master sends a Query to the heartbeat's source address and port. It lists the server only after a matching Reply. Each heartbeat refreshes the entry. An entry without a Reply for 90 s is dropped, and a Bye with the right token drops it at once. The master serves the list over HTTPS on `hub.prison.mp`, where `/api/servers` returns the address, name, players, max players, password and host-speed flags, protocol, build and a compatibility flag for each server. Join links on the hub are `prisonmp://HOST:PORT`, handled by the launcher.

Server settings: `public_listing=1` turns heartbeats on (default 0), and `master_server=hub.prison.mp:27160` is the default target.
