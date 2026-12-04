#include "dualsense_effects.h"

#include <cstdio>
#include <string>

using namespace DualSenseEffects;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("  FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}

bool IsOff(const TriggerEffect& effect) {
    return effect == Off();
}

KartFrame Driving(float speedRatio = 1.0f) {
    KartFrame frame;
    frame.speed = 80.0f * speedRatio;
    frame.speedRatio = speedRatio;
    return frame;
}

void TestTriggerEncoding() {
    const TriggerEffect off = Off();
    Check(off[0] == 0x05, "off mode byte");
    for (size_t i = 1; i < off.size(); ++i) {
        Check(off[i] == 0, "off rest is zero");
    }

    // Zones 8 and 9 at strength 8 (level 7): active 0x0300, levels 7<<24 | 7<<27.
    const TriggerEffect feedback = Feedback(8, 8);
    Check(feedback[0] == 0x21, "feedback mode byte");
    Check(feedback[1] == 0x00 && feedback[2] == 0x03, "feedback active zones");
    const uint32_t levels = feedback[3] | (feedback[4] << 8) | (feedback[5] << 16) |
                            (static_cast<uint32_t>(feedback[6]) << 24);
    Check(levels == ((7u << 24) | (7u << 27)), "feedback zone levels");
    Check(IsOff(Feedback(3, 0)), "zero strength is off");

    const TriggerEffect clamped = Feedback(-4, 99);
    Check(clamped[1] == 0xFF && clamped[2] == 0x03, "start zone clamps to 0");

    const TriggerEffect vibration = Vibration(0, 1, 40);
    Check(vibration[0] == 0x26, "vibration mode byte");
    Check(vibration[1] == 0xFF && vibration[2] == 0x03, "vibration zones");
    Check(vibration[3] == 0 && vibration[6] == 0, "amplitude 1 packs as level 0");
    Check(vibration[9] == 40, "vibration frequency");

    const auto payload = TriggerPayload(feedback, vibration);
    Check(payload.size() == 47, "payload size");
    Check(payload[0] == 0x0C, "payload enables only both triggers");
    Check(payload[1] == 0 && payload[2] == 0 && payload[3] == 0, "payload leaves rumble and leds alone");
    Check(payload[kRightTriggerOffset] == 0x21, "right trigger at offset 10");
    Check(payload[kLeftTriggerOffset] == 0x26, "left trigger at offset 21");
}

void TestProfileParsing() {
    Profile parsed;
    std::string error;
    Check(ParseProfile(DefaultProfileText(), parsed, error), "default profile parses: " + error);

    const Profile defaults;
    Check(parsed.master == defaults.master, "default master");
    Check(parsed.drift.startZone == defaults.drift.startZone, "default start zone");
    Check(parsed.drift.mtThreshold == defaults.drift.mtThreshold, "default mt threshold");
    Check(parsed.surfaces.offroad.high == defaults.surfaces.offroad.high, "default offroad");
    Check(parsed.surfaces.ice.high == defaults.surfaces.ice.high, "default ice");
    Check(parsed.events.hit.frames == defaults.events.hit.frames, "default hit frames");
    Check(parsed.events.wallFullSpeed == defaults.events.wallFullSpeed, "default wall speed");

    Profile custom;
    Check(ParseProfile("[drift]\ntrigger = \"left\"\nmax_strength = 20\nmin_strength = 4\n"
                       "[general]\ngame_rumble = \"replace\"\nmaster = 2\n"
                       "[events]\nhit = { low = 0.5, frames = 3 }\n",
                       custom, error),
          "custom profile parses: " + error);
    Check(custom.drift.trigger == Trigger::Left, "trigger left");
    Check(custom.drift.maxStrength == 8, "strength clamps to 8");
    Check(custom.drift.minStrength == 4, "min strength");
    Check(custom.gameRumble == GameRumbleMode::Replace, "replace mode");
    Check(custom.master == 1.0f, "master clamps to 1");
    Check(custom.events.hit.rumble.low == 0.5f && custom.events.hit.frames == 3, "partial pulse");
    Check(custom.events.hit.rumble.high == defaults.events.hit.rumble.high, "missing pulse key keeps default");
    Check(custom.drift.startZone == defaults.drift.startZone, "missing key keeps default");

    Profile untouched;
    untouched.master = 0.25f;
    Check(!ParseProfile("[drift]\nstart_zone = \"far\"\n", untouched, error), "type error fails");
    Check(error.find("drift.start_zone") != std::string::npos, "type error names the key");
    Check(untouched.master == 0.25f, "failed parse leaves profile");
    Check(!ParseProfile("[drift\n", untouched, error), "syntax error fails");
    Check(!ParseProfile("[general]\ngame_rumble = \"loud\"\n", untouched, error), "bad enum fails");
    Check(!ParseProfile("[general]\nmaster = nan\n", untouched, error), "nan is rejected");
    Check(!ParseProfile("[surfaces]\ngrit = inf\n", untouched, error), "inf is rejected");
    Check(untouched.master == 0.25f, "rejected value leaves profile");
}

void TestSurfaces() {
    KartFrame frame = Driving();
    Check(ClassifySurface(frame) == Surface::Road, "road");
    frame.surfaceFlags = kSurfaceOffroad;
    Check(ClassifySurface(frame) == Surface::Offroad, "offroad flag");
    frame.surfaceFlags = 0;
    frame.floorKclMask = KclBit(kKclHeavyOffroad);
    Check(ClassifySurface(frame) == Surface::HeavyOffroad, "heavy offroad");
    frame.floorKclMask = KclBit(kKclSlipperyRoad2);
    Check(ClassifySurface(frame) == Surface::Ice, "ice");
    frame.floorKclMask = KclBit(kKclSlipperyRoad);
    Check(ClassifySurface(frame) == Surface::Loose, "loose");
    frame.floorKclMask = KclBit(kKclBoostPad);
    Check(ClassifySurface(frame) == Surface::Boost, "boost pad");

    const Profile profile;
    Engine engine;
    KartFrame road = Driving();
    Output out = engine.Step(road, profile, false);
    Check(out.rumble.low == 0.0f && out.rumble.high == 0.0f, "road is silent by default");
    KartFrame offroad = Driving();
    offroad.surfaceFlags = kSurfaceOffroad;
    out = engine.Step(offroad, profile, false);
    Check(out.rumble.high > 0.0f && out.rumble.high <= profile.surfaces.offroad.high, "offroad rumbles");
    offroad.speedRatio = 0.0f;
    out = engine.Step(offroad, profile, false);
    Check(out.rumble.high == 0.0f, "no surface rumble when stopped");
    KartFrame airborne = Driving();
    airborne.surfaceFlags = kSurfaceOffroad;
    airborne.grounded = false;
    out = engine.Step(airborne, profile, false);
    Check(out.rumble.high == 0.0f, "no surface rumble in the air");
}

void TestDriftTrigger() {
    const Profile profile;
    Engine engine;
    KartFrame frame = Driving();
    Output out = engine.Step(frame, profile, false);
    Check(IsOff(out.right) && IsOff(out.left), "triggers off when not drifting");

    frame.driftState = 1;
    out = engine.Step(frame, profile, false);
    const TriggerEffect start = out.right;
    Check(start == Feedback(profile.drift.startZone, profile.drift.minStrength), "drift start resistance");
    Check(IsOff(out.left), "left untouched");

    frame.mtCharge = profile.drift.mtThreshold - 1;
    const Output before = engine.Step(frame, profile, false);
    Check(before.right[0] == 0x21, "still feedback below threshold");

    frame.mtCharge = profile.drift.mtThreshold;
    out = engine.Step(frame, profile, false);
    Check(out.right == Vibration(profile.drift.startZone, profile.drift.mtReadyAmplitude,
                                 profile.drift.mtReadyFrequency),
          "mt ready click");
    for (int i = 1; i < profile.drift.readyFrames; ++i) {
        out = engine.Step(frame, profile, false);
    }
    out = engine.Step(frame, profile, false);
    Check(out.right[0] == 0x21, "back to resistance after click");
    Check(out.right != start, "resistance grew with charge");

    frame.smtCharge = profile.drift.smtThreshold;
    out = engine.Step(frame, profile, false);
    Check(out.right == Vibration(profile.drift.startZone, profile.drift.smtReadyAmplitude,
                                 profile.drift.smtReadyFrequency),
          "smt ready click");
    for (int i = 0; i < profile.drift.readyFrames; ++i) {
        out = engine.Step(frame, profile, false);
    }
    Check(out.right == Feedback(profile.drift.startZone, profile.drift.maxStrength), "full charge is max");

    // Release: drift ends with SMT charged.
    KartFrame released = Driving();
    out = engine.Step(released, profile, false);
    Check(IsOff(out.right), "release frees the trigger");
    Check(out.rumble.high > 0.8f, "smt release pulse");

    Profile left = profile;
    left.drift.trigger = Trigger::Left;
    Engine leftEngine;
    KartFrame drifting = Driving();
    drifting.driftState = 1;
    out = leftEngine.Step(drifting, left, false);
    Check(IsOff(out.right) && out.left[0] == 0x21, "left trigger profile");
}

void TestBikeDrift() {
    const Profile profile;
    Engine engine;
    KartFrame frame = Driving();
    frame.isBike = true;
    frame.driftState = 1;
    frame.mtCharge = profile.drift.mtThreshold;
    frame.smtCharge = profile.drift.smtThreshold; // ignored on bikes
    Output out = engine.Step(frame, profile, false);
    Check(out.right[0] == 0x26 && out.right[9] == profile.drift.mtReadyFrequency, "bike gets the blue click");
    for (int i = 0; i < profile.drift.readyFrames; ++i) {
        out = engine.Step(frame, profile, false);
    }
    Check(out.right == Feedback(profile.drift.startZone, profile.drift.maxStrength), "bike full at blue");
    frame.driftState = 0;
    frame.mtCharge = 0;
    out = engine.Step(frame, profile, false);
    Check(out.rumble.high > 0.6f && out.rumble.high < profile.events.smtRelease.rumble.high, "bike mt release");
}

void TestEvents() {
    const Profile profile;

    {
        Engine engine;
        engine.Step(Driving(), profile, false);
        KartFrame hit = Driving();
        hit.hit = true;
        Output out = engine.Step(hit, profile, false);
        Check(out.rumble.low == profile.events.hit.rumble.low, "hit pulse starts at full");
        out = engine.Step(hit, profile, false);
        Check(out.rumble.low < profile.events.hit.rumble.low, "hit pulse fades and does not retrigger");
        for (int i = 0; i < profile.events.hit.frames; ++i) {
            out = engine.Step(hit, profile, false);
        }
        Check(out.rumble.low == 0.0f, "hit pulse ends");
    }
    {
        Engine engine;
        engine.Step(Driving(), profile, false);
        KartFrame panel = Driving();
        panel.onBoostPanel = true;
        Output out = engine.Step(panel, profile, false);
        Check(out.rumble.high == profile.events.boostPanel.rumble.high, "boost panel pulse");
        // The speed-up right after a panel is not a second (mushroom) pulse.
        KartFrame fast = Driving(1.3f);
        engine.Step(fast, profile, false);
        Engine fresh;
        fresh.Step(Driving(), profile, false);
        out = fresh.Step(fast, profile, false);
        Check(out.rumble.low == profile.events.mushroom.rumble.low, "speed surge alone is a mushroom");
    }
    {
        Engine engine;
        KartFrame slow = Driving(0.1f);
        engine.Step(slow, profile, false);
        slow.surfaceFlags = kSurfaceWall;
        Output out = engine.Step(slow, profile, false);
        Check(out.rumble.low == 0.0f, "slow wall touch is silent");
        Engine fastEngine;
        KartFrame fast = Driving(1.0f);
        fastEngine.Step(fast, profile, false);
        fast.surfaceFlags = kSurfaceWall;
        out = fastEngine.Step(fast, profile, false);
        Check(out.rumble.low == profile.events.wall.rumble.low, "full speed wall bump");
    }
    {
        Engine engine;
        KartFrame air = Driving();
        air.grounded = false;
        air.airtime = static_cast<uint32_t>(profile.events.landingMinAirFrames);
        engine.Step(air, profile, false);
        Output out = engine.Step(Driving(), profile, false);
        Check(out.rumble.low == profile.events.landing.rumble.low, "landing pulse");
        Engine hop;
        air.airtime = 3;
        hop.Step(air, profile, false);
        out = hop.Step(Driving(), profile, false);
        Check(out.rumble.low == 0.0f, "short hop lands silently");
    }
    {
        Engine engine;
        Output out = engine.Step(Driving(), profile, true);
        Check(out.rumble.low == profile.gameRumbleScale, "game rumble blends");
        Profile replace = profile;
        replace.gameRumble = GameRumbleMode::Replace;
        out = engine.Step(Driving(), replace, true);
        Check(out.rumble.low == 0.0f, "game rumble replaced");
        Profile quiet = profile;
        quiet.master = 0.0f;
        out = engine.Step(Driving(), quiet, true);
        Check(out.rumble.low == 0.0f, "master scales everything");
    }
    {
        Engine engine;
        KartFrame hit = Driving();
        hit.hit = true;
        Output out = engine.Step(hit, profile, false);
        Check(out.rumble.low == 0.0f, "no event on the first frame after reset");
    }
    {
        // More simultaneous pulses than storage: newest still plays, nothing allocates.
        Profile longPulses = profile;
        longPulses.events.hit = {{0.1f, 0.1f}, 600};
        longPulses.events.landing = {{0.9f, 0.9f}, 600};
        Engine engine;
        KartFrame frame = Driving();
        engine.Step(frame, longPulses, false);
        for (int i = 0; i < 12; ++i) {
            frame.hit = !frame.hit;
            engine.Step(frame, longPulses, false);
        }
        KartFrame air = frame;
        air.grounded = false;
        air.airtime = 100;
        engine.Step(air, longPulses, false);
        Output out = engine.Step(frame, longPulses, false);
        Check(out.rumble.low == 0.9f, "new pulse plays when storage is full");
    }
}

} // namespace

int main() {
    TestTriggerEncoding();
    TestProfileParsing();
    TestSurfaces();
    TestDriftTrigger();
    TestBikeDrift();
    TestEvents();
    if (g_failures != 0) {
        std::printf("dualsense_effects_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dualsense_effects_tests: all passed\n");
    return 0;
}
