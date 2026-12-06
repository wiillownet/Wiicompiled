#include "dualsense_hd.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace DualSenseHd;
using DualSenseEffects::KartFrame;
using DualSenseEffects::Output;
using DualSenseEffects::Profile;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("  FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

// A synthetic wave: a 100 Hz sine at 48 kHz, `seconds` long. Not game data.
WavePtr Sine(float seconds, float hz = 100.0f) {
    auto wave = std::make_shared<GameSoundArchive::Wave>();
    wave->sampleRate = kSampleRate;
    const int count = static_cast<int>(seconds * kSampleRate);
    for (int i = 0; i < count; ++i) {
        wave->samples.push_back(std::sin(6.2831853f * hz * static_cast<float>(i) / kSampleRate));
    }
    return wave;
}

struct Stats {
    float peak[4] = {0, 0, 0, 0};
    int crossingsLeft = 0;
};

Stats RenderFor(Mixer& mixer, float seconds) {
    const int frames = static_cast<int>(seconds * kSampleRate);
    std::vector<float> out(static_cast<size_t>(frames) * kChannels);
    mixer.Render(out.data(), frames);
    Stats stats;
    for (int f = 0; f < frames; ++f) {
        for (int c = 0; c < kChannels; ++c) {
            stats.peak[c] = std::max(stats.peak[c], std::fabs(out[static_cast<size_t>(f) * kChannels + c]));
        }
        if (f > 0 && (out[static_cast<size_t>(f - 1) * kChannels + 2] < 0.0f) != (out[static_cast<size_t>(f) * kChannels + 2] < 0.0f)) {
            ++stats.crossingsLeft;
        }
    }
    return stats;
}

void TestOneShot() {
    Mixer mixer;
    Voice voice;
    mixer.Trigger(Sine(0.1f), voice, 1.0f);
    Check(mixer.ActiveOneShots() == 1, "a trigger starts a one-shot");
    const Stats playing = RenderFor(mixer, 0.05f);
    Check(playing.peak[0] == 0.0f && playing.peak[1] == 0.0f, "speaker channels stay silent");
    Check(playing.peak[2] > 0.1f && playing.peak[3] > 0.1f, "both motors play by default");
    RenderFor(mixer, 0.1f);
    Check(mixer.ActiveOneShots() == 0, "a one-shot ends after its wave");
    const Stats after = RenderFor(mixer, 0.02f);
    Check(after.peak[2] == 0.0f && after.peak[3] == 0.0f, "silence after the one-shot");

    voice.side = Profile::HdSide::Left;
    mixer.Trigger(Sine(0.1f), voice, 1.0f);
    const Stats left = RenderFor(mixer, 0.05f);
    Check(left.peak[2] > 0.1f && left.peak[3] == 0.0f, "side left plays only the left motor");

    Check(mixer.ActiveOneShots() == 1, "one shot before filling");
    for (int i = 0; i < 20; ++i) {
        mixer.Trigger(Sine(0.5f), Voice{}, 1.0f);
    }
    Check(mixer.ActiveOneShots() == 8, "one-shots are capped and the oldest are replaced");
}

void TestSmoothMode() {
    Mixer mixer;
    Voice voice;
    voice.mode = Profile::HdMode::Smooth;
    voice.carrier = 80.0f;
    mixer.Trigger(Sine(1.2f, 300.0f), voice, 1.0f);
    RenderFor(mixer, 0.1f); // let the loudness follower settle
    const Stats stats = RenderFor(mixer, 1.0f);
    // An 80 Hz carrier crosses zero about 160 times a second, whatever the sound's pitch.
    Check(stats.crossingsLeft > 150 && stats.crossingsLeft < 170, "smooth mode plays the carrier tone");
}

void TestLoopGlideAndFade() {
    Mixer mixer;
    const WavePtr wave = Sine(0.05f);
    mixer.SetLoop(Mixer::kEngine, wave, Voice{}, 1.0f, 1.0f);
    const Stats start = RenderFor(mixer, 0.5f);
    Check(start.peak[2] > 0.1f, "a loop plays");
    const Stats still = RenderFor(mixer, 0.5f);
    Check(still.peak[2] > 0.1f, "a loop keeps playing past its wave's length");
    mixer.SetLoop(Mixer::kEngine, wave, Voice{}, 0.0f, 1.0f);
    RenderFor(mixer, 0.3f);
    Check(mixer.LoopWave(Mixer::kEngine) == nullptr, "a loop set to level 0 fades out and frees its wave");
}

void TestDirector() {
    std::map<std::string, WavePtr> waves;
    const Profile profile;
    for (const Voice* v : {&profile.hd.engineKart, &profile.hd.slipRoad, &profile.hd.slipIce, &profile.hd.sparksBlue,
                           &profile.hd.sparksOrange, &profile.hd.boost, &profile.hd.wall}) {
        waves[v->sound] = Sine(0.2f);
    }
    // slip_loose and slip_offroad share SE_VCL_SLIP_DIRT; give it its own wave.
    waves["SE_VCL_SLIP_DIRT"] = Sine(0.2f, 50.0f);
    const WaveLookup lookup = [&waves](const std::string& name) {
        const auto it = waves.find(name);
        return it == waves.end() ? WavePtr{} : it->second;
    };

    Mixer mixer;
    Director director;
    KartFrame frame;
    frame.speedRatio = 0.5f;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopWave(Mixer::kEngine) == waves["SE_VCL_CAR_KART_LOOP"], "the kart engine loop plays");
    Check(mixer.LoopTarget(Mixer::kSlip) == 0.0f, "no slip sound when not drifting");

    frame.driftState = 1;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopTarget(Mixer::kSlip) > 0.0f && mixer.LoopWave(Mixer::kSlip) == waves["SE_VCL_SLIP_ASPHALT"],
          "drifting on road plays the road slip sound");
    frame.floorKclMask = DualSenseEffects::KclBit(DualSenseEffects::kKclSlipperyRoad2);
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopWave(Mixer::kSlip) == waves["SE_VCL_SLIP_ICE"], "drifting on ice plays the ice slip sound");
    Check(mixer.LoopTarget(Mixer::kSparks) == 0.0f, "no sparks before a mini-turbo is charged");

    frame.mtCharge = profile.drift.mtThreshold;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopTarget(Mixer::kSparks) > 0.0f && mixer.LoopWave(Mixer::kSparks) == waves["SE_VCL_DRIFT_HIBANA_BLUE"],
          "a charged mini-turbo plays blue sparks");
    frame.smtCharge = profile.drift.smtThreshold;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopWave(Mixer::kSparks) == waves["SE_VCL_DRIFT_HIBANA_RED"], "a super mini-turbo plays orange sparks");

    Output events;
    events.events = DualSenseEffects::kEventBoostPanel | DualSenseEffects::kEventWall;
    events.wallScale = 0.5f;
    director.Step(frame, events, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "a boost and a wall each trigger a one-shot");

    events.events = DualSenseEffects::kEventLanding; // its sound is not loaded
    director.Step(frame, events, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "an effect whose sound is missing plays nothing");

    frame.isBike = true;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopTarget(Mixer::kEngine) == 0.0f, "a bike with no loaded engine sound fades the engine out");
}

