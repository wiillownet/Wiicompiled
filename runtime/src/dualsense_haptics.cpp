#include "dualsense_haptics.h"

#include "dualsense_effects.h"
#include "dualsense_hd.h"
#include "game_signals.h"
#include "game_sound_archive.h"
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
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>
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
std::string g_statusHd;
uint32_t g_lastRaceTimer = 0;
int g_timerStalls = 0;
// Bumped on every profile load, so HD sounds are requested once per change.
int g_profileGeneration = 0;

void PublishHdStatus(const std::string& status) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_statusHd = status;
}

// ---- HD haptics: the game's sounds ------------------------------------------------------

// Decodes the sounds the profile names from the user's revo_kart.brsar on a worker thread.
// Heap-allocated and never destroyed, and the worker detached, so exit never waits on it.
class WaveBank {
public:
    static WaveBank& Get() {
        static WaveBank* bank = new WaveBank;
        return *bank;
    }

    void Request(const DualSenseEffects::Profile::Hd& hd, const std::filesystem::path& archivePath) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const std::string& name : hd.SoundNames()) {
            if (!m_waves.count(name) && !m_failed.count(name) && !m_inFlight.count(name)) {
                m_pending.insert(name);
            }
        }
        if (m_pending.empty() || m_running) {
            return;
        }
        m_running = true;
        std::thread([this, archivePath] { Work(archivePath); }).detach();
    }

    DualSenseHd::WavePtr Find(const std::string& name) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_waves.find(name);
        return it == m_waves.end() ? DualSenseHd::WavePtr{} : it->second;
    }

    // The archive's id for a loaded sound (the id the game's sound calls use), or -1.
    int32_t Id(const std::string& name) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_ids.find(name);
        return it == m_ids.end() ? -1 : it->second;
    }

    // Empty while all is well; otherwise what went wrong, for the settings menu.
    std::string Problem() {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_archiveError.empty()) {
            return "could not read the game's sounds: " + m_archiveError;
        }
        if (!m_failed.empty()) {
            std::string names;
            for (const std::string& name : m_failed) {
                names += (names.empty() ? "" : ", ") + name;
            }
            return "sound not usable: " + names;
        }
        return {};
    }

private:
    void Work(const std::filesystem::path& archivePath) {
        std::ifstream file(archivePath, std::ios::binary);
        const GameSoundArchive::ReadRange read = [&file](uint64_t offset, size_t size, std::vector<uint8_t>& out) {
            out.resize(size);
            file.clear();
            file.seekg(static_cast<std::streamoff>(offset));
            file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
            return static_cast<size_t>(file.gcount()) == size;
        };
        std::unique_ptr<GameSoundArchive::Archive> archive;
        std::string archiveError;
        try {
            if (!file) {
                throw GameSoundArchive::ArchiveError("cannot open " + RuntimeConfigFile::PathToUtf8(archivePath));
            }
            archive = std::make_unique<GameSoundArchive::Archive>(GameSoundArchive::Archive::Open(read));
        } catch (const std::exception& e) {
            archiveError = e.what();
            RT_LOGF(RT_TAG_HAPTICS, "HD haptics: could not read the game's sounds: %s\n", e.what());
        }
        for (;;) {
            std::set<std::string> batch;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_archiveError = archiveError;
                if (m_pending.empty()) {
                    m_running = false;
                    return;
                }
                batch.swap(m_pending);
                m_inFlight = batch;
            }
            for (const std::string& name : batch) {
                DualSenseHd::WavePtr wave;
                std::string error = archiveError;
                int32_t id = -1;
                if (archive) {
                    id = archive->SoundId(name);
                    try {
                        wave = std::make_shared<const GameSoundArchive::Wave>(archive->Decode(name));
                    } catch (const std::exception& e) {
                        error = e.what();
                    }
                }
                std::lock_guard<std::mutex> lock(m_mutex);
                m_inFlight.erase(name);
                if (wave) {
                    m_waves[name] = std::move(wave);
                    m_ids[name] = id;
                } else {
                    m_failed.insert(name);
                    if (archive) {
                        RT_LOGF(RT_TAG_HAPTICS, "HD haptics: sound %s not usable: %s\n", name.c_str(), error.c_str());
                    }
                }
            }
        }
    }

    std::mutex m_mutex;
    std::map<std::string, DualSenseHd::WavePtr> m_waves;
    std::map<std::string, int32_t> m_ids;
    std::set<std::string> m_pending, m_inFlight, m_failed;
    std::string m_archiveError;
    bool m_running = false;
};

