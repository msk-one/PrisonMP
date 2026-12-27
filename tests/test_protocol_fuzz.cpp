#include "game_session.h"
#include "prisonmp/fuzz_corpus.h"
#include "prisonmp/protocol.h"
#include "prisonmp/script_value.h"
#include "prisonmp/stock_save.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::Sha256Digest;

[[noreturn]] void Fail(const std::string& message) {
    throw std::runtime_error(message);
}

// Seeded mutation fuzzing of every wire decoder. For each message type, a
// valid encoding is mutated many times; a decoder must never crash, must
// reject every truncation and any trailing byte, and anything it accepts must
// re-encode to exactly the bytes it was given (one canonical encoding, so two
// peers can never read the same bytes differently). The messages that may grow
// skip a bounded tail and re-encode to the bytes before it.
struct FuzzTarget {
    const char* name;
    bool grows = false;
    // The message as older releases of this protocol send it, without the
    // fields added since: the truncations that are messages of their own.
    std::vector<size_t> olderSizes;
    std::vector<uint8_t> seed;
    // Decodes and re-encodes; returns false when the decoder rejects.
    std::function<bool(const std::vector<uint8_t>&, std::vector<uint8_t>&)> roundtrip;
};

template <typename Message>
FuzzTarget MakeTarget(const char* name, const Message& sample,
                      std::vector<uint8_t> (*encode)(const Message&),
                      bool (*decode)(const uint8_t*, size_t, Message&), bool grows = false) {
    FuzzTarget target;
    target.name = name;
    target.grows = grows;
    target.seed = encode(sample);
    target.roundtrip = [encode, decode](const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
        Message message;
        if (!decode(in.data(), in.size(), message)) {
            return false;
        }
        out = encode(message);
        return true;
    };
    return target;
}

bool IsCanonical(const FuzzTarget& target, const std::vector<uint8_t>& input, const std::vector<uint8_t>& reencoded) {
    if (!target.grows) {
        return reencoded == input;
    }
    return !reencoded.empty() && reencoded.size() <= input.size() &&
           input.size() - reencoded.size() <= prisonmp::kMaxAddedFieldBytes &&
           std::equal(reencoded.begin(), reencoded.end(), input.begin());
}

Sha256Digest Digest(uint8_t fill) {
    Sha256Digest digest{};
    for (size_t i = 0; i < digest.size(); ++i) {
        digest[i] = static_cast<uint8_t>(fill + i);
    }
    return digest;
}