void TestEngineEvents() {
    const Profile profile;
    DualSenseEffects::Engine engine;
    KartFrame frame;
    frame.speed = 60.0f;
    frame.speedRatio = 0.8f;
    engine.Step(frame, profile, false);
    KartFrame panel = frame;
    panel.surfaceFlags = DualSenseEffects::kSurfaceBoostPanel;
    Check(engine.Step(panel, profile, false).events == DualSenseEffects::kEventBoostPanel, "a boost panel event");

    engine.Reset();
    engine.Step(frame, profile, false);
    KartFrame ramp = frame;
    ramp.surfaceFlags = DualSenseEffects::kSurfaceBoostRamp;
    Check(engine.Step(ramp, profile, false).events == DualSenseEffects::kEventBoostRamp, "a boost ramp event");

    engine.Reset();
    engine.Step(frame, profile, false);
    KartFrame wall = frame;
    wall.surfaceFlags = DualSenseEffects::kSurfaceWall;
    const Output out = engine.Step(wall, profile, false);
    Check((out.events & DualSenseEffects::kEventWall) != 0 &&
              std::fabs(out.wallScale - 60.0f / profile.events.wallFullSpeed) < 1e-4f,
          "a wall event with its impact scale");
    Check(engine.Step(wall, profile, false).events == 0, "staying on the wall is not a new event");
}

void TestProfileParsing() {
    Profile profile;
    std::string error;
    const char* text = R"(
[hd]
master = 0.9
[hd.engine]
kart_sound = "SE_A"
mode = "smooth"
pitch_top = 2.0
[hd.boost]
sound = ""
side = "right"
strength = 5.0
)";
    Check(DualSenseEffects::ParseProfile(text, profile, error), "an [hd] profile parses: " + error);
    Check(std::fabs(profile.hd.master - 0.9f) < 1e-6f, "hd.master is read");
    Check(profile.hd.engineKart.sound == "SE_A" && profile.hd.engineBike.sound == "SE_VCL_BIKE_4ST_LOOP",
          "engine sounds are read separately");
    Check(profile.hd.engineKart.mode == Profile::HdMode::Smooth && profile.hd.engineBike.mode == Profile::HdMode::Smooth,
          "engine settings apply to both engine sounds");
    Check(std::fabs(profile.hd.enginePitchTop - 2.0f) < 1e-6f, "engine pitch_top is read");
    Check(profile.hd.boost.sound.empty(), "an empty sound turns an effect off");
    Check(profile.hd.boost.side == Profile::HdSide::Right, "side is read");
    Check(std::fabs(profile.hd.boost.strength - 2.0f) < 1e-6f, "strength is clamped to 2");
    Check(profile.hd.wall.sound == "SE_VCL_COL_CONCRETE", "untouched effects keep their defaults");

    Profile unchanged;
    Check(!DualSenseEffects::ParseProfile("[hd.wall]\nmode = \"loud\"\n", unchanged, error), "a bad mode is an error");
    Check(error.find("hd.wall.mode") != std::string::npos, "the error names the key");

    Profile defaults;
    Check(DualSenseEffects::ParseProfile(DualSenseEffects::DefaultProfileText(), defaults, error),
          "the default profile text parses: " + error);
    const Profile builtIn;
    Check(defaults.hd.sparksBlue.mode == builtIn.hd.sparksBlue.mode &&
              std::fabs(defaults.hd.sparksBlue.pitch - builtIn.hd.sparksBlue.pitch) < 1e-6f &&
              defaults.hd.rampBoost.mode == builtIn.hd.rampBoost.mode &&
              std::fabs(defaults.hd.miniTurbo.strength - builtIn.hd.miniTurbo.strength) < 1e-6f &&
              defaults.hd.engineKart.sound == builtIn.hd.engineKart.sound,
          "the default profile text matches the built-in defaults");
}

} // namespace

int main() {
    TestOneShot();
    TestSmoothMode();
    TestLoopGlideAndFade();
    TestDirector();
    TestEngineEvents();
    TestProfileParsing();
    if (g_failures != 0) {
        std::printf("dualsense_hd_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dualsense_hd_tests: all passed\n");
    return 0;
}
