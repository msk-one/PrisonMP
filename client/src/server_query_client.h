#pragma once

#include "prisonmp/server_query.h"

#include <cstdint>
#include <string>

namespace prisonmp {

// Sends one server query to host:port and waits for the matching reply,
// retrying twice. Needs enet_initialize. False with error on failure.
bool QueryServerInfo(const std::string& host, uint16_t port, uint32_t timeoutMs, ServerInfo& info,
                     uint32_t& rttMs, std::string& error);

}
