#include "prisonmp/workshop.h"

#include "prisonmp/crypto.h"
#include "prisonmp/mod_sync.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace prisonmp {

namespace fs = std::filesystem;

namespace {

constexpr const char* kStampDir = ".prisonmp-workshop";
constexpr const char* kDetailsUrl = "https://api.steampowered.com/ISteamRemoteStorage/GetPublishedFileDetails/v1/";
constexpr size_t kMaxDetailsBytes = 4 * 1024 * 1024;

// Free text from Steam as one log value: no quotes or control characters.
std::string LogText(std::string text) {
    for (char& c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == '"' || c == 0x7F) {
            c = ' ';
        }
    }
    return text.substr(0, 120);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
    return text;
}

// A small JSON reader for the details response.
struct Json {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;

    const Json* Member(std::string_view key) const {
        for (const auto& member : members) {
            if (member.first == key) {
                return &member.second;
            }
        }
        return nullptr;
    }
};

class JsonReader {
public:
    explicit JsonReader(std::string_view text) : text_(text) {}

    bool Document(Json& out) {
        if (!Value(out, 0)) {
            return false;
        }
        Space();
        return pos_ == text_.size();
    }

private:
    void Space() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' ||
                                       text_[pos_] == '\r')) {
            ++pos_;
        }
    }

    static void AppendUtf8(std::string& out, uint32_t code) {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    bool Hex4(uint32_t& code) {
        if (pos_ + 4 > text_.size()) {
            return false;
        }
        code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            code <<= 4;
            if (c >= '0' && c <= '9') {
                code |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                code |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                code |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    bool String(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') {
            return false;
        }
        ++pos_;
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') {
                return true;
            }
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) {
                return false;
            }
            const char e = text_[pos_++];
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                uint32_t code = 0;
                if (!Hex4(code)) {
                    return false;
                }
                if (code >= 0xD800 && code < 0xDC00 && pos_ + 6 <= text_.size() && text_[pos_] == '\\' &&
                    text_[pos_ + 1] == 'u') {
                    pos_ += 2;
                    uint32_t low = 0;
                    if (!Hex4(low)) {
                        return false;
                    }
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                }
                AppendUtf8(out, code);
                break;
            }
            default:
                return false;
            }
        }
        return false;
    }

    bool Value(Json& out, int depth) {
        if (depth > 32) {
            return false;
        }
        Space();
        if (pos_ >= text_.size()) {
            return false;
        }
        const char c = text_[pos_];
        if (c == '"') {
            out.kind = Json::Kind::String;
            return String(out.text);
        }
        if (c == '{') {
            out.kind = Json::Kind::Object;
            ++pos_;
            Space();
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (true) {
                Space();
                std::string key;
                if (!String(key)) {
                    return false;
                }
                Space();
                if (pos_ >= text_.size() || text_[pos_] != ':') {
                    return false;
                }
                ++pos_;
                Json value;
                if (!Value(value, depth + 1)) {
                    return false;
                }
                out.members.emplace_back(std::move(key), std::move(value));
                Space();
                if (pos_ < text_.size() && text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < text_.size() && text_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                return false;
            }
        }
        if (c == '[') {
            out.kind = Json::Kind::Array;
            ++pos_;
            Space();
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (true) {
                Json value;
                if (!Value(value, depth + 1)) {
                    return false;
                }
                out.items.push_back(std::move(value));
                Space();
                if (pos_ < text_.size() && text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < text_.size() && text_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                return false;
            }
        }
        const size_t start = pos_;
        while (pos_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[pos_])) || text_[pos_] == '-' ||
                                       text_[pos_] == '+' || text_[pos_] == '.')) {
            ++pos_;
        }
        out.text = std::string(text_.substr(start, pos_ - start));
        if (out.text == "null") {
            out.kind = Json::Kind::Null;
        } else if (out.text == "true" || out.text == "false") {
            out.kind = Json::Kind::Bool;
        } else if (!out.text.empty() && (std::isdigit(static_cast<unsigned char>(out.text[0])) || out.text[0] == '-')) {
            out.kind = Json::Kind::Number;
        } else {
            return false;
        }
        return true;
    }

    std::string_view text_;
    size_t pos_ = 0;
};

