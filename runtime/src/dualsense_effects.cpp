#include "dualsense_effects.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>

#include <toml.hpp>

namespace DualSenseEffects {
namespace {

// ---- Trigger encoding -------------------------------------------------------------------
//
// Effect block layouts follow the DualSense output report as driven by PlayStation titles
// and documented by the open-source DualSense tooling community. Byte 0 is the mode.

constexpr uint8_t kModeOff = 0x05;
constexpr uint8_t kModeFeedback = 0x21;
constexpr uint8_t kModeVibration = 0x26;

// Active zones from startZone to the end, plus a 3-bit level per active zone.
struct ZoneBits {
    uint16_t active = 0;
    uint32_t levels = 0;
};

ZoneBits ZonesFrom(int startZone, int level) {
    ZoneBits bits;
    const uint32_t value = static_cast<uint32_t>(level - 1) & 0x7u;
    for (int zone = std::clamp(startZone, 0, kZoneCount - 1); zone < kZoneCount; ++zone) {
        bits.active = static_cast<uint16_t>(bits.active | (1u << zone));
        bits.levels |= value << (3 * zone);
    }
    return bits;
}

void WriteZones(TriggerEffect& effect, const ZoneBits& bits) {
    effect[1] = static_cast<uint8_t>(bits.active & 0xFF);
    effect[2] = static_cast<uint8_t>(bits.active >> 8);
    effect[3] = static_cast<uint8_t>(bits.levels & 0xFF);
    effect[4] = static_cast<uint8_t>((bits.levels >> 8) & 0xFF);
    effect[5] = static_cast<uint8_t>((bits.levels >> 16) & 0xFF);
    effect[6] = static_cast<uint8_t>((bits.levels >> 24) & 0xFF);
}

// ---- Profile parsing --------------------------------------------------------------------

class ProfileError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string Where(std::string_view section, std::string_view key) {
    return std::string(section) + "." + std::string(key);
}

const toml::value* Find(const toml::value& table, std::string_view key) {
    if (!table.is_table()) {
        return nullptr;
    }
    const auto& entries = table.as_table();
    const auto it = entries.find(std::string(key));
    return it == entries.end() ? nullptr : &it->second;
}

// TOML allows nan and inf. The runtime builds with -ffast-math, under which no floating-point
// test for them is reliable, so look at the literal instead: the only TOML float literals
// containing an 'n' or an 'i' are nan and inf (with an optional sign).
bool IsNonFiniteLiteral(const toml::value& value) {
    if (!value.is_floating()) {
        return false;
    }
    const toml::source_location location = value.location();
    if (!location.is_ok() || location.num_lines() == 0) {
        return false;
    }
    const std::string& line = location.first_line();
    const size_t begin = location.first_column_offset() > 0 ? location.first_column_offset() - 1 : 0;
    if (begin >= line.size()) {
        return false;
    }
    const std::string_view literal = std::string_view(line).substr(begin, location.length() + 1);
    return literal.find_first_of("niNI") != std::string_view::npos;
}

void ReadFloat(const toml::value& table, std::string_view section, std::string_view key, float& out,
               float min, float max) {
    const toml::value* value = Find(table, key);
    if (value == nullptr) {
        return;
    }
    double number = 0.0;
    if (value->is_floating()) {
        number = value->as_floating();
    } else if (value->is_integer()) {
        number = static_cast<double>(value->as_integer());
    } else {
        throw ProfileError(Where(section, key) + " must be a number");
    }
    if (IsNonFiniteLiteral(*value)) {
        throw ProfileError(Where(section, key) + " must be a finite number");
    }
    out = std::clamp(static_cast<float>(number), min, max);
}

void ReadInt(const toml::value& table, std::string_view section, std::string_view key, int& out, int min,
             int max) {
    const toml::value* value = Find(table, key);
    if (value == nullptr) {
        return;
    }
    if (!value->is_integer()) {
        throw ProfileError(Where(section, key) + " must be a whole number");
    }
    out = static_cast<int>(std::clamp<int64_t>(value->as_integer(), min, max));
}

void ReadBool(const toml::value& table, std::string_view section, std::string_view key, bool& out) {
    const toml::value* value = Find(table, key);
    if (value == nullptr) {
        return;
    }
    if (!value->is_boolean()) {
        throw ProfileError(Where(section, key) + " must be true or false");
    }
    out = value->as_boolean();
}

std::string ReadString(const toml::value& table, std::string_view section, std::string_view key) {
    const toml::value* value = Find(table, key);
    if (value == nullptr) {
        return {};
    }
    if (!value->is_string()) {
        throw ProfileError(Where(section, key) + " must be a string");
    }
    return value->as_string();
}

void ReadRumble(const toml::value& table, std::string_view section, std::string_view key, Rumble& out) {
    const toml::value* value = Find(table, key);
    if (value == nullptr) {
        return;
    }
    if (!value->is_table()) {
        throw ProfileError(Where(section, key) + " must be a table like { low = 0.2, high = 0.4 }");
    }
    const std::string where = Where(section, key);
    ReadFloat(*value, where, "low", out.low, 0.0f, 1.0f);
    ReadFloat(*value, where, "high", out.high, 0.0f, 1.0f);
}

void ReadPulse(const toml::value& table, std::string_view section, std::string_view key, Pulse& out) {
    ReadRumble(table, section, key, out.rumble);
    if (const toml::value* value = Find(table, key)) {
        ReadInt(*value, Where(section, key), "frames", out.frames, 0, 600);
    }
}

void ReadVoice(const toml::value& table, const std::string& section, Profile::HdVoice& voice, bool withSound) {
    if (withSound && Find(table, "sound") != nullptr) {
        voice.sound = ReadString(table, section, "sound");
    }
    if (const std::string mode = ReadString(table, section, "mode"); !mode.empty()) {
        if (mode == "textured") {
            voice.mode = Profile::HdMode::Textured;
        } else if (mode == "smooth") {
            voice.mode = Profile::HdMode::Smooth;
        } else {
            throw ProfileError(section + ".mode must be \"textured\" or \"smooth\"");
        }
    }
    if (const std::string side = ReadString(table, section, "side"); !side.empty()) {
        if (side == "both") {
            voice.side = Profile::HdSide::Both;
        } else if (side == "left") {
            voice.side = Profile::HdSide::Left;
        } else if (side == "right") {
            voice.side = Profile::HdSide::Right;
        } else {
            throw ProfileError(section + ".side must be \"both\", \"left\" or \"right\"");
        }
    }
    ReadFloat(table, section, "strength", voice.strength, 0.0f, 2.0f);
    ReadFloat(table, section, "pitch", voice.pitch, 0.1f, 4.0f);
    ReadFloat(table, section, "cutoff", voice.cutoff, 10.0f, 2000.0f);
    ReadFloat(table, section, "carrier", voice.carrier, 10.0f, 500.0f);
}

const toml::value& Section(const toml::value& root, std::string_view name) {
    static const toml::value empty = toml::table{};
    const toml::value* value = Find(root, name);
    if (value == nullptr) {
        return empty;
    }
    if (!value->is_table()) {
        throw ProfileError("[" + std::string(name) + "] must be a section");
    }
    return *value;
}

Profile ParseDocument(const toml::value& root) {
    Profile profile;

    const toml::value& general = Section(root, "general");
    ReadFloat(general, "general", "master", profile.master, 0.0f, 1.0f);
    if (const std::string mode = ReadString(general, "general", "game_rumble"); !mode.empty()) {
        if (mode == "blend") {
            profile.gameRumble = GameRumbleMode::Blend;
        } else if (mode == "replace") {
            profile.gameRumble = GameRumbleMode::Replace;
        } else {
            throw ProfileError("general.game_rumble must be \"blend\" or \"replace\"");
        }
    }
    ReadFloat(general, "general", "game_rumble_scale", profile.gameRumbleScale, 0.0f, 1.0f);

    const toml::value& drift = Section(root, "drift");
    Profile::Drift& d = profile.drift;
    ReadBool(drift, "drift", "enabled", d.enabled);
    if (const std::string trigger = ReadString(drift, "drift", "trigger"); !trigger.empty()) {
        if (trigger == "right") {
            d.trigger = Trigger::Right;
        } else if (trigger == "left") {
            d.trigger = Trigger::Left;
        } else {
            throw ProfileError("drift.trigger must be \"right\" or \"left\"");
        }
    }
    ReadInt(drift, "drift", "start_zone", d.startZone, 0, kZoneCount - 1);
    ReadInt(drift, "drift", "min_strength", d.minStrength, 1, kMaxStrength);
    ReadInt(drift, "drift", "max_strength", d.maxStrength, 1, kMaxStrength);
    d.maxStrength = std::max(d.maxStrength, d.minStrength);
    ReadInt(drift, "drift", "mt_threshold", d.mtThreshold, 1, 10000);
    ReadInt(drift, "drift", "smt_threshold", d.smtThreshold, 1, 10000);
    ReadInt(drift, "drift", "ready_frames", d.readyFrames, 0, 120);
    ReadInt(drift, "drift", "mt_ready_amplitude", d.mtReadyAmplitude, 1, kMaxStrength);
    ReadInt(drift, "drift", "mt_ready_frequency", d.mtReadyFrequency, 1, 255);
    ReadInt(drift, "drift", "smt_ready_amplitude", d.smtReadyAmplitude, 1, kMaxStrength);
    ReadInt(drift, "drift", "smt_ready_frequency", d.smtReadyFrequency, 1, 255);

    const toml::value& surfaces = Section(root, "surfaces");
    Profile::Surfaces& s = profile.surfaces;
    ReadBool(surfaces, "surfaces", "enabled", s.enabled);
    ReadFloat(surfaces, "surfaces", "grit", s.grit, 0.0f, 1.0f);
    ReadFloat(surfaces, "surfaces", "full_speed_ratio", s.fullSpeedRatio, 0.05f, 2.0f);
    ReadRumble(surfaces, "surfaces", "road", s.road);
    ReadRumble(surfaces, "surfaces", "loose", s.loose);
    ReadRumble(surfaces, "surfaces", "offroad", s.offroad);
    ReadRumble(surfaces, "surfaces", "heavy_offroad", s.heavyOffroad);
    ReadRumble(surfaces, "surfaces", "ice", s.ice);
    ReadFloat(surfaces, "surfaces", "ice_grit", s.iceGrit, 0.0f, 1.0f);

    const toml::value& events = Section(root, "events");
    Profile::Events& e = profile.events;
    ReadPulse(events, "events", "boost_panel", e.boostPanel);
    ReadPulse(events, "events", "mushroom", e.mushroom);
    ReadPulse(events, "events", "mt_release", e.mtRelease);
    ReadPulse(events, "events", "smt_release", e.smtRelease);
    ReadPulse(events, "events", "hit", e.hit);
    ReadPulse(events, "events", "wall", e.wall);
    ReadPulse(events, "events", "landing", e.landing);
    ReadFloat(events, "events", "mushroom_surge_ratio", e.mushroomSurgeRatio, 1.0f, 3.0f);
    ReadFloat(events, "events", "wall_min_speed", e.wallMinSpeed, 0.0f, 500.0f);
    ReadFloat(events, "events", "wall_full_speed", e.wallFullSpeed, 1.0f, 500.0f);
    e.wallFullSpeed = std::max(e.wallFullSpeed, e.wallMinSpeed + 1.0f);
    ReadInt(events, "events", "landing_min_air_frames", e.landingMinAirFrames, 0, 6000);

    const toml::value& hd = Section(root, "hd");
    Profile::Hd& h = profile.hd;
    ReadBool(hd, "hd", "enabled", h.enabled);
    ReadFloat(hd, "hd", "master", h.master, 0.0f, 2.0f);
    const toml::value& engine = Section(hd, "engine");
    if (Find(engine, "kart_sound") != nullptr) {
        h.engineKart.sound = ReadString(engine, "hd.engine", "kart_sound");
    }
    if (Find(engine, "bike_sound") != nullptr) {
        h.engineBike.sound = ReadString(engine, "hd.engine", "bike_sound");
    }
    // The rest of [hd.engine] applies to both engine sounds.
    Profile::HdVoice engineSettings = h.engineKart;
    ReadVoice(engine, "hd.engine", engineSettings, false);
    for (Profile::HdVoice* voice : {&h.engineKart, &h.engineBike}) {
        const std::string sound = voice->sound;
        *voice = engineSettings;
        voice->sound = sound;
    }
    ReadFloat(engine, "hd.engine", "pitch_idle", h.enginePitchIdle, 0.1f, 4.0f);
    ReadFloat(engine, "hd.engine", "pitch_top", h.enginePitchTop, 0.1f, 4.0f);
    const struct { const char* key; Profile::HdVoice* voice; } voices[] = {
        {"slip_road", &h.slipRoad}, {"slip_loose", &h.slipLoose}, {"slip_offroad", &h.slipOffroad},
        {"slip_ice", &h.slipIce}, {"sparks_blue", &h.sparksBlue}, {"sparks_orange", &h.sparksOrange},
        {"boost", &h.boost}, {"ramp_boost", &h.rampBoost}, {"mini_turbo", &h.miniTurbo},
        {"wall", &h.wall}, {"landing", &h.landing}, {"hit", &h.hit},
    };
    for (const auto& entry : voices) {
        ReadVoice(Section(hd, entry.key), "hd." + std::string(entry.key), *entry.voice, true);
    }

    ReadBool(hd, "hd", "game_events", h.gameEvents);
    ReadVoice(Section(hd, "menu"), "hd.menu", h.menu, true);
    ReadVoice(Section(hd, "alarm"), "hd.alarm", h.alarm, true);
    ReadVoice(Section(hd, "alarm_item"), "hd.alarm_item", h.alarmItem, true);
    // [hd.rumble]: keys are the game's rumble pattern numbers; entries merge into the defaults.
    for (const auto& [key, value] : Section(hd, "rumble").as_table()) {
        int pattern = -1;
        try {
            size_t used = 0;
            pattern = std::stoi(key, &used);
            if (used != key.size()) {
                pattern = -1;
            }
        } catch (const std::exception&) {
            pattern = -1;
        }
        if (pattern < 0 || pattern > Profile::kMaxRumblePattern) {
            throw ProfileError("hd.rumble keys must be pattern numbers 0 to " + std::to_string(Profile::kMaxRumblePattern) +
                               ", not \"" + key + "\"");
        }
        if (!value.is_table()) {
            throw ProfileError("hd.rumble." + key + " must be a table like { sound = \"SE_VCL_DASH\" }");
        }
        ReadVoice(value, "hd.rumble." + key, h.rumble[pattern], true);
    }

    return profile;
}

constexpr std::string_view kDefaultProfile = R"(# DualSense haptics effect profile for WiiCompiled.
# Edit while the game runs: changes apply within a second. Delete this file to get the
# defaults back. Keys you leave out keep their default.
#
# Rumble values go from 0.0 to 1.0. "low" is the heavy left motor, "high" the light right
# motor. Pulse lengths are in frames (60 per second).

[general]
master = 1.0               # scales every rumble effect
game_rumble = "blend"      # "blend" mixes in the game's own rumble, "replace" drops it
game_rumble_scale = 0.5    # strength of the game's rumble when blended

[drift]
enabled = true
trigger = "right"          # the trigger you drift with: "right" (R2) or "left" (L2)
start_zone = 3             # where resistance starts: 0 (at rest) to 9 (fully pulled)
min_strength = 1           # resistance as a drift starts, 1 to 8
max_strength = 6           # resistance at full charge, 1 to 8
mt_threshold = 270         # charge for a blue mini-turbo
smt_threshold = 300        # extra charge for an orange super mini-turbo (karts only)
ready_frames = 6           # length of the click when a mini-turbo is ready
mt_ready_amplitude = 6     # click strength, 1 to 8
mt_ready_frequency = 40    # click frequency in Hz
smt_ready_amplitude = 8
smt_ready_frequency = 25

[surfaces]
enabled = true
grit = 0.6                 # 0 smooth to 1 fully gritty
full_speed_ratio = 0.8     # speed (fraction of top speed) where surface rumble is strongest
road = { low = 0.0, high = 0.0 }
loose = { low = 0.10, high = 0.25 }          # dirt and sand roads
offroad = { low = 0.30, high = 0.45 }        # grass, dirt and sand off-road
heavy_offroad = { low = 0.50, high = 0.60 }
ice = { low = 0.0, high = 0.10 }
ice_grit = 0.05

[events]
boost_panel = { low = 0.20, high = 0.90, frames = 10 }
mushroom = { low = 0.55, high = 0.80, frames = 12 }
mt_release = { low = 0.30, high = 0.70, frames = 8 }
smt_release = { low = 0.45, high = 0.90, frames = 10 }
hit = { low = 1.0, high = 0.60, frames = 20 }
wall = { low = 0.80, high = 0.40, frames = 7 }
landing = { low = 0.60, high = 0.30, frames = 6 }
mushroom_surge_ratio = 1.12  # speed above top speed that counts as a boost
wall_min_speed = 25.0        # slower wall touches stay silent
wall_full_speed = 80.0       # wall bumps at this speed get the full pulse
landing_min_air_frames = 20  # shorter hops land without a pulse

# HD haptics: with the DualSense on USB, the game's own sound effects play on its two
# motors instead of the rumble above. They are read from your game files at startup.
#   sound     a sound name from the game (empty "" turns the effect off)
#   mode      "textured" feels the sound itself, "smooth" plays only its loudness as a buzz
#   strength  0.0 to 2.0     pitch  playback speed, 0.5 is an octave down
#   cutoff    textured: higher keeps more detail (Hz)
#   carrier   smooth: the buzz tone, lower is deeper (Hz)
#   side      "both", "left" or "right"
[hd]
enabled = true
master = 0.6
game_events = true           # one-shots follow the game's own rumble requests (see [hd.rumble]);
                             # false: boost to hit below play from the kart's state instead

[hd.engine]                  # plays the whole race; pitch follows speed
kart_sound = "SE_VCL_CAR_KART_LOOP"
bike_sound = "SE_VCL_BIKE_4ST_LOOP"
mode = "textured"
strength = 0.2
pitch_idle = 0.6
pitch_top = 1.4

[hd.slip_road]               # while drifting, by ground type
sound = "SE_VCL_SLIP_ASPHALT"
[hd.slip_loose]
sound = "SE_VCL_SLIP_DIRT"
[hd.slip_offroad]
sound = "SE_VCL_SLIP_DIRT"
[hd.slip_ice]
sound = "SE_VCL_SLIP_ICE"

[hd.sparks_blue]             # while a mini-turbo is charged
sound = "SE_VCL_DRIFT_HIBANA_BLUE"
mode = "smooth"
pitch = 0.7
[hd.sparks_orange]
sound = "SE_VCL_DRIFT_HIBANA_RED"
mode = "smooth"
pitch = 0.7

[hd.boost]                   # boost to hit: used only with game_events = false
sound = "SE_VCL_DASH"
[hd.ramp_boost]
sound = "SE_VCL_DASHJ"
mode = "smooth"
[hd.mini_turbo]
sound = "SE_VCL_DASH"
strength = 0.6
[hd.wall]
sound = "SE_VCL_COL_CONCRETE"
[hd.landing]
sound = "SE_VCL_JUMP_ACTION"
mode = "smooth"
[hd.hit]
sound = "SE_VCL_COL_CAR"

# Effects the game itself asks for (game_events = true in [hd]).
[hd.menu]                    # moving onto a menu button
sound = "SE_UI_BTN_IN"
strength = 0.8
[hd.alarm]                   # a Spiny Shell homing in on you (the Wii Remote's warning)
sound = "SE_ITM_ALARM"
strength = 0.7
[hd.alarm_item]              # an item coming at you
sound = "SE_ITM_ALARM_VCL"
strength = 0.5

# The game's rumble patterns, by number, and what plays for each. A pattern the game repeats
# every frame plays its sound once and again only after it ends. Numbers not listed are
# silent; add one with any sound. Meanings come from traces; "?" marks a guess.
[hd.rumble]
0 = { sound = "SE_VCL_COL_CAR", strength = 0.5 }                      # touching another kart
1 = { sound = "SE_VCL_COL_CONCRETE", strength = 0.8 }                 # wall or object hit
2 = { sound = "SE_VCL_JUMP_ACTION", mode = "smooth", strength = 0.5 } # landing ?
3 = { sound = "SE_VCL_DASH", mode = "smooth" }                        # boosts: start, mushroom, trick, slipstream
4 = { sound = "SE_VCL_DASHJ", mode = "smooth", strength = 0.8 }       # boost panel or ramp ?
5 = { sound = "SE_VCL_DASH", mode = "smooth", strength = 0.6 }        # mini-turbo release
9 = { sound = "SE_VCL_SPIN" }                                         # banana
10 = { sound = "SE_VCL_SPIN" }                                        # POW, Goomba, fire
11 = { sound = "SE_ITM_STAR_HIT" }                                    # shell or star knockback
12 = { sound = "SE_ITM_STAR_HIT" }                                    # Bullet Bill hit
15 = { sound = "SE_VCL_SPIN" }                                        # lightning
19 = { sound = "SE_ITM_BOX_BRK", strength = 0.7 }                     # item box
21 = { sound = "SE_ITM_THNDR_USE", mode = "smooth", strength = 0.8 }  # using lightning
23 = { sound = "SE_ITM_STAR_HIT", strength = 0.8 }                    # explosion nearby
24 = { sound = "SE_VCL_COL_CAR" }                                     # kart bump
27 = { sound = "SE_ITM_BIG_KINOKO_USE", mode = "smooth" }             # Mega Mushroom
28 = { sound = "SE_VCL_COL_CAR" }                                     # squashed by a kart
34 = { sound = "SE_VCL_COL_CAR" }                                     # crushed (Thwomp, press, Mega)
36 = { sound = "SE_ITM_STAR_HIT" }                                    # launched (Spiny Shell, bomb)
40 = { sound = "SE_ITM_KILLER_OFF", mode = "smooth", strength = 0.8 } # Bullet Bill ends
)";

float Clamp01(float value) {
    return std::clamp(value, 0.0f, 1.0f);
}

Rumble Max(Rumble a, Rumble b) {
    return {std::max(a.low, b.low), std::max(a.high, b.high)};
}

Rumble Scale(Rumble rumble, float scale) {
    return {rumble.low * scale, rumble.high * scale};
}

bool OnBoost(const KartFrame& frame) {
    return frame.onBoostPanel || (frame.surfaceFlags & (kSurfaceBoostPanel | kSurfaceBoostRamp)) != 0;
}

// Long enough to cover the speed-up after an MT or panel so it is not also read as a mushroom.
constexpr int kBoostCooldownFrames = 30;

} // namespace

