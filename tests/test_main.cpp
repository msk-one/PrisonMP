#include <string>

#include "test_support.h"

PRISONMP_TEST(test_runner_sanity) {
    Check(true);
}

int main(int argc, char** argv) {
    std::string filter;
    if (argc > 1) {
        filter = argv[1];
    }
    return prisonmp::test::RunRegisteredTests(filter);
}