std::vector<FuzzTarget> AllTargets() {
    std::vector<FuzzTarget> targets;

    prisonmp::Hello hello;
    hello.clientName = "fuzz client";
    hello.nonce = 77;
    hello.launcherRelease = "0.2.0";
    hello.package = prisonmp::PackageKind::Zip;
    hello.dlcKnown = true;
    hello.dlc = 0x0420;
    targets.push_back(MakeTarget("Hello", hello, prisonmp::EncodeHello, prisonmp::DecodeHello, true));
    // Without the DLC (0.3.0), and without the feature bits before them (0.2.0).
    targets.back().olderSizes = {targets.back().seed.size() - 2, targets.back().seed.size() - 6};

    prisonmp::HelloAccepted accepted;
    accepted.clientId = 3;
    accepted.serverTimeMs = 123456789;
    accepted.serverName = "fuzz server";
    accepted.joinChallenge = Digest(9);
    targets.push_back(MakeTarget("HelloAccepted", accepted, prisonmp::EncodeHelloAccepted,
                                 prisonmp::DecodeHelloAccepted, true));
    targets.back().olderSizes = {targets.back().seed.size() - 4};

    prisonmp::Heartbeat heartbeat{3, 9, 1000};
    targets.push_back(MakeTarget("Heartbeat", heartbeat, prisonmp::EncodeHeartbeat,
                                 prisonmp::DecodeHeartbeat));

    prisonmp::HeartbeatAck ack{3, 9, 1000, 2000};
    targets.push_back(MakeTarget("HeartbeatAck", ack, prisonmp::EncodeHeartbeatAck,
                                 prisonmp::DecodeHeartbeatAck));

    prisonmp::CustomEvent custom;
    custom.eventId = 4;
    custom.sourceClientId = 2;
    custom.name = "chat";
    custom.payload = {1, 2, 3, 4};
    targets.push_back(MakeTarget("CustomEvent", custom, prisonmp::EncodeCustomEvent,
                                 prisonmp::DecodeCustomEvent));

    prisonmp::Disconnect disconnect;
    disconnect.clientId = 3;
    disconnect.reason = prisonmp::DisconnectReason::Timeout;
    disconnect.message = "bye";
    targets.push_back(MakeTarget("Disconnect", disconnect, prisonmp::EncodeDisconnect,
                                 prisonmp::DecodeDisconnect));

    prisonmp::StockEvent stock;
    stock.rpcId = 42;
    stock.sourceActor = 2;
    stock.overrideValue = -1;
    stock.targetCount = 2;
    stock.targetActors = {1, 3, 0, 0, 0, 0, 0, 0};
    stock.payload = {9, 8, 7, 6, 5};
    stock.payloadHash = prisonmp::HashBytes(stock.payload.data(), stock.payload.size());
    targets.push_back(MakeTarget("StockEvent", stock, prisonmp::EncodeStockEvent,
                                 prisonmp::DecodeStockEvent));

    prisonmp::SessionRequest request;
    request.role = prisonmp::StockRole::Client;
    request.requestNonce = 5;
    request.expectedResourceSet = Digest(1);
    request.reconnectToken = 0x0123456789ABCDEFull;
    request.joinProof = Digest(4);
    request.dlcKnown = true;
    request.dlc = 0x0420;
    targets.push_back(MakeTarget("SessionRequest", request, prisonmp::EncodeSessionRequest,
                                 prisonmp::DecodeSessionRequest, true));
    targets.back().olderSizes = {targets.back().seed.size() - 2};

    prisonmp::SessionAccepted sessionAccepted;
    sessionAccepted.sessionId = 7;
    sessionAccepted.requestNonce = 5;
    sessionAccepted.actorId = 2;
    sessionAccepted.role = prisonmp::StockRole::Client;
    sessionAccepted.reconnectToken = 0x0123456789ABCDEFull;
    sessionAccepted.resourceSet = Digest(2);
    targets.push_back(MakeTarget("SessionAccepted", sessionAccepted,
                                 prisonmp::EncodeSessionAccepted, prisonmp::DecodeSessionAccepted));

    prisonmp::SessionEnded ended{7, 2, prisonmp::DisconnectReason::HostUnavailable};
    targets.push_back(MakeTarget("SessionEnded", ended, prisonmp::EncodeSessionEnded,
                                 prisonmp::DecodeSessionEnded));

    prisonmp::SessionReady ready{7, 2, 3};
    targets.push_back(MakeTarget("SessionReady", ready, prisonmp::EncodeSessionReady,
                                 prisonmp::DecodeSessionReady));

    prisonmp::SnapshotControl control;
    control.transferId = 3;
    control.actorId = 2;
    control.phase = prisonmp::SnapshotPhase::Loaded;
    control.sequence = 4;
    control.previousSpeed = 1;
    control.compressedSize = 900;
    control.digest = Digest(3);
    control.gameplaySequence = 11;
    targets.push_back(MakeTarget("SnapshotControl", control, prisonmp::EncodeSnapshotControl,
                                 prisonmp::DecodeSnapshotControl));

    prisonmp::SnapshotData data;
    data.transferId = 3;
    data.chunkIndex = 1;
    data.chunkCount = 4;
    data.payload = {1, 2, 3, 250};
    targets.push_back(MakeTarget("SnapshotData", data, prisonmp::EncodeSnapshotData,
                                 prisonmp::DecodeSnapshotData));

    prisonmp::ResourceManifest manifest;
    manifest.setHash = Digest(4);
    prisonmp::ResourceEntry entry;
    entry.name = "world_rules";
    entry.version = 1;
    entry.clientSize = 10;
    entry.clientHash = Digest(5);
    entry.configHash = Digest(6);
    manifest.resources.push_back(entry);
    targets.push_back(MakeTarget("ResourceManifest", manifest, prisonmp::EncodeResourceManifest,
                                 prisonmp::DecodeResourceManifest));

    prisonmp::ResourceChunk chunk;
    chunk.setHash = Digest(7);
    chunk.name = "world_rules";
    chunk.offset = 0;
    chunk.totalSize = 3;
    chunk.data = {1, 2, 3};
    targets.push_back(MakeTarget("ResourceChunk", chunk, prisonmp::EncodeResourceChunk,
                                 prisonmp::DecodeResourceChunk));

    prisonmp::ResourceReady resourceReady;
    resourceReady.setHash = Digest(8);
    targets.push_back(MakeTarget("ResourceReady", resourceReady, prisonmp::EncodeResourceReady,
                                 prisonmp::DecodeResourceReady));

    prisonmp::ResourceEvent resourceEvent;
    resourceEvent.resource = "world_rules";
    resourceEvent.kind = prisonmp::ResourceEventKind::Custom;
    resourceEvent.name = "speed";
    resourceEvent.value.type = prisonmp::ScriptValueType::String;
    resourceEvent.value.stringValue = "fast";
    targets.push_back(MakeTarget("ResourceEvent", resourceEvent, prisonmp::EncodeResourceEvent,
                                 prisonmp::DecodeResourceEvent));

    prisonmp::SyncProbe syncProbe;
    syncProbe.probeId = 3;
    syncProbe.gameplayCount = 512;
    syncProbe.gameplayDigest = 0xA5A5A5A5DEADBEEFull;
    targets.push_back(MakeTarget("SyncProbe", syncProbe, prisonmp::EncodeSyncProbe, prisonmp::DecodeSyncProbe));

    prisonmp::SyncReport syncReport;
    syncReport.probeId = 3;
    syncReport.gameplayCount = 511;
    syncReport.gameplayDigest = 77;
    syncReport.values = {{1, 2}, {2, 40000}};
    syncReport.stockError = "fuzz cause";
    targets.push_back(MakeTarget("SyncReport", syncReport, prisonmp::EncodeSyncReport, prisonmp::DecodeSyncReport));

    prisonmp::Presence presence;
    presence.change = prisonmp::PresenceChange::Joined;
    presence.actorId = 3;
    presence.players = {{1, prisonmp::StockRole::Host, true, "Warden"}, {3, prisonmp::StockRole::Client, false, "Guard"}};
    targets.push_back(MakeTarget("Presence", presence, prisonmp::EncodePresence, prisonmp::DecodePresence));

    prisonmp::Chat chat;
    chat.actorId = 2;
    chat.text = "lockdown at 9";
    targets.push_back(MakeTarget("Chat", chat, prisonmp::EncodeChat, prisonmp::DecodeChat));

    prisonmp::RoleChanged role;
    role.sessionId = 4;
    role.actorId = 1;
    role.role = prisonmp::StockRole::Host;
    targets.push_back(MakeTarget("RoleChanged", role, prisonmp::EncodeRoleChanged, prisonmp::DecodeRoleChanged));

    prisonmp::CheckpointUpload upload;
    upload.uploadId = 2;
    upload.contentMask = 4;
    upload.totalSize = 300;
    upload.offset = 100;
    upload.data.assign(120, 0x33);
    targets.push_back(MakeTarget("CheckpointUpload", upload, prisonmp::EncodeCheckpointUpload,
                                 prisonmp::DecodeCheckpointUpload));

    prisonmp::CheckpointUploadAck uploadAck;
    uploadAck.uploadId = 2;
    uploadAck.saved = true;
    targets.push_back(MakeTarget("CheckpointUploadAck", uploadAck, prisonmp::EncodeCheckpointUploadAck,
                                 prisonmp::DecodeCheckpointUploadAck));

    prisonmp::ScriptEvent script;
    script.actorId = 2;
    script.name = "shop:buy";
    prisonmp::ScriptValue item;
    item.type = prisonmp::ScriptValueType::Table;
    item.tableKeys = {prisonmp::ScriptString("item"), prisonmp::ScriptInteger(1)};
    item.tableValues = {prisonmp::ScriptString("bed"), prisonmp::ScriptInteger(4)};
    script.args = {item, prisonmp::ScriptNil()};
    targets.push_back(MakeTarget("ScriptEvent", script, prisonmp::EncodeScriptEvent, prisonmp::DecodeScriptEvent));

    prisonmp::StateBagChange state;
    state.bag = 3;
    state.key = "role";
    state.present = true;
    state.value = item;
    targets.push_back(MakeTarget("StateBagChange", state, prisonmp::EncodeStateBagChange,
                                 prisonmp::DecodeStateBagChange));

    prisonmp::ModManifestChunk manifestChunk;
    manifestChunk.setHash[0] = 7;
    manifestChunk.offset = 2;
    manifestChunk.totalSize = 9;
    manifestChunk.data = {1, 2, 3, 4};
    targets.push_back(MakeTarget("ModManifestChunk", manifestChunk, prisonmp::EncodeModManifestChunk,
                                 prisonmp::DecodeModManifestChunk));

    prisonmp::ModFileRequest fileRequest;
    fileRequest.setHash[1] = 3;
    fileRequest.files.resize(2);
    fileRequest.files[1][5] = 9;
    targets.push_back(MakeTarget("ModFileRequest", fileRequest, prisonmp::EncodeModFileRequest,
                                 prisonmp::DecodeModFileRequest));

    prisonmp::ModFileChunk fileChunk;
    fileChunk.file[2] = 1;
    fileChunk.offset = 3;
    fileChunk.totalSize = 8;
    fileChunk.data = {9, 8, 7};
    targets.push_back(MakeTarget("ModFileChunk", fileChunk, prisonmp::EncodeModFileChunk,
                                 prisonmp::DecodeModFileChunk));

    prisonmp::ModsInstalled modsInstalled;
    modsInstalled.setHash[3] = 4;
    modsInstalled.status = prisonmp::ModsStatus::RestartRequired;
    modsInstalled.detail = "scanned early";
    targets.push_back(MakeTarget("ModsInstalled", modsInstalled, prisonmp::EncodeModsInstalled,
                                 prisonmp::DecodeModsInstalled));

    targets.push_back(MakeTarget("SpeedStatus", prisonmp::SpeedStatus{2, true}, prisonmp::EncodeSpeedStatus,
                                 prisonmp::DecodeSpeedStatus));

    return targets;
}