TriggerEffect Off() noexcept {
    TriggerEffect effect{};
    effect[0] = kModeOff;
    return effect;
}

TriggerEffect Feedback(int startZone, int strength) noexcept {
    if (strength <= 0) {
        return Off();
    }
    TriggerEffect effect{};
    effect[0] = kModeFeedback;
    WriteZones(effect, ZonesFrom(startZone, std::min(strength, kMaxStrength)));
    return effect;
}

TriggerEffect Vibration(int startZone, int amplitude, int frequency) noexcept {
    if (amplitude <= 0 || frequency <= 0) {
        return Off();
    }
    TriggerEffect effect{};
    effect[0] = kModeVibration;
    WriteZones(effect, ZonesFrom(startZone, std::min(amplitude, kMaxStrength)));
    effect[9] = static_cast<uint8_t>(std::min(frequency, 255));
    return effect;
}

std::array<uint8_t, kEffectsPayloadSize> TriggerPayload(const TriggerEffect& right,
                                                         const TriggerEffect& left) noexcept {
    std::array<uint8_t, kEffectsPayloadSize> payload{};
    payload[0] = kEnableRightTrigger | kEnableLeftTrigger;
    std::copy(right.begin(), right.end(), payload.begin() + kRightTriggerOffset);
    std::copy(left.begin(), left.end(), payload.begin() + kLeftTriggerOffset);
    return payload;
}