bool ParseUnsigned(std::string_view text, uint64_t& value) {
    if (text.empty() || text.size() > 20) {
        return false;
    }
    uint64_t result = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (result > (UINT64_MAX - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    value = result;
    return true;
}

uint64_t NumberMember(const Json& object, std::string_view key) {
    const Json* member = object.Member(key);
    uint64_t value = 0;
    if (member != nullptr && (member->kind == Json::Kind::Number || member->kind == Json::Kind::String)) {
        ParseUnsigned(member->text, value);
    }
    return value;
}

std::string StringMember(const Json& object, std::string_view key) {
    const Json* member = object.Member(key);
    return member != nullptr && member->kind == Json::Kind::String ? member->text : std::string();
}

uint16_t U16At(const std::vector<uint8_t>& data, size_t at) {
    return static_cast<uint16_t>(data[at] | (data[at + 1] << 8));
}

uint32_t U32At(const std::vector<uint8_t>& data, size_t at) {
    return static_cast<uint32_t>(data[at]) | (static_cast<uint32_t>(data[at + 1]) << 8) |
           (static_cast<uint32_t>(data[at + 2]) << 16) | (static_cast<uint32_t>(data[at + 3]) << 24);
}

bool WriteWholeFile(const fs::path& path, const uint8_t* data, size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (size > 0) {
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }
    out.close();
    return static_cast<bool>(out);
}

bool ReadWholeFile(const fs::path& path, uint64_t maxBytes, std::vector<uint8_t>& out) {
    std::error_code ec;
    const uint64_t size = static_cast<uint64_t>(fs::file_size(path, ec));
    if (ec || size > maxBytes) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    out.assign(static_cast<size_t>(size), 0);
    return in && (size == 0 || in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size)));
}

// The content id of a CDN URL: .../ugc/<id>/<hash>/.
std::string UrlContentId(const std::string& url) {
    constexpr std::string_view kPrefix = "https://cdn.steamusercontent.com/ugc/";
    if (url.compare(0, kPrefix.size(), kPrefix) != 0) {
        return {};
    }
    const std::string rest = url.substr(kPrefix.size());
    const std::string id = rest.substr(0, rest.find('/'));
    uint64_t value = 0;
    return ParseUnsigned(id, value) ? id : std::string();
}

