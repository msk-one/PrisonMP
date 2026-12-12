#include "prisonmp/mod_sync.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <string_view>
#include <system_error>

namespace prisonmp {

namespace fs = std::filesystem;

namespace {

bool HashFile(const fs::path& path, uint64_t expectedSize, Sha256Digest& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    Sha256Stream stream;
    std::vector<uint8_t> buffer(256 * 1024);
    uint64_t total = 0;
    while (in) {
        in.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        stream.Update(buffer.data(), static_cast<size_t>(got));
        total += static_cast<uint64_t>(got);
    }
    if (in.bad() || total != expectedSize) {
        return false;
    }
    out = stream.Final();
    return true;
}

bool PlaceFile(const fs::path& source, const fs::path& target, std::string& error) {
    std::error_code ec;
    fs::create_hard_link(source, target, ec);
    if (!ec) {
        return true;
    }
    ec.clear();
    fs::copy_file(source, target, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "cannot place " + target.filename().string() + ": " + ec.message();
        return false;
    }
    return true;
}

bool HasMarker(const fs::path& folder) {
    std::error_code ec;
    return fs::is_regular_file(folder / kModMarkerFile, ec);
}

bool ReadSmallFile(const fs::path& path, std::string& out) {
    constexpr uint64_t kMaxManifestTextBytes = 1024 * 1024;
    std::error_code ec;
    const uint64_t size = static_cast<uint64_t>(fs::file_size(path, ec));
    if (ec || size > kMaxManifestTextBytes) {
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    out.assign(static_cast<size_t>(size), '\0');
    return in && (size == 0 || in.read(out.data(), static_cast<std::streamsize>(size)));
}

std::string LowerText(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
    return text;
}

fs::path AsideRoot(const fs::path& modsDir) {
    fs::path dir = modsDir.lexically_normal();
    if (dir.filename().empty()) {
        dir = dir.parent_path();
    }
    return dir.parent_path() / (dir.filename().string() + kModOwnSuffix);
}

std::vector<std::string_view> LineTokens(std::string_view line) {
    std::vector<std::string_view> tokens;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
            ++i;
        }
        const size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
            ++i;
        }
        if (i > start) {
            tokens.push_back(line.substr(start, i - start));
        }
    }
    return tokens;
}

} // namespace

std::string ParseModGameName(std::string_view text) {
    int depth = 0;
    size_t lineStart = 0;
    while (lineStart <= text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) {
            lineEnd = text.size();
        }
        std::string_view line = text.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::vector<std::string_view> tokens = LineTokens(line);
        if (tokens.empty()) {
            continue;
        }
        if (tokens.front() == "BEGIN") {
            depth += tokens.size() > 1 && tokens.back() == "END" ? 0 : 1;
            continue;
        }
        if (tokens.front() == "END") {
            depth = (std::max)(0, depth - 1);
            continue;
        }
        if (depth != 0 || tokens.front() != "Name") {
            continue;
        }
        std::string_view rest = line.substr(line.find("Name") + 4);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
            rest.remove_prefix(1);
        }
        if (!rest.empty() && rest.front() == '"') {
            rest.remove_prefix(1);
            return std::string(rest.substr(0, rest.find('"')));
        }
        return std::string(rest.substr(0, rest.find_first_of(" \t")));
    }
    return {};
}

