# PrisonMP wire protocol

Games and the server talk over ENet (reliable and unreliable UDP) on the
server's port, 27150 by default. The definitions live in
`shared/include/prisonmp/protocol.h` and `shared/src/protocol.cpp`; this
page is the map.

## Encoding

- Every message starts with one byte, its `MessageType`, followed by its
  fields in a fixed order.
- Integers are little-endian. Strings are a 16-bit length and the bytes.
  Every field has a bound; anything over it, trailing bytes, or a second
  encoding of the same value is rejected (one canonical encoding per
  message, which the fuzz tests check).
- A packet is at most 64 KiB. Larger data (worlds, mod files, resources)
  travels in chunks.

## Channels

| Channel | Carries |
|---|---|
| 0 Control | handshake, sessions, presence, chat, resources, script events, state bags |
| 1 Gameplay | stock game messages (the game's own RPCs) in order |
| 2 Bulk | world snapshots, checkpoints, mod files |

## Messages

| Id | Message | Direction | Purpose |
|---:|---|---|---|
| 1 | Hello | game to server | protocol version, game build, game SHA-256, name |
| 2 | HelloAccepted | server to game | client id, server time, server name, server id |
| 3, 4 | Heartbeat, HeartbeatAck | both | liveness and round-trip time |
| 5 | CustomEvent | both | small named events |
| 6 | Disconnect | both | a reason code and text |
| 7 | StockEvent | both | one stock game RPC with its source and targets |
| 8 | StockHello | game to server | reserved; the server refuses it with Malformed |
| 9 | SessionRequest | game to server | role, join password, a host key the server ignores, identity proof, SteamID, reconnect token |
| 10, 11, 12 | SessionAccepted, SessionEnded, SessionReady | both | the actor (1-8), session end with a reason, ready after the world loads |
| 13, 18 | SnapshotControl, SnapshotData | both | world snapshot pacing and data |
| 14, 15, 16 | ResourceManifest, ResourceChunk, ResourceReady | server to game, then game to server | resource delivery and verification |
| 17 | ResourceEvent | both | resource events and server speed control |
| 19, 20 | SyncProbe, SyncReport | both | desync checks |
| 21 | Presence | server to game | who is connected and ready |
| 22 | Chat | both | chat lines |
| 23 | RoleChanged | server to game | a player becomes the simulator |
| 24, 25 | CheckpointUpload, CheckpointUploadAck | game to server, server to game | the simulator's final save at map close |
| 26 | ScriptEvent | both | resource events with table payloads |
| 27 | StateBagChange | both | state bag updates |
| 28-31 | ModManifestChunk, ModFileRequest, ModFileChunk, ModsInstalled | both | mod sync |

## Disconnect reasons

`ProtocolMismatch` 1, `BuildMismatch` 2, `Malformed` 3, `TooLarge` 4,
`Timeout` 5, `ServerShutdown` 6, `RateLimited` 7, `InvalidSession` 8,
`ServerFull` 9, `HostConflict` 10, `HostUnavailable` 11,
`SnapshotMismatch` 12, `ResourceMismatch` 13, `PermissionDenied` 14,
`Aborted` 15, `AuthFailed` 16, `SimulatorChanged` 17, `ModMismatch` 18,
`Kicked` 19, `Banned` 20. Kicks and bans carry the reason text, which
the game shows.

A SessionEnded for a player's own session with `SimulatorChanged` asks the
game to join again on the same transport: SessionRequest with no token,
resources, AuthoriseConnection, a fresh load. The server sends it to
everyone when the simulator leaves, to everyone again when the player
holding actor 1 fails its load or does not ask for the world within 20 s,
and to a single player whose load failed. After three failed loads in a row
on one connection the server refuses that game with `Aborted`.

A game that had the world loaded treats `Timeout`, `ServerShutdown`,
`InvalidSession` (a refused reclaim) and `ServerFull` as temporary: it
reconnects when it has to and sends a fresh SessionRequest, with delays of
1, 2, 4, 8 and then 15 s between attempts, for five minutes. Every other
reason, and any failure of a first join, ends the session at once.

SessionEnded notices about other players' sessions are information only.
A game sends SessionEnded for its own session when the player loads or
starts another prison. Its connection stays, without a session.
Stock events a game sends between SessionAccepted and the start of its
snapshot, other than its AuthoriseConnection, are dropped by a server that
runs its own world: they come from the world the game is about to replace.

## Versioning

`kProtocolVersion` (currently 13) must match exactly, as must the game
build. Any change to a message, its bounds or its meaning bumps the version
and updates the tests that pin it.

## Stock game messages

The game's own RPCs (144 ids, listed in [rpc-catalog.md](rpc-catalog.md))
travel inside StockEvent. The server checks each one against the catalog's
size bounds and role rules, applies rate limits and forwards it to its
targets. `tools/gen_rpc_policy.py` turns the catalog into
`shared/src/stock_rpc_table.inc`.

## Server list

Queries, heartbeats to the list server and its behavior are described in
[server-query-protocol.md](server-query-protocol.md). They share the game
port as connectionless datagrams outside ENet: requests are always 128
bytes and a reply is never longer.