#ifdef _WIN32
std::wstring Widen(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

struct HttpHandle {
    HINTERNET handle = nullptr;
    ~HttpHandle() {
        if (handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
    }
};

bool HttpRequest(const std::string& url, const std::string* form, uint64_t maxBytes, std::vector<uint8_t>& body,
                 std::string& error) {
    body.clear();
    const std::wstring wideUrl = Widen(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256] = {};
    wchar_t path[2048] = {};
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
        error = "bad url";
        return false;
    }
    HttpHandle session{WinHttpOpen(L"PrisonMP", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0)};
    if (session.handle == nullptr) {
        error = "WinHttpOpen failed " + std::to_string(GetLastError());
        return false;
    }
    WinHttpSetTimeouts(session.handle, 15000, 15000, 30000, 60000);
    HttpHandle connection{WinHttpConnect(session.handle, host, parts.nPort, 0)};
    HttpHandle request{connection.handle != nullptr
                           ? WinHttpOpenRequest(connection.handle, form != nullptr ? L"POST" : L"GET", path, nullptr,
                                                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                           : nullptr};
    if (request.handle == nullptr) {
        error = "cannot open request " + std::to_string(GetLastError());
        return false;
    }
    const wchar_t* headers = form != nullptr ? L"Content-Type: application/x-www-form-urlencoded\r\n" : nullptr;
    const BOOL sent = WinHttpSendRequest(
        request.handle, headers, headers != nullptr ? static_cast<DWORD>(-1L) : 0,
        form != nullptr ? const_cast<char*>(form->data()) : WINHTTP_NO_REQUEST_DATA,
        form != nullptr ? static_cast<DWORD>(form->size()) : 0, form != nullptr ? static_cast<DWORD>(form->size()) : 0,
        0);
    if (!sent || !WinHttpReceiveResponse(request.handle, nullptr)) {
        error = "request failed " + std::to_string(GetLastError());
        return false;
    }
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
        error = "http status " + std::to_string(status);
        return false;
    }
    while (true) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.handle, &available)) {
            error = "read failed " + std::to_string(GetLastError());
            return false;
        }
        if (available == 0) {
            return true;
        }
        if (body.size() + available > maxBytes) {
            error = "response larger than " + std::to_string(maxBytes) + " bytes";
            return false;
        }
        const size_t at = body.size();
        body.resize(at + available);
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, body.data() + at, available, &read)) {
            error = "read failed " + std::to_string(GetLastError());
            return false;
        }
        body.resize(at + read);
    }
}
#else
bool HttpRequest(const std::string& url, const std::string* form, uint64_t maxBytes, std::vector<uint8_t>& body,
                 std::string& error) {
    body.clear();
    int pipeFds[2];
    if (pipe(pipeFds) != 0) {
        error = "pipe failed";
        return false;
    }
    const std::string limit = std::to_string(maxBytes);
    std::vector<std::string> args = {"curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https",
                                     "--max-time", "600", "--max-filesize", limit};
    if (form != nullptr) {
        args.push_back("--data-binary");
        args.push_back(*form);
    }
    args.push_back("--");
    args.push_back(url);
    std::vector<char*> argv;
    for (std::string& arg : args) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);
    const pid_t child = fork();
    if (child < 0) {
        close(pipeFds[0]);
        close(pipeFds[1]);
        error = "fork failed";
        return false;
    }
    if (child == 0) {
        dup2(pipeFds[1], 1);
        close(pipeFds[0]);
        close(pipeFds[1]);
        execvp("curl", argv.data());
        _exit(127);
    }
    close(pipeFds[1]);
    bool tooLarge = false;
    uint8_t buffer[65536];
    while (true) {
        const ssize_t got = read(pipeFds[0], buffer, sizeof(buffer));
        if (got <= 0) {
            break;
        }
        if (body.size() + static_cast<size_t>(got) > maxBytes) {
            tooLarge = true;
            break;
        }
        body.insert(body.end(), buffer, buffer + got);
    }
    close(pipeFds[0]);
    int status = 0;
    waitpid(child, &status, 0);
    if (tooLarge) {
        error = "response larger than " + limit + " bytes";
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        error = WIFEXITED(status) && WEXITSTATUS(status) == 127 ? "the curl tool is not installed"
                                                                 : "curl failed (" + std::to_string(status) + ")";
        return false;
    }
    return true;
}
#endif

} // namespace

bool ParseWorkshopId(std::string_view name, uint64_t& id) {
    uint64_t value = 0;
    if (!ParseUnsigned(name, value) || value == 0) {
        return false;
    }
    id = value;
    return true;
}

std::string WorkshopDetailsForm(const std::vector<uint64_t>& ids) {
    std::string form = "itemcount=" + std::to_string(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        form += "&publishedfileids%5B" + std::to_string(i) + "%5D=" + std::to_string(ids[i]);
    }
    return form;
}

bool ParseWorkshopDetails(std::string_view json, const std::vector<uint64_t>& ids, std::vector<WorkshopItem>& items,
                          std::string& error) {
    Json root;
    if (!JsonReader(json).Document(root) || root.kind != Json::Kind::Object) {
        error = "workshop details are not JSON";
        return false;
    }
    const Json* response = root.Member("response");
    const Json* list = response != nullptr ? response->Member("publishedfiledetails") : nullptr;
    if (list == nullptr || list->kind != Json::Kind::Array) {
        error = "workshop details response has no item list";
        return false;
    }
    items.clear();
    for (const uint64_t id : ids) {
        WorkshopItem item;
        item.id = id;
        item.problem = "not in the response";
        for (const Json& entry : list->items) {
            if (entry.kind != Json::Kind::Object || NumberMember(entry, "publishedfileid") != id) {
                continue;
            }
            item.title = StringMember(entry, "title");
            item.fileUrl = StringMember(entry, "file_url");
            item.fileSize = NumberMember(entry, "file_size");
            item.timeUpdated = NumberMember(entry, "time_updated");
            if (NumberMember(entry, "result") != 1) {
                item.problem = "not found (result " + std::to_string(NumberMember(entry, "result")) + ")";
            } else if (NumberMember(entry, "consumer_app_id") != kPrisonArchitectAppId) {
                item.problem = "not a Prison Architect item";
            } else if (NumberMember(entry, "banned") != 0) {
                item.problem = "banned";
            } else if (!IsValidWorkshopUrl(item.fileUrl)) {
                item.problem = "no file on Steam's CDN";
            } else {
                item.usable = true;
                item.problem.clear();
            }
            break;
        }
        items.push_back(std::move(item));
    }
    return true;
}