bool BuildModManifest(const fs::path& root, const std::vector<std::string>& names, ModManifest& out,
                      std::string& error) {
    ModManifest manifest;
    uint64_t total = 0;
    size_t files = 0;
    for (const std::string& name : names) {
        if (!IsValidModName(name)) {
            error = "invalid mod name '" + name + "'";
            return false;
        }
        const fs::path folder = root / name;
        std::error_code ec;
        if (!fs::is_directory(folder, ec)) {
            error = "mod " + name + ": folder not found";
            return false;
        }
        ModEntry mod;
        mod.name = name;
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::directory_entry& entry = *it;
            if (entry.is_symlink(ec)) {
                error = "mod " + name + ": links are not supported: " +
                        fs::relative(entry.path(), folder, ec).generic_string();
                return false;
            }
            if (entry.is_directory(ec)) {
                continue;
            }
            const std::string path = fs::relative(entry.path(), folder, ec).generic_string();
            if (!entry.is_regular_file(ec)) {
                error = "mod " + name + ": not a regular file: " + path;
                return false;
            }
            if (!IsValidModPath(path)) {
                error = "mod " + name + ": unsupported file path: " + path;
                return false;
            }
            ModFile file;
            file.path = path;
            file.size = static_cast<uint64_t>(entry.file_size(ec));
            if (ec || file.size > kMaxModFileBytes || file.size > kMaxModSetBytes - total) {
                error = "mod " + name + ": file too large: " + path;
                return false;
            }
            if (++files > kMaxModFiles) {
                error = "mod set has more than " + std::to_string(kMaxModFiles) + " files";
                return false;
            }
            if (!HashFile(entry.path(), file.size, file.hash)) {
                error = "mod " + name + ": cannot read " + path;
                return false;
            }
            total += file.size;
            mod.files.push_back(std::move(file));
        }
        if (ec) {
            error = "mod " + name + ": " + ec.message();
            return false;
        }
        std::sort(mod.files.begin(), mod.files.end(),
                  [](const ModFile& a, const ModFile& b) { return a.path < b.path; });
        const auto manifestFile = std::find_if(mod.files.begin(), mod.files.end(),
                                               [](const ModFile& file) { return LowerText(file.path) == "manifest.txt"; });
        std::string text;
        if (manifestFile == mod.files.end()) {
            error = "mod " + name + ": manifest.txt not found";
            return false;
        }
        if (!ReadSmallFile(folder / manifestFile->path, text)) {
            error = "mod " + name + ": cannot read manifest.txt";
            return false;
        }
        mod.gameName = ParseModGameName(text);
        if (mod.gameName.empty()) {
            error = "mod " + name + ": manifest.txt has no Name";
            return false;
        }
        if (!IsValidModGameName(mod.gameName)) {
            error = "mod " + name + ": manifest Name '" + mod.gameName +
                    "' cannot go in the game's mod list (comma, quote, control character, edge space or too long)";
            return false;
        }
        for (const ModEntry& other : manifest.mods) {
            if (LowerText(other.gameName) == LowerText(mod.gameName)) {
                error = "mods " + other.name + " and " + name + " share the manifest Name '" + mod.gameName + "'";
                return false;
            }
        }
        manifest.mods.push_back(std::move(mod));
    }
    if (EncodeModManifestBody(manifest).empty()) {
        error = "mod set breaks a protocol limit (duplicate names or paths, or too large)";
        return false;
    }
    out = std::move(manifest);
    return true;
}

Sha256Digest ModEntryHash(const ModEntry& mod) {
    ModManifest single;
    single.mods.push_back(mod);
    const std::vector<uint8_t> body = EncodeModManifestBody(single);
    Sha256Digest digest{};
    Sha256(body.data(), body.size(), digest);
    return digest;
}

std::string ModEnabledList(const ModManifest& manifest) {
    std::string list;
    for (const ModEntry& mod : manifest.mods) {
        if (!list.empty()) {
            list += ',';
        }
        list += mod.gameName;
    }
    return list;
}

uint64_t ModSetBytes(const ModManifest& manifest) {
    uint64_t total = 0;
    for (const ModEntry& mod : manifest.mods) {
        for (const ModFile& file : mod.files) {
            total += file.size;
        }
    }
    return total;
}

std::map<Sha256Digest, ModFileSource> IndexModFiles(const fs::path& root, const ModManifest& manifest) {
    std::map<Sha256Digest, ModFileSource> index;
    for (const ModEntry& mod : manifest.mods) {
        for (const ModFile& file : mod.files) {
            index.emplace(file.hash, ModFileSource{root / mod.name / fs::path(file.path), file.size});
        }
    }
    return index;
}

fs::path ModCachePath(const fs::path& cacheDir, const Sha256Digest& hash) {
    return cacheDir / DigestHex(hash);
}

std::vector<Sha256Digest> MissingModFiles(const ModManifest& manifest, const fs::path& cacheDir) {
    std::vector<Sha256Digest> missing;
    for (const ModEntry& mod : manifest.mods) {
        for (const ModFile& file : mod.files) {
            if (std::find(missing.begin(), missing.end(), file.hash) != missing.end()) {
                continue;
            }
            std::error_code ec;
            const fs::path cached = ModCachePath(cacheDir, file.hash);
            if (!fs::is_regular_file(cached, ec) || fs::file_size(cached, ec) != file.size || ec) {
                missing.push_back(file.hash);
            }
        }
    }
    return missing;
}

ModFileWriter::~ModFileWriter() {
    Abort();
}

bool ModFileWriter::Begin(const fs::path& cacheDir, const Sha256Digest& hash, uint64_t size, std::string& error) {
    Abort();
    std::error_code ec;
    fs::create_directories(cacheDir, ec);
    cacheDir_ = cacheDir;
    hash_ = hash;
    size_ = size;
    written_ = 0;
    stream_ = Sha256Stream();
    partPath_ = cacheDir / (DigestHex(hash) + ".part");
#ifdef _WIN32
    if (_wfopen_s(&file_, partPath_.c_str(), L"wb") != 0) {
        file_ = nullptr;
    }
#else
    file_ = std::fopen(partPath_.c_str(), "wb");
#endif
    if (file_ == nullptr) {
        error = "cannot create " + partPath_.filename().string();
        return false;
    }
    return true;
}