// ---- HD haptics: the controller's audio device --------------------------------------------

constexpr uint64_t kHdRetryNs = 2'000'000'000;
constexpr int kHdRenderChunk = 256;

struct HdOutput {
    SDL_AudioStream* stream = nullptr;
    SDL_JoystickID pad = 0;
    bool audioInitialized = false;
    uint64_t retryAtNs = 0;
    std::string problem;
    std::string lastStatus;
    std::array<int32_t, 2> watched{-2, -2}; // warning sound ids handed to GameSignals (-2: none yet)
    int requestedGeneration = -1;
    // Shared with the audio callback: only touched with the stream locked (SDL holds that
    // lock while the callback runs), or while no stream exists.
    DualSenseHd::Mixer mixer;
    DualSenseHd::Director director;
};
HdOutput g_hd;

void SDLCALL FeedHd(void* userdata, SDL_AudioStream* stream, int additionalBytes, int) {
    auto* mixer = static_cast<DualSenseHd::Mixer*>(userdata);
    float buffer[DualSenseHd::kChannels * kHdRenderChunk];
    int frames = additionalBytes / static_cast<int>(sizeof(float) * DualSenseHd::kChannels);
    while (frames > 0) {
        const int n = std::min(frames, kHdRenderChunk);
        mixer->Render(buffer, n);
        SDL_PutAudioStreamData(stream, buffer, n * DualSenseHd::kChannels * static_cast<int>(sizeof(float)));
        frames -= n;
    }
}

// The DualSense's USB audio endpoint: a 4-channel playback device named after the pad.
// With more than one DualSense on USB this takes the first; split-screen HD is not mapped yet.
SDL_AudioDeviceID FindDualSenseAudio() {
    int count = 0;
    SDL_AudioDeviceID* devices = SDL_GetAudioPlaybackDevices(&count);
    if (devices == nullptr) {
        return 0;
    }
    SDL_AudioDeviceID found = 0;
    for (int i = 0; i < count && found == 0; ++i) {
        const char* name = SDL_GetAudioDeviceName(devices[i]);
        SDL_AudioSpec spec{};
        int frames = 0;
        if (name != nullptr && (SDL_strcasestr(name, "DualSense") != nullptr || SDL_strcasestr(name, "Wireless Controller") != nullptr) &&
            SDL_GetAudioDeviceFormat(devices[i], &spec, &frames) && spec.channels >= DualSenseHd::kChannels) {
            found = devices[i];
        }
    }
    SDL_free(devices);
    return found;
}

void CloseHd() {
    if (g_hd.stream != nullptr) {
        SDL_DestroyAudioStream(g_hd.stream); // waits out a running callback
        g_hd.stream = nullptr;
        RT_LOGF(RT_TAG_HAPTICS, "HD haptics stopped\n");
    }
    g_hd.pad = 0;
    g_hd.mixer.StopAll();
    g_hd.director.Reset();
}