bool ReadZipDirectory(const std::vector<uint8_t>& zip, std::vector<ZipEntry>& entries, std::string& error) {
    entries.clear();
    constexpr size_t kEndSize = 22;
    if (zip.size() < kEndSize) {
        error = "not a zip";
        return false;
    }
    size_t end = SIZE_MAX;
    const size_t lowest = zip.size() > kEndSize + 65535 ? zip.size() - kEndSize - 65535 : 0;
    for (size_t at = zip.size() - kEndSize + 1; at-- > lowest;) {
        if (U32At(zip, at) == 0x06054b50) {
            end = at;
            break;
        }
    }
    if (end == SIZE_MAX) {
        error = "not a zip";
        return false;
    }
    const uint16_t disk = U16At(zip, end + 4);
    const uint16_t count = U16At(zip, end + 10);
    const uint32_t directorySize = U32At(zip, end + 12);
    const uint32_t directoryOffset = U32At(zip, end + 16);
    if (disk != 0 || count == 0xFFFF || directoryOffset == 0xFFFFFFFFu ||
        static_cast<uint64_t>(directoryOffset) + directorySize > end) {
        error = "unsupported zip (split or zip64)";
        return false;
    }
    if (count > kMaxModFiles) {
        error = "zip has more than " + std::to_string(kMaxModFiles) + " entries";
        return false;
    }
    size_t at = directoryOffset;
    for (uint16_t i = 0; i < count; ++i) {
        if (at + 46 > end || U32At(zip, at) != 0x02014b50) {
            error = "broken zip directory";
            return false;
        }
        const uint16_t flags = U16At(zip, at + 8);
        ZipEntry entry;
        entry.method = U16At(zip, at + 10);
        entry.crc = U32At(zip, at + 16);
        entry.compressedSize = U32At(zip, at + 20);
        entry.size = U32At(zip, at + 24);
        const uint16_t nameLength = U16At(zip, at + 28);
        const uint16_t extraLength = U16At(zip, at + 30);
        const uint16_t commentLength = U16At(zip, at + 32);
        entry.localOffset = U32At(zip, at + 42);
        if (at + 46 + nameLength > end) {
            error = "broken zip directory";
            return false;
        }
        entry.path.assign(reinterpret_cast<const char*>(zip.data() + at + 46), nameLength);
        at += 46 + static_cast<size_t>(nameLength) + extraLength + commentLength;
        std::replace(entry.path.begin(), entry.path.end(), '\\', '/');
        if (!entry.path.empty() && entry.path.back() == '/') {
            continue;
        }
        if ((flags & 1) != 0) {
            error = "encrypted zip entry " + entry.path;
            return false;
        }
        if (entry.size == 0xFFFFFFFFu || entry.compressedSize == 0xFFFFFFFFu || entry.localOffset == 0xFFFFFFFFu) {
            error = "unsupported zip (zip64)";
            return false;
        }
        entries.push_back(std::move(entry));
    }
    return true;
}