bool ModFileWriter::Write(const ModFileChunk& chunk, bool& done, std::string& error) {
    done = false;
    if (file_ == nullptr || chunk.file != hash_ || chunk.totalSize != size_ || chunk.offset != written_ ||
        chunk.data.size() > size_ - written_) {
        error = "unexpected mod file chunk";
        return false;
    }
    if (!chunk.data.empty()) {
        if (std::fwrite(chunk.data.data(), 1, chunk.data.size(), file_) != chunk.data.size()) {
            error = "cannot write " + partPath_.filename().string();
            Abort();
            return false;
        }
        stream_.Update(chunk.data.data(), chunk.data.size());
        written_ += chunk.data.size();
    }
    if (written_ < size_) {
        return true;
    }
    const bool closed = std::fclose(file_) == 0;
    file_ = nullptr;
    if (!closed || stream_.Final() != hash_) {
        error = "mod file hash mismatch";
        std::error_code ec;
        fs::remove(partPath_, ec);
        return false;
    }
    std::error_code ec;
    fs::rename(partPath_, ModCachePath(cacheDir_, hash_), ec);
    if (ec) {
        error = "cannot move " + partPath_.filename().string() + " into the cache: " + ec.message();
        fs::remove(partPath_, ec);
        return false;
    }
    done = true;
    return true;
}

void ModFileWriter::Abort() {
    if (file_ != nullptr) {
        std::fclose(file_);
        file_ = nullptr;
        std::error_code ec;
        fs::remove(partPath_, ec);
    }
}

bool ModReceiver::OnManifestChunk(const ModManifestChunk& chunk, std::string& error) {
    if (haveManifest_) {
        error = "mod manifest sent twice";
        return false;
    }
    if (!started_) {
        started_ = true;
        setHash_ = chunk.setHash;
        bodyTotal_ = chunk.totalSize;
        body_.reserve(chunk.totalSize);
    }
    if (chunk.setHash != setHash_ || chunk.totalSize != bodyTotal_ || chunk.offset != body_.size()) {
        error = "mod manifest chunk out of order";
        return false;
    }
    body_.insert(body_.end(), chunk.data.begin(), chunk.data.end());
    if (body_.size() < bodyTotal_) {
        return true;
    }
    Sha256Digest digest{};
    Sha256(body_.data(), body_.size(), digest);
    if (digest != setHash_ || !DecodeModManifestBody(body_.data(), body_.size(), manifest_)) {
        error = "mod manifest does not match its hash";
        return false;
    }
    haveManifest_ = true;
    body_.clear();
    for (const ModEntry& mod : manifest_.mods) {
        for (const ModFile& file : mod.files) {
            sizes_.emplace(file.hash, file.size);
        }
    }
    return true;
}

std::vector<ModFileRequest> ModReceiver::StartRequests() {
    std::vector<ModFileRequest> requests;
    if (!haveManifest_ || requested_) {
        return requests;
    }
    requested_ = true;
    pending_ = MissingModFiles(manifest_, cacheDir_);
    missingFiles_ = pending_.size();
    for (const Sha256Digest& hash : pending_) {
        missingBytes_ += sizes_.at(hash);
    }
    for (size_t i = 0; i < pending_.size(); i += kMaxModFileRequestHashes) {
        ModFileRequest request;
        request.setHash = setHash_;
        const size_t end = (std::min)(pending_.size(), i + kMaxModFileRequestHashes);
        request.files.assign(pending_.begin() + static_cast<std::ptrdiff_t>(i),
                             pending_.begin() + static_cast<std::ptrdiff_t>(end));
        requests.push_back(std::move(request));
    }
    return requests;
}

bool ModReceiver::OnFileChunk(const ModFileChunk& chunk, std::string& error) {
    if (!haveManifest_ || next_ >= pending_.size() || chunk.file != pending_[next_]) {
        error = "unexpected mod file";
        return false;
    }
    if (!writer_.Active()) {
        if (chunk.offset != 0 || chunk.totalSize != sizes_.at(chunk.file) ||
            !writer_.Begin(cacheDir_, chunk.file, chunk.totalSize, error)) {
            if (error.empty()) {
                error = "mod file size mismatch";
            }
            return false;
        }
    }
    bool done = false;
    if (!writer_.Write(chunk, done, error)) {
        return false;
    }
    receivedBytes_ += chunk.data.size();
    if (done) {
        ++receivedFiles_;
        ++next_;
        if (next_ == pending_.size()) {
            pending_.clear();
        }
    }
    return true;
}

