// PrisonMP launcher, Linux front end. Prison Architect runs as the Windows
// build through Proton, so the launcher patches that install and starts it
// with "steam -applaunch". Links are handled through a desktop entry for the
// x-scheme-handler/prisonmp MIME type. Dialogs use zenity or kdialog when
// present and always go to stderr as well.

#include <dirent.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "launcher_app.h"
#include "launcher_core.h"

extern char** environ;

namespace fs = std::filesystem;
using namespace prisonmp::launcher;

namespace {

constexpr const char* kDesktopFile = "prisonmp-launcher.desktop";

fs::path Home() {
    const char* home = std::getenv("HOME");
    return home ? fs::path(home) : fs::temp_directory_path();
}

fs::path XdgDir(const char* variable, const char* fallback) {
    const char* value = std::getenv(variable);
    return value && *value ? fs::path(value) : Home() / fallback;
}

fs::path SelfPath() {
    std::error_code error;
    return fs::read_symlink("/proc/self/exe", error);
}

bool OnPath(const std::string& program) {
    const char* path = std::getenv("PATH");
    std::stringstream dirs(path ? path : "");
    std::string dir;
    while (std::getline(dirs, dir, ':')) {
        if (!dir.empty() && access((fs::path(dir) / program).c_str(), X_OK) == 0) {
            return true;
        }
    }
    return false;
}

// Runs argv[0] from PATH without a shell. With output set, captures stdout.
// Returns the exit status, or -1 when it could not run.
int Run(const std::vector<std::string>& argv, std::string* output = nullptr) {
    std::vector<char*> raw;
    for (const auto& arg : argv) {
        raw.push_back(const_cast<char*>(arg.c_str()));
    }
    raw.push_back(nullptr);
    int pipeFds[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (output) {
        if (pipe(pipeFds) != 0) {
            posix_spawn_file_actions_destroy(&actions);
            return -1;
        }
        posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions, pipeFds[0]);
        posix_spawn_file_actions_addclose(&actions, pipeFds[1]);
    }
    pid_t pid = 0;
    const int spawned = posix_spawnp(&pid, raw[0], &actions, nullptr, raw.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (output) {
        close(pipeFds[1]);
        if (spawned == 0) {
            char buffer[512];
            ssize_t got = 0;
            while ((got = read(pipeFds[0], buffer, sizeof(buffer))) > 0) {
                output->append(buffer, static_cast<size_t>(got));
            }
        }
        close(pipeFds[0]);
    }
    if (spawned != 0) {
        return -1;
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status)) {
        return -1;
    }
    return WEXITSTATUS(status);
}

std::string ChompLine(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}

// Desktop entry Exec quoting: the path in double quotes, with double quote,
// backquote, dollar and backslash escaped.
std::string DesktopQuote(const std::string& path) {
    std::string quoted = "\"";
    for (const char c : path) {
        if (c == '"' || c == '`' || c == '$' || c == '\\') {
            quoted += "\\\\";
        }
        quoted.push_back(c);
    }
    return quoted + "\"";
}

class LinuxPlatform : public Platform {
public:
    void ShowError(const std::string& message) override {
        std::cerr << "PrisonMP: " << message << '\n';
        Dialog("--error", message);
    }

    void ShowInfo(const std::string& message) override {
        std::cerr << "PrisonMP: " << message << '\n';
        Dialog("--info", message);
    }

    // The link is in the message.
    void OfferDownload(const std::string& message, const std::string&) override { ShowInfo(message); }

    bool PromptPassword(const std::string& serverName, std::string& password) override {
        std::string output;
        int status = -1;
        if (OnPath("zenity")) {
            status = Run({"zenity", "--password", "--title=PrisonMP: " + serverName}, &output);
        } else if (OnPath("kdialog")) {
            status = Run({"kdialog", "--title", "PrisonMP", "--password", "Join password for " + serverName + ":"},
                         &output);
        } else {
            std::cerr << "PrisonMP: install zenity or kdialog to enter join passwords.\n";
        }
        if (status != 0) {
            return false;
        }
        password = ChompLine(output);
        std::fill(output.begin(), output.end(), '\0');
        return true;
    }

    bool PromptName(const std::string& message, std::string& name) override {
        std::string output;
        int status = -1;
        if (OnPath("zenity")) {
            status = Run({"zenity", "--entry", "--title=PrisonMP", "--text=" + message, "--entry-text=" + name}, &output);
        } else if (OnPath("kdialog")) {
            status = Run({"kdialog", "--title", "PrisonMP", "--inputbox", message, name}, &output);
        } else {
            std::cerr << "PrisonMP: install zenity or kdialog to change your name.\n";
        }
        if (status != 0) {
            return false;
        }
        name = ChompLine(output);
        return true;
    }

    bool AskYesNo(const std::string& question) override {
        if (OnPath("zenity")) {
            return Run({"zenity", "--question", "--no-markup", "--title=PrisonMP", "--text=" + question}) == 0;
        }
        return OnPath("kdialog") && Run({"kdialog", "--title", "PrisonMP", "--yesno", question}) == 0;
    }

