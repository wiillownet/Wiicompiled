#pragma once

// DualSense haptics, pure part: trigger effect encoding, the effect profile and the
// per-player effect engine. Nothing here touches SDL or guest memory, so it is unit tested
// on its own (tests/dualsense_effects_tests.cpp). dualsense_haptics.cpp feeds it game state
// and sends its output to the controller.

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <string_view>

namespace DualSenseEffects {

// ---- Trigger effects --------------------------------------------------------------------

// One adaptive trigger's 11-byte effect block. The travel is split into zones 0 (rest) to 9
// (fully pulled).
inline constexpr size_t kTriggerEffectSize = 11;
using TriggerEffect = std::array<uint8_t, kTriggerEffectSize>;

inline constexpr int kZoneCount = 10;
inline constexpr int kMaxStrength = 8;

// Releases the trigger: no resistance, no vibration.
TriggerEffect Off() noexcept;
// Constant resistance from startZone to the end of the travel. strength 1..8; 0 gives Off().
TriggerEffect Feedback(int startZone, int strength) noexcept;
// Vibration from startZone to the end of the travel. amplitude 1..8, frequency in Hz.
TriggerEffect Vibration(int startZone, int amplitude, int frequency) noexcept;

// The 47-byte payload SDL_SendGamepadEffect expects for a PS5 pad (SDL's DS5EffectsState_t),
// with only the two trigger effects enabled. SDL adds the USB or Bluetooth report header.
inline constexpr size_t kEffectsPayloadSize = 47;
inline constexpr size_t kRightTriggerOffset = 10;
inline constexpr size_t kLeftTriggerOffset = 21;
inline constexpr uint8_t kEnableRightTrigger = 0x04;
inline constexpr uint8_t kEnableLeftTrigger = 0x08;
std::array<uint8_t, kEffectsPayloadSize> TriggerPayload(const TriggerEffect& right,
                                                         const TriggerEffect& left) noexcept;

// ---- Profile ----------------------------------------------------------------------------

enum class Trigger { Right, Left };
enum class GameRumbleMode { Blend, Replace };

// Motor strength 0..1 for the low (left, heavy) and high (right, light) motors.
struct Rumble {
    float low = 0.0f;
    float high = 0.0f;
};

// A short rumble that fades out linearly over its length.
struct Pulse {
    Rumble rumble;
    int frames = 0;
};

struct Profile {
    float master = 1.0f;
    GameRumbleMode gameRumble = GameRumbleMode::Blend;
    float gameRumbleScale = 0.5f;

    struct Drift {
        bool enabled = true;
        Trigger trigger = Trigger::Right;
        int startZone = 3;
        int minStrength = 1;
        int maxStrength = 6;
        int mtThreshold = 270;
        int smtThreshold = 300;
        int readyFrames = 6;
        int mtReadyAmplitude = 6;
        int mtReadyFrequency = 40;
        int smtReadyAmplitude = 8;
        int smtReadyFrequency = 25;
    } drift;

    struct Surfaces {
        bool enabled = true;
        // How much of the rumble is random per frame, 0 smooth to 1 fully gritty.
        float grit = 0.6f;
        // Speed ratio at which surface rumble reaches full strength.
        float fullSpeedRatio = 0.8f;
        Rumble road{0.0f, 0.0f};
        Rumble offroad{0.30f, 0.45f};
        Rumble heavyOffroad{0.50f, 0.60f};
        // Dirt and sand roads (KCL slippery road): no slowdown, light grit.
        Rumble loose{0.10f, 0.25f};
        // Ice (KCL slippery road 2): light and smooth.
        Rumble ice{0.0f, 0.10f};
        float iceGrit = 0.05f;
    } surfaces;

