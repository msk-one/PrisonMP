#include "prisonmp/world_directory.h"

#include <cstdint>
#include <string>
#include <vector>

#include "test_support.h"

namespace {

using prisonmp::Directory;
using prisonmp::DirectoryData;
using prisonmp::DirectoryType;

Directory Parse(const std::string& text) {
    Directory root;
    std::string error;
    Check(prisonmp::ParsePlainTextDirectory(text, root, error));
    return root;
}

const DirectoryData& Item(const Directory& dir, const char* name) {
    const DirectoryData* item = dir.FindData(name);
    Check(item != nullptr);
    static const DirectoryData missing;
    return item != nullptr ? *item : missing;
}

DirectoryType TypeOf(const std::string& token) {
    const Directory root = Parse("K " + token + "\n");
    Check(root.data.size() == 1);
    return root.data.empty() ? DirectoryType::Raw : root.data[0].type;
}

bool SameData(const DirectoryData& a, const DirectoryData& b) {
    if (a.name != b.name || a.type != b.type) {
        return false;
    }
    switch (a.type) {
    case DirectoryType::Int:
        return a.intValue == b.intValue;
    case DirectoryType::Float:
        return a.floatValue == b.floatValue;
    case DirectoryType::Char:
        return a.charValue == b.charValue;
    case DirectoryType::String:
        return a.stringValue == b.stringValue;
    case DirectoryType::Bool:
        return a.boolValue == b.boolValue;
    case DirectoryType::Raw:
        return a.rawValue == b.rawValue;
    case DirectoryType::Double:
        return a.doubleValue == b.doubleValue;
    case DirectoryType::UInt16:
        return a.uint16Value == b.uint16Value;
    case DirectoryType::UInt64:
        return a.uint64Value == b.uint64Value;
    }
    return false;
}

bool SameTree(const Directory& a, const Directory& b) {
    if (a.name != b.name || a.data.size() != b.data.size() || a.subdirs.size() != b.subdirs.size()) {
        return false;
    }
    for (size_t i = 0; i < a.data.size(); ++i) {
        if (!SameData(a.data[i], b.data[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < a.subdirs.size(); ++i) {
        if (!SameTree(a.subdirs[i], b.subdirs[i])) {
            return false;
        }
    }
    return true;
}

const char* kSampleSave =
    "\r\n"
    "Version              The_Jailhouse_1.02  \r\n"
    "NumCellsX            300  \r\n"
    "TimeIndex            112999.25783234835  \r\n"
    "TimeWarpFactor       0.7500000  \r\n"
    "EnabledElectricity   true  \r\n"
    "Balance              11477.00  \r\n"
    "BEGIN Cells      \r\n"
    "    BEGIN \"0 0\"        Mat PavingStone  Con 0.0000000  END\r\n"
    "    BEGIN \"0 2\"        Con 0.0000000  END\r\n"
    "END\r\n"
    "BEGIN Climate    END\r\n"
    "BEGIN DescDir    Desc (empty)  AuthorName (empty)  END\r\n";

} // namespace

PRISONMP_TEST(world_text_parses_a_save_with_game_types) {
    const Directory root = Parse(kSampleSave);
    Check(root.data.size() == 6);
    Check(Item(root, "Version").type == DirectoryType::String);
    Check(Item(root, "Version").stringValue == "The_Jailhouse_1.02");
    Check(Item(root, "NumCellsX").type == DirectoryType::Int && Item(root, "NumCellsX").intValue == 300);
    Check(Item(root, "TimeIndex").type == DirectoryType::Double);
    Check(Item(root, "TimeIndex").doubleValue == static_cast<double>(112999.25783234835f));
    Check(Item(root, "TimeWarpFactor").type == DirectoryType::Float && Item(root, "TimeWarpFactor").floatValue == 0.75f);
    Check(Item(root, "EnabledElectricity").type == DirectoryType::Bool && Item(root, "EnabledElectricity").boolValue);
    Check(Item(root, "Balance").type == DirectoryType::Float && Item(root, "Balance").floatValue == 11477.0f);
    Check(root.subdirs.size() == 3);
    const Directory* cells = root.FindSubdir("Cells");
    Check(cells != nullptr && cells->subdirs.size() == 2 && cells->data.empty());
    if (cells != nullptr && cells->subdirs.size() == 2) {
        Check(cells->subdirs[0].name == "0 0");
        Check(Item(cells->subdirs[0], "Mat").stringValue == "PavingStone");
        Check(Item(cells->subdirs[0], "Con").type == DirectoryType::Float);
        Check(cells->subdirs[1].data.size() == 1);
    }
    const Directory* climate = root.FindSubdir("Climate");
    Check(climate != nullptr && climate->data.empty() && climate->subdirs.empty());
    const Directory* desc = root.FindSubdir("DescDir");
    Check(desc != nullptr && Item(*desc, "Desc").type == DirectoryType::String && Item(*desc, "Desc").stringValue.empty());
}

PRISONMP_TEST(world_text_infers_types_like_the_game) {
    Check(TypeOf("0") == DirectoryType::Int);
    Check(TypeOf("-12") == DirectoryType::Int);
    Check(TypeOf("-") == DirectoryType::Int);
    Check(TypeOf("1.5") == DirectoryType::Float);
    Check(TypeOf("-0.25") == DirectoryType::Float);
    Check(TypeOf("12345678.0") == DirectoryType::Float);
    Check(TypeOf("123456789.0") == DirectoryType::Double);
    Check(TypeOf("1234567890.5") == DirectoryType::Double);
    Check(TypeOf("0.0000000001") == DirectoryType::Float);
    Check(TypeOf("0.000000000") == DirectoryType::Double);
    Check(TypeOf("1.5e10") == DirectoryType::Float);
    Check(TypeOf("1.5E-3") == DirectoryType::Float);
    Check(TypeOf("1e5") == DirectoryType::String);
    Check(TypeOf("1.5e") == DirectoryType::String);
    Check(TypeOf("1.2.3") == DirectoryType::String);
    Check(TypeOf("0xffffffff") == DirectoryType::String);
    Check(TypeOf("12-3") == DirectoryType::String);
    Check(TypeOf("true") == DirectoryType::Bool);
    Check(TypeOf("FALSE") == DirectoryType::Bool);
    Check(TypeOf("t") == DirectoryType::Bool);
    Check(TypeOf("trueish") == DirectoryType::String);
    Check(TypeOf("\"\"") == DirectoryType::Bool);
    Check(TypeOf("Sand") == DirectoryType::String);
    Check(TypeOf(".5") == DirectoryType::String);
}

PRISONMP_TEST(world_text_values_match_the_game_parsers) {
    const Directory root = Parse(
        "A 99999999999\n"
        "N -99999999999\n"
        "C 1.5E3\n"
        "D True\n"
        "E1 t\n"
        "F \"two words\"\n"
        "G \"line\\nbreak \\\"q\\\" back\\\\slash\"\n"
        "H (em\n"
        "I \"\"\n");
    Check(Item(root, "A").intValue == INT32_MAX);
    Check(Item(root, "N").intValue == INT32_MIN);
    Check(Item(root, "C").type == DirectoryType::Float && Item(root, "C").floatValue == 1.5f);
    Check(Item(root, "D").type == DirectoryType::Bool && !Item(root, "D").boolValue);
    Check(Item(root, "E1").boolValue);
    Check(Item(root, "F").stringValue == "two words");
    Check(Item(root, "G").stringValue == "line\nbreak \"q\" back\\slash");
    Check(Item(root, "H").type == DirectoryType::String && Item(root, "H").stringValue.empty());
    Check(Item(root, "I").type == DirectoryType::Bool && Item(root, "I").boolValue);
}

PRISONMP_TEST(world_text_structure_quirks_match_the_game) {
    // Comment lines, keys without a value on their line, END prefixes, and a
    // BEGIN without a name ending the directory.
    const Directory root = Parse(
        "# comment K 1\n"
        "Lonely\n"
        "X 1\n"
        "BEGIN Outer\n"
        "  BEGIN Inner  V 2  EN\n"
        "  W 3\n"
        "E\n"
        "Y 4\n"
        "BEGIN Broken  Z 5  BEGIN\n"
        "Q 6\n");
    Check(root.data.size() == 3);
    Check(root.FindData("K") == nullptr && root.FindData("Lonely") == nullptr);
    Check(Item(root, "X").intValue == 1 && Item(root, "Y").intValue == 4 && Item(root, "Q").intValue == 6);
    const Directory* outer = root.FindSubdir("Outer");
    Check(outer != nullptr && outer->subdirs.size() == 1 && Item(*outer, "W").intValue == 3);
    const Directory* broken = root.FindSubdir("Broken");
    Check(broken != nullptr && broken->data.size() == 1 && broken->subdirs.empty());

    // A key that is a prefix of BEGIN opens a directory named by its value.
    const Directory quirk = Parse("B 7\nC 1\nE\nD 2\n");
    Check(quirk.subdirs.size() == 1 && quirk.subdirs[0].name == "7");
    Check(quirk.subdirs.size() == 1 && quirk.subdirs[0].FindData("C") != nullptr);
    Check(quirk.data.size() == 1 && Item(quirk, "D").intValue == 2);
}

PRISONMP_TEST(world_text_writer_reproduces_game_lines) {
    const Directory root = Parse(kSampleSave);
    const std::string text = prisonmp::WritePlainTextDirectory(root);
    Check(text.find("Version              The_Jailhouse_1.02  \n") == 0);
    Check(text.find("NumCellsX            300  \n") != std::string::npos);
    Check(text.find("TimeWarpFactor       0.7500000  \n") != std::string::npos);
    Check(text.find("Balance              11477.00  \n") != std::string::npos);
    Check(text.find("EnabledElectricity   true  \n") != std::string::npos);
    Check(text.find("\nBEGIN Cells      \n    BEGIN \"0 0\"        Mat PavingStone  Con 0.0000000  END\n") != std::string::npos);
    Check(text.find("\nBEGIN Climate    END\n") != std::string::npos);
    Check(text.find("BEGIN DescDir    Desc (empty)  AuthorName (empty)  END\n") != std::string::npos);
    Check(text.find("TimeIndex            112999.25781250000  \n") != std::string::npos);

    Directory reparsed;
    std::string error;
    Check(prisonmp::ParsePlainTextDirectory(text, reparsed, error));
    Check(SameTree(root, reparsed));
}

PRISONMP_TEST(world_text_writer_quotes_and_breaks_long_directories) {
    Directory root;
    Directory big;
    big.name = "Big";
    for (int i = 0; i < 13; ++i) {
        DirectoryData item;
        item.name = "k" + std::to_string(i);
        item.type = DirectoryType::Int;
        item.intValue = i;
        big.data.push_back(item);
    }
    DirectoryData quoted;
    quoted.name = "Name";
    quoted.type = DirectoryType::String;
    quoted.stringValue = "a \"b\"\\c\nd";
    root.data.push_back(quoted);
    DirectoryData skipped;
    skipped.name = "Raw";
    skipped.type = DirectoryType::Raw;
    skipped.rawValue = {1, 2};
    root.data.push_back(skipped);
    root.subdirs.push_back(big);
    size_t skippedCount = 0;
    const std::string text = prisonmp::WritePlainTextDirectory(root, &skippedCount);
    Check(skippedCount == 1);
    Check(text.find("Name " + std::string(16, ' ') + "\"a \\\"b\\\"\\\\c\\nd\"  \n") == 0);
    Check(text.find("BEGIN Big" + std::string(8, ' ') + "\n    k0 " + std::string(18, ' ') + "0  \n") != std::string::npos);
    Check(text.find("    k12 " + std::string(17, ' ') + "12  \nEND\n") != std::string::npos);
    const Directory reparsed = Parse(text);
    Check(Item(reparsed, "Name").stringValue == quoted.stringValue);
    Check(reparsed.FindSubdir("Big") != nullptr && reparsed.FindSubdir("Big")->data.size() == 13);
}

PRISONMP_TEST(world_binary_matches_the_stock_layout) {
    Directory root;
    root.name = "FullSave";
    DirectoryData item;
    item.name = "A";
    item.type = DirectoryType::Int;
    item.intValue = 5;
    root.data.push_back(item);
    Directory child;
    child.name = "B";
    root.subdirs.push_back(child);
    Directory unnamed;
    root.subdirs.push_back(unnamed);
    std::vector<uint8_t> bytes;
    std::string error;
    Check(prisonmp::SerializeDirectoryBinary(root, bytes, error));
    const std::vector<uint8_t> expected = {
        '<', 8, 'F', 'u', 'l', 'l', 'S', 'a', 'v', 'e',
        1, 1, 'A', 1, 5, 0, 0, 0,
        2,
        '<', 1, 'B', 0, 0, '>',
        '<', 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0, '>',
        '>'};
    Check(bytes == expected);
}

PRISONMP_TEST(world_binary_round_trips_every_type) {
    Directory root;
    root.name = "FullSave";
    const DirectoryType types[] = {DirectoryType::Int, DirectoryType::Float, DirectoryType::Char,
                                   DirectoryType::String, DirectoryType::Bool, DirectoryType::Raw,
                                   DirectoryType::Double, DirectoryType::UInt16, DirectoryType::UInt64};
    int index = 0;
    for (const DirectoryType type : types) {
        DirectoryData item;
        item.name = "v" + std::to_string(index++);
        item.type = type;
        item.intValue = -7;
        item.floatValue = 2.5f;
        item.charValue = 'x';
        item.stringValue = "s";
        item.boolValue = true;
        item.rawValue = {9, 8, 7};
        item.doubleValue = 1.0 / 3.0;
        item.uint16Value = 0xbeef;
        item.uint64Value = 0x0123456789abcdefull;
        root.data.push_back(item);
    }
    Directory many;
    many.name = std::string(300, 'n');
    for (int i = 0; i < 300; ++i) {
        Directory leaf;
        leaf.name = std::to_string(i);
        many.subdirs.push_back(leaf);
    }
    root.subdirs.push_back(many);
    std::vector<uint8_t> bytes;
    std::string error;
    Check(prisonmp::SerializeDirectoryBinary(root, bytes, error));
    Directory decoded;
    Check(prisonmp::DeserializeDirectoryBinary(bytes.data(), bytes.size(), decoded, error));
    Check(SameTree(root, decoded));
}

PRISONMP_TEST(world_binary_rejects_malformed_input) {
    Directory root;
    root.name = "R";
    DirectoryData item;
    item.name = "S";
    item.type = DirectoryType::String;
    item.stringValue = std::string(prisonmp::kDirectoryMaxStringBytes, 'a');
    root.data.push_back(item);
    std::vector<uint8_t> bytes;
    std::string error;
    Check(prisonmp::SerializeDirectoryBinary(root, bytes, error));
    root.data[0].stringValue.push_back('a');
    std::vector<uint8_t> tooLong;
    Check(!prisonmp::SerializeDirectoryBinary(root, tooLong, error));

    Directory decoded;
    Check(prisonmp::DeserializeDirectoryBinary(bytes.data(), bytes.size(), decoded, error));
    for (size_t cut = 0; cut < 12; ++cut) {
        Check(!prisonmp::DeserializeDirectoryBinary(bytes.data(), cut, decoded, error));
    }
    std::vector<uint8_t> trailing = bytes;
    trailing.push_back(0);
    Check(!prisonmp::DeserializeDirectoryBinary(trailing.data(), trailing.size(), decoded, error));
    std::vector<uint8_t> badMarker = bytes;
    badMarker[0] = '[';
    Check(!prisonmp::DeserializeDirectoryBinary(badMarker.data(), badMarker.size(), decoded, error));
    const std::vector<uint8_t> badType = {'<', 1, 'R', 1, 1, 'K', 10, 0, '>'};
    Check(!prisonmp::DeserializeDirectoryBinary(badType.data(), badType.size(), decoded, error));
    const std::vector<uint8_t> hugeCount = {'<', 1, 'R', 0xff, 0xff, 0xff, 0xff, 0x7f, 0, '>'};
    Check(!prisonmp::DeserializeDirectoryBinary(hugeCount.data(), hugeCount.size(), decoded, error));
    std::vector<uint8_t> deep;
    for (int i = 0; i < 100; ++i) {
        deep.insert(deep.end(), {'<', 1, 'D', 0, 1});
    }
    Check(!prisonmp::DeserializeDirectoryBinary(deep.data(), deep.size(), decoded, error));
}

PRISONMP_TEST(world_stock_block_has_the_reversed_length_trailer) {
    std::vector<uint8_t> raw(98602);
    for (size_t i = 0; i < raw.size(); ++i) {
        raw[i] = static_cast<uint8_t>((i * 31u) % 251u);
    }
    std::vector<uint8_t> block;
    std::string error;
    Check(prisonmp::CompressStockBlock(raw, block, error));
    Check(block.size() > 6);
    if (block.size() > 6) {
        Check(block[0] == 0x78);
        Check(block[block.size() - 1] == 0x04 && block[block.size() - 2] == 0x2a &&
              block[block.size() - 3] == 0x81 && block[block.size() - 4] == 0x01);
    }
    std::vector<uint8_t> back;
    Check(prisonmp::DecompressStockBlock(block, back, error));
    Check(back == raw);

    const std::vector<uint8_t> empty;
    Check(prisonmp::CompressStockBlock(empty, block, error));
    Check(block.back() == 0x00);
    Check(prisonmp::DecompressStockBlock(block, back, error) && back.empty());

    std::vector<uint8_t> corrupt = block;
    corrupt[2] ^= 0xff;
    Check(!prisonmp::DecompressStockBlock(corrupt, back, error));
    const std::vector<uint8_t> lying = {0x78, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01, 0x05, 0x02};
    Check(!prisonmp::DecompressStockBlock(lying, back, error));
}

PRISONMP_TEST(world_content_token_round_trips_the_mask) {
    for (uint32_t mask = 0; mask <= prisonmp::kStockContentMaskBits; mask += 97) {
        for (const int32_t chunks : {1, 36, 2048}) {
            const int32_t token = prisonmp::EncodeSaveContentToken(chunks, mask);
            Check(prisonmp::DecodeSaveContentToken(chunks, token) == mask);
        }
    }
    const int32_t token = prisonmp::EncodeSaveContentToken(36, 4);
    const int32_t sum = prisonmp::kStandaloneRoomViewSize30 + prisonmp::kStandaloneRoomViewSize50;
    const int32_t mixed = prisonmp::kStandaloneRoomViewSize50 * sum * sum + 36;
    Check(((mixed ^ sum ^ token) / sum) - 0x1650 == 4);
}

PRISONMP_TEST(world_snapshot_chunks_a_full_save) {
    Directory root = Parse(kSampleSave);
    for (int i = 0; i < 4000; ++i) {
        Directory cell;
        cell.name = std::to_string(i) + " " + std::to_string(i * 7);
        DirectoryData item;
        item.name = "Con";
        item.type = DirectoryType::Float;
        item.floatValue = static_cast<float>(i) * 0.37f;
        cell.data.push_back(item);
        root.subdirs.push_back(cell);
    }
    prisonmp::WorldSnapshot snapshot;
    std::string error;
    Check(prisonmp::BuildWorldSnapshot(root, snapshot, error));
    Check(!snapshot.chunks.empty());
    size_t total = 0;
    for (size_t i = 0; i < snapshot.chunks.size(); ++i) {
        total += snapshot.chunks[i].size();
        if (i + 1 < snapshot.chunks.size()) {
            Check(snapshot.chunks[i].size() == prisonmp::kStockSaveChunkBytes);
        }
    }
    Check(total == snapshot.block.size());
    Check(snapshot.sha256 == prisonmp::Sha256Hex(snapshot.block.data(), snapshot.block.size()));
    std::vector<uint8_t> raw;
    Check(prisonmp::DecompressStockBlock(snapshot.block, raw, error));
    Check(raw.size() == snapshot.uncompressedBytes);
    Directory decoded;
    Check(prisonmp::DeserializeDirectoryBinary(raw.data(), raw.size(), decoded, error));
    Check(decoded.name == "FullSave");
    root.name = "FullSave";
    Check(SameTree(root, decoded));
}
