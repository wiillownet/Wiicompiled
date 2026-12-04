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

// Guards everything below that the guest thread touches.
std::mutex g_mutex;
std::array<PortState, PAD_CHANMAX> g_ports;
DualSenseEffects::Profile g_profile;
std::filesystem::file_time_type g_profileTime{};
bool g_profileLoaded = false;
int g_profileCheckCountdown = 0;
bool g_reportedError = false;

// What F10 shows, behind its own lock so the menu never waits on a guest frame.
std::mutex g_statusMutex;
std::string g_statusPath;
std::string g_statusError;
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

enum class GameRumbleOnRelease { Restore, Drop };

// Puts the controller back the way the game would have it: triggers free, our rumble off,
// and the game's own motor state handed back. A trigger write that fails while the pad is
// still connected stays pending and is retried on the next read.
void Release(uint32_t port, PortState& state, GameRumbleOnRelease gameRumble) {
    bool triggersPending = false;
    if (state.id != 0 && (state.triggersTouched || state.rumbleTouched)) {
        if (SDL_Gamepad* gamepad = SDL_GetGamepadFromID(state.id)) {
            if (state.triggersTouched) {
                triggersPending = !SDL_SendGamepadEffect(gamepad, ReleasedPayload().data(),
                                                         static_cast<int>(ReleasedPayload().size()));
            }
            if (state.rumbleTouched) {
                SDL_RumbleGamepad(gamepad, 0, 0, 0);
            }
        }
    }
    if (state.owned && gameRumble == GameRumbleOnRelease::Restore && state.gameRumble && PAD_HLE_RumbleEnabled()) {
        PADControlMotor(static_cast<s32>(port), PAD_MOTOR_RUMBLE);
    }
    state.owned = false;
    state.triggersTouched = triggersPending;
    state.rumbleTouched = false;
    state.lastPayload = {};
    state.lastLow = 0;
    state.lastHigh = 0;
    state.engine.Reset();
}

void Attach(uint32_t port, PortState& state, SDL_Gamepad* gamepad) {
    const SDL_JoystickID id = gamepad != nullptr ? SDL_GetGamepadID(gamepad) : 0;
    if (id == state.id) {
        return;
    }
    Release(port, state, GameRumbleOnRelease::Restore);
    state.triggersTouched = false; // the old pad is gone or belongs elsewhere now
    state.id = id;
}

// Taking a port over: whatever the game left running on the motor is ours to stop, since
// its later STOP will be folded into our output instead of reaching the controller.
void Acquire(uint32_t port, PortState& state) {
    if (!state.owned) {
        PADControlMotor(static_cast<s32>(port), PAD_MOTOR_STOP_HARD);
        state.owned = true;
    }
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

void PublishStatus(const std::filesystem::path& path, const std::string& error) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_statusPath = RuntimeConfigFile::PathToUtf8(path);
    g_statusError = error;
}

void LoadProfile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    DualSenseEffects::Profile parsed;
    std::string error;
    if (!file || !DualSenseEffects::ParseProfile(text.str(), parsed, error)) {
        if (error.empty()) {
            error = "could not read the file";
        }
        RT_LOGF(RT_TAG_HAPTICS, "effect profile not applied (%s): %s\n", RuntimeConfigFile::PathToUtf8(path).c_str(),
                error.c_str());
        PublishStatus(path, error);
        return;
    }
    g_profile = parsed;
    RT_LOGF(RT_TAG_HAPTICS, "effect profile loaded from %s\n", RuntimeConfigFile::PathToUtf8(path).c_str());
    PublishStatus(path, {});
}

