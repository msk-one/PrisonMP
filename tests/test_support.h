#pragma once

#include "prisonmp/crypto.h"

#include <map>
#include <string>

namespace prisonmp::test {

using TestFunction = void (*)();

void Register(const char* name, TestFunction function);
void Check(bool condition, const char* expression, const char* file, int line);

// Runs every registered test, or the single exact-name match when filter is
// nonempty. Prints [PASS]/[FAIL] per test plus a summary line. Returns 0 only
// when every selected test passed.
int RunRegisteredTests(const std::string& filter);

using TestRegistry = std::map<std::string, TestFunction>;
const TestRegistry& RegisteredTests();

using prisonmp::Sha256;
using prisonmp::Sha256Digest;
using prisonmp::Sha256Hex;

} // namespace prisonmp::test

using prisonmp::test::Check;

#define Check(condition) \
    ::prisonmp::test::Check((condition), #condition, __FILE__, __LINE__)

#define PRISONMP_TEST(Name) \
    void Name(); \
    const bool Name##_registered = [] { \
        prisonmp::test::Register(#Name, &Name); \
        return true; \
    }(); \
    void Name()