std::map<int, Profile::HdVoice> Profile::Hd::DefaultRumbleVoices() {
    using M = HdMode;
    return {
        {0, {"SE_VCL_COL_CAR", M::Textured, 0.5f}},
        {1, {"SE_VCL_COL_CONCRETE", M::Textured, 0.8f}},
        {2, {"SE_VCL_JUMP_ACTION", M::Smooth, 0.5f}},
        {3, {"SE_VCL_DASH", M::Smooth, 1.0f}},
        {4, {"SE_VCL_DASHJ", M::Smooth, 0.8f}},
        {5, {"SE_VCL_DASH", M::Smooth, 0.6f}},
        {9, {"SE_VCL_SPIN"}},
        {10, {"SE_VCL_SPIN"}},
        {11, {"SE_ITM_STAR_HIT"}},
        {12, {"SE_ITM_STAR_HIT"}},
        {15, {"SE_VCL_SPIN"}},
        {19, {"SE_ITM_BOX_BRK", M::Textured, 0.7f}},
        {21, {"SE_ITM_THNDR_USE", M::Smooth, 0.8f}},
        {23, {"SE_ITM_STAR_HIT", M::Textured, 0.8f}},
        {24, {"SE_VCL_COL_CAR"}},
        {27, {"SE_ITM_BIG_KINOKO_USE", M::Smooth, 1.0f}},
        {28, {"SE_VCL_COL_CAR"}},
        {34, {"SE_VCL_COL_CAR"}},
        {36, {"SE_ITM_STAR_HIT"}},
        {40, {"SE_ITM_KILLER_OFF", M::Smooth, 0.8f}},
    };
}

