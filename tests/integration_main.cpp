#include <iostream>
#include <string>

#include "test_support.h"

// Process/network integration runner: identical selection semantics to the
// unit runner (all tests, or one exact-name filter), but the registry here
// contains only integration suites that spawn real server/connector processes.

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: prisonmp_integration [exact-test-name]\n";
        return 1;
    }
    std::string filter;
    if (argc == 2) {
        filter = argv[1];
    }
    return prisonmp::test::RunRegisteredTests(filter);
}
