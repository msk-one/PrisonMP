#pragma once

#include <cstdint>
#include <random>
#include <vector>

namespace prisonmp {

// Valid encodings of every wire message type, used as fuzz seeds by the unit
// fuzz tests and the connector's malformed-input soak modes.
std::vector<std::vector<uint8_t>> WireFuzzSeeds();

// One to three seeded edits: bit flips, boundary bytes, random bytes,
// truncation, insertion, deletion, or appended garbage.
std::vector<uint8_t> MutateBytes(const std::vector<uint8_t>& seed, std::mt19937& rng);

} // namespace prisonmp