std::vector<std::string> Profile::Hd::SoundNames() const {
    std::vector<std::string> names;
    auto add = [&names](const HdVoice& voice) {
        if (!voice.sound.empty() && std::find(names.begin(), names.end(), voice.sound) == names.end()) {
            names.push_back(voice.sound);
        }
    };
    for (const HdVoice* voice : {&engineKart, &engineBike, &slipRoad, &slipLoose, &slipOffroad, &slipIce, &sparksBlue,
                                 &sparksOrange, &boost, &rampBoost, &miniTurbo, &wall, &landing, &hit, &menu, &alarm,
                                 &alarmItem}) {
        add(*voice);
    }
    for (const auto& entry : rumble) {
        add(entry.second);
    }
    return names;
}

bool ParseProfile(std::string_view text, Profile& profile, std::string& error) {
    try {
        profile = ParseDocument(toml::parse_str(std::string(text)));
        return true;
    } catch (const ProfileError& e) {
        error = e.what();
    } catch (const std::exception& e) {
        error = e.what();
    }
    return false;
}

std::string_view DefaultProfileText() noexcept {
    return kDefaultProfile;
}

Surface ClassifySurface(const KartFrame& frame) noexcept {
    const uint32_t kcl = frame.floorKclMask;
    if (OnBoost(frame) || (kcl & (KclBit(kKclBoostPad) | KclBit(kKclBoostRamp))) != 0) {
        return Surface::Boost;
    }
    if ((kcl & KclBit(kKclHeavyOffroad)) != 0) {
        return Surface::HeavyOffroad;
    }
    if ((kcl & (KclBit(kKclOffroad) | KclBit(kKclWeakOffroad))) != 0 ||
        (frame.surfaceFlags & kSurfaceOffroad) != 0) {
        return Surface::Offroad;
    }
    if ((kcl & KclBit(kKclSlipperyRoad2)) != 0) {
        return Surface::Ice;
    }
    if ((kcl & KclBit(kKclSlipperyRoad)) != 0) {
        return Surface::Loose;
    }
    return Surface::Road;
}

