#include "prisonmp/fuzz_corpus.h"

#include "prisonmp/protocol.h"

namespace prisonmp {

std::vector<std::vector<uint8_t>> WireFuzzSeeds() {
    Sha256Digest digest{};
    for (size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<uint8_t>(i + 1);
    }
    std::vector<std::vector<uint8_t>> seeds;

    Hello hello;
    hello.clientName = "fuzz client";
    hello.nonce = 77;
    seeds.push_back(EncodeHello(hello));

    HelloAccepted accepted;
    accepted.clientId = 3;
    accepted.serverName = "fuzz server";
    seeds.push_back(EncodeHelloAccepted(accepted));
    seeds.push_back(EncodeHeartbeat(Heartbeat{3, 9, 1000}));
    seeds.push_back(EncodeHeartbeatAck(HeartbeatAck{3, 9, 1000, 2000}));

    CustomEvent custom;
    custom.eventId = 4;
    custom.sourceClientId = 2;
    custom.name = "chat";
    custom.payload = {1, 2, 3, 4};
    seeds.push_back(EncodeCustomEvent(custom));

    Disconnect disconnect;
    disconnect.clientId = 3;
    disconnect.reason = DisconnectReason::Timeout;
    disconnect.message = "bye";
    seeds.push_back(EncodeDisconnect(disconnect));
    seeds.push_back(EncodeStockHello(StockHello{2, StockRole::Client}));

    StockEvent stock;
    stock.rpcId = 42;
    stock.sourceActor = 2;
    stock.targetCount = 1;
    stock.targetActors = {1, 0, 0, 0, 0, 0, 0, 0};
    stock.payload = {9, 8, 7, 6, 5};
    stock.payloadHash = HashBytes(stock.payload.data(), stock.payload.size());
    seeds.push_back(EncodeStockEvent(stock));

    SessionRequest request;
    request.role = StockRole::Client;
    request.requestNonce = 5;
    request.reconnectToken = 0x0123456789ABCDEFull;
    seeds.push_back(EncodeSessionRequest(request));

    SessionAccepted sessionAccepted;
    sessionAccepted.sessionId = 7;
    sessionAccepted.requestNonce = 5;
    sessionAccepted.actorId = 2;
    sessionAccepted.role = StockRole::Client;
    sessionAccepted.reconnectToken = 0x0123456789ABCDEFull;
    seeds.push_back(EncodeSessionAccepted(sessionAccepted));
    seeds.push_back(EncodeSessionEnded(SessionEnded{7, 2, DisconnectReason::HostUnavailable}));
    seeds.push_back(EncodeSessionReady(SessionReady{7, 2, 3}));

    SnapshotControl control;
    control.transferId = 3;
    control.actorId = 2;
    control.phase = SnapshotPhase::Loaded;
    control.sequence = 2;
    control.compressedSize = 900;
    control.digest = digest;
    seeds.push_back(EncodeSnapshotControl(control));

    SnapshotData data;
    data.transferId = 3;
    data.chunkIndex = 0;
    data.chunkCount = 2;
    data.payload = {1, 2, 3, 250};
    seeds.push_back(EncodeSnapshotData(data));

    ResourceManifest manifest;
    manifest.setHash = digest;
    ResourceEntry entry;
    entry.name = "world_rules";
    entry.version = 1;
    entry.clientSize = 10;
    manifest.resources.push_back(entry);
    seeds.push_back(EncodeResourceManifest(manifest));

    ResourceChunk chunk;
    chunk.setHash = digest;
    chunk.name = "world_rules";
    chunk.totalSize = 3;
    chunk.data = {1, 2, 3};
    seeds.push_back(EncodeResourceChunk(chunk));

    ResourceReady ready;
    ready.setHash = digest;
    seeds.push_back(EncodeResourceReady(ready));

    ResourceEvent resourceEvent;
    resourceEvent.resource = "world_rules";
    resourceEvent.name = "speed";
    resourceEvent.value.type = ScriptValueType::Integer;
    resourceEvent.value.integerValue = 3;
    seeds.push_back(EncodeResourceEvent(resourceEvent));
    return seeds;
}

std::vector<uint8_t> MutateBytes(const std::vector<uint8_t>& seed, std::mt19937& rng) {
    static const uint8_t kBoundary[] = {0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF};
    std::vector<uint8_t> bytes = seed;
    const uint32_t edits = 1 + rng() % 3;
    for (uint32_t edit = 0; edit < edits; ++edit) {
        const uint32_t op = rng() % 7;
        const size_t at = bytes.empty() ? 0 : rng() % bytes.size();
        switch (op) {
        case 0:
            if (!bytes.empty()) {
                bytes[at] ^= static_cast<uint8_t>(1u << (rng() % 8));
            }
            break;
        case 1:
            if (!bytes.empty()) {
                bytes[at] = kBoundary[rng() % sizeof(kBoundary)];
            }
            break;
        case 2:
            if (!bytes.empty()) {
                bytes[at] = static_cast<uint8_t>(rng());
            }
            break;
        case 3:
            bytes.resize(bytes.empty() ? 0 : rng() % bytes.size());
            break;
        case 4:
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at), static_cast<uint8_t>(rng()));
            break;
        case 5:
            if (!bytes.empty()) {
                bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at));
            }
            break;
        default:
            for (uint32_t i = 0, n = 1 + rng() % 8; i < n; ++i) {
                bytes.push_back(static_cast<uint8_t>(rng()));
            }
            break;
        }
    }
    return bytes;
}

} // namespace prisonmp
