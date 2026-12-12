#include "prisonmp/crypto.h"

#include <cstdint>
#include <string>

#include "test_support.h"

PRISONMP_TEST(sha256_known_vectors) {
    using namespace prisonmp::test;
    const std::string empty = Sha256Hex(nullptr, 0);
    const std::string abc = Sha256Hex(reinterpret_cast<const uint8_t*>("abc"), 3);
    Check(empty == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    Check(abc == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string twoBlocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    Check(Sha256Hex(reinterpret_cast<const uint8_t*>(twoBlocks.data()), twoBlocks.size()) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    const std::string million(1000000, 'a');
    Check(Sha256Hex(reinterpret_cast<const uint8_t*>(million.data()), million.size()) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    for (size_t size : {55u, 56u, 63u, 64u, 65u, 119u, 120u}) {
        const std::string text(size, 'x');
        Check(Sha256Hex(reinterpret_cast<const uint8_t*>(text.data()), text.size()).size() == 64);
    }
}

PRISONMP_TEST(secure_random_bytes_fill_the_buffer) {
    uint64_t a = 0;
    uint64_t b = 0;
    Check(prisonmp::SecureRandomBytes(&a, sizeof(a)));
    Check(prisonmp::SecureRandomBytes(&b, sizeof(b)));
    Check(a != b);
}
