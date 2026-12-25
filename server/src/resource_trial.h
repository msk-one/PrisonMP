#pragma once

#include "prisonmp/config.h"

#include <ostream>

namespace prisonmp {

bool TryResources(const ServerConfig& config, unsigned players, const std::vector<std::string>& chat,
                  std::ostream& out);
int RunResourceTrial(int argc, char** argv);

}
