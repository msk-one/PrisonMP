#pragma once

#include "prisonmp/game_signatures.h"

#include <string_view>

namespace prisonmp {

// Every signature the game-proxy wiring resolves: MinHook hook targets and
// direct-call addresses alike. A name referenced by the wiring must stay in
// this list AND in kSignatureSpecs; the proxy enforces this at compile time
// (static_assert) and the unit test enforces it at runtime against the real
// pinned table. This is the regression gate for wiring/signature drift: the
// Review found InstallHooks referencing "ManagerReset" while no such
// pinned entry existed, which made startup abort every run.
inline constexpr std::string_view kRequiredSignatureNames[] = {
    // MinHook hook targets.
    "Join",
    "Host",
    "Leave",
    "QueuedSend",
    "CustomEvent",
    "TypedDispatch",
    "SaveCompressSend",
    "SaveChunkCount",
    "SaveReceive",
    "SaveWorldLoad", // world-load result gate; correlated + outermost-guarded
    "SaveDecompressContinuation", // earlier-stage signal + correlation token (rdx = block)
    // MinHook target: read-only observation of the stock speed callback.
    // The pinned address is ALSO resolved directly (FindSignatureAddress)
    // for the signature-derived speed readback chain; it is never invoked
    // through a stored direct-call pointer.
    "GameSpeedCallback",
    "SaveAck",
    "ProcessingStarted",
    // Stock manager Start's DirectoryData and save queue blocks; the joiner
    // replays both.
    "ManagerStartDirectoryQueue",
    "ManagerStartSaveQueue",
    // The block after them: the shared sounds, registered in every game.
    "ManagerStartSharedSounds",
    "ManagerConstructor",
    // A PrisonMP session builds its own network interface in the buffer the
    // manager hands this constructor.
    "InterfaceConstructor",
    // Observed (hook calls the original): reports the stock desync cause.
    "SynchronisationError",
    // Read-only layout pin for the sampled object count (never called).
    "WorldAddObject",
    // Direct-call addresses (no hook/trampoline; resolved from the table).
    "RoomJoinCallback",
    "RoomStartCallback",
    "ManagerReset",
    // Leave from CloseMap's call site is map housekeeping, not the player
    // leaving, until the joiner's snapshot world is loaded.
    "CloseMap",
    // Also a MinHook target: repeated lines are counted instead of written.
    "DebugLog",
    // MinHook target: the game's "Mods Updated" box never saves over the
    // player's autosave and never reloads mods under a server's set.
    "ModsUpdatedAccept",
    "RpcStringConstructorCall",
    // Frees each send payload the interface is handed.
    "GameStringDestroy",
    // Fixed game speed: the authority check hook and the four speed
    // control call sites it answers false for, and the clock window's
    // buttons, which show the speed strip instead.
    "ManagerIsAuthority",
    "SpeedButtonAuthorityCheck",
    "SpeedKeyAuthorityCheck",
    "PauseKeyAuthorityCheck",
    "ResumeKeyAuthorityCheck",
    "ClockButtonRender",
    "ClockButtonEvent",
    "DrawCentredText",
    // PrisonMP joins through its launcher and links: the stock online
    // entries go from the main menu.
    "MainMenuBuild",
    // The server menu: the same menu's layout, clicks and drawing.
    "MainMenuCreate",
    "MainMenuClick",
    "MainMenuDraw",
    "WindowRemoveButton",
    // The game Lua bridge: the world's ScriptSystem.
    "ScriptSystemInit",
    // Direct call: finishes a research item for prisonmp.completeResearch.
    "ResearchAdvance",
    // Direct calls: an admin's orders (lockdown, riot, objects at a place).
    "EmergencyChange",
    "LockdownToggle",
    "PrisonerCalmDown",
    "IsStaffType",
    "PrisonerStaysOut",
    "WorkQueueFinish",
    // Late joiners: a typeless world object survives the snapshot load.
    "ReadNewObject",
    "PlainWorldObjectCreate",
    // No world simulation before the session is ready.
    "WorldSimulate",
    "WorldUpdateDispatch",
    // A joiner keeps the simulator's shakedown until its count arrives.
    "ClientContrabandUpdate",
    // The daily budget limit on hiring, which a server can lift.
    "StaffBudgetAllows",
    // Final checkpoint: the simulator builds and compresses its save on the
    // game thread as it closes its world (CloseMap is then also hooked).
    "SaveFullBuild",
    "SaveCompressJob",
    // Mod sync: hooked from DllMain before any game code runs, and the
    // reload the game runs after a runtime rescan.
    "ModScan",
    "ModPlayNow",
    "NetworkMapLoad",
    // No autosave over the player's own saves while a server world is loaded.
    "CanAutosave",
};

constexpr bool RequiredSignaturesPresent() {
    for (const std::string_view required : kRequiredSignatureNames) {
        bool found = false;
        for (const auto& spec : kSignatureSpecs) {
            if (required == std::string_view(spec.name)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

} // namespace prisonmp