// Opens the audio device for `pad`. Failures are retried every couple of seconds.
bool OpenHd(SDL_JoystickID pad) {
    if (g_hd.stream != nullptr && g_hd.pad == pad) {
        return true;
    }
    CloseHd();
    const uint64_t now = SDL_GetTicksNS();
    if (now < g_hd.retryAtNs) {
        return false;
    }
    g_hd.retryAtNs = now + kHdRetryNs;
    if (!g_hd.audioInitialized) {
        g_hd.audioInitialized = SDL_InitSubSystem(SDL_INIT_AUDIO);
        if (!g_hd.audioInitialized) {
            g_hd.problem = std::string("audio is unavailable: ") + SDL_GetError();
            return false;
        }
    }
    const SDL_AudioDeviceID device = FindDualSenseAudio();
    if (device == 0) {
        g_hd.problem = "the controller's audio device was not found";
        return false;
    }
    const SDL_AudioSpec spec{SDL_AUDIO_F32, DualSenseHd::kChannels, DualSenseHd::kSampleRate};
    g_hd.stream = SDL_OpenAudioDeviceStream(device, &spec, FeedHd, &g_hd.mixer);
    if (g_hd.stream == nullptr || !SDL_ResumeAudioStreamDevice(g_hd.stream)) {
        g_hd.problem = std::string("could not open the controller's audio: ") + SDL_GetError();
        if (g_hd.stream != nullptr) {
            SDL_DestroyAudioStream(g_hd.stream);
            g_hd.stream = nullptr;
        }
        RT_LOGF(RT_TAG_HAPTICS, "HD haptics: %s\n", g_hd.problem.c_str());
        return false;
    }
    g_hd.pad = pad;
    g_hd.problem.clear();
    RT_LOGF(RT_TAG_HAPTICS, "HD haptics on %s\n", SDL_GetAudioDeviceName(device));
    return true;
}

// Runs `fn` with the mixer safe to touch.
template <typename Fn>
void WithMixer(Fn&& fn) {
    if (g_hd.stream != nullptr) {
        SDL_LockAudioStream(g_hd.stream);
        fn(g_hd.mixer);
        SDL_UnlockAudioStream(g_hd.stream);
    } else {
        fn(g_hd.mixer);
    }
}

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
    ++g_profileGeneration;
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
        ++g_profileGeneration;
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
    CloseHd();
    GameSignals::SetActive(false);
    g_hd.watched = {-2, -2};
    g_hd.lastStatus.clear();
    PublishHdStatus({});
}

// Tells the signal wrappers which held sounds are the warnings, once their ids are known.
void WatchWarnings() {
    WaveBank& bank = WaveBank::Get();
    const std::array<int32_t, 2> ids{bank.Id(g_profile.hd.alarm.sound), bank.Id(g_profile.hd.alarmItem.sound)};
    if (ids == g_hd.watched) {
        return;
    }
    g_hd.watched = ids;
    const int32_t watch[GameSignals::kMaxWatched] = {ids[0], ids[1], -1, -1};
    const uint32_t roles[GameSignals::kMaxWatched] = {DualSenseHd::kRoleAlarm, DualSenseHd::kRoleAlarmItem, 0, 0};
    GameSignals::Watch(watch, roles);
}

// Asks for the profile's sounds once per profile change.
void RequestHdSounds() {
    if (g_hd.requestedGeneration == g_profileGeneration) {
        return;
    }
    g_hd.requestedGeneration = g_profileGeneration;
    const std::filesystem::path dvdRoot = RuntimeConfigFile::ResolvedDvdRoot();
    if (dvdRoot.empty()) {
        g_hd.problem = "no game data folder is configured";
        return;
    }
    WaveBank::Get().Request(g_profile.hd, dvdRoot / "files" / "sound" / "revo_kart.brsar");
}