    struct Events {
        Pulse boostPanel{{0.20f, 0.90f}, 10};
        Pulse mushroom{{0.55f, 0.80f}, 12};
        Pulse mtRelease{{0.30f, 0.70f}, 8};
        Pulse smtRelease{{0.45f, 0.90f}, 10};
        Pulse hit{{1.00f, 0.60f}, 20};
        Pulse wall{{0.80f, 0.40f}, 7};
        Pulse landing{{0.60f, 0.30f}, 6};
        float mushroomSurgeRatio = 1.12f;
        float wallMinSpeed = 25.0f;
        float wallFullSpeed = 80.0f;
        int landingMinAirFrames = 20;
    } events;

    // Highest rumble pattern number [hd.rumble] accepts.
    static constexpr int kMaxRumblePattern = 63;

    // HD haptics (DualSense over USB): game sound effects played on the two motors.
    enum class HdMode { Textured, Smooth };
    enum class HdSide { Both, Left, Right };
    struct HdVoice {
        std::string sound;      // a sequence sound in revo_kart.brsar; empty turns it off
        HdMode mode = HdMode::Textured;
        float strength = 1.0f;  // 0..2
        float pitch = 1.0f;     // playback rate, 0.1..4
        float cutoff = 300.0f;  // textured: low-pass in Hz
        float carrier = 80.0f;  // smooth: tone in Hz
        HdSide side = HdSide::Both;
    };
    struct Hd {
        bool enabled = true;
        float master = 0.6f;
        // The engine loop is off by default (constant buzzing); name a sound to turn it on,
        // e.g. "SE_VCL_CAR_KART_LOOP", "SE_VCL_BIKE_4ST_LOOP". Drift slip plays only while drifting.
        HdVoice engineKart{"", HdMode::Textured, 0.2f};
        HdVoice engineBike{"", HdMode::Textured, 0.2f};
        float enginePitchIdle = 0.6f; // engine pitch at a standstill
        float enginePitchTop = 1.4f;  // engine pitch at top speed
        HdVoice slipRoad{"SE_VCL_SLIP_ASPHALT", HdMode::Textured, 0.5f};
        HdVoice slipLoose{"SE_VCL_SLIP_DIRT", HdMode::Textured, 0.5f};
        HdVoice slipOffroad{"SE_VCL_SLIP_DIRT", HdMode::Textured, 0.5f};
        HdVoice slipIce{"SE_VCL_SLIP_ICE", HdMode::Textured, 0.5f};
        // Played once when a mini-turbo (blue) or super mini-turbo (orange) is ready.
        HdVoice sparksBlue{"SE_VCL_DRIFT_HIBANA_BLUE", HdMode::Smooth, 0.6f, 0.7f};
        HdVoice sparksOrange{"SE_VCL_DRIFT_HIBANA_RED", HdMode::Smooth, 0.8f, 0.7f};
        HdVoice boost{"SE_VCL_DASH"};
        HdVoice rampBoost{"SE_VCL_DASHJ", HdMode::Smooth};
        HdVoice miniTurbo{"SE_VCL_DASH", HdMode::Textured, 0.6f};
        HdVoice wall{"SE_VCL_COL_CONCRETE"};
        HdVoice landing{"SE_VCL_JUMP_ACTION", HdMode::Smooth};
        HdVoice hit{"SE_VCL_COL_CAR"};

        // One-shots from the game's own signals (game_signals.h). With game_events off, the
        // boost to hit voices above play from kart state instead.
        bool gameEvents = true;
        HdVoice menu{"SE_UI_BTN_IN", HdMode::Smooth, 1.5f, 1.0f, 300.0f, 120.0f}; // cursor onto a button
        HdVoice alarm{"SE_ITM_ALARM", HdMode::Textured, 0.7f};      // Spiny Shell homing in
        HdVoice alarmItem{"SE_ITM_ALARM_VCL", HdMode::Textured, 0.5f}; // an item coming at you
        std::map<int, HdVoice> rumble = DefaultRumbleVoices();     // game rumble pattern -> voice

