#include "test_support.h"

#include <iostream>
#include <stdexcept>

#undef Check

namespace prisonmp::test {

namespace {

TestRegistry& Registry() {
    static TestRegistry registry;
    return registry;
}

} // namespace

void Register(const char* name, TestFunction function) {
    Registry().emplace(name, function);
}

const TestRegistry& RegisteredTests() {
    return Registry();
}

void Check(bool condition, const char* expression, const char* file, int line) {
    if (condition) {
        return;
    }
    std::string message = "check failed: ";
    message += expression;
    message += " (";
    message += file;
    message += ':';
    message += std::to_string(line);
    message += ')';
    throw std::runtime_error(message);
}

int RunRegisteredTests(const std::string& filter) {
    size_t passed = 0;
    size_t failed = 0;
    bool matchedFilter = filter.empty();

    for (const auto& entry : Registry()) {
        if (!filter.empty() && filter != entry.first) {
            continue;
        }
        matchedFilter = true;
        try {
            entry.second();
            std::cout << "[PASS] " << entry.first << '\n';
            ++passed;
        } catch (const std::exception& error) {
            std::cout << "[FAIL] " << entry.first << ": " << error.what() << '\n';
            ++failed;
        } catch (...) {
            std::cout << "[FAIL] " << entry.first << ": unknown exception" << '\n';
            ++failed;
        }
    }

    if (!matchedFilter) {
        std::cout << "[FAIL] unknown test: " << filter << '\n';
        std::cout << "0 passed; 0 failed" << '\n';
        return 1;
    }

    std::cout << passed << " passed; " << failed << " failed" << '\n';
    return failed == 0 ? 0 : 1;
}

} // namespace prisonmp::test