DualSenseHd::WavePtr FindWave(const std::string& name) {
    return WaveBank::Get().Find(name);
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
    // HD haptics follow the same vibration switch as the rumble they replace.
    const bool hdWanted = g_profile.hd.enabled && rumbleAllowed;
    if (hdWanted) {
        RequestHdSounds();
        GameSignals::SetActive(true);
        WatchWarnings();
    }
    // The game's own signals since the last read; dropped if no pad plays HD this frame.
    const std::vector<GameSignals::Signal> signals = GameSignals::Drain();
    bool hdPlayed = false;
    std::string hdStatus; // empty: keep the last one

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
        const bool dualSense = IsDualSense(gamepad);
        const bool wired = dualSense && SDL_GetGamepadConnectionState(gamepad) == SDL_JOYSTICK_CONNECTION_WIRED;
        if (hdWanted && !hdPlayed && dualSense && !wired) {
            hdStatus = "plug the DualSense in with a USB cable";
        }
        if (!dualSense || kart == nullptr || kart->finished) {
            // Menus, pause and results: HD haptics on the first wired DualSense, which then owns
            // its rumble so the game's menu rumble does not double the HD menu tick.
            if (hdWanted && !hdPlayed && wired) {
                if (OpenHd(SDL_GetGamepadID(gamepad))) {
                    hdPlayed = true;
                    hdStatus = "on";
                    Acquire(port, state);
                    state.engine.Reset();
                    if (state.triggersTouched) {
                        SendTriggers(gamepad, state, ReleasedPayload());
                    }
                    SendRumble(gamepad, state, 0, 0);
                    WithMixer([&](DualSenseHd::Mixer& mixer) {
                        DualSenseHd::Director::Quiet(mixer);
                        g_hd.director.Signals(signals, g_profile, FindWave, mixer);
                    });
                    continue;
                }
                hdStatus = g_hd.problem;
            }
            if (state.owned || state.triggersTouched || state.rumbleTouched) {
                Release(port, state, GameRumbleOnRelease::Restore);
            }
            continue;
        }

        Acquire(port, state);
        const Output output = state.engine.Step(kart->frame, g_profile, state.gameRumble);
        SendTriggers(gamepad, state, DualSenseEffects::TriggerPayload(output.right, output.left));

        // HD haptics on the first wired DualSense in a race; the rest keep the plain rumble.
        bool hdHere = false;
        if (hdWanted && !hdPlayed && wired) {
            if (OpenHd(SDL_GetGamepadID(gamepad))) {
                hdHere = true;
                hdStatus = "on";
                WithMixer([&](DualSenseHd::Mixer& mixer) {
                    g_hd.director.Step(kart->frame, output, g_profile, FindWave, mixer);
                    g_hd.director.Signals(signals, g_profile, FindWave, mixer);
                });
            } else {
                hdStatus = g_hd.problem;
            }
            hdPlayed = hdHere;
        }
        if (hdHere) {
            SendRumble(gamepad, state, 0, 0);
        } else {
            SendRumble(gamepad, state, rumbleAllowed ? MotorLevel(output.rumble.low) : 0,
                       rumbleAllowed ? MotorLevel(output.rumble.high) : 0);
        }
    }

    if (!hdWanted) {
        CloseHd();
        GameSignals::SetActive(false);
        g_hd.watched = {-2, -2};
        g_hd.lastStatus.clear();
        PublishHdStatus({});
        return;
    }
    if (!hdPlayed) {
        // With no wired DualSense the device stays open, silent, so HD resumes at once.
        WithMixer([](DualSenseHd::Mixer& mixer) { mixer.StopAll(); });
        g_hd.director.Reset();
    }
    std::string& lastStatus = g_hd.lastStatus;
    if (!hdStatus.empty()) {
        lastStatus = hdStatus;
    } else if (lastStatus.empty()) {
        lastStatus = g_hd.problem.empty() ? "ready" : g_hd.problem;
    }
    const std::string problem = WaveBank::Get().Problem();
    PublishHdStatus(problem.empty() ? lastStatus : lastStatus + " (" + problem + ")");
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
        return {g_statusPath, g_statusError, g_statusHd};
    } catch (const std::exception&) {
        return {};
    }
}

} // namespace DualSenseHaptics
