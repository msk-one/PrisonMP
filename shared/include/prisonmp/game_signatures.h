#pragma once
#include <cstdint>

struct SignatureSpec {
    const char* name;
    std::uint32_t expectedRva;
    const char* pattern;
};

inline constexpr SignatureSpec kSignatureSpecs[] = {
    {"Join", 0x3C4230u, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B D9 49 8B F1 48 81 C1 E0 03 00 00 49 8B E8 48 8B FA 49 3B C9 74 0F 49 83 C9 FF 45 33 C0 48 8B D6 E8 ? ? ? ?"},
    {"Host", 0x3C42F0u, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 49 8B C1 48 81 C1 E0 03 00 00 49 8B F0 48 8B FA 49 3B C9 74 0F 49 83 C9 FF 45 33 C0 48 8B D0 E8 ? ? ? ? 48 8D 8B 00 04 00 00 48 3B CF"},
    {"Leave", 0x3C4380u, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 01 41 0F B6 D8 0F B6 EA 48 8B F9 FF 50 38 C6 87 20 04 00 00 00 0F B6 F0 84 DB 74 1A E8 ? ? ? ? 48 8B 0D ? ? ? ? B2 01"},
    {"QueuedSend", 0x133F90u, "4C 89 4C 24 20 89 54 24 10 53 56 57 48 81 EC E0 00 00 00 48 C7 44 24 30 FE FF FF FF 49 8B D9 49 8B F0 48 8B F9 48 83 B9 88 00 00 00 00 74 38 89 94 24 00 01 00 00 48 8B 89 88 00 00 00 48 85 C9"},
    {"PhotonSend", 0x12F930u, "4C 89 4C 24 20 89 54 24 10 55 56 57 41 56 41 57 48 81 EC 70 01 00 00 48 C7 44 24 60 FE FF FF FF 48 89 9C 24 B0 01 00 00 49 8B F9 4D 8B F0 44 8B FA 48 8B E9 FF 15 ? ? ? ? 39 85 80 00 00 00"},
    {"CustomEvent", 0x131430u, "48 8B C4 56 57 41 56 48 83 EC 70 48 C7 40 98 FE FF FF FF 48 89 58 10 48 89 68 18 49 8B D9 41 0F B6 F8 8B F2 48 8B E9 49 8B C9 E8 ? ? ? ? 4C 8B F0 48 8B CB E8 ? ? ? ? 3C 62 75 17"},
    {"ReceiveDispatch", 0x126D00u, "4C 89 4C 24 20 44 89 44 24 18 89 54 24 10 53 55 56 57 41 56 48 81 EC E0 00 00 00 48 C7 44 24 50 FE FF FF FF 49 8B F1 41 8B E8 8B FA 4C 8B F1 FF 15 ? ? ? ? 41 39 46 68 0F 84 ? ? ? ?"},
    {"TypedDispatch", 0x127750u, "4C 89 44 24 18 89 54 24 10 53 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 49 8B D8 48 8B 49 38 48 85 C9 75 06 E8 ? ? ? ? CC 48 8B 01 48 8D 54 24 48 FF 50 10 90 4C 8B 43 18 49 83 F8 10 72 0E"},
    {"SaveCompressSend", 0x3E57E0u, "48 8B C4 4C 89 40 18 89 50 10 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC A0 00 00 00 48 C7 45 F7 FE FF FF FF 48 89 58 08 4D 8B F0 4C 8B E9 45 8B 20 41 8B D4 48 8D 0D ? ? ? ?"},
    {"SaveChunkCount", 0x3E5DB0u, "48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57 48 83 EC 50 48 8B F1 44 89 81 4C 02 00 00 33 C9 0F 57 C0 48 89 48 D8 41 8B E9 48 89 48 E0 48 89 48 E8 8D 79 01 48 C7 86 44 02 00 00 01 00 00 00"},
    {"SaveReceive", 0x3E5EE0u, "4C 89 44 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 D9 48 81 EC F0 00 00 00 48 C7 45 D7 FE FF FF FF 48 89 9C 24 38 01 00 00 8B F2 48 8B F9 45 8B 30 48 8D 99 50 02 00 00 49 8B D0"},
    // Load-completion observation: entry of the
    // save-receive ASYNC continuation (0x3E6290), started once per save after
    // the final chunk. Its second argument is the decompressed block: the
    // original tests it immediately (0x3E62AF mov rbx,rdx / 0x3E62BC test
    // rbx,rbx) - non-null exactly on the decompression-success path, null on
    // the failure branch. Function-entry hook (standard call ABI, like every
    // other hook); read-only evidence for the Loaded gate. Stock parse/
    // world-load completion beyond this handoff is NOT claimed.
    // World-load gate: 0x7CC2D0 is the pinned
    // synchronous save/world-load result point - single exit, AL = 1 on
    // success (mov al,1) or 0 on failure (xor al,al -> shared epilogue), no
    // async starters; its caller tests AL immediately. (rcx=new world,
    // rdx=decompressed block, r8=aux). Entry-hook observes the forwarded
    // result AFTER the original returns, correlated to the active
    // continuation's block; ordinary/foreign loads never satisfy the gate.
    {"SaveWorldLoad", 0x7CC2D0u, "48 8B C4 4C 89 40 18 48 89 50 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 D8 FE FF FF 48 81 EC E8 01 00 00"},
    // Earlier-stage signal: entry of the
    // save-receive ASYNC continuation (0x3E6290), started once per save after
    // the final chunk. Its second argument is the decompressed block: the
    // original tests it immediately (0x3E62AF mov rbx,rdx / 0x3E62BC test
    // rbx,rbx) - non-null exactly on the decompression-success path, null on
    // the failure branch. Correlates the world-load observation to this
    // block; it alone must NEVER release Loaded.
    {"SaveDecompressContinuation", 0x3E6290u, "48 8B C4 55 48 8D 68 A1 48 81 EC 90 00 00 00 48 C7 45 E7 FE FF FF FF 48 89 58 08 48 89 78 18 48 8B DA 33 FF 89 7D 6F E8 84 F2 FF FF"},
    {"SaveAck", 0x3E5D80u, "3B 91 78 02 00 00 75 0F C7 81 7C 02 00 00 00 00 00 00 E9 ? ? ? ? C3 CC CC CC CC CC CC CC CC C7 81 44 02 00 00 01 00 00 00 C3 CC CC CC CC CC 48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57"},
    {"ProcessingStarted", 0x3E5DA0u, "C7 81 44 02 00 00 01 00 00 00 C3 CC CC CC CC CC 48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57 48 83 EC 50 48 8B F1 44 89 81 4C 02 00 00 33 C9 0F 57 C0 48 89 48 D8 41 8B E9 48 89 48 E0"},
    // Photon interface local player number (vtable+0x58 of the interface
    // built at 0x1257C0): in-room byte [this+0x124] ? [this+0x128] : -1.
    // Stock authority (manager vtable+0x38, 0x3C3FC0) is "single-player, or
    // this == 1". Standalone suppresses the room join, so the proxy reports
    // the server-assigned actor once forwarding is bound.
    {"LocalPlayerNumber", 0x126130u, "80 B9 24 01 00 00 00 74 07 8B 81 28 01 00 00 C3 83 C8 FF C3"},
    // Manager vtable+0x58 thunk to interface vtable+0x88, which returns the
    // room view at [this+0x150]+0x28 (three std::strings). Consumed only by
    // the RPC1 save-count codec (host 0x3E57E0, joiner 0x3E5DB0), which
    // divides by the sizes at +0x30 and +0x50 on the joiner.
    // DirectoryData-queue block of stock manager Start (vtable slot 0,
    // 0x3C3DB0): MessageQueue start (0x15F7A0) on +0x1C8, the queue the RPC9
    // handler 0x3CE390 feeds; +0x3D8 = 1. Standalone joiners replay it too.
    {"ManagerStartDirectoryQueue", 0x3C3DDDu, "48 8D 8F C8 01 00 00 E8 ? ? ? ? C6 87 D8 03 00 00 01"},
    // Save-queue block of stock manager Start (vtable slot 0, 0x3C3DB0):
    // if !+0x7C0 { MessageQueue start (0x15F7A0) on +0x540; +0x750 = 1;
    // +0x7C0 = 1 }. Standalone joiners skip Start, so the proxy replays it.
    {"ManagerStartSaveQueue", 0x3C3DF0u, "80 BF C0 07 00 00 00 75 1A 48 8D 8F 40 05 00 00 E8 ? ? ? ? C6 87 50 07 00 00 01 C6 87 C0 07 00 00 01"},
    {"RoomView", 0x3C4030u, "48 8B 49 10 48 8B 01 48 FF A0 88 00 00 00 CC CC 48 8B 49 10 48 8B 01 48 FF A0 80 00 00 00 CC CC 80 B9 21 04 00 00 00 0F 94 C0 C3"},
    // Stock close-map routine ("CLOSING MAP..."). The pattern runs through its
    // network Leave call, so the Leave return address is CloseMap + 0x7E.
    {"CloseMap", 0x1844D0u, "40 53 48 83 EC 40 48 8B D9 84 D2 74 71 48 8B 89 78 0F 00 00 48 8B 01 FF 50 40 84 C0 74 4B 41 B8 12 00 00 00 48 C7 44 24 38 0F 00 00 00 48 8D 15 ? ? ? ? 48 C7 44 24 30 00 00 00 00 48 8D 4C 24 20 C6 44 24 20 00 E8 ? ? ? ? 4C 8B 44 24 38 49 83 F8 10 72 12 48 8B 54 24 20 48 8D 4C 24 20 49 FF C0 E8 ? ? ? ? 48 8B 8B 78 0F 00 00 45 33 C0 33 D2 48 8B 01 FF 90 90 00 00 00"},
    {"DebugLog", 0xF26B0u, "48 89 4C 24 08 48 89 54 24 10 4C 89 44 24 18 4C 89 4C 24 20 53 56 57 B8 40 28 00 00 E8 ? ? ? ? 48 2B E0 48 C7 44 24 38 FE FF FF FF 48 8D 1D ? ? ? ? 48 89 5C 24 30 48 8B CB"},
    {"RpcStringConstructorCall", 0x3C1BF5u, "E8 ? ? ? ? 90 4C 8B C6 48 8D 15 ? ? ? ? 48 8D 4C 24 70 E8 ? ? ? ? 48 8D 8E C8 0B 00 00 4C 8B C8 4C 8B 46 10 BA 06 00 00 00 E8 ? ? ? ? 90 4C 8B C6 48 8D 15 ? ? ? ?"},
    // Standalone session adapter. RVAs pinned to executable
    // SHA-256 CC460FC435F2AF4B1165F32CADDE62B7943890EC8C9B2994E9F120830B2DE1D9 and
    // uniqueness-proven by tools/verify_signatures.py.
    {"ManagerConstructor", 0x3C18D0u, "48 89 4C 24 08 55 56 57 41 56 41 57 48 8D AC 24 40 EF FF FF B8 C0 11 00 00 E8 ? ? ? ? 48 2B E0 48 C7 45 30 FE FF FF FF 48 89 9C 24 00 12 00 00 48 8B F1 48 8D 05 ? ? ? ? 48 89 01 C6 41 08 00 80 3D ? ? ? ? 00 74 1C"},
    {"RawRoomStart", 0x126A30u, "48 8B C1 48 8B 89 18 01 00 00 48 85 C9 74 17 44 88 80 25 01 00 00 4C 8B 11 0F B6 44 24 28 88 44 24 28 49 FF 62 30 C3"},
    {"RawRoomJoin", 0x126A60u, "48 8B 89 18 01 00 00 48 85 C9 74 07 48 8B 01 48 FF 60 38 C3"},
    {"RoomJoinCallback", 0x3C4470u, "48 8B C4 55 57 41 56 48 8D 68 A1 48 81 EC 00 01 00 00 48 C7 45 3F FE FF FF FF 48 89 58 08 48 89 70 18 48 8B FA 48 8B D9 45 33 F6 44 89 75 6F 44 39 32 75 09 C6 81 24 04 00 00 01 EB 1C"},
    {"RoomStartCallback", 0x3C4720u, "48 8B C4 55 57 41 56 48 8D 68 A1 48 81 EC F0 00 00 00 48 C7 45 37 FE FF FF FF 48 89 58 10 48 89 70 18 48 8B FA 48 8B D9 45 33 F6 44 89 75 67 0F B6 91 23 04 00 00 E8 ? ? ? ? 44 39 37 0F 84 ? ? ? ?"},
    {"RawSetPlayerName", 0x126AC0u, "48 8B 89 18 01 00 00 48 85 C9 74 07 48 8B 01 48 FF 60 50 C3"},
    {"GameSpeedCallback", 0x3CA970u, "48 8B 05 ? ? ? ? 66 41 0F 6E C0 0F 5B C0 48 8B 88 98 01 00 00 F3 0F 11 81 88 00 00 00 C3"},
    {"ManagerReset", 0x3C3E30u, "48 89 5C 24 08 57 48 83 EC 20 80 B9 C0 07 00 00 00 48 8B F9 74 1F 48 81 C1 40 05 00 00 E8 ? ? ? ? 48 8D 8F 40 05 00 00 E8 ? ? ? ? C6 87 C0 07 00 00 00 48 8D 8F C8 01 00 00 E8 ? ? ? ? 48 8B 4F 10 48 8B 01 FF 50 30"},
    // Interface vtable method (vtable entry at 0xAB46B8, beside LocalPlayerNumber
    // 0x126130): the service loop that dispatches received stock events. It
    // reads [this+0x118] after dispatching; ManagerReset clears it.
    {"InterfaceService", 0x125E20u, "40 55 56 57 41 56 41 57 48 81 EC 80 00 00 00 48 C7 44 24 20 FE FF FF FF 48 89 9C 24 B8 00 00 00 4C 8B F1 48 83 B9 18 01 00 00 00 0F 84"},
    // Stock SynchronisationError(this, const std::string* cause): the object
    // and room identity checks call it before the client leaves the session.
    {"SynchronisationError", 0x3CF270u, "48 8B C4 55 48 8D 68 A1 48 81 EC 90 00 00 00 48 C7 45 E7 FE FF FF FF 48 89 58 10 48 89 70 18 48 89 78 20 48 8B FA 48 8B D9 33 F6 89 75 67 4C 8D 81 00 04 00 00 E8 ? ? ? ? 48 8B 03 41 B0 01"},
    // World::AddObject: the object slot allocator lives at World+0x44B0 (the
    // pinned add rcx imm32). The world is [[speed global]+0x198], the same
    // object the GameSpeedCallback writes speed into. The allocator (0x662F90,
    // a template shared by six identical instantiations, so not pinnable on
    // its own) keeps the slot count at +4 (int32) and one used flag byte per
    // slot behind the pointer at +0x10.
    {"WorldAddObject", 0x7BAAF0u, "48 89 5C 24 08 48 89 74 24 18 48 89 54 24 10 57 48 83 EC 20 48 8B DA 48 8B F9 48 81 C1 B0 44 00 00 48 8D 54 24 38 41 8B F0 E8 ? ? ? ? 48 8D 53 38 85 F6 78 07 89 43 3C 89 32"},
    // Manager authority check (manager vtable slot 0x38): true in single
    // player, otherwise only when the local player number is 1.
    {"ManagerIsAuthority", 0x3C3FC0u, "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 50 40 84 C0 75 08 B0 01 48 83 C4 20 5B C3 48 8B 4B 10 48 8B 01 FF 50 58 83 F8 01 0F 94 C0 48 83 C4 20 5B C3"},
    // The stock speed controls: the clock window's "Speed_N" buttons
    // (0x230A10) and the speed, pause and resume paths of the key handler
    // (0x1CBF00). Each asks the authority check (the pause site returns to
    // +0x0D, the others to +0x14); on true it writes World+0x88 itself,
    // otherwise it calls manager slot 0x380 (0x3CA920), which sends RPC 96 to
    // actor 1 and does nothing on the authority.
    {"SpeedButtonAuthorityCheck", 0x230B48u, "48 8B 05 ? ? ? ? 48 8B 88 78 0F 00 00 48 8B 01 FF 50 38 84 C0 48 8B 05 ? ? ? ? 74 11 48 8B 88 98 01 00 00 F3 0F 11 B1 88 00 00 00"},
    {"SpeedKeyAuthorityCheck", 0x1CC42Eu, "48 8B 05 ? ? ? ? 48 8B 88 78 0F 00 00 48 8B 01 FF 50 38 84 C0 48 8B 05 ? ? ? ? 74 18 66 0F 6E C3 0F 5B C0 48 8B 88 98 01 00 00 F3 0F 11 81 88 00 00 00"},
    {"PauseKeyAuthorityCheck", 0x1CC50Cu, "48 8B 89 78 0F 00 00 48 8B 01 FF 50 38 84 C0 48 8B 05 ? ? ? ? 74 0F 48 8B 88 98 01 00 00 89 B9 88 00 00 00"},
    {"ResumeKeyAuthorityCheck", 0x1CC537u, "48 8B 05 ? ? ? ? 48 8B 88 78 0F 00 00 48 8B 01 FF 50 38 84 C0 48 8B 05 ? ? ? ? 74 19 48 8B 88 98 01 00 00 F3 0F 10 05 ? ? ? ? F3 0F 11 81 88 00 00 00"},
    // Clock window build (vtable 0xAC4B00): loads clock.txt (clock-small.txt
    // at small UI scales), then removes the debug Speed_5/Speed_10 buttons
    // and AddHour with the window's remove-button-by-name (0x10C6E0, takes a
    // std::string, returns whether a button was removed and destroyed).
    {"ClockWindowCreate", 0x2306A0u, "48 8B C4 55 48 8D 68 A1 48 81 EC 00 01 00 00 48 C7 45 B7 FE FF FF FF 48 89 58 08 48 89 70 10 48 89 78 18 48 8B D9 48 8B 01 FF 50 28 48 C7 45 AF 0F 00 00 00 33 F6 48 89 75 A7 40 88 75 97 44 8D 46 09 48 8D 15 ? ? ? ? 48 8D 4D 97 E8 ? ? ? ? 90 8B 83 C0 00 00 00 FF C8 83 F8 01 77 14"},
    {"WindowRemoveButton", 0x10C6E0u, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 40 44 8B A1 B8 00 00 00 33 DB 4C 8B FA 45 85 E4 0F 8E ? ? ? ? 4C 8B 6A 18 4C 8D B1 A8 00 00 00 48 8B 6A 10"},
    // ScriptSystem init: a new Lua 5.1 state (lua_State* at +0) with the
    // Game table (DebugOut, Time), "print = Game.DebugOut" and the sandbox
    // chunk ("arg=nil;debug=nil;dofile=nil;io=nil;..."). Its call sites give
    // luaL_register, luaL_loadbuffer, luaD_pcall with f_call, and through
    // Game.Time lua_pushnumber. The world's state is built from 0x7BFE21.
    {"ScriptSystemInit", 0x46D0D0u, "48 8B C4 55 57 41 56 48 8D 68 A1 48 81 EC 90 00 00 00 48 C7 45 E7 FE FF FF FF 48 89 58 10 48 89 70 18 0F 29 70 D8 48 8B F9 80 3D ? ? ? ? 00 75 0C 48 8D 0D ? ? ? ? E8 ? ? ? ? 48 8D 4D 67 FF 15 ? ? ? ? 0F 57 F6 F2 48 0F 2A 75"},
    // Main menu ("codex", vtable 0xAC5FF8) constructor, called from 0x235420
    // whenever the menu opens (Escape overlays it on the running prison).
    // Returns this. It appends each entry (New, Load, StartOnlineGame,
    // MultiplayerOptions, JoinOnlineGame, ...) to the pointer list at +0xC0
    // (count at +0xCC); an entry starts with its name as a std::string, which
    // the click handler (vtable slot 11, 0x24EDA0) compares. Create (slot 4)
    // lays the entries out from that list later.
    {"MainMenuBuild", 0x24BEE0u, "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 E8 FE FF FF 48 81 EC 18 02 00 00 48 C7 85 C0 00 00 00 FE FF FF FF 4C 8B F9 45 33 ED 44 89 AD 68 01 00 00 44 89 AD 70 01 00 00 41 8B F5 44 89 AD 78 01 00 00 44 89 AD 70 01 00 00 44 89 6D 50 E8"},
    // ReadNewObject (0x7CC150), the save loader's per-object reader (only
    // caller: the object list loader 0x7D3620): resolves "Type" by name (-1
    // when the key is missing, as a type 0 "None" object is saved), asks the
    // object factory (0x7DAC00, null for 0 and -1), and on null logs "Failed
    // to create WorldObject" and returns null, leaving the slot empty. The
    // network ObjectAdded receive (0x3C5BE0) instead builds a plain
    // WorldObject for type 0 at 0x3C5C0C: operator new(0x238) (call at +5),
    // then the WorldObject constructor (call at +0x12).
    {"ReadNewObject", 0x7CC150u, "48 8B C4 57 48 83 EC 70 48 C7 40 A8 FE FF FF FF 48 89 58 08 48 8B F9 48 C7 40 C8 0F 00 00 00 48 C7 40 C0 00 00 00 00 C6 40 B0 00 41 B8 04 00 00 00 48 8D 15"},
    {"PlainWorldObjectCreate", 0x3C5C0Cu, "B9 38 02 00 00 E8 ? ? ? ? 48 89 44 24 70 48 8B C8 E8 ? ? ? ? 48 8B D8 EB 0A 8B CF E8"},
    // World update dispatch in the game frame (0x184B00): with the speed
    // above 0 it asks the authority check and runs the full world simulation
    // (0x7BB360, call at +0x1B) on the authority, the client world update
    // (0x7BC880, call at +0x22) otherwise. Both take (world, dt in xmm1).
    // Client contraband update (0x4F76E0, called by the client world update):
    // with the shakedown flag (+0x60) set it copies the remaining search
    // count (+0x68, sent by the authority) to +0x70 and, when it is 0, ends
    // the shakedown (0x502180 zeroes the flags and the total at +0x74).
    {"ClientContrabandUpdate", 0x4F76E0u, "40 53 48 83 EC 20 48 8B D9 E8 ? ? ? ? 80 BB 8C 00 00 00 00 75 0F 48 8B CB E8 ? ? ? ? C6 83 8C 00 00 00 01 80 7B 60 00 74 66 8B 43 70 39 43 68 7D 21"},
    {"WorldSimulate", 0x7BB360u, "48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC B0 00 00 00 48 C7 45 97 FE FF FF FF 48 89 58 10 0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 44 0F 29 54 24 60 44 0F 28 C9 48 8B F9 F2 0F 10 99 80 00 00 00"},
    {"WorldUpdateDispatch", 0x184C93u, "48 8B 8F 78 0F 00 00 48 8B 01 FF 50 38 0F 28 CE 48 8B 8F 98 01 00 00 84 C0 74 07 E8 ? ? ? ? EB 05 E8 ? ? ? ?"},
    // CanAutosave(app): false without a map, in a campaign or a few other
    // states, else what the network manager's slot 0x38 says. The frame
    // update's autosave timer (0x184D2D) writes saves/autosave.prison (and
    // continue_game.json) only when it says yes, and restarts the timer
    // either way; the "autosaving" caption (0x1879AF) asks it too.
    {"CanAutosave", 0x18CDE0u, "40 53 48 83 EC 20 48 8B D9 48 8B 89 98 01 00 00 48 85 C9 75 08 32 C0 48 83 C4 20 5B C3 48 81 C1 08 42 00 00 48 8B 01 FF 50 40 84 C0 75 E7 48 8B 83 90 01 00 00 48 85 C0 74 09 83 B8 D0 00 00 00 00 75 D2 E8 ? ? ? ? 83 F8 FF 75 C8"},
    // Interface worker allocator (PhotonInterfaceNew vtable slot 4): the only
    // code that creates the stock Photon interface thread and its online
    // client. A PrisonMP game refuses it and runs its own transport worker.
    {"InterfaceWorkerInit", 0x125CD0u, "40 57 48 83 EC 30 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 48 48 89 74 24 50 48 8B DA 48 8B F9 B9 A8 01 00 00 E8 ? ? ? ? 48 89 44 24 40 48 8D 57 08 33 F6 48 85 FF 48 0F 44 D6 48 8B C8 E8 ? ? ? ? 90 48 89 87 18 01 00 00 4C 8B 00 48 8B D3 48 8B C8 41 FF 50 08 48 8B 97 58 01 00 00 48 89 B7 58 01 00 00 48 8B 8F 18 01 00 00 48 8B 01 48 8B 5C 24 48 48 8B 74 24 50 48 83 C4 30 5F 48 FF 60 58"},
    // The game's std::string destructor (frees the heap buffer through the
    // sized delete at +0x19, then resets to the empty inline state). Strings
    // passed by value are destroyed by the callee, so PrisonMP's transport
    // worker frees each send payload it is handed with the game's own code.
    {"GameStringDestroy", 0xED220u, "40 53 48 83 EC 20 4C 8B 41 18 48 8B D9 49 83 F8 10 72 0B 48 8B 11 49 FF C0 E8 ? ? ? ? 48 C7 43 18 0F 00 00 00 48 83 7B 18 10 48 C7 43 10 00 00 00 00 72 0C 48 8B 03 C6 00 00 48 83 C4 20 5B C3 C6 03 00 48 83 C4 20 5B C3"},
    // Final checkpoint on a clean simulator quit. SaveFullBuild (0x3E55F0,
    // sender, actor) is the stock FullSave builder: operator new at +0x32,
    // Directory constructor at +0x3E, string free at +0xAC, the world save
    // into the Directory (0x7CA890, world, dir, 1) at +0xC5 and the job
    // queue (0x120C20) at +0x1AC, whose Directory destructor and sized
    // delete calls sit at +0x57 and +0x64. SaveCompressJob (0x1211D0) is the
    // compression thread's job body: Directory serialize (0x164690, dir,
    // std::string*) at +0x2E and compress (0x1205B0, {i32 size, u8* data}*,
    // std::string*) at +0x47.
    {"SaveFullBuild", 0x3E55F0u, "48 8B C4 55 57 41 56 48 8D 68 A1 48 81 EC F0 00 00 00 48 C7 45 F7 FE FF FF FF 48 89 58 10 48 89 70 18 8B F2 48 8B F9 89 91 78 02 00 00 B9 80 00 00 00 E8 ? ? ? ? 48 89 45 67 48 8B C8 E8 ? ? ? ?"},
    // Mod scan (ModSystem, called once at startup ~1.5 s in): splits the
    // preferences "Mods" string (a std::string, lea rcx at +0x93, split on
    // ',' by the call at +0x9A) and loads <profile>/mods/<name>/ for each
    // listed folder. Hooked from DllMain so a PrisonMP launch can place the
    // server's mod set first.
    {"ModScan", 0x3B3630u, "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 98 FE FF FF 48 81 EC 68 02 00 00 48 C7 45 D0 FE FF FF FF 4C 8B E1 80 3D ? ? ? ? 00 0F 85 ? ? ? ? E8 ? ? ? ? 49 8D 4C 24 10 E8 ? ? ? ? 49 8D 8C 24 70 01 00 00 E8 ? ? ? ? 49 8D 8C 24 80 01 00 00 E8"},
    // The "Mod Differences Found" popup's Play Now handler, from its
    // enabled-list rebuild and scan (+0x00..+0x17) through the reload the
    // game runs after a scan: a cache clear (mov rcx,[rip] at +0x18, call at
    // +0x1F), a virtual reload (mov rcx,[rip] at +0x24, call [rax+0x58] at
    // +0x2E), then language, sprites and the menu map (calls at +0x31,
    // +0x36, +0x3B, +0x40). Mod sync repeats that reload after a rescan.
    {"ModPlayNow", 0x2CCBEAu, "48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B 0D ? ? ? ? E8 ? ? ? ? 48 8B 0D ? ? ? ? 48 8B 01 FF 50 58 E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? C6"},
    // The joiner's network world load: with a map loaded (app global at
    // +0x34, map pointer at +0x198 per the cmp at +0x3B) it closes that map
    // inline ("CLOSING MAP..." at +0x44), then reads the server's world.
    // Mod sync switches an armed set at entry, while the old map is still
    // loaded, as the game's own reload needs.
    {"NetworkMapLoad", 0x18A590u, "48 8B C4 48 89 48 08 55 57 41 56 48 8D 68 A8 48 81 EC 40 01 00 00 48 C7 45 E0 FE FF FF FF 48 89 58 18 48 89 70 20 0F 29 70 D8 48 8B DA 45 33 F6 44 89 75 60 48 8B 3D ? ? ? ? 4C 39 B7 98 01 00 00 74 28 48 8D 0D ? ? ? ? E8"},
    {"SaveCompressJob", 0x1211D0u, "4C 8B DC 49 89 53 10 57 41 56 41 57 48 83 EC 70 49 C7 43 98 FE FF FF FF 49 89 5B 08 49 89 6B 18 48 8B DA 48 8B 02 49 8D 53 C0 48 8B 48 08 E8 ? ? ? ? 90 48 8B 03 80 78 05 00 74 5E"},
};

inline constexpr const char* kExpectedExecutableSha256 = "CC460FC435F2AF4B1165F32CADDE62B7943890EC8C9B2994E9F120830B2DE1D9";
