#include "test_support.h"

#include "prisonmp/access_control.h"
#include "prisonmp/play_permissions.h"

#include <string>
#include <vector>

namespace {

std::vector<uint8_t> Bytes(const char* hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; hex[i] != 0 && hex[i + 1] != 0; i += 2) {
        out.push_back(static_cast<uint8_t>(std::stoi(std::string(hex + i, 2), nullptr, 16)));
    }
    return out;
}

// What a second player's game sent for a hire, an object and a room.
constexpr char kHireGuard[] =
    "120c436f6e737472756374696f6e1290789c2d4dcb0ac23010cc4aa21e7af013fc04bd070fed4d14848828e221daad046a12badb837ebc"
    "75290e0c0cc33c6c51a548dcf50f0e29c2240b955260f536dd09b40b1f04181d730dcbd56da68fef8cda38f64d33df7bc62ef8168244f4"
    "21d119767f7581b5a8a9e4b8a771425789188aef301897116b39ca25d8c5c9b7a19686c3e70b2393521bc10f875527cc9a02";
constexpr char kPlaceObject[] =
    "120c436f6e737472756374696f6e1276789cb3e171cecf2b2e292a4d2ec9cccf63642a0062060606461b16affca4624696e0ccaa544646"
    "b0086b74a682412c3b4b4865412a0bbb7f52566a724931876f62496a5166620e232b50114b407e7104a31f9415c9680664b1828c88009b"
    "0166468299ccfe4591408b1aec19ececec00491d1d4b8502";
constexpr char kSetRoom[] =
    "120c436f6e737472756374696f6e12f0789c55cecb6a02311406e09c92514b5df9045dd7dbcc78db0c5d8cdd2808c274a1141751830434"
    "33985854faec4e93a8240984fc09df3927497d9c73218fa78d64398797426d841024789aaf05e08c5d298079097ed87bb8aae1ef4b41f1"
    "db17156cc789aeaacd88a44746f606e2792e16903ed2123e540a749b05bc3ee312aa2a563249e449c0ad2ccb202b28ddaad17f29248d09"
    "ff257bb655f519dd1d28970255cdfcd10ac319c6fa3f17d3192298ea233637f49954948a8686a577d6f458d3b278e0b296c75a96f5fa2e"
    "6b7bac6d59bfe7b28ec73a960d6297753dd6b56c18b92cf45868985eff696c4cf001be03";

} // namespace

PRISONMP_TEST(play_permissions_name_what_a_building_message_asks_for) {
    using prisonmp::PlayObjectsFor;
    Check(PlayObjectsFor(9, Bytes(kHireGuard)) == std::vector<std::string>{"play.staff.hire"});
    Check(PlayObjectsFor(9, Bytes(kPlaceObject)) == std::vector<std::string>{"play.build.objects"});
    Check(PlayObjectsFor(9, Bytes(kSetRoom)) == std::vector<std::string>{"play.build.rooms"});

    // Another directory's data is nothing a rule limits. A building message
    // that cannot be read could hold anything, so it needs the right to everything.
    Check(PlayObjectsFor(9, Bytes("1203466f6f1200")).empty());
    Check(PlayObjectsFor(9, {}) == std::vector<std::string>{"play"});
    std::vector<uint8_t> cut = Bytes(kHireGuard);
    cut.resize(cut.size() - 20);
    Check(PlayObjectsFor(9, cut) == std::vector<std::string>{"play"});
    std::vector<uint8_t> wrong = Bytes(kHireGuard);
    wrong[40] ^= 0x5a;
    Check(PlayObjectsFor(9, wrong) == std::vector<std::string>{"play"});
}

PRISONMP_TEST(play_permissions_name_the_other_actions_by_message) {
    using prisonmp::PlayObjectsFor;
    Check(PlayObjectsFor(45, {}) == std::vector<std::string>{"play.staff.fire"});
    Check(PlayObjectsFor(53, {}) == std::vector<std::string>{"play.regime"});
    Check(PlayObjectsFor(79, {}) == std::vector<std::string>{"play.intake"});
    Check(PlayObjectsFor(87, {}) == std::vector<std::string>{"play.land"});
    // Sounds, the join and requests for data are never limited.
    for (const int rpc : {2, 5, 11, 76, 88, 89, 90, 91, 94, 95}) {
        Check(PlayObjectsFor(static_cast<uint16_t>(rpc), {}).empty());
    }
    Check(prisonmp::PlayObjectText("play.staff.hire") == "hire staff");
    Check(prisonmp::PlayObjectText("play.staff.rank") == "manage staff");
    Check(prisonmp::PlayObjectText("play.build.walls") == "build");
    Check(prisonmp::PlayObjectText("play.unknown") == "do that");
}

PRISONMP_TEST(play_permissions_read_like_any_other_rule) {
    prisonmp::AccessControl access;
    std::string error;
    Check(!access.HasRuleUnder("play"));
    for (const char* line : {"add_ace builtin.everyone command.help allow", "add_ace builtin.everyone playground allow"}) {
        prisonmp::AceCommand command;
        bool aceVerb = false;
        Check(prisonmp::ParseAceCommand(line, command, error, aceVerb) && access.Apply(command, error));
    }
    Check(!access.HasRuleUnder("play"));
    for (const char* line : {"add_ace builtin.everyone play.build allow", "add_ace builtin.everyone play.policy allow",
                             "add_ace group.admin play allow", "add_principal identifier.license:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa group.admin"}) {
        prisonmp::AceCommand command;
        bool aceVerb = false;
        Check(prisonmp::ParseAceCommand(line, command, error, aceVerb) && access.Apply(command, error));
    }
    Check(access.HasRuleUnder("play"));
    const std::vector<std::string> guest = {"license:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"};
    const std::vector<std::string> admin = {"license:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"};
    Check(access.IsAllowed(guest, "play.build.objects") && access.IsAllowed(guest, "play.policy"));
    Check(!access.IsAllowed(guest, "play.staff.hire") && !access.IsAllowed(guest, "play.finance"));
    Check(access.IsAllowed(admin, "play.staff.hire") && access.IsAllowed(admin, "play.finance"));
}
