#pragma once

// Read-only view of race and kart state in guest memory, for output-only features such as
// DualSense haptics. Names and offsets follow the Mario Kart Wii decompilation
// (doldecomp/mkw); docs/haptics-plan.md lists each one and how sure it is. Nothing here
// writes guest memory.

#include <cstddef>
#include <cstdint>

#include "dualsense_effects.h"

namespace MkwKartState {

// Most karts in one race (12 racers).
inline constexpr size_t kMaxKarts = 12;
inline constexpr size_t kMaxLocalPlayers = 4;

enum class Stage : uint32_t {
    Intro = 0,
    Countdown = 1,
    Race = 2,
    Finished = 3,
    Unknown = 0xFFFFFFFF,
};

struct LocalKart {
    uint8_t playerIdx = 0;
    bool finished = false;
    DualSenseEffects::KartFrame frame;
};

struct Snapshot {
    // False outside a race, or when the kart data failed validation.
    bool valid = false;
    Stage stage = Stage::Unknown;
    uint32_t raceTimer = 0;
    // Human players on this console, in player index order (not ghosts, CPUs or online
    // opponents).
    size_t localCount = 0;
    LocalKart local[kMaxLocalPlayers];
};

// Reads the current state. Safe to call at any time, including in menus and while the game
// is loading: anything unexpected yields valid = false instead of throwing.
Snapshot Read() noexcept;

// True when the running region's layout has been checked. Only PAL (RMCP01) for now.
bool RegionSupported() noexcept;

} // namespace MkwKartState
