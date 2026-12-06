#include "dualsense_hd.h"

#include <algorithm>
#include <cmath>

namespace DualSenseHd {
namespace {

using DualSenseEffects::KartFrame;
using DualSenseEffects::Output;
using DualSenseEffects::Profile;

constexpr double kTau = 6.283185307179586;
// Matches the test program the defaults were tuned with: strength 1 at master 0.6 was its
// "drive 2, gain 60%".
constexpr float kDrive = 2.0f;
// Level glide per output sample: about 15 ms to settle.
constexpr float kGlide = 0.0015f;
// Smooth mode: the loudness follower's low-pass.
constexpr float kEnvelopeHz = 30.0f;

float OnePole(float hz) {
    return 1.0f - std::exp(static_cast<float>(-kTau) * hz / static_cast<float>(kSampleRate));
}

const Voice& SlipVoice(const KartFrame& frame, const Profile::Hd& hd) {
    switch (DualSenseEffects::ClassifySurface(frame)) {
    case DualSenseEffects::Surface::Loose: return hd.slipLoose;
    case DualSenseEffects::Surface::Offroad:
    case DualSenseEffects::Surface::HeavyOffroad: return hd.slipOffroad;
    case DualSenseEffects::Surface::Ice: return hd.slipIce;
    case DualSenseEffects::Surface::Road:
    case DualSenseEffects::Surface::Boost: break;
    }
    return hd.slipRoad;
}

} // namespace

void Mixer::Start(Player& player, const WavePtr& wave, const Voice& voice, bool loop) {
    player.wave = wave;
    player.voice = voice;
    player.loop = loop;
    player.position = 0.0;
    player.lp1 = player.lp2 = player.envelope = 0.0f;
    player.phase = 0.0;
}

void Mixer::SetLoop(Loop slot, const WavePtr& wave, const Voice& voice, float level, float pitch) {
    Player& player = m_loops[slot];
    if (!wave || level <= 0.0f) {
        player.target = 0.0f;
        return;
    }
    if (player.wave != wave) {
        Start(player, wave, voice, true);
        player.level = 0.0f;
    } else {
        player.voice = voice; // settings may have been edited; keep the position
    }
    player.target = level;
    player.step = static_cast<double>(std::max(pitch, 0.05f)) * wave->sampleRate / kSampleRate;
}

void Mixer::Trigger(const WavePtr& wave, const Voice& voice, float level, int key) {
    if (!wave || wave->samples.empty() || level <= 0.0f) {
        return;
    }
    if (key != 0 && std::any_of(m_shots.begin(), m_shots.end(),
                                [key](const Player& shot) { return shot.wave && shot.key == key; })) {
        return;
    }
    // A free slot, or else the one nearest its end.
    Player* slot = nullptr;
    double mostDone = -1.0;
    for (Player& shot : m_shots) {
        if (!shot.wave) {
            slot = &shot;
            break;
        }
        const double done = shot.position / static_cast<double>(shot.wave->samples.size());
        if (done > mostDone) {
            mostDone = done;
            slot = &shot;
        }
    }
    Start(*slot, wave, voice, false);
    slot->key = key;
    slot->level = slot->target = level;
    slot->step = static_cast<double>(voice.pitch) * wave->sampleRate / kSampleRate;
}

void Mixer::StopAll() noexcept {
    for (Player& loop : m_loops) {
        loop.target = loop.level = 0.0f;
        loop.wave.reset();
    }
    for (Player& shot : m_shots) {
        shot.wave.reset();
    }
}

int Mixer::ActiveOneShots() const noexcept {
    return static_cast<int>(std::count_if(m_shots.begin(), m_shots.end(), [](const Player& p) { return p.wave != nullptr; }));
}

// Adds one output sample of `player` to left/right. Returns false once it has finished.
bool Mixer::RenderOne(Player& player, float& left, float& right) noexcept {
    const std::vector<float>& samples = player.wave->samples;
    const size_t count = samples.size();
    if (count < 2) {
        return false;
    }
    if (player.position >= static_cast<double>(count - 1)) {
        if (!player.loop) {
            return false;
        }
        player.position = std::fmod(player.position, static_cast<double>(count - 1));
    }
    const size_t i = static_cast<size_t>(player.position);
    const float frac = static_cast<float>(player.position - static_cast<double>(i));
    const float x = samples[i] + (samples[i + 1] - samples[i]) * frac;
    player.position += player.step;

    float y;
    if (player.voice.mode == Profile::HdMode::Textured) {
        const float a = OnePole(player.voice.cutoff);
        player.lp1 += a * (x - player.lp1);
        player.lp2 += a * (player.lp1 - player.lp2);
        y = player.lp2;
    } else {
        player.envelope += OnePole(kEnvelopeHz) * (std::fabs(x) - player.envelope);
        player.phase += kTau * player.voice.carrier / kSampleRate;
        if (player.phase > kTau) {
            player.phase -= kTau;
        }
        y = 2.0f * player.envelope * static_cast<float>(std::sin(player.phase));
    }
    player.level += (player.target - player.level) * kGlide;
    y *= player.level * player.voice.strength * kDrive;
    if (player.voice.side != Profile::HdSide::Right) {
        left += y;
    }
    if (player.voice.side != Profile::HdSide::Left) {
        right += y;
    }
    return true;
}

void Mixer::Render(float* out, int frames) noexcept {
    for (int f = 0; f < frames; ++f) {
        float left = 0.0f;
        float right = 0.0f;
        for (Player& loop : m_loops) {
            if (!loop.wave) {
                continue;
            }
            if (!RenderOne(loop, left, right) || (loop.target == 0.0f && loop.level < 1e-4f)) {
                loop.wave.reset();
            }
        }
        for (Player& shot : m_shots) {
            if (shot.wave && !RenderOne(shot, left, right)) {
                shot.wave.reset();
            }
        }
        float* frame = out + static_cast<ptrdiff_t>(f) * kChannels;
        frame[0] = 0.0f;
        frame[1] = 0.0f;
        frame[2] = std::clamp(left * m_master, -1.0f, 1.0f);
        frame[3] = std::clamp(right * m_master, -1.0f, 1.0f);
    }
}

void Director::Step(const KartFrame& frame, const Output& output, const Profile& profile, const WaveLookup& lookup,
                    Mixer& mixer) {
    const Profile::Hd& hd = profile.hd;
    mixer.SetMaster(hd.master);
    auto wave = [&lookup](const Voice& voice) { return voice.sound.empty() ? WavePtr{} : lookup(voice.sound); };

    // Engine: always on, pitch follows speed.
    const Voice& engine = frame.isBike ? hd.engineBike : hd.engineKart;
    const float speed = std::clamp(std::fabs(frame.speedRatio), 0.0f, 1.0f);
    mixer.SetLoop(Mixer::kEngine, wave(engine), engine, 1.0f,
                  hd.enginePitchIdle + (hd.enginePitchTop - hd.enginePitchIdle) * speed);

    // Drifting on the ground: the ground's slip sound.
    const bool drifting = frame.driftState != 0 && frame.grounded;
    const Voice& slip = SlipVoice(frame, hd);
    mixer.SetLoop(Mixer::kSlip, wave(slip), slip, drifting ? 1.0f : 0.0f, slip.pitch);

    // Mini-turbo ready: one pulse at blue sparks, another at orange (karts only).
    const auto& drift = profile.drift;
    const bool inDrift = frame.driftState != 0;
    const bool orange = inDrift && !frame.isBike && frame.smtCharge >= drift.smtThreshold;
    const bool blue = inDrift && frame.mtCharge >= drift.mtThreshold;
    constexpr int kBlueKey = 2001;
    constexpr int kOrangeKey = 2002;
    if (blue && !m_wasBlue) {
        mixer.Trigger(wave(hd.sparksBlue), hd.sparksBlue, 1.0f, kBlueKey);
    }
    if (orange && !m_wasOrange) {
        mixer.Trigger(wave(hd.sparksOrange), hd.sparksOrange, 1.0f, kOrangeKey);
    }
    m_wasBlue = blue;
    m_wasOrange = orange;

    if (hd.gameEvents) {
        m_hasPrevious = true;
        return; // one-shots come from the game's own signals instead
    }
    using namespace DualSenseEffects;
    if (output.events & (kEventBoostPanel | kEventMushroom)) {
        mixer.Trigger(wave(hd.boost), hd.boost, 1.0f);
    }
    if (output.events & kEventBoostRamp) {
        mixer.Trigger(wave(hd.rampBoost), hd.rampBoost, 1.0f);
    }
    if (output.events & (kEventMtRelease | kEventSmtRelease)) {
        mixer.Trigger(wave(hd.miniTurbo), hd.miniTurbo, (output.events & kEventSmtRelease) ? 1.3f : 1.0f);
    }
    if (output.events & kEventWall) {
        mixer.Trigger(wave(hd.wall), hd.wall, output.wallScale);
    }
    if (output.events & kEventLanding) {
        mixer.Trigger(wave(hd.landing), hd.landing, 1.0f);
    }
    if (output.events & kEventHit) {
        mixer.Trigger(wave(hd.hit), hd.hit, 1.0f);
    }
    m_hasPrevious = true;
}

void Director::Signals(const std::vector<GameSignals::Signal>& signals, const Profile& profile,
                       const WaveLookup& lookup, Mixer& mixer) {
    const Profile::Hd& hd = profile.hd;
    mixer.SetMaster(hd.master);
    auto wave = [&lookup](const Voice& voice) { return voice.sound.empty() ? WavePtr{} : lookup(voice.sound); };
    constexpr int kMenuKey = 1000;
    m_alarmFrames = std::max(m_alarmFrames - 1, 0);
    m_alarmItemFrames = std::max(m_alarmItemFrames - 1, 0);
    for (const GameSignals::Signal& signal : signals) {
        switch (signal.kind) {
        case GameSignals::Kind::Rumble:
            if (hd.gameEvents) {
                const auto it = hd.rumble.find(static_cast<int>(signal.value));
                if (it != hd.rumble.end()) {
                    mixer.Trigger(wave(it->second), it->second, 1.0f, static_cast<int>(signal.value) + 1);
                }
            }
            break;
        case GameSignals::Kind::MenuRumble:
            mixer.Trigger(wave(hd.menu), hd.menu, 1.0f, kMenuKey);
            break;
        case GameSignals::Kind::HeldSound:
            if (signal.value == kRoleAlarm) {
                m_alarmFrames = kHoldFrames;
            } else if (signal.value == kRoleAlarmItem) {
                m_alarmItemFrames = kHoldFrames;
            }
            break;
        }
    }
    // The Spiny Shell warning wins over the item warning.
    const Voice& alarm = m_alarmFrames > 0 ? hd.alarm : hd.alarmItem;
    const bool alarmOn = m_alarmFrames > 0 || m_alarmItemFrames > 0;
    mixer.SetLoop(Mixer::kAlarm, wave(alarm), alarm, alarmOn ? 1.0f : 0.0f, alarm.pitch);
}

void Director::Quiet(Mixer& mixer) {
    const Voice none;
    for (Mixer::Loop slot : {Mixer::kEngine, Mixer::kSlip, Mixer::kSparks}) {
        mixer.SetLoop(slot, nullptr, none, 0.0f, 1.0f);
    }
}

} // namespace DualSenseHd