std::vector<uint8_t> Mutate(const std::vector<uint8_t>& seed, std::mt19937& rng) {
    return prisonmp::MutateBytes(seed, rng);
}

// PRISONMP_FUZZ_ROUNDS and PRISONMP_FUZZ_SEED scale a run up for soak use;
// CTest runs the fixed defaults.
uint32_t EnvOr(const char* name, uint32_t fallback) {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return fallback;
    }
    const uint32_t parsed = static_cast<uint32_t>(std::strtoul(value, nullptr, 0));
    std::free(value);
#else
    const char* value = std::getenv(name);
    if (value == nullptr) {
        return fallback;
    }
    const uint32_t parsed = static_cast<uint32_t>(std::strtoul(value, nullptr, 0));
#endif
    return parsed == 0 ? fallback : parsed;
}

std::string Hex(const std::vector<uint8_t>& bytes) {
    std::string out;
    char buffer[4];
    for (const uint8_t byte : bytes) {
        std::snprintf(buffer, sizeof(buffer), "%02x", byte);
        out += buffer;
    }
    return out;
}

} // namespace

// docs/protocol.md lists what protocol.h defines, and names as growing exactly
// the messages whose decoders skip added fields.
PRISONMP_TEST(protocol_docs_match_the_code) {
    const auto read = [](const std::string& path) {
        std::ifstream in(std::string(PRISONMP_SOURCE_ROOT) + "/" + path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    const auto names = [](const std::string& text) {
        std::vector<std::string> found;
        std::string word;
        for (const char c : text + ",") {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                word += c;
            } else if (!word.empty()) {
                found.push_back(word);
                word.clear();
            }
        }
        return found;
    };

    const std::string header = read("shared/include/prisonmp/protocol.h");
    std::map<int, std::string> inCode;
    size_t at = header.find("enum class MessageType : uint8_t {");
    Check(at != std::string::npos);
    const size_t end = header.find("};", at);
    at = header.find('\n', at) + 1;
    while (at < end) {
        const size_t stop = header.find('\n', at);
        const std::string line = header.substr(at, stop - at);
        at = stop + 1;
        const size_t equals = line.find(" = ");
        if (line.find("//") == std::string::npos && equals != std::string::npos) {
            inCode[std::atoi(line.c_str() + equals + 3)] = names(line.substr(0, equals)).at(0);
        }
    }
    Check(inCode.size() == 31 && inCode.count(8) == 0);

    const std::string docs = read("docs/protocol.md");
    std::map<int, std::string> inDocs;
    at = docs.find("| Id | Message |");
    Check(at != std::string::npos);
    at = docs.find('\n', docs.find('\n', at) + 1) + 1;
    while (docs[at] == '|') {
        const size_t stop = docs.find('\n', at);
        const std::string line = docs.substr(at, stop - at);
        at = stop + 1;
        const size_t second = line.find('|', 1);
        const std::string ids = line.substr(1, second - 1);
        std::vector<int> numbers;
        for (size_t i = 0; i < ids.size(); ++i) {
            if (ids[i] >= '0' && ids[i] <= '9' && (i == 0 || ids[i - 1] < '0' || ids[i - 1] > '9')) {
                numbers.push_back(std::atoi(ids.c_str() + i));
            }
        }
        if (ids.find('-') != std::string::npos) {
            const int last = numbers.at(1);
            numbers.pop_back();
            while (numbers.back() < last) {
                numbers.push_back(numbers.back() + 1);
            }
        }
        const std::vector<std::string> messages = names(line.substr(second, line.find('|', second + 1) - second));
        Check(messages.size() == numbers.size());
        for (size_t i = 0; i < numbers.size(); ++i) {
            inDocs[numbers[i]] = messages[i];
        }
    }
    Check(inDocs == inCode);
    Check(docs.find("`kProtocolVersion` (currently " + std::to_string(prisonmp::kProtocolVersion) + ")") !=
          std::string::npos);

    const std::string marker = "Messages that may grow: ";
    at = docs.find(marker);
    Check(at != std::string::npos);
    at += marker.size();
    const std::vector<std::string> listed = names(docs.substr(at, docs.find('.', at) - at));
    std::set<std::string> growing;
    std::set<std::string> covered;
    for (const FuzzTarget& target : AllTargets()) {
        std::vector<uint8_t> grown = target.seed;
        grown.push_back(0);
        std::vector<uint8_t> again;
        if (target.roundtrip(grown, again)) {
            growing.insert(target.name);
        }
        covered.insert(target.name);
    }
    Check(growing == std::set<std::string>(listed.begin(), listed.end()));
    for (const auto& [id, name] : inCode) {
        Check(covered.count(name) == 1);
    }
}

PRISONMP_TEST(protocol_fuzz_shared_corpus_covers_every_message_type) {
    const auto seeds = prisonmp::WireFuzzSeeds();
    Check(seeds.size() == 17);
    std::vector<bool> types(19, false);
    for (const auto& seed : seeds) {
        Check(!seed.empty());
        Check(seed[0] >= 1 && seed[0] <= 18);
        types[seed[0]] = true;
    }
    for (size_t type = 1; type < types.size(); ++type) {
        // 8 is retired.
        Check(types[type] == (type != 8));
    }
}

PRISONMP_TEST(protocol_fuzz_seeds_roundtrip_and_reject_truncation) {
    for (const FuzzTarget& target : AllTargets()) {
        if (target.seed.empty()) {
            Fail(std::string(target.name) + ": sample did not encode");
        }
        std::vector<uint8_t> again;
        if (!target.roundtrip(target.seed, again) || again != target.seed) {
            Fail(std::string(target.name) + ": seed does not roundtrip");
        }
        for (size_t size = 0; size < target.seed.size(); ++size) {
            const std::vector<uint8_t> truncated(target.seed.begin(),
                                                 target.seed.begin() + static_cast<ptrdiff_t>(size));
            const bool older =
                std::find(target.olderSizes.begin(), target.olderSizes.end(), size) != target.olderSizes.end();
            if (target.roundtrip(truncated, again) != older || (older && again != truncated)) {
                Fail(std::string(target.name) + ": wrong answer to truncation to " + std::to_string(size));
            }
        }
        std::vector<uint8_t> trailing = target.seed;
        trailing.resize(trailing.size() + (target.grows ? prisonmp::kMaxAddedFieldBytes + 1 : 1), 0);
        if (target.roundtrip(trailing, again)) {
            Fail(std::string(target.name) + ": accepted a trailing byte");
        }
    }
}

PRISONMP_TEST(protocol_fuzz_mutations_are_rejected_or_canonical) {
    std::mt19937 rng(EnvOr("PRISONMP_FUZZ_SEED", 0x50A11E57u));
    const uint32_t kRounds = EnvOr("PRISONMP_FUZZ_ROUNDS", 4000);
    for (const FuzzTarget& target : AllTargets()) {
        for (uint32_t round = 0; round < kRounds; ++round) {
            const std::vector<uint8_t> input = Mutate(target.seed, rng);
            std::vector<uint8_t> reencoded;
            if (target.roundtrip(input, reencoded) && !IsCanonical(target, input, reencoded)) {
                Fail(std::string(target.name) + ": accepted non-canonical bytes " + Hex(input) +
                     " which re-encode as " + Hex(reencoded));
            }
        }
        for (uint32_t round = 0; round < kRounds; ++round) {
            std::vector<uint8_t> input(rng() % 96);
            for (uint8_t& byte : input) {
                byte = static_cast<uint8_t>(rng());
            }
            if (!input.empty()) {
                input[0] = target.seed[0];
            }
            std::vector<uint8_t> reencoded;
            if (target.roundtrip(input, reencoded) && !IsCanonical(target, input, reencoded)) {
                Fail(std::string(target.name) + ": accepted non-canonical garbage " + Hex(input));
            }
        }
    }
}

// The game-thread control channel (custom RPC 144) decodes these bytes; they
// must be as strict as the wire decoders.
PRISONMP_TEST(protocol_fuzz_control_messages_are_rejected_or_canonical) {
    std::mt19937 rng(EnvOr("PRISONMP_FUZZ_SEED", 0xC0A7201Eu));
    const uint32_t rounds = EnvOr("PRISONMP_FUZZ_ROUNDS", 4000);
    std::vector<prisonmp::ControlMessage> samples;
    for (const prisonmp::ControlKind kind :
         {prisonmp::ControlKind::BeginManagedJoin, prisonmp::ControlKind::SessionAccepted,
          prisonmp::ControlKind::SessionEnded, prisonmp::ControlKind::SessionRejected,
          prisonmp::ControlKind::SnapshotControl, prisonmp::ControlKind::ConfirmSpeed,
          prisonmp::ControlKind::ApplyJoinerSpeed, prisonmp::ControlKind::TransportDropped}) {
        prisonmp::ControlMessage message;
        message.kind = kind;
        message.sessionId = 7;
        message.requestNonce = 5;
        message.actorId = 2;
        message.role = prisonmp::StockRole::Client;
        message.reconnectToken = 0x0123456789ABCDEFull;
        message.reason = prisonmp::DisconnectReason::HostUnavailable;
        message.speed = 3;
        message.snapshot.transferId = 3;
        message.snapshot.actorId = 2;
        message.snapshot.phase = prisonmp::SnapshotPhase::Resume;
        message.snapshot.previousSpeed = 1;
        samples.push_back(message);
    }
    for (const prisonmp::ControlMessage& sample : samples) {
        std::vector<uint8_t> seed;
        Check(prisonmp::EncodeControlMessage(sample, seed));
        for (uint32_t round = 0; round < rounds; ++round) {
            const std::vector<uint8_t> input = Mutate(seed, rng);
            prisonmp::ControlMessage decoded;
            if (!prisonmp::DecodeControlMessage(input.data(), input.size(), decoded)) {
                continue;
            }
            std::vector<uint8_t> reencoded;
            if (!prisonmp::EncodeControlMessage(decoded, reencoded) || reencoded != input) {
                Fail("ControlMessage: accepted non-canonical bytes " + Hex(input));
            }
        }
    }
}

PRISONMP_TEST(protocol_fuzz_script_value_and_stock_save_framing) {
    std::mt19937 rng(0x5C21F7EDu);
    std::vector<std::vector<uint8_t>> seeds;
    for (int kind = 1; kind <= 3; ++kind) {
        prisonmp::ScriptValue value;
        value.type = static_cast<prisonmp::ScriptValueType>(kind);
        value.boolValue = true;
        value.integerValue = -42;
        value.stringValue = "abc";
        std::vector<uint8_t> encoded;
        Check(prisonmp::EncodeScriptValue(value, encoded));
        seeds.push_back(encoded);
    }
    for (const std::vector<uint8_t>& seed : seeds) {
        for (uint32_t round = 0; round < 4000; ++round) {
            const std::vector<uint8_t> input = Mutate(seed, rng);
            prisonmp::ScriptValue value;
            if (!prisonmp::DecodeScriptValue(input.data(), input.size(), value)) {
                continue;
            }
            std::vector<uint8_t> reencoded;
            if (!prisonmp::EncodeScriptValue(value, reencoded) || reencoded != input) {
                Fail("ScriptValue: accepted non-canonical bytes " + Hex(input));
            }
        }
    }

    const std::vector<uint8_t> countSeed = prisonmp::EncodeStockChunkCount(3, 900);
    const std::vector<uint8_t> chunkSeed = prisonmp::EncodeStockChunk({1, 2, 3, 4, 5});
    for (uint32_t round = 0; round < 4000; ++round) {
        uint32_t chunks = 0;
        uint32_t size = 0;
        (void)prisonmp::DecodeStockChunkCount(Mutate(countSeed, rng), chunks, size);
        prisonmp::StockSaveChunkView view;
        (void)prisonmp::DecodeStockChunk(Mutate(chunkSeed, rng), view);
    }
}
