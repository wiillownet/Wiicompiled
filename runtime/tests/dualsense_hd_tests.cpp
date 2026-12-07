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
    Profile profile;
    profile.hd.gameEvents = false; // this test covers the kart-state one-shots
    // The loops are off by default; name sounds so they play here.
    profile.hd.engineKart.sound = "SE_VCL_CAR_KART_LOOP";
    profile.hd.slipRoad.sound = "SE_VCL_SLIP_ASPHALT";
    profile.hd.slipLoose.sound = profile.hd.slipOffroad.sound = "SE_VCL_SLIP_DIRT";
    profile.hd.slipIce.sound = "SE_VCL_SLIP_ICE";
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
    Check(mixer.ActiveOneShots() == 0, "no spark pulse before a mini-turbo is charged");

    frame.mtCharge = profile.drift.mtThreshold;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 1, "a mini-turbo becoming ready pulses once");
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 1, "staying charged does not pulse again");
    frame.smtCharge = profile.drift.smtThreshold;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "a super mini-turbo becoming ready pulses again");

    Output events;
    events.events = DualSenseEffects::kEventBoostPanel | DualSenseEffects::kEventWall;
    events.wallScale = 0.5f;
    director.Step(frame, events, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 4, "a boost and a wall each trigger a one-shot");

    events.events = DualSenseEffects::kEventLanding; // its sound is not loaded
    director.Step(frame, events, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 4, "an effect whose sound is missing plays nothing");

    frame.isBike = true;
    director.Step(frame, Output{}, profile, lookup, mixer);
    Check(mixer.LoopTarget(Mixer::kEngine) == 0.0f, "a bike with no loaded engine sound fades the engine out");

    Mixer quiet;
    Director gameDriven;
    const Profile defaults; // game_events on, loops off
    frame.mtCharge = frame.smtCharge = 0;
    gameDriven.Step(frame, events, defaults, lookup, quiet);
    Check(quiet.ActiveOneShots() == 0, "with game events on, kart-state events play nothing");
    Check(quiet.LoopTarget(Mixer::kEngine) == 0.0f, "the engine loop is off by default");
    Check(defaults.hd.slipRoad.sound == "SE_VCL_SLIP_ASPHALT" && defaults.hd.rumble.count(19) == 1,
          "drift slip and the item box pattern are on by default");
}