    fs::path PromptGameDir() override {
        std::string output;
        int status = -1;
        if (OnPath("zenity")) {
            status = Run({"zenity", "--file-selection", "--directory",
                          "--title=Locate Prison Architect (the folder with Prison Architect64.exe)"},
                         &output);
        } else if (OnPath("kdialog")) {
            status = Run({"kdialog", "--title", "Locate Prison Architect", "--getexistingdirectory",
                          Home().string()},
                         &output);
        }
        return status == 0 ? fs::path(ChompLine(output)) : fs::path();
    }

    std::vector<fs::path> GameDirCandidates() override {
        std::vector<fs::path> candidates;
        for (const fs::path& root : SteamRoots()) {
            std::ifstream vdf(root / "steamapps" / "libraryfolders.vdf");
            std::stringstream text;
            text << vdf.rdbuf();
            for (auto& candidate : CandidateGameDirs(root, ParseSteamLibraryFolders(text.str()), {})) {
                candidates.push_back(std::move(candidate));
            }
        }
        return candidates;
    }

    std::vector<fs::path> SteamLoginUserFiles() override {
        std::vector<fs::path> files;
        for (const fs::path& root : SteamRoots()) {
            files.push_back(root / "config" / "loginusers.vdf");
        }
        return files;
    }

    bool GameRunning() override {
        DIR* proc = opendir("/proc");
        if (!proc) {
            return false;
        }
        bool running = false;
        while (dirent* entry = readdir(proc)) {
            if (entry->d_name[0] < '0' || entry->d_name[0] > '9') {
                continue;
            }
            std::ifstream cmdline(std::string("/proc/") + entry->d_name + "/cmdline", std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(cmdline)), std::istreambuf_iterator<char>());
            if (text.find(kGameExeName) != std::string::npos) {
                running = true;
                break;
            }
        }
        closedir(proc);
        return running;
    }

    // Steam starts the game under the configured Proton version and passes
    // the arguments through; the call returns once Steam has the request.
    bool LaunchGame(const fs::path&, const std::vector<std::string>& arguments, std::string& error) override {
        if (!OnPath("steam")) {
            error = "Steam was not found on PATH.";
            return false;
        }
        std::vector<std::string> argv = {"steam", "-applaunch", kSteamAppId};
        argv.insert(argv.end(), arguments.begin(), arguments.end());
        const int status = Run(argv);
        for (auto& argument : argv) {
            std::fill(argument.begin(), argument.end(), '\0');
        }
        if (status != 0) {
            error = "steam -applaunch failed.";
            return false;
        }
        return true;
    }

    bool RegisterProtocol() override {
        const fs::path applications = XdgDir("XDG_DATA_HOME", ".local/share") / "applications";
        std::error_code error;
        fs::create_directories(applications, error);
        std::ofstream entry(applications / kDesktopFile, std::ios::trunc);
        entry << "[Desktop Entry]\nType=Application\nName=PrisonMP Launcher\n"
              << "Exec=" << DesktopQuote(SelfPath().string()) << " %u\n"
              << "MimeType=x-scheme-handler/prisonmp;\nNoDisplay=true\nTerminal=false\n";
        entry.close();
        if (!entry) {
            return false;
        }
        Run({"update-desktop-database", applications.string()});
        return Run({"xdg-mime", "default", kDesktopFile, "x-scheme-handler/prisonmp"}) == 0;
    }

    void UnregisterProtocol() override {
        const fs::path applications = XdgDir("XDG_DATA_HOME", ".local/share") / "applications";
        std::error_code error;
        fs::remove(applications / kDesktopFile, error);
        Run({"update-desktop-database", applications.string()});
    }

    fs::path DataDir() override { return XdgDir("XDG_STATE_HOME", ".local/state") / "prisonmp"; }

    fs::path BundledProxy() override {
        const fs::path dir = SelfPath().parent_path();
        std::error_code error;
        for (const auto& candidate : {dir / "proxy" / "pops_api.dll", dir / "pops_api.dll"}) {
            if (fs::is_regular_file(candidate, error)) {
                return candidate;
            }
        }
        return {};
    }

private:
    // Steam installs that exist: native, Flatpak and Snap.
    static std::vector<fs::path> SteamRoots() {
        const fs::path home = Home();
        std::vector<fs::path> roots;
        for (const fs::path& root : {home / ".steam/steam", home / ".steam/root", home / ".local/share/Steam",
                                     home / ".var/app/com.valvesoftware.Steam/.local/share/Steam",
                                     home / "snap/steam/common/.local/share/Steam"}) {
            std::error_code error;
            if (fs::is_directory(root, error)) {
                roots.push_back(root);
            }
        }
        return roots;
    }

    void Dialog(const char* kind, const std::string& message) {
        if (OnPath("zenity")) {
            Run({"zenity", kind, "--title=PrisonMP", "--text=" + message});
        } else if (OnPath("kdialog")) {
            Run({"kdialog", "--title", "PrisonMP", std::string(kind) == "--error" ? "--error" : "--msgbox", message});
        }
    }
};

}

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    LinuxPlatform platform;
    return RunLauncher(platform, args);
}