bool InflateZipEntry(const std::vector<uint8_t>& zip, const ZipEntry& entry, std::vector<uint8_t>& out,
                     std::string& error) {
    out.clear();
    const uint64_t local = entry.localOffset;
    if (local + 30 > zip.size() || U32At(zip, static_cast<size_t>(local)) != 0x04034b50) {
        error = "broken zip entry " + entry.path;
        return false;
    }
    const uint64_t data = local + 30 + U16At(zip, static_cast<size_t>(local + 26)) +
                          U16At(zip, static_cast<size_t>(local + 28));
    if (data + entry.compressedSize > zip.size() || entry.size > kMaxModFileBytes) {
        error = "broken zip entry " + entry.path;
        return false;
    }
    const uint8_t* source = zip.data() + data;
    if (entry.method == 0) {
        if (entry.compressedSize != entry.size) {
            error = "broken zip entry " + entry.path;
            return false;
        }
        out.assign(source, source + entry.size);
    } else if (entry.method == 8) {
        // One extra byte of room shows a stream longer than the entry says.
        out.resize(static_cast<size_t>(entry.size) + 1);
        z_stream stream{};
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
            error = "inflate init failed";
            return false;
        }
        stream.next_in = const_cast<Bytef*>(source);
        stream.avail_in = static_cast<uInt>(entry.compressedSize);
        stream.next_out = out.data();
        stream.avail_out = static_cast<uInt>(out.size());
        const int status = inflate(&stream, Z_FINISH);
        const size_t produced = out.size() - stream.avail_out;
        inflateEnd(&stream);
        out.resize(static_cast<size_t>(entry.size));
        if (status != Z_STREAM_END || produced != entry.size) {
            error = "cannot inflate " + entry.path;
            return false;
        }
    } else {
        error = "unsupported compression in " + entry.path;
        return false;
    }
    uLong crc = crc32(0L, Z_NULL, 0);
    size_t done = 0;
    while (done < out.size()) {
        const size_t take = (std::min)(out.size() - done, size_t{1} << 30);
        crc = crc32(crc, out.data() + done, static_cast<uInt>(take));
        done += take;
    }
    if (static_cast<uint32_t>(crc) != entry.crc) {
        error = "CRC mismatch in " + entry.path;
        return false;
    }
    return true;
}

bool ExtractWorkshopZip(const std::vector<uint8_t>& zip, const fs::path& dir, std::string& error) {
    std::vector<ZipEntry> entries;
    if (!ReadZipDirectory(zip, entries, error)) {
        return false;
    }
    uint64_t total = 0;
    std::set<std::string> seen;
    for (const ZipEntry& entry : entries) {
        if (!IsValidModPath(entry.path)) {
            error = "unsupported file path in zip: " + entry.path;
            return false;
        }
        if (!seen.insert(Lower(entry.path)).second) {
            error = "zip holds " + entry.path + " twice";
            return false;
        }
        if (entry.size > kMaxModFileBytes || entry.size > kMaxModSetBytes - total) {
            error = "zip entry too large: " + entry.path;
            return false;
        }
        total += entry.size;
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        error = "cannot create " + dir.string() + ": " + ec.message();
        return false;
    }
    std::vector<uint8_t> bytes;
    for (const ZipEntry& entry : entries) {
        if (!InflateZipEntry(zip, entry, bytes, error)) {
            return false;
        }
        const fs::path target = dir / fs::path(entry.path);
        fs::create_directories(target.parent_path(), ec);
        if (ec || !WriteWholeFile(target, bytes.data(), bytes.size())) {
            error = "cannot write " + entry.path;
            return false;
        }
    }
    return true;
}

bool ImportWorkshopZip(const std::vector<uint8_t>& zip, const ModEntry& mod, const fs::path& cacheDir,
                       WorkshopImport& result, std::string& error) {
    result = WorkshopImport{};
    std::vector<ZipEntry> entries;
    if (!ReadZipDirectory(zip, entries, error)) {
        return false;
    }
    std::map<std::string, const ZipEntry*> byPath;
    for (const ZipEntry& entry : entries) {
        byPath.emplace(Lower(entry.path), &entry);
    }
    std::error_code ec;
    fs::create_directories(cacheDir, ec);
    std::set<Sha256Digest> done;
    std::vector<uint8_t> bytes;
    for (const ModFile& file : mod.files) {
        const fs::path cached = ModCachePath(cacheDir, file.hash);
        if (done.count(file.hash) != 0 || fs::exists(cached, ec)) {
            continue;
        }
        const auto it = byPath.find(Lower(file.path));
        if (it == byPath.end() || it->second->size != file.size) {
            if (it != byPath.end()) {
                ++result.mismatched;
            }
            continue;
        }
        std::string entryError;
        Sha256Digest digest{};
        if (!InflateZipEntry(zip, *it->second, bytes, entryError) || !Sha256(bytes.data(), bytes.size(), digest) ||
            digest != file.hash) {
            ++result.mismatched;
            continue;
        }
        const fs::path part = cacheDir / (DigestHex(file.hash) + ".workshop.part");
        if (!WriteWholeFile(part, bytes.data(), bytes.size())) {
            fs::remove(part, ec);
            error = "cannot write to the mod cache";
            return false;
        }
        fs::rename(part, cached, ec);
        if (ec) {
            fs::remove(part, ec);
            error = "cannot write to the mod cache";
            return false;
        }
        done.insert(file.hash);
        ++result.files;
        result.bytes += file.size;
    }
    return true;
}

