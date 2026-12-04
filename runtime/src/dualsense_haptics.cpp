#include "dualsense_haptics.h"

#include "dualsense_effects.h"
#include "host_file.h"
#include "input_bindings.h"
#include "mkw_kart_state.h"
#include "runtime_config.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_timer.h>

extern "C" bool PAD_HLE_RumbleEnabled();

namespace DualSenseHaptics {
namespace {

using DualSenseEffects::Engine;
using DualSenseEffects::Output;
using DualSenseEffects::TriggerEffect;

constexpr const char* kProfileFileName = "DualSenseHaptics.toml";
// About twice a second at 60 reads per second.
constexpr int kProfileCheckInterval = 30;
// The race timer standing still for this many reads means the race is paused.
constexpr int kPausedAfterStalls = 3;
// Custom rumble is sent with a lifetime so a stalled game can never leave a motor running.
constexpr uint32_t kRumbleLifetimeMs = 250;
constexpr uint64_t kRumbleRefreshNs = 100'000'000;

using Payload = std::array<uint8_t, DualSenseEffects::kEffectsPayloadSize>;

struct PortState {
    SDL_JoystickID id = 0;
    bool owned = false;
    bool gameRumble = false;
    bool triggersTouched = false;
    bool rumbleTouched = false;
    Payload lastPayload{};
    uint16_t lastLow = 0;
    uint16_t lastHigh = 0;
    uint64_t lastRumbleNs = 0;
    Engine engine;
};

std::atomic<bool> g_enabled{RuntimeConfigFile::DualSenseHapticsEnabled(false)};
// Set on exit so a last guest frame cannot stiffen the triggers again after release.
std::atomic<bool> g_shutDown{false};

std::mutex g_mutex;
std::array<PortState, PAD_CHANMAX> g_ports;
DualSenseEffects::Profile g_profile;
std::filesystem::path g_profilePath;
std::filesystem::file_time_type g_profileTime{};
bool g_profileLoaded = false;
std::string g_profileError;
int g_profileCheckCountdown = 0;
uint32_t g_lastRaceTimer = 0;
int g_timerStalls = 0;

const Payload& ReleasedPayload() {
    static const Payload payload = DualSenseEffects::TriggerPayload(DualSenseEffects::Off(), DualSenseEffects::Off());
    return payload;
}

// A keyboard player keeps their controller assigned, but aurora ignores it.
SDL_Gamepad* GamepadForPort(uint32_t port) {
    uint32_t keyCount = 0;
    if (PADGetKeyButtonBindings(port, &keyCount) != nullptr) {
        return nullptr;
    }
    const s32 index = PADGetIndexForPort(port);
    return index < 0 ? nullptr : PADGetSDLGamepadForIndex(static_cast<u32>(index));
}

bool IsDualSense(SDL_Gamepad* gamepad) {
    return gamepad != nullptr && SDL_GetGamepadType(gamepad) == SDL_GAMEPAD_TYPE_PS5;
}

void SendTriggers(SDL_Gamepad* gamepad, PortState& state, const Payload& payload) {
    if (state.triggersTouched && payload == state.lastPayload) {
        return;
    }
    if (SDL_SendGamepadEffect(gamepad, payload.data(), static_cast<int>(payload.size()))) {
        state.lastPayload = payload;
        state.triggersTouched = true;
    }
}

void SendRumble(SDL_Gamepad* gamepad, PortState& state, uint16_t low, uint16_t high) {
    const uint64_t now = SDL_GetTicksNS();
    const bool changed = low != state.lastLow || high != state.lastHigh;
    const bool running = low != 0 || high != 0;
    if (!changed && !(running && now - state.lastRumbleNs >= kRumbleRefreshNs)) {
        return;
    }
    SDL_RumbleGamepad(gamepad, low, high, running ? kRumbleLifetimeMs : 0);
    state.lastLow = low;
    state.lastHigh = high;
    state.lastRumbleNs = now;
    state.rumbleTouched = true;
}

// Puts the controller back the way the game would have it: triggers free, our rumble off.
void Release(PortState& state) {
    if (state.id != 0 && (state.triggersTouched || state.rumbleTouched)) {
        if (SDL_Gamepad* gamepad = SDL_GetGamepadFromID(state.id)) {
            if (state.triggersTouched) {
                SDL_SendGamepadEffect(gamepad, ReleasedPayload().data(), static_cast<int>(ReleasedPayload().size()));
            }
            if (state.rumbleTouched) {
                SDL_RumbleGamepad(gamepad, 0, 0, 0);
            }
        }
    }
    state.owned = false;
    state.gameRumble = false;
    state.triggersTouched = false;
    state.rumbleTouched = false;
    state.lastPayload = {};
    state.lastLow = 0;
    state.lastHigh = 0;
    state.engine.Reset();
}

void Attach(PortState& state, SDL_Gamepad* gamepad) {
    const SDL_JoystickID id = gamepad != nullptr ? SDL_GetGamepadID(gamepad) : 0;
    if (id == state.id) {
        return;
    }
    Release(state);
    state.id = id;
}

std::filesystem::path ProfilePath() {
    return RuntimeConfigFile::ApplicationDataDirectory() / kProfileFileName;
}

void WriteDefaultProfileIfMissing() {
    std::error_code ec;
    const std::filesystem::path path = ProfilePath();
    if (std::filesystem::exists(path, ec)) {
        return;
    }
    if (!RuntimeHostFile::WriteAtomically(path, DualSenseEffects::DefaultProfileText(), false)) {
        RT_LOGF(RT_TAG_HAPTICS, "could not write the default effect profile to %s\n",
                RuntimeConfigFile::PathToUtf8(path).c_str());
    }
}

// Loads the profile when it is new or changed on disk. A broken file keeps the last good
// profile so a half-typed edit never turns the effects off mid-race.
void RefreshProfile() {
    if (g_profileLoaded && --g_profileCheckCountdown > 0) {
        return;
    }
    g_profileCheckCountdown = kProfileCheckInterval;
    g_profilePath = ProfilePath();
    if (!g_profileLoaded) {
        WriteDefaultProfileIfMissing();
    }

    std::error_code ec;
    const auto time = std::filesystem::last_write_time(g_profilePath, ec);
    if (ec) {
        if (!g_profileLoaded) {
            g_profile = DualSenseEffects::Profile{};
            g_profileLoaded = true;
            g_profileError.clear();
        }
        return;
    }
    if (g_profileLoaded && time == g_profileTime) {
        return;
    }
    g_profileTime = time;
    g_profileLoaded = true;

    std::ifstream file(g_profilePath, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    DualSenseEffects::Profile parsed;
    std::string error;
    if (!file || !DualSenseEffects::ParseProfile(text.str(), parsed, error)) {
        g_profileError = error.empty() ? "could not read the file" : error;
        RT_LOGF(RT_TAG_HAPTICS, "effect profile not applied (%s): %s\n",
                RuntimeConfigFile::PathToUtf8(g_profilePath).c_str(), g_profileError.c_str());
        return;
    }
    g_profile = parsed;
    g_profileError.clear();
    RT_LOGF(RT_TAG_HAPTICS, "effect profile loaded from %s\n", RuntimeConfigFile::PathToUtf8(g_profilePath).c_str());
}

bool RaceIsLive(const MkwKartState::Snapshot& snapshot) {
    if (!snapshot.valid || snapshot.stage != MkwKartState::Stage::Race) {
        g_timerStalls = 0;
        g_lastRaceTimer = snapshot.raceTimer;
        return false;
    }
    g_timerStalls = snapshot.raceTimer == g_lastRaceTimer ? g_timerStalls + 1 : 0;
    g_lastRaceTimer = snapshot.raceTimer;
    return g_timerStalls < kPausedAfterStalls;
}

uint16_t MotorLevel(float value) {
    return static_cast<uint16_t>(std::clamp(value, 0.0f, 1.0f) * 65535.0f + 0.5f);
}

void ReleaseAllLocked() {
    for (PortState& state : g_ports) {
        Release(state);
    }
}

} // namespace

bool Enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}

void SetEnabled(bool enabled) noexcept {
    g_enabled.store(enabled, std::memory_order_relaxed);
    RuntimeConfigFile::SetDualSenseHapticsEnabled(enabled);
    if (enabled) {
        WriteDefaultProfileIfMissing();
    }
}

void Update(const PADStatus* statuses) noexcept {
    if (statuses == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!Enabled() || g_shutDown.load(std::memory_order_relaxed)) {
        ReleaseAllLocked();
        return;
    }
    RefreshProfile();

    const MkwKartState::Snapshot snapshot = MkwKartState::Read();
    const bool live = RaceIsLive(snapshot) && !InputBindings::InputBlocked();
    const bool rumbleAllowed = PAD_HLE_RumbleEnabled();

    // Local players take the active ports in order: player 1 on the first, and so on.
    size_t nextLocal = 0;
    for (uint32_t port = 0; port < PAD_CHANMAX; ++port) {
        PortState& state = g_ports[port];
        const bool active = statuses[port].err == PAD_ERR_NONE;
        SDL_Gamepad* gamepad = active ? GamepadForPort(port) : nullptr;
        Attach(state, gamepad);

        const MkwKartState::LocalKart* kart = nullptr;
        if (active && live && nextLocal < snapshot.localCount) {
            kart = &snapshot.local[nextLocal];
        }
        if (active) {
            ++nextLocal;
        }
        if (!IsDualSense(gamepad) || kart == nullptr || kart->finished) {
            if (state.owned || state.triggersTouched || state.rumbleTouched) {
                Release(state);
            }
            continue;
        }

        state.owned = true;
        const Output output = state.engine.Step(kart->frame, g_profile, state.gameRumble);
        SendTriggers(gamepad, state, DualSenseEffects::TriggerPayload(output.right, output.left));
        SendRumble(gamepad, state, rumbleAllowed ? MotorLevel(output.rumble.low) : 0,
                   rumbleAllowed ? MotorLevel(output.rumble.high) : 0);
    }
}

bool TakeGameRumble(int32_t chan, uint32_t command) noexcept {
    if (chan < 0 || chan >= PAD_CHANMAX || !Enabled()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    PortState& state = g_ports[static_cast<size_t>(chan)];
    if (!state.owned) {
        return false;
    }
    state.gameRumble = command == PAD_MOTOR_RUMBLE;
    return true;
}

void ReleaseAll() noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_shutDown.store(true, std::memory_order_relaxed);
    ReleaseAllLocked();
}

bool PortIsDualSense(uint32_t port) noexcept {
    return port < PAD_CHANMAX && IsDualSense(GamepadForPort(port));
}

ProfileStatus Profile() noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    return {RuntimeConfigFile::PathToUtf8(g_profilePath.empty() ? ProfilePath() : g_profilePath), g_profileError};
}

} // namespace DualSenseHaptics
