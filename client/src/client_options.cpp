#include "prisonmp/client_options.h"

#include <charconv>
#include <system_error>

namespace prisonmp {

bool ParseClientEndpoint(std::string_view value, std::string& host, uint16_t& port) {
    const size_t colon = value.rfind(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    const std::string_view hostPart = value.substr(0, colon);
    const std::string_view portPart = value.substr(colon + 1);
    if (hostPart.empty() || portPart.empty()) {
        return false;
    }
    uint16_t parsed = 0;
    const auto result = std::from_chars(portPart.data(), portPart.data() + portPart.size(), parsed, 10);
    if (result.ec != std::errc() || result.ptr != portPart.data() + portPart.size()) {
        return false;
    }
    if (parsed == 0) {
        return false;
    }
    host.assign(hostPart);
    port = parsed;
    return true;
}

} // namespace prisonmp