void FetchWorkshopFiles(const ModManifest& manifest, const fs::path& cacheDir, const WorkshopSource& source,
                        WorkshopFetch& result) {
    result = WorkshopFetch{};
    std::error_code ec;
    for (const ModEntry& mod : manifest.mods) {
        if (mod.workshopUrl.empty()) {
            continue;
        }
        uint64_t missingBytes = 0;
        size_t missingFiles = 0;
        for (const ModFile& file : mod.files) {
            if (!fs::exists(ModCachePath(cacheDir, file.hash), ec)) {
                missingBytes += file.size;
                ++missingFiles;
            }
        }
        if (missingFiles == 0) {
            continue;
        }
        uint64_t modBytes = 0;
        for (const ModFile& file : mod.files) {
            modBytes += file.size;
        }
        const uint64_t cap = (std::min)(kMaxWorkshopZipBytes,
                                        modBytes + modBytes / 10 + 1024 * 1024 + 1024 * mod.files.size());
        ++result.items;
        const auto start = std::chrono::steady_clock::now();
        std::vector<uint8_t> zip;
        std::string error;
        WorkshopImport imported;
        if (!source.download(mod.workshopUrl, cap, zip, error) ||
            !ImportWorkshopZip(zip, mod, cacheDir, imported, error)) {
            ++result.failedItems;
            result.log.push_back("event=mod-workshop-failed mod=" + mod.name + " error=\"" + LogText(error) + "\"");
            continue;
        }
        result.downloadedBytes += zip.size();
        result.imported.files += imported.files;
        result.imported.bytes += imported.bytes;
        result.imported.mismatched += imported.mismatched;
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        result.log.push_back("event=mod-workshop-fetched mod=" + mod.name + " zip-bytes=" + std::to_string(zip.size()) +
                             " files=" + std::to_string(imported.files) + " of=" + std::to_string(missingFiles) +
                             " bytes=" + std::to_string(imported.bytes) + " of-bytes=" + std::to_string(missingBytes) +
                             " mismatched=" + std::to_string(imported.mismatched) + " ms=" + std::to_string(ms));
    }
}

WorkshopSource SteamWorkshopSource() {
    WorkshopSource source;
    source.details = [](const std::string& form, std::string& json, std::string& error) {
        std::vector<uint8_t> body;
        if (!HttpRequest(kDetailsUrl, &form, kMaxDetailsBytes, body, error)) {
            return false;
        }
        json.assign(body.begin(), body.end());
        return true;
    };
    source.download = [](const std::string& url, uint64_t maxBytes, std::vector<uint8_t>& body, std::string& error) {
        if (!IsValidWorkshopUrl(url)) {
            error = "not a Steam CDN url";
            return false;
        }
        return HttpRequest(url, nullptr, maxBytes, body, error);
    };
    return source;
}

WorkshopSource MirrorWorkshopSource(const fs::path& dir) {
    WorkshopSource source;
    source.details = [dir](const std::string&, std::string& json, std::string& error) {
        std::vector<uint8_t> body;
        if (!ReadWholeFile(dir / "details.json", kMaxDetailsBytes, body)) {
            error = "cannot read " + (dir / "details.json").string();
            return false;
        }
        json.assign(body.begin(), body.end());
        return true;
    };
    source.download = [dir](const std::string& url, uint64_t maxBytes, std::vector<uint8_t>& body,
                             std::string& error) {
        const std::string id = UrlContentId(url);
        if (id.empty() || !ReadWholeFile(dir / (id + ".zip"), maxBytes, body)) {
            error = "no mirror file for " + url;
            return false;
        }
        return true;
    };
    return source;
}