// Loads the profile when it is new or changed on disk. A broken file keeps the last good
// profile so a half-typed edit never turns the effects off mid-race. A deleted file brings
// the defaults back, and a fresh commented copy of them.
void RefreshProfile() {
    if (g_profileLoaded && --g_profileCheckCountdown > 0) {
        return;
    }
    g_profileCheckCountdown = kProfileCheckInterval;
    const std::filesystem::path path = ProfilePath();

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        g_profile = DualSenseEffects::Profile{};
        g_profileTime = {};
        g_profileLoaded = true;
        PublishStatus(path, {});
        WriteDefaultProfileIfMissing();
        return;
    }
    const auto time = std::filesystem::last_write_time(path, ec);
    if (ec || (g_profileLoaded && time == g_profileTime)) {
        return;
    }
    g_profileTime = time;
    g_profileLoaded = true;
    LoadProfile(path);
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

void ReleaseAllLocked(GameRumbleOnRelease gameRumble) {
    for (uint32_t port = 0; port < PAD_CHANMAX; ++port) {
        Release(port, g_ports[port], gameRumble);
    }
}

void UpdateLocked(const PADStatus* statuses) {
    if (!Enabled() || g_shutDown.load(std::memory_order_relaxed)) {
        ReleaseAllLocked(GameRumbleOnRelease::Restore);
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
        Attach(port, state, gamepad);

        const MkwKartState::LocalKart* kart = nullptr;
        if (active && live && nextLocal < snapshot.localCount) {
            kart = &snapshot.local[nextLocal];
        }
        if (active) {
            ++nextLocal;
        }
        if (!IsDualSense(gamepad) || kart == nullptr || kart->finished) {
            if (state.owned || state.triggersTouched || state.rumbleTouched) {
                Release(port, state, GameRumbleOnRelease::Restore);
            }
            continue;
        }

        Acquire(port, state);
        const Output output = state.engine.Step(kart->frame, g_profile, state.gameRumble);
        SendTriggers(gamepad, state, DualSenseEffects::TriggerPayload(output.right, output.left));
        SendRumble(gamepad, state, rumbleAllowed ? MotorLevel(output.rumble.low) : 0,
                   rumbleAllowed ? MotorLevel(output.rumble.high) : 0);
    }
}

} // namespace

bool Enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}

void SetEnabled(bool enabled) noexcept {
    g_enabled.store(enabled, std::memory_order_relaxed);
    try {
        RuntimeConfigFile::SetDualSenseHapticsEnabled(enabled);
        if (enabled) {
            WriteDefaultProfileIfMissing();
        }
    } catch (const std::exception& e) {
        RT_LOGF(RT_TAG_HAPTICS, "could not save the setting: %s\n", e.what());
    }
}

void Update(const PADStatus* statuses) noexcept {
    if (statuses == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    try {
        UpdateLocked(statuses);
    } catch (const std::exception& e) {
        // Never take the game down for a rumble effect: free the controller and carry on.
        if (!g_reportedError) {
            g_reportedError = true;
            RT_LOGF(RT_TAG_HAPTICS, "update failed, effects released: %s\n", e.what());
        }
        ReleaseAllLocked(GameRumbleOnRelease::Restore);
    }
}

bool TakeGameRumble(int32_t chan, uint32_t command) noexcept {
    if (chan < 0 || chan >= PAD_CHANMAX) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    PortState& state = g_ports[static_cast<size_t>(chan)];
    // Tracked even while not owned, so taking a port over mid-rumble keeps the game's state.
    state.gameRumble = command == PAD_MOTOR_RUMBLE;
    return state.owned;
}

void ReleaseAll() noexcept {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_shutDown.store(true, std::memory_order_relaxed);
    ReleaseAllLocked(GameRumbleOnRelease::Drop);
}

bool PortIsDualSense(uint32_t port) noexcept {
    return port < PAD_CHANMAX && IsDualSense(GamepadForPort(port));
}

ProfileStatus Profile() noexcept {
    try {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        if (g_statusPath.empty()) {
            g_statusPath = RuntimeConfigFile::PathToUtf8(ProfilePath());
        }
        return {g_statusPath, g_statusError};
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace DualSenseHaptics
