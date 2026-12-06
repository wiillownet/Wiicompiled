#pragma once

// DualSense HD haptics, pure part: a small mixer that plays game sound effects on the two
// motors, and the director that decides from game state what plays. No SDL or guest memory
// here (tests/dualsense_hd_tests.cpp). dualsense_haptics.cpp owns the audio device, calls
// Director::Step on the guest thread and Mixer::Render on the audio thread, under one lock.

#include "dualsense_effects.h"
#include "game_signals.h"
#include "game_sound_archive.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace DualSenseHd {

using WavePtr = std::shared_ptr<const GameSoundArchive::Wave>;
using Voice = DualSenseEffects::Profile::HdVoice;

// The DualSense USB audio device: 4 channels at 48 kHz, 3 and 4 drive the left and right motors.
inline constexpr int kSampleRate = 48000;
inline constexpr int kChannels = 4;

class Mixer {
public:
    enum Loop { kEngine, kSlip, kSparks, kAlarm, kLoopCount };

    // Keeps `slot` playing `wave` in a loop. Level changes glide over a few milliseconds; a new
    // wave restarts the loop. level 0 (or no wave) fades the slot out.
    void SetLoop(Loop slot, const WavePtr& wave, const Voice& voice, float level, float pitch);
    // Plays `wave` once. A nonzero `key` is not started again while a one-shot with the same
    // key is still playing (for signals the game repeats every frame).
    void Trigger(const WavePtr& wave, const Voice& voice, float level, int key = 0);
    void StopAll() noexcept;
    void SetMaster(float master) noexcept { m_master = master; }

    // Writes `frames` interleaved 4-channel frames; the speaker channels (1, 2) stay silent.
    void Render(float* out, int frames) noexcept;

    int ActiveOneShots() const noexcept;
    float LoopTarget(Loop slot) const noexcept { return m_loops[slot].target; }
    const WavePtr& LoopWave(Loop slot) const noexcept { return m_loops[slot].wave; }

private:
    struct Player {
        WavePtr wave;
        Voice voice;
        bool loop = false;
        double position = 0.0;
        double step = 1.0;  // source samples per output sample
        float level = 0.0f; // current, glides toward target
        float target = 0.0f;
        float lp1 = 0.0f, lp2 = 0.0f, envelope = 0.0f;
        double phase = 0.0;
        int key = 0;
    };

    static void Start(Player& player, const WavePtr& wave, const Voice& voice, bool loop);
    static bool RenderOne(Player& player, float& left, float& right) noexcept;

    float m_master = 0.6f;
    std::array<Player, kLoopCount> m_loops{};
    static constexpr size_t kMaxOneShots = 8;
    std::array<Player, kMaxOneShots> m_shots{};
};

// Looks a wave up by sound name; returns null if it is not loaded (or failed to load).
using WaveLookup = std::function<WavePtr(const std::string& name)>;

// GameSignals::Watch roles for the held warnings.
inline constexpr uint32_t kRoleAlarm = 1;
inline constexpr uint32_t kRoleAlarmItem = 2;

class Director {
public:
    void Reset() noexcept {
        m_hasPrevious = false;
        m_alarmFrames = m_alarmItemFrames = 0;
        m_wasBlue = m_wasOrange = false;
    }
    // One game frame: frame and output are what Engine::Step saw and produced.
    void Step(const DualSenseEffects::KartFrame& frame, const DualSenseEffects::Output& output,
              const DualSenseEffects::Profile& profile, const WaveLookup& lookup, Mixer& mixer);
    // One frame of the game's own signals (in races and menus): one-shots for rumble requests
    // and menu moves, the warning loop while the game holds a warning.
    void Signals(const std::vector<GameSignals::Signal>& signals, const DualSenseEffects::Profile& profile,
                 const WaveLookup& lookup, Mixer& mixer);
    // Outside a race: fades the engine, slip and spark loops out.
    static void Quiet(Mixer& mixer);

private:
    // A held warning counts as playing for this many frames after the game last held it.
    static constexpr int kHoldFrames = 6;
    bool m_hasPrevious = false;
    int m_alarmFrames = 0;
    int m_alarmItemFrames = 0;
    bool m_wasBlue = false;
    bool m_wasOrange = false;
};

} // namespace DualSenseHd