bool SyncWorkshopMods(const fs::path& root, const std::vector<std::string>& mods, bool fetch,
                      const WorkshopSource& source, std::map<std::string, std::string>& urls,
                      std::vector<std::string>& log, std::string& error) {
    urls.clear();
    std::vector<uint64_t> ids;
    std::vector<std::string> names;
    for (const std::string& name : mods) {
        uint64_t id = 0;
        if (ParseWorkshopId(name, id)) {
            ids.push_back(id);
            names.push_back(name);
        }
    }
    if (ids.empty()) {
        return true;
    }
    std::error_code ec;
    const fs::path stamps = root / kStampDir;
    std::vector<WorkshopItem> items;
    std::string lookupError;
    bool looked = false;
    if (fetch) {
        std::string json;
        looked = source.details(WorkshopDetailsForm(ids), json, lookupError) &&
                 ParseWorkshopDetails(json, ids, items, lookupError);
        if (!looked) {
            log.push_back("event=workshop-lookup-failed error=\"" + LogText(lookupError) + "\"");
        }
    }
    for (size_t i = 0; i < ids.size(); ++i) {
        const std::string& name = names[i];
        const fs::path folder = root / name;
        const fs::path stampPath = stamps / name;
        const bool haveFolder = fs::is_directory(folder, ec);
        std::string stamp;
        {
            std::vector<uint8_t> bytes;
            if (ReadWholeFile(stampPath, 4096, bytes)) {
                stamp.assign(bytes.begin(), bytes.end());
            }
        }
        const bool ours = !stamp.empty();
        if (haveFolder && !ours) {
            log.push_back("event=workshop-local id=" + name + " reason=no-stamp");
            continue;
        }
        if (!looked) {
            if (!haveFolder) {
                error = "mod " + name + ": workshop item not fetched" +
                        (fetch ? ": " + lookupError : std::string(" (workshop_fetch=0)"));
                return false;
            }
            log.push_back("event=workshop-cached id=" + name + " reason=" + (fetch ? "lookup-failed" : "fetch-off"));
            continue;
        }
        const WorkshopItem& item = items[i];
        if (!item.usable) {
            if (!haveFolder) {
                error = "mod " + name + ": workshop item " + item.problem;
                return false;
            }
            log.push_back("event=workshop-cached id=" + name + " reason=\"" + LogText(item.problem) + "\"");
            continue;
        }
        const std::string wanted = std::to_string(item.timeUpdated) + " " + item.fileUrl + "\n";
        if (haveFolder && stamp == wanted) {
            urls[name] = item.fileUrl;
            log.push_back("event=workshop-current id=" + name + " updated=" + std::to_string(item.timeUpdated));
            continue;
        }
        const auto start = std::chrono::steady_clock::now();
        std::vector<uint8_t> zip;
        std::string fetchError;
        const fs::path fresh = root / (name + ".prisonmp-new");
        fs::remove_all(fresh, ec);
        const bool fetched =
            source.download(item.fileUrl, kMaxWorkshopZipBytes, zip, fetchError) &&
            ExtractWorkshopZip(zip, fresh, fetchError);
        if (!fetched) {
            fs::remove_all(fresh, ec);
            if (!haveFolder) {
                error = "mod " + name + ": cannot fetch workshop item: " + fetchError;
                return false;
            }
            log.push_back("event=workshop-cached id=" + name + " reason=\"fetch failed: " + LogText(fetchError) + "\"");
            continue;
        }
        fs::remove_all(folder, ec);
        fs::rename(fresh, folder, ec);
        if (ec) {
            error = "mod " + name + ": cannot replace its folder: " + ec.message();
            return false;
        }
        fs::create_directories(stamps, ec);
        if (!WriteWholeFile(stampPath, reinterpret_cast<const uint8_t*>(wanted.data()), wanted.size())) {
            error = "mod " + name + ": cannot write its workshop stamp";
            return false;
        }
        urls[name] = item.fileUrl;
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        log.push_back("event=workshop-fetched id=" + name + " bytes=" + std::to_string(zip.size()) +
                      " updated=" + std::to_string(item.timeUpdated) + " ms=" + std::to_string(ms) + " title=\"" +
                      LogText(item.title) + "\"");
    }
    return true;
}

} // namespace prisonmp