bool InstallModSet(const ModManifest& manifest, const fs::path& cacheDir, const fs::path& modsDir,
                   std::string& error) {
    std::error_code ec;
    fs::create_directories(modsDir, ec);
    std::vector<std::string> folders;
    std::vector<std::string> gameNames;
    for (const ModEntry& mod : manifest.mods) {
        folders.push_back(LowerText(mod.name));
        gameNames.push_back(LowerText(mod.gameName));
    }
    std::vector<fs::path> shadowing;
    for (fs::directory_iterator it(modsDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec) || HasMarker(it->path())) {
            continue;
        }
        const std::string folder = LowerText(it->path().filename().string());
        std::string text;
        const std::string gameName =
            ReadSmallFile(it->path() / "manifest.txt", text) ? LowerText(ParseModGameName(text)) : std::string();
        if (std::find(folders.begin(), folders.end(), folder) != folders.end() ||
            (!gameName.empty() && std::find(gameNames.begin(), gameNames.end(), gameName) != gameNames.end())) {
            shadowing.push_back(it->path());
        }
    }
    if (ec) {
        error = "cannot list " + modsDir.string() + ": " + ec.message();
        return false;
    }
    if (!shadowing.empty()) {
        const fs::path asideRoot = AsideRoot(modsDir);
        fs::create_directories(asideRoot, ec);
        for (const fs::path& folder : shadowing) {
            const fs::path aside = asideRoot / folder.filename();
            if (fs::exists(aside, ec)) {
                error = "cannot set aside " + folder.filename().string() + ": " + aside.string() + " already exists";
                return false;
            }
            fs::rename(folder, aside, ec);
            if (ec) {
                error = "cannot set aside " + folder.filename().string() + ": " + ec.message();
                return false;
            }
        }
    }
    for (const ModEntry& mod : manifest.mods) {
        const fs::path target = modsDir / mod.name;
        if (fs::exists(target, ec)) {
            fs::remove_all(target, ec);
            if (ec) {
                error = "mod " + mod.name + ": cannot clear its folder: " + ec.message();
                return false;
            }
        }
        fs::create_directories(target, ec);
        if (ec) {
            error = "mod " + mod.name + ": cannot create its folder: " + ec.message();
            return false;
        }
        {
            std::ofstream marker(target / kModMarkerFile, std::ios::binary | std::ios::trunc);
            marker << DigestHex(ModEntryHash(mod)) << '\n';
            if (!marker) {
                error = "mod " + mod.name + ": cannot write its marker";
                return false;
            }
        }
        for (const ModFile& file : mod.files) {
            const fs::path placed = target / fs::path(file.path);
            fs::create_directories(placed.parent_path(), ec);
            if (ec) {
                error = "mod " + mod.name + ": cannot create folders for " + file.path;
                return false;
            }
            if (!PlaceFile(ModCachePath(cacheDir, file.hash), placed, error)) {
                error = "mod " + mod.name + ": " + error;
                return false;
            }
        }
    }
    return true;
}

ModSwitch DecideModSwitch(const ModSwitchState& state) {
    if (!state.delivered) {
        return ModSwitch::Wait;
    }
    if (state.setRunning) {
        return ModSwitch::ReportActive;
    }
    if (state.worldLoaded || !state.canRescan) {
        return ModSwitch::RestartRequired;
    }
    return state.joinRequested ? ModSwitch::SwitchBeforeWorld : ModSwitch::Wait;
}

bool RestoreModFolders(const fs::path& modsDir, std::string& error) {
    std::error_code ec;
    if (!fs::is_directory(modsDir, ec)) {
        return true;
    }
    std::vector<fs::path> placed;
    for (fs::directory_iterator it(modsDir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec) && HasMarker(it->path())) {
            placed.push_back(it->path());
        }
    }
    if (ec) {
        error = "cannot list " + modsDir.string() + ": " + ec.message();
        return false;
    }
    bool ok = true;
    for (const fs::path& folder : placed) {
        fs::remove_all(folder, ec);
        if (ec) {
            error = "cannot remove " + folder.filename().string() + ": " + ec.message();
            ok = false;
        }
    }
    const fs::path asideRoot = AsideRoot(modsDir);
    if (!fs::is_directory(asideRoot, ec)) {
        return ok;
    }
    std::vector<fs::path> aside;
    for (fs::directory_iterator it(asideRoot, ec), end; !ec && it != end; it.increment(ec)) {
        aside.push_back(it->path());
    }
    for (const fs::path& folder : aside) {
        const fs::path original = modsDir / folder.filename();
        if (fs::exists(original, ec)) {
            error = "cannot restore " + folder.filename().string() + ": it exists in " + modsDir.string();
            ok = false;
            continue;
        }
        fs::rename(folder, original, ec);
        if (ec) {
            error = "cannot restore " + folder.filename().string() + ": " + ec.message();
            ok = false;
        }
    }
    if (ok && fs::is_empty(asideRoot, ec)) {
        fs::remove(asideRoot, ec);
    }
    return ok;
}

} // namespace prisonmp