void Engine::Reset() noexcept {
    m_hasPrevious = false;
    m_previous = KartFrame{};
    m_mtReadyFired = false;
    m_smtReadyFired = false;
    m_readyFrames = 0;
    m_readyIsSmt = false;
    m_recentBoostFrames = 0;
    m_pulseCount = 0;
}

void Engine::Start(const Pulse& pulse, float scale) {
    if (pulse.frames <= 0) {
        return;
    }
    const ActivePulse started{Scale(pulse.rumble, scale), pulse.frames, pulse.frames};
    if (m_pulseCount < kMaxPulses) {
        m_pulses[m_pulseCount++] = started;
        return;
    }
    // Full: replace the pulse closest to its end.
    auto weakest = std::min_element(m_pulses.begin(), m_pulses.end(), [](const ActivePulse& a, const ActivePulse& b) {
        return a.remaining < b.remaining;
    });
    *weakest = started;
}

// xorshift32: cheap, deterministic, and only ever used for output texture.
float Engine::Noise() noexcept {
    m_noise ^= m_noise << 13;
    m_noise ^= m_noise >> 17;
    m_noise ^= m_noise << 5;
    return static_cast<float>(m_noise >> 8) / static_cast<float>(1u << 24);
}

Output Engine::Step(const KartFrame& frame, const Profile& profile, bool gameRumble) noexcept {
    const Profile::Drift& drift = profile.drift;
    const Profile::Events& events = profile.events;
    const bool drifting = frame.driftState != 0;

    // Mini-turbo ready clicks fire once per drift.
    if (!drifting) {
        m_mtReadyFired = false;
        m_smtReadyFired = false;
        m_readyFrames = 0;
    } else {
        if (!m_mtReadyFired && frame.mtCharge >= drift.mtThreshold) {
            m_mtReadyFired = true;
            m_readyFrames = drift.readyFrames;
            m_readyIsSmt = false;
        }
        if (!frame.isBike && !m_smtReadyFired && frame.smtCharge >= drift.smtThreshold) {
            m_smtReadyFired = true;
            m_readyFrames = drift.readyFrames;
            m_readyIsSmt = true;
        }
    }

    if (m_recentBoostFrames > 0) {
        --m_recentBoostFrames;
    }

    Output output;
    if (m_hasPrevious) {
        const KartFrame& previous = m_previous;
        if (previous.driftState != 0 && !drifting) {
            if (!previous.isBike && previous.smtCharge >= drift.smtThreshold) {
                Start(events.smtRelease);
                output.events |= kEventSmtRelease;
                m_recentBoostFrames = kBoostCooldownFrames;
            } else if (previous.mtCharge >= drift.mtThreshold) {
                Start(events.mtRelease);
                output.events |= kEventMtRelease;
                m_recentBoostFrames = kBoostCooldownFrames;
            }
        }
        if (OnBoost(frame) && !OnBoost(previous)) {
            Start(events.boostPanel);
            output.events |= (frame.surfaceFlags & kSurfaceBoostRamp) != 0 ? kEventBoostRamp : kEventBoostPanel;
            m_recentBoostFrames = kBoostCooldownFrames;
        }
        if (frame.speedRatio >= events.mushroomSurgeRatio && previous.speedRatio < events.mushroomSurgeRatio &&
            m_recentBoostFrames == 0) {
            Start(events.mushroom);
            output.events |= kEventMushroom;
            m_recentBoostFrames = kBoostCooldownFrames;
        }
        if (frame.hit && !previous.hit) {
            Start(events.hit);
            output.events |= kEventHit;
        }
        const bool wall = (frame.surfaceFlags & kSurfaceWall) != 0;
        const bool wasWall = (previous.surfaceFlags & kSurfaceWall) != 0;
        const float impactSpeed = std::max(std::fabs(frame.speed), std::fabs(previous.speed));
        if (wall && !wasWall && impactSpeed >= events.wallMinSpeed) {
            output.wallScale = Clamp01(impactSpeed / events.wallFullSpeed);
            Start(events.wall, output.wallScale);
            output.events |= kEventWall;
        }
        if (frame.grounded && !previous.grounded &&
            previous.airtime >= static_cast<uint32_t>(events.landingMinAirFrames)) {
            Start(events.landing);
            output.events |= kEventLanding;
        }
    }
    m_previous = frame;
    m_hasPrevious = true;


    TriggerEffect driftEffect = Off();
    if (drift.enabled) {
        if (m_readyFrames > 0) {
            --m_readyFrames;
            driftEffect = m_readyIsSmt
                ? Vibration(drift.startZone, drift.smtReadyAmplitude, drift.smtReadyFrequency)
                : Vibration(drift.startZone, drift.mtReadyAmplitude, drift.mtReadyFrequency);
        } else if (drifting) {
            const float mt = static_cast<float>(std::clamp(frame.mtCharge, 0, drift.mtThreshold));
            const float smt = static_cast<float>(std::clamp(frame.smtCharge, 0, drift.smtThreshold));
            const float charge = frame.isBike ? mt : mt + smt;
            const float full = static_cast<float>(frame.isBike ? drift.mtThreshold
                                                               : drift.mtThreshold + drift.smtThreshold);
            const float fraction = Clamp01(charge / full);
            const int strength = drift.minStrength +
                static_cast<int>(std::lround(fraction * static_cast<float>(drift.maxStrength - drift.minStrength)));
            driftEffect = Feedback(drift.startZone, strength);
        }
    }
    (drift.trigger == Trigger::Right ? output.right : output.left) = driftEffect;

    Rumble rumble;
    const Profile::Surfaces& surfaces = profile.surfaces;
    if (surfaces.enabled && frame.grounded) {
        Rumble base;
        float grit = surfaces.grit;
        switch (ClassifySurface(frame)) {
        case Surface::Road: base = surfaces.road; break;
        case Surface::Loose: base = surfaces.loose; break;
        case Surface::Offroad: base = surfaces.offroad; break;
        case Surface::HeavyOffroad: base = surfaces.heavyOffroad; break;
        case Surface::Ice:
            base = surfaces.ice;
            grit = surfaces.iceGrit;
            break;
        case Surface::Boost: break;
        }
        const float speedScale = Clamp01(std::fabs(frame.speedRatio) / surfaces.fullSpeedRatio);
        rumble = Scale(base, speedScale * (1.0f - grit * Noise()));
    }

    size_t kept = 0;
    for (size_t i = 0; i < m_pulseCount; ++i) {
        ActivePulse& pulse = m_pulses[i];
        const float envelope = static_cast<float>(pulse.remaining) / static_cast<float>(pulse.frames);
        rumble = Max(rumble, Scale(pulse.rumble, envelope));
        if (--pulse.remaining > 0) {
            m_pulses[kept++] = pulse;
        }
    }
    m_pulseCount = kept;

    if (gameRumble && profile.gameRumble == GameRumbleMode::Blend) {
        rumble = Max(rumble, {profile.gameRumbleScale, profile.gameRumbleScale});
    }

    output.rumble = {Clamp01(rumble.low * profile.master), Clamp01(rumble.high * profile.master)};
    return output;
}

} // namespace DualSenseEffects
