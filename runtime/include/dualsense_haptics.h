#pragma once

// DualSense haptics: adaptive-trigger resistance and rumble driven by what happens in the
// race (drift charge, surfaces, boosts, hits). Over USB, HD haptics play the game's own sound
// effects on the controller's motors instead of the rumble. Opt in from F10 > Controller
// settings. Output only: it reads game state and writes to the controller, never to the game.
// Effects are tuned in DualSenseHaptics.toml in the user data folder, reloaded on save.

#include <cstdint>
#include <string>

#include <dolphin/pad.h>

namespace DualSenseHaptics {

bool Enabled() noexcept;
void SetEnabled(bool enabled) noexcept;

// Call once per guest PADRead, after every other input source has been merged.
void Update(const PADStatus* statuses) noexcept;

// Called with each motor command the game sends. Returns true when this port's rumble is
// currently driven by the haptics module; the command is then folded into its output
// instead of being sent.
bool TakeGameRumble(int32_t chan, uint32_t command) noexcept;

// Frees the triggers and stops custom rumble on every controller touched. Used on exit.
void ReleaseAll() noexcept;

// A DualSense is assigned to this port.
bool PortIsDualSense(uint32_t port) noexcept;

struct ProfileStatus {
    std::string path;
    std::string error; // empty when the last load succeeded
    std::string hd;    // HD haptics state for the settings menu; empty when not in use
};
ProfileStatus Profile() noexcept;

} // namespace DualSenseHaptics
