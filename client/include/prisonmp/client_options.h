#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace prisonmp {

bool ParseClientEndpoint(std::string_view value, std::string& host, uint16_t& port);

} // namespace prisonmp
