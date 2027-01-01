// prisonmp_world: inspect and convert Prison Architect worlds with the same
// code the server uses, without a game.
//   prisonmp_world info WORLD.prison
//   prisonmp_world pack WORLD.prison OUT.block
//   prisonmp_world unpack IN.block OUT.prison
//   prisonmp_world map WORLD.prison OUT.prison    the map of WORLD in a new prison
#include "prisonmp/map_import.h"
#include "prisonmp/world_directory.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

bool ReadFile(const char* path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool WriteFile(const char* path, const void* data, size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
}

bool LoadText(const char* path, prisonmp::Directory& root) {
    std::string text;
    if (!ReadFile(path, text)) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return false;
    }
    std::string error;
    if (!prisonmp::ParsePlainTextDirectory(text, root, error)) {
        std::fprintf(stderr, "cannot parse %s: %s\n", path, error.c_str());
        return false;
    }
    return true;
}

bool SameBinary(const prisonmp::Directory& a, const prisonmp::Directory& b) {
    std::vector<uint8_t> left;
    std::vector<uint8_t> right;
    std::string error;
    return prisonmp::SerializeDirectoryBinary(a, left, error) && prisonmp::SerializeDirectoryBinary(b, right, error) &&
           left == right;
}

int Info(const char* path) {
    const auto start = std::chrono::steady_clock::now();
    prisonmp::Directory root;
    if (!LoadText(path, root)) {
        return 1;
    }
    const auto parsed = std::chrono::steady_clock::now();
    const prisonmp::DirectoryStats stats = prisonmp::CountDirectory(root);
    std::printf("directories=%zu data=%zu depth=%zu top_data=%zu top_dirs=%zu\n", stats.directories, stats.data,
                stats.maxDepth, root.data.size(), root.subdirs.size());
    prisonmp::WorldSnapshot snapshot;
    std::string error;
    if (!prisonmp::BuildWorldSnapshot(root, snapshot, error)) {
        std::fprintf(stderr, "snapshot failed: %s\n", error.c_str());
        return 1;
    }
    const auto built = std::chrono::steady_clock::now();
    std::printf("binary=%zu compressed=%zu chunks=%zu sha256=%s\n", snapshot.uncompressedBytes, snapshot.block.size(),
                snapshot.chunks.size(), snapshot.sha256.c_str());
    std::printf("parse_ms=%lld snapshot_ms=%lld\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(parsed - start).count()),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(built - parsed).count()));

    std::vector<uint8_t> raw;
    prisonmp::Directory decoded;
    if (!prisonmp::DecompressStockBlock(snapshot.block, raw, error) ||
        !prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), decoded, error)) {
        std::fprintf(stderr, "binary round trip failed: %s\n", error.c_str());
        return 1;
    }
    decoded.name = root.name;
    const bool binaryOk = SameBinary(root, decoded);
    size_t skipped = 0;
    const std::string text = prisonmp::WritePlainTextDirectory(root, &skipped);
    prisonmp::Directory reparsed;
    const bool textOk = prisonmp::ParsePlainTextDirectory(text, reparsed, error) && SameBinary(root, reparsed);
    std::printf("binary_round_trip=%s text_round_trip=%s text_bytes=%zu skipped=%zu\n", binaryOk ? "ok" : "MISMATCH",
                textOk ? "ok" : "MISMATCH", text.size(), skipped);
    return binaryOk && textOk ? 0 : 2;
}

int Pack(const char* in, const char* out) {
    prisonmp::Directory root;
    if (!LoadText(in, root)) {
        return 1;
    }
    prisonmp::WorldSnapshot snapshot;
    std::string error;
    if (!prisonmp::BuildWorldSnapshot(root, snapshot, error) ||
        !WriteFile(out, snapshot.block.data(), snapshot.block.size())) {
        std::fprintf(stderr, "pack failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("wrote %s: %zu bytes, %zu chunks, sha256=%s\n", out, snapshot.block.size(), snapshot.chunks.size(),
                snapshot.sha256.c_str());
    return 0;
}

int Unpack(const char* in, const char* out) {
    std::string bytes;
    if (!ReadFile(in, bytes)) {
        std::fprintf(stderr, "cannot read %s\n", in);
        return 1;
    }
    const std::vector<uint8_t> block(bytes.begin(), bytes.end());
    std::vector<uint8_t> raw;
    prisonmp::Directory root;
    std::string error;
    if (!prisonmp::DecompressStockBlock(block, raw, error) ||
        !prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), root, error)) {
        std::fprintf(stderr, "unpack failed: %s\n", error.c_str());
        return 1;
    }
    size_t skipped = 0;
    const std::string text = prisonmp::WritePlainTextDirectory(root, &skipped);
    if (!WriteFile(out, text.data(), text.size())) {
        std::fprintf(stderr, "cannot write %s\n", out);
        return 1;
    }
    std::printf("wrote %s: root=%s %zu bytes, %zu data items without a text form skipped\n", out, root.name.c_str(),
                text.size(), skipped);
    return 0;
}

int Map(const char* in, const char* out) {
    prisonmp::Directory source;
    if (!LoadText(in, source)) {
        return 1;
    }
    prisonmp::Directory made;
    prisonmp::MapImportReport report;
    std::string error;
    if (!prisonmp::MakeMapOnlyWorld(source, made, report, error)) {
        std::fprintf(stderr, "map failed: %s\n", error.c_str());
        return 1;
    }
    size_t skipped = 0;
    const std::string text = prisonmp::WritePlainTextDirectory(made, &skipped);
    if (!WriteFile(out, text.data(), text.size())) {
        std::fprintf(stderr, "cannot write %s\n", out);
        return 1;
    }
    std::printf("wrote %s: %zu bytes, %s\n", out, text.size(), prisonmp::DescribeMapImport(report).c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string command = argc > 1 ? argv[1] : "";
    if (command == "info" && argc == 3) {
        return Info(argv[2]);
    }
    if (command == "pack" && argc == 4) {
        return Pack(argv[2], argv[3]);
    }
    if (command == "unpack" && argc == 4) {
        return Unpack(argv[2], argv[3]);
    }
    if (command == "map" && argc == 4) {
        return Map(argv[2], argv[3]);
    }
    std::fprintf(stderr,
                 "usage: prisonmp_world info WORLD.prison\n"
                 "       prisonmp_world pack WORLD.prison OUT.block\n"
                 "       prisonmp_world unpack IN.block OUT.prison\n"
                 "       prisonmp_world map WORLD.prison OUT.prison\n");
    return 64;
}