void TestSignals() {
    std::map<std::string, WavePtr> waves;
    const Profile profile;
    for (const std::string& name : profile.hd.SoundNames()) {
        waves[name] = Sine(0.2f);
    }
    const WaveLookup lookup = [&waves](const std::string& name) {
        const auto it = waves.find(name);
        return it == waves.end() ? WavePtr{} : it->second;
    };
    using GameSignals::Kind;
    Mixer mixer;
    Director director;
    director.Signals({{Kind::Rumble, 3}, {Kind::Rumble, 9}}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "mapped rumble patterns each start a one-shot");
    director.Signals({{Kind::Rumble, 3}}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "a pattern repeated while its sound plays does not restart it");
    director.Signals({{Kind::Rumble, 6}}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 2, "an unmapped pattern is silent");
    director.Signals({{Kind::MenuRumble, 3}}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 3, "the menu rumble plays the menu tick");
    RenderFor(mixer, 0.3f);
    director.Signals({{Kind::Rumble, 3}}, profile, lookup, mixer);
    Check(mixer.ActiveOneShots() == 1, "a pattern plays again once its sound has ended");

    director.Signals({{Kind::HeldSound, kRoleAlarmItem}}, profile, lookup, mixer);
    Check(mixer.LoopTarget(Mixer::kAlarm) > 0.0f && mixer.LoopWave(Mixer::kAlarm) == waves["SE_ITM_ALARM_VCL"],
          "a held item warning plays its loop");
    director.Signals({{Kind::HeldSound, kRoleAlarmItem}, {Kind::HeldSound, kRoleAlarm}}, profile, lookup, mixer);
    Check(mixer.LoopWave(Mixer::kAlarm) == waves["SE_ITM_ALARM"], "the Spiny Shell warning wins");
    for (int i = 0; i < 10; ++i) {
        director.Signals({}, profile, lookup, mixer);
    }
    Check(mixer.LoopTarget(Mixer::kAlarm) == 0.0f, "the warning fades once the game stops holding it");

    Profile stateDriven;
    stateDriven.hd.gameEvents = false;
    Mixer other;
    director.Signals({{Kind::Rumble, 3}}, stateDriven, lookup, other);
    Check(other.ActiveOneShots() == 0, "with game events off, rumble requests play nothing");
    director.Signals({{Kind::MenuRumble, 3}}, stateDriven, lookup, other);
    Check(other.ActiveOneShots() == 1, "the menu tick plays either way");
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
    Check(profile.hd.engineKart.sound == "SE_A" && profile.hd.engineBike.sound.empty(),
          "engine sounds are read separately");
    Check(profile.hd.engineKart.mode == Profile::HdMode::Smooth && profile.hd.engineBike.mode == Profile::HdMode::Smooth,
          "engine settings apply to both engine sounds");
    Check(std::fabs(profile.hd.enginePitchTop - 2.0f) < 1e-6f, "engine pitch_top is read");
    Check(profile.hd.boost.sound.empty(), "an empty sound turns an effect off");
    Check(profile.hd.boost.side == Profile::HdSide::Right, "side is read");
    Check(std::fabs(profile.hd.boost.strength - 2.0f) < 1e-6f, "strength is clamped to 2");
    Check(profile.hd.wall.sound == "SE_VCL_COL_CONCRETE", "untouched effects keep their defaults");

    Profile rumble;
    Check(DualSenseEffects::ParseProfile("[hd]\ngame_events = false\n[hd.rumble]\n3 = { sound = \"SE_X\", strength = 0.5 }\n"
                                         "50 = { sound = \"SE_Y\" }\n19 = { sound = \"\" }\n[hd.menu]\nsound = \"SE_M\"\n",
                                         rumble, error),
          "an [hd.rumble] table parses: " + error);
    Check(!rumble.hd.gameEvents, "game_events is read");
    Check(rumble.hd.rumble[3].sound == "SE_X" && std::fabs(rumble.hd.rumble[3].strength - 0.5f) < 1e-6f &&
              rumble.hd.rumble[3].mode == Profile::HdMode::Smooth,
          "a pattern entry overrides only the keys it names");
    Check(rumble.hd.rumble[50].sound == "SE_Y", "a new pattern number can be added");
    Check(rumble.hd.rumble[19].sound.empty(), "an empty sound silences a pattern");
    Check(rumble.hd.rumble[5].sound == "SE_VCL_DASH", "patterns not named keep their defaults");
    Check(rumble.hd.menu.sound == "SE_M", "the menu sound is read");
    Profile badKey;
    Check(!DualSenseEffects::ParseProfile("[hd.rumble]\nboost = { sound = \"SE_X\" }\n", badKey, error) &&
              error.find("hd.rumble") != std::string::npos,
          "a rumble key that is not a pattern number is an error");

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
    bool rumbleMatches = defaults.hd.rumble.size() == builtIn.hd.rumble.size();
    for (const auto& [pattern, voice] : builtIn.hd.rumble) {
        const auto it = defaults.hd.rumble.find(pattern);
        rumbleMatches = rumbleMatches && it != defaults.hd.rumble.end() && it->second.sound == voice.sound &&
                        it->second.mode == voice.mode && std::fabs(it->second.strength - voice.strength) < 1e-6f;
    }
    Check(rumbleMatches, "the default [hd.rumble] table matches the built-in patterns");
    Check(defaults.hd.menu.sound == builtIn.hd.menu.sound &&
              std::fabs(defaults.hd.alarm.strength - builtIn.hd.alarm.strength) < 1e-6f &&
              defaults.hd.alarmItem.sound == builtIn.hd.alarmItem.sound && defaults.hd.gameEvents,
          "the default menu and warning entries match the built-in ones");
}

} // namespace

int main() {
    TestOneShot();
    TestSmoothMode();
    TestLoopGlideAndFade();
    TestDirector();
    TestSignals();
    TestEngineEvents();
    TestProfileParsing();
    if (g_failures != 0) {
        std::printf("dualsense_hd_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dualsense_hd_tests: all passed\n");
    return 0;
}