        static std::map<int, HdVoice> DefaultRumbleVoices();
        // Every sound name the profile uses, without duplicates or empty names.
        std::vector<std::string> SoundNames() const;
    } hd;
};

// Parses a profile. Keys left out keep the defaults; out-of-range values are clamped.
// Returns false with a message (and leaves `profile` unchanged) on a syntax or type error.
bool ParseProfile(std::string_view text, Profile& profile, std::string& error);

// The commented default profile written for the user to edit.
std::string_view DefaultProfileText() noexcept;

// ---- Engine -----------------------------------------------------------------------------

// Surface flags (Kart::KartCollide::surfaceFlags) used here.
inline constexpr uint32_t kSurfaceWall = 0x1;
inline constexpr uint32_t kSurfaceBoostRamp = 0x10;
inline constexpr uint32_t kSurfaceOffroad = 0x40;
inline constexpr uint32_t kSurfaceBoostPanel = 0x100;

// KCL collision types (Field COL_TYPE_*), as bits of KartCollisionInfo::floorKclTypeMask.
inline constexpr uint32_t KclBit(int type) { return 1u << type; }
inline constexpr int kKclSlipperyRoad = 1;
inline constexpr int kKclWeakOffroad = 2;
inline constexpr int kKclOffroad = 3;
inline constexpr int kKclHeavyOffroad = 4;
inline constexpr int kKclSlipperyRoad2 = 5;
inline constexpr int kKclBoostPad = 6;
inline constexpr int kKclBoostRamp = 7;

// One frame of the local player's kart, as read from the game.
struct KartFrame {
    bool isBike = false;
    int driftState = 0; // 0 when not drifting
    int mtCharge = 0;
    int smtCharge = 0;
    float speed = 0.0f;
    float speedRatio = 0.0f;
    uint32_t surfaceFlags = 0;
    uint32_t floorKclMask = 0;
    bool onBoostPanel = false;
    bool hit = false;
    bool grounded = true;
    uint32_t airtime = 0;
};

// Events Step found this frame, for HD haptics.
enum Event : uint32_t {
    kEventBoostPanel = 1u << 0,
    kEventBoostRamp = 1u << 1,
    kEventMushroom = 1u << 2,
    kEventMtRelease = 1u << 3,
    kEventSmtRelease = 1u << 4,
    kEventHit = 1u << 5,
    kEventWall = 1u << 6,
    kEventLanding = 1u << 7,
};

struct Output {
    TriggerEffect right = Off();
    TriggerEffect left = Off();
    Rumble rumble;
    uint32_t events = 0;    // Event bits
    float wallScale = 0.0f; // 0..1 by impact speed when kEventWall is set
};

enum class Surface { Road, Loose, Offroad, HeavyOffroad, Ice, Boost };
Surface ClassifySurface(const KartFrame& frame) noexcept;

// Turns successive kart frames into controller output. Events are found by comparing each
// frame with the previous one, so call Step exactly once per game frame and Reset whenever
// the sequence breaks (race start, pause, port change).
class Engine {
public:
    void Reset() noexcept;
    // gameRumble: whether the game currently asks this port's motor to run.
    Output Step(const KartFrame& frame, const Profile& profile, bool gameRumble) noexcept;

private:
    struct ActivePulse {
        Rumble rumble;
        int frames = 0;
        int remaining = 0;
    };

    void Start(const Pulse& pulse, float scale = 1.0f);
    float Noise() noexcept;

    bool m_hasPrevious = false;
    KartFrame m_previous;
    bool m_mtReadyFired = false;
    bool m_smtReadyFired = false;
    int m_readyFrames = 0;
    bool m_readyIsSmt = false;
    int m_recentBoostFrames = 0;
    uint32_t m_noise = 0x9E3779B9u;
    // Fixed storage: Step runs every frame on the guest thread and must not allocate.
    static constexpr size_t kMaxPulses = 8;
    std::array<ActivePulse, kMaxPulses> m_pulses{};
    size_t m_pulseCount = 0;
};

} // namespace DualSenseEffects
