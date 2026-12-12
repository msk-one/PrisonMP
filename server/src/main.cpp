#include "server.h"

#include <atomic>
#include <csignal>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

std::atomic<bool> g_stopRequested = false;

void SignalHandler(int) {
    g_stopRequested = true;
}

} // namespace

int main(int argc, char** argv) {
    prisonmp::ServerCommandLine command;
    std::string error;
    if (!prisonmp::ParseServerCommandLine(argc, argv, command, error)) {
        std::cerr << error << '\n';
        std::cerr << "usage: prisonmp_server [--config PATH] [--write-contract PATH] "
                     "[--duration-seconds N] [--listen-host HOST] [--listen-port N] "
                     "[--max-players N] [--server-name NAME] [--mode standalone|stock_compat] "
                     "[--log-path PATH] [--auto-forward] [--save-chunk-delay-ms N] "
                     "[--test-tokens-base N] [--test-reconnect-grace-ms N]\n";
        return 1;
    }
    // Configuration must be fully valid before ENet initializes or the
    // listener opens.
    std::vector<prisonmp::ResourcePackage> packages;
    prisonmp::ServerWorld world;
    prisonmp::ModManifest mods;
    std::vector<std::string> notes;
    if (!prisonmp::ValidateServerBootstrap(command, packages, world, mods, notes, error)) {
        for (const std::string& note : notes) {
            std::cerr << note << '\n';
        }
        std::cerr << error << '\n';
        return 1;
    }
    if (!command.writeContractPath.empty()) {
        const prisonmp::ResourceManager resources(std::move(packages));
        if (!prisonmp::WriteServerContract(command, resources, command.writeContractPath, error)) {
            std::cerr << error << '\n';
            return 1;
        }
        return 0;
    }
    std::signal(SIGINT, SignalHandler);
    std::signal(SIGTERM, SignalHandler);
    prisonmp::Server server(std::move(command), std::move(packages), std::move(world), std::move(mods),
                            g_stopRequested);
    server.LogNotes(notes);
    return server.Run();
}
