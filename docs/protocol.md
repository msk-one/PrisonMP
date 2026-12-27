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
- Hello, HelloAccepted and SessionRequest may end in fields a newer release
  added. A reader skips up to 1024 bytes of them
  ([Growing without a bump](#growing-without-a-bump)).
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
| 1 | Hello | game to server | protocol version, game build, PrisonMP release, the launcher's release, installer or zip, Windows or Wine, game SHA-256, name |
| 2 | HelloAccepted | server to game | protocol version, game build, PrisonMP release, client id, server time, server name, server id, join challenge |
| 3, 4 | Heartbeat, HeartbeatAck | both | liveness and round-trip time |
| 5 | CustomEvent | both | small named events |
| 6 | Disconnect | both | a reason code and text |
| 7 | StockEvent | both | one stock game RPC with its source and targets |
| 9 | SessionRequest | game to server | role, answer to the join challenge, identity proof, SteamID, reconnect token |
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
| 32 | SpeedStatus | server to game | the room's speed (0 paused, 1, 2 or 3) and whether this player may change it, for games with that feature |

Id 8 was a message until protocol 13 and is not used again.

A game asks to join as a client. The host role is left for servers that
listen on loopback and have no world of their own, which the test suites use:
there the first test client brings the world. A server with a world, and every
public one, refuses it.

## Join password

The password itself is never sent. HelloAccepted carries 32 random bytes, new
for every connection, and SessionRequest answers with HMAC-SHA256, keyed with
the password, over `prisonmp-join-v1` with a closing zero byte, the server id
and those bytes. Without a password the answer is all zeros. The server
computes the same and compares in constant time. An open server does not look
at it. A recorded answer is useless on any other connection, but it lets
someone try passwords on their own PC, so a short or common one can still be
guessed.

## Disconnect reasons

`ProtocolMismatch` 1, `BuildMismatch` 2, `Malformed` 3, `TooLarge` 4,
`Timeout` 5, `ServerShutdown` 6, `RateLimited` 7, `InvalidSession` 8,
`ServerFull` 9, `HostConflict` 10, `HostUnavailable` 11,
`SnapshotMismatch` 12, `ResourceMismatch` 13, `PermissionDenied` 14,
`Aborted` 15, `AuthFailed` 16, `SimulatorChanged` 17, `ModMismatch` 18,
`Kicked` 19, `Banned` 20, `MissingDlc` 21. Kicks and bans carry the reason
text, which the game shows. `MissingDlc` answers a Hello on a server with
`required_dlc` and names the DLC the game lacks; only a game whose Hello
reports its DLC gets it, an older one gets the same words with
`BuildMismatch`, which it shows.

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

`kProtocolVersion` (currently 14) must match exactly, as must the game
build. PrisonMP releases with the same protocol and build play together.

These parts are the same in every protocol version, so two sides of any
versions can tell each other what is wrong:

- The start of Hello: type 1, a 32-bit magic, the protocol version (16 bits),
  the game build (32 bits) and, from protocol 14 on, the release as a string.
- Disconnect: type 6, a 16-bit client id, a 16-bit reason and the text.
- The server query formats ([server-query-protocol.md](server-query-protocol.md)).

A server that gets a Hello of another version answers with Disconnect,
`ProtocolMismatch` or `BuildMismatch`. The text names both releases and
where to get the new one, and the game shows it and stops trying. Games
up to 0.1.2 try again without showing it, so the server also sends them the
text as a chat line, and a mod list with a wrong hash, which ends their wait
for the server's mods at the start. Servers up to 0.1.2 cannot read a newer Hello and
answer `Malformed`; a game takes that, before its Hello was accepted, as an
older server.

### Growing without a bump

Messages that may grow: Hello, HelloAccepted, SessionRequest.

May be added in a release without changing `kProtocolVersion`:

- Fields at the end of those three. An older reader skips them, a newer one
  has to work without them.
- Values of the package and platform fields in Hello. An older server reads
  them as unknown.
- An optional feature that both sides have said they know, as a new bit in the
  feature bits. A game may use the feature, new message types included, only
  when the server's HelloAccepted has its bit, and a server only when the
  game's Hello has it.
- Fields at the end of a Status, the reply to a server query.

The feature bits are 32 bits at the end of Hello and HelloAccepted. 0.2.0
sends none, which reads as no features, and later fields come after them.

From 0.3.1 a Hello ends in 16 bits after its feature bits: the DLC the game
has, as Steam named them installed. Bit 15 says the game knows; without it
the game could not ask Steam and the other bits are 0. Each other bit is the
game's own number of that content: 1 Psych Ward, 4 Cleared For Transfer,
5 Island Bound, 7 Going Green, 8 Second Chances, 9 Perfect Storm, 10 Gangs,
11 Free For Life, 12 Undead, 13 Future Tech Pack, 14 Jungle Pack. A server
with `required_dlc` refuses a Hello that lacks one of its bits, and one that
ends before the field. A game seldom knows this early, because its Hello
goes out before Steam answers it: then it sends bit 15 clear, and the same
16 bits at the end of its SessionRequest, where the server decides. It is a
claim, not a proof.

| Bit | Feature |
|---:|---|
| 0 | SpeedStatus, and the speeds 0 (paused) and 3 in it and in the server's speed control. The server sends it when the player is ready and when the speed or the player's `command.speed` permission changes. The game shows its speed buttons with it; a press is the chat line `/speed N`. |
| 1 | Only in HelloAccepted: the server lifts the game's daily budget limit on hiring (`staff_budget_limit=0`). A game without it keeps the limit for its own player. |

A game without bit 0 follows speeds 1 and 2 only. The server keeps the room at
those while such a game is in it, and answers its SessionRequest with
`ProtocolMismatch` while the room is at another speed.

Needs a new `kProtocolVersion`:

- Any other change to a message: a field in the middle, its bounds, its
  meaning, or a field added to a message that is not in the list above.
- A message or value that a side has to understand to play along, or one sent
  without the other side having said that it knows it. A server refuses
  unknown messages with `Malformed`.
- A change to the rules of a session: who may send what and when, how a game
  joins, loads the world or rejoins.

## Stock game messages

The game's own RPCs (144 ids, listed in [rpc-catalog.md](rpc-catalog.md))
travel inside StockEvent. The server checks each one against the catalog's
size bounds and role rules, applies rate limits and forwards it to its
targets, or refuses it
([security.md](security.md#game-messages-the-server-refuses)). `tools/gen_rpc_policy.py` turns the catalog into
`shared/src/stock_rpc_table.inc`.

## Server list

Queries, heartbeats to the list server and its behavior are described in
[server-query-protocol.md](server-query-protocol.md). They share the game
port as connectionless datagrams outside ENet: requests are always 128
bytes and a reply is never longer.
