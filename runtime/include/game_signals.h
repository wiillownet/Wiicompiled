#pragma once

// Signals from the game's own code for DualSense HD haptics: rumble requests (with their
// pattern number), the menu's timed rumble, and held warning sounds. The wrappers in
// game_event_trace.cpp push them on the guest thread; dualsense_haptics.cpp drains them once
// per PADRead. Collected only while haptics ask for them. No guest or SDL dependencies here
// (tests/game_signals_tests.cpp).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace GameSignals {

enum class Kind : uint8_t {
    Rumble,     // value: rumble pattern number
    MenuRumble, // value: pattern number of a timed (menu) rumble
    HeldSound,  // value: the watch role the held sound was registered with
};

struct Signal {
    Kind kind;
    uint32_t value;
};

// Most signals kept between drains; older ones are dropped first.
inline constexpr size_t kCapacity = 256;
inline constexpr size_t kMaxWatched = 4;

// Turns collection on or off. Off clears the queue and the watch list.
void SetActive(bool active) noexcept;
bool Active() noexcept;

// Held sounds to report: sound `ids[i]` is reported as HeldSound with value `roles[i]`.
// Negative ids are ignored.
void Watch(const int32_t (&ids)[kMaxWatched], const uint32_t (&roles)[kMaxWatched]) noexcept;

// From the wrappers. No-ops while inactive.
void PushRumble(uint32_t pattern) noexcept;
void PushMenuRumble(uint32_t pattern) noexcept;
void PushHeldSound(uint32_t soundId) noexcept;

// Everything pushed since the last drain, oldest first.
std::vector<Signal> Drain();

} // namespace GameSignals
