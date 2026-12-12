#pragma once

// Builds zip archives for tests, laid out like the game's workshop zips:
// backslash paths, stored or raw-deflated entries.

#include <zlib.h>

#include <cstdint>
#include <string>
#include <vector>

namespace prisonmp::test {

struct ZipInput {
    std::string name;
    std::string content;
    bool deflate = true;
    uint16_t flags = 0;
};

inline void ZipPut16(std::vector<uint8_t>& out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

inline void ZipPut32(std::vector<uint8_t>& out, uint32_t value) {
    ZipPut16(out, value & 0xFFFF);
    ZipPut16(out, value >> 16);
}

inline std::vector<uint8_t> RawDeflate(const std::string& content) {
    z_stream stream{};
    deflateInit2(&stream, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::vector<uint8_t> out(deflateBound(&stream, static_cast<uLong>(content.size())) + 16);
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(content.data()));
    stream.avail_in = static_cast<uInt>(content.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);
    out.resize(out.size() - stream.avail_out);
    deflateEnd(&stream);
    return out;
}

inline std::vector<uint8_t> MakeZip(const std::vector<ZipInput>& files) {
    std::vector<uint8_t> zip;
    std::vector<uint8_t> directory;
    for (const ZipInput& file : files) {
        const uint32_t crc = static_cast<uint32_t>(
            crc32(0L, reinterpret_cast<const Bytef*>(file.content.data()), static_cast<uInt>(file.content.size())));
        const std::vector<uint8_t> data =
            file.deflate ? RawDeflate(file.content) : std::vector<uint8_t>(file.content.begin(), file.content.end());
        const uint32_t offset = static_cast<uint32_t>(zip.size());
        const uint16_t method = file.deflate ? 8 : 0;
        ZipPut32(zip, 0x04034b50);
        ZipPut16(zip, 20);
        ZipPut16(zip, file.flags);
        ZipPut16(zip, method);
        ZipPut32(zip, 0);
        ZipPut32(zip, crc);
        ZipPut32(zip, static_cast<uint32_t>(data.size()));
        ZipPut32(zip, static_cast<uint32_t>(file.content.size()));
        ZipPut16(zip, static_cast<uint32_t>(file.name.size()));
        ZipPut16(zip, 0);
        zip.insert(zip.end(), file.name.begin(), file.name.end());
        zip.insert(zip.end(), data.begin(), data.end());
        ZipPut32(directory, 0x02014b50);
        ZipPut16(directory, 20);
        ZipPut16(directory, 20);
        ZipPut16(directory, file.flags);
        ZipPut16(directory, method);
        ZipPut32(directory, 0);
        ZipPut32(directory, crc);
        ZipPut32(directory, static_cast<uint32_t>(data.size()));
        ZipPut32(directory, static_cast<uint32_t>(file.content.size()));
        ZipPut16(directory, static_cast<uint32_t>(file.name.size()));
        ZipPut16(directory, 0);
        ZipPut16(directory, 0);
        ZipPut16(directory, 0);
        ZipPut16(directory, 0);
        ZipPut32(directory, 0);
        ZipPut32(directory, offset);
        directory.insert(directory.end(), file.name.begin(), file.name.end());
    }
    const uint32_t directoryOffset = static_cast<uint32_t>(zip.size());
    zip.insert(zip.end(), directory.begin(), directory.end());
    ZipPut32(zip, 0x06054b50);
    ZipPut16(zip, 0);
    ZipPut16(zip, 0);
    ZipPut16(zip, static_cast<uint32_t>(files.size()));
    ZipPut16(zip, static_cast<uint32_t>(files.size()));
    ZipPut32(zip, static_cast<uint32_t>(directory.size()));
    ZipPut32(zip, directoryOffset);
    ZipPut16(zip, 0);
    return zip;
}

} // namespace prisonmp::test
