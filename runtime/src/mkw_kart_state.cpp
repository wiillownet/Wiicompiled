#include "mkw_kart_state.h"

#include "memory.h"
#include "runtime_log.h"

#include "guest_abi/guest_region.h"

namespace MkwKartState {
namespace {

// System::RaceManager (size 0x4C).
constexpr uint32_t kRaceManagerPlayers = 0x0C; // RaceManagerPlayer**
constexpr uint32_t kRaceManagerTimer = 0x20;   // u32, frames since the countdown started
constexpr uint32_t kRaceManagerStage = 0x28;   // RaceStage
constexpr size_t kRaceManagerSize = 0x4C;
// System::RaceManagerPlayer (size 0x54).
constexpr uint32_t kRacePlayerFlags = 0x38;
constexpr uint32_t kRacePlayerFinished = 0x2;
constexpr size_t kRacePlayerSize = 0x54;

// Kart::KartObjectManager. Not decompiled yet: the slot and both fields are inferred, which
// is why every kart is checked against its own player index before anything is trusted.
constexpr uint32_t kManagerObjects = 0x20; // KartObject**
constexpr uint32_t kManagerCount = 0x24;   // u8
constexpr size_t kManagerSize = 0x28;

// Kart::KartObject is a KartObjectProxy: its first word is the KartAccessor*.
constexpr size_t kObjectSize = 0x10;

// Kart::KartAccessor (size 0x64).
constexpr uint32_t kAccessorSettings = 0x00;
constexpr uint32_t kAccessorState = 0x04;
constexpr uint32_t kAccessorBody = 0x08;
constexpr uint32_t kAccessorMove = 0x28;
constexpr uint32_t kAccessorCollide = 0x30;
constexpr size_t kAccessorSize = 0x64;

// Kart::KartSettings (size 0x3C).
constexpr uint32_t kSettingsIsBike = 0x00;
constexpr uint32_t kSettingsPlayerIdx = 0x10;
constexpr size_t kSettingsSize = 0x3C;

// Kart::KartState (size 0xC0): RKBitField<160> flags, then the airtime counter.
constexpr uint32_t kStateFlags = 0x04;
constexpr uint32_t kStateAirtime = 0x1C;
constexpr size_t kStateSize = 0xC0;
constexpr uint32_t kFlagTouchingGround = 18;
constexpr uint32_t kFlagLargeFlipHit = 25;
constexpr uint32_t kFlagHitItemOrObject = 32;
constexpr uint32_t kFlagCpu = 0x80;
constexpr uint32_t kFlagLocal = 0x81;
constexpr uint32_t kFlagOnlineLocal = 0x82;
constexpr uint32_t kFlagGhost = 0x86;

// Kart::KartMove (size 0x294).
constexpr uint32_t kMoveSpeed = 0x20;       // f32
constexpr uint32_t kMoveSpeedRatio = 0xB4;  // f32, speed / base speed
constexpr uint32_t kMoveDriftState = 0xFC;  // s16
constexpr uint32_t kMoveMtCharge = 0xFE;    // s16
constexpr uint32_t kMoveSmtCharge = 0x100;  // s16
constexpr uint32_t kMovePadType = 0x250;    // u32
constexpr uint32_t kPadTypeBoostPanel = 0x1;
constexpr size_t kMoveSize = 0x294;

// Kart::KartCollide: surfaceFlags after the IKartCollide vtable, the proxy and four fields.
constexpr uint32_t kCollideSurfaceFlags = 0x2C;
constexpr size_t kCollideSize = 0x74;

// Body collision: KartBody::mpPhysics, KartPhysics::mpHitboxGroup, HitboxGroup::colInfo,
// KartCollisionInfo::floorKclTypeMask.
constexpr uint32_t kBodyPhysics = 0x90;
constexpr size_t kBodySize = 0x94;
constexpr uint32_t kPhysicsHitboxGroup = 0x08;
constexpr size_t kPhysicsSize = 0x100;
constexpr uint32_t kHitboxGroupColInfo = 0x08;
constexpr size_t kHitboxGroupSize = 0x9C;
constexpr uint32_t kColInfoFloorKclMask = 0x6C;

struct InvalidData {};

uint32_t ReadPointer(uint32_t address, size_t pointeeSize) {
    const uint32_t pointer = Memory::Read32(address);
    if (pointer == 0 || !Memory::Contains(pointer, pointeeSize)) {
        throw InvalidData{};
    }
    return pointer;
}

bool Flag(uint32_t state, uint32_t flag) {
    const uint32_t word = Memory::Read32(state + kStateFlags + 4 * (flag / 32));
    return ((word >> (flag % 32)) & 1u) != 0;
}

int16_t ReadS16(uint32_t address) {
    return static_cast<int16_t>(Memory::Read16(address));
}

// The floor type under the body. Missing data only loses the KCL detail, not the kart.
uint32_t ReadFloorKclMask(uint32_t accessor) {
    try {
        const uint32_t body = ReadPointer(accessor + kAccessorBody, kBodySize);
        const uint32_t physics = ReadPointer(body + kBodyPhysics, kPhysicsSize);
        const uint32_t group = ReadPointer(physics + kPhysicsHitboxGroup, kHitboxGroupSize);
        return Memory::Read32(group + kHitboxGroupColInfo + kColInfoFloorKclMask);
    } catch (const InvalidData&) {
        return 0;
    }
}

bool ReadFinished(uint32_t raceManager, uint8_t playerIdx) {
    const uint32_t players = ReadPointer(raceManager + kRaceManagerPlayers, 4 * kMaxKarts);
    const uint32_t player = ReadPointer(players + 4u * playerIdx, kRacePlayerSize);
    return (Memory::Read32(player + kRacePlayerFlags) & kRacePlayerFinished) != 0;
}

DualSenseEffects::KartFrame ReadFrame(uint32_t accessor, uint32_t settings, uint32_t state) {
    const uint32_t move = ReadPointer(accessor + kAccessorMove, kMoveSize);
    const uint32_t collide = ReadPointer(accessor + kAccessorCollide, kCollideSize);

    DualSenseEffects::KartFrame frame;
    frame.isBike = Memory::Read32(settings + kSettingsIsBike) != 0;
    frame.driftState = ReadS16(move + kMoveDriftState);
    frame.mtCharge = ReadS16(move + kMoveMtCharge);
    frame.smtCharge = ReadS16(move + kMoveSmtCharge);
    frame.speed = Memory::ReadFloat32(move + kMoveSpeed);
    frame.speedRatio = Memory::ReadFloat32(move + kMoveSpeedRatio);
    frame.onBoostPanel = (Memory::Read32(move + kMovePadType) & kPadTypeBoostPanel) != 0;
    frame.surfaceFlags = Memory::Read32(collide + kCollideSurfaceFlags);
    frame.floorKclMask = ReadFloorKclMask(accessor);
    frame.hit = Flag(state, kFlagHitItemOrObject) || Flag(state, kFlagLargeFlipHit);
    frame.grounded = Flag(state, kFlagTouchingGround);
    frame.airtime = Memory::Read32(state + kStateAirtime);
    return frame;
}

Snapshot ReadUnchecked() {
    Snapshot snapshot;
    const uint32_t raceManager = ReadPointer(MKW_GADDR(809BD730), kRaceManagerSize);
    const uint32_t stage = Memory::Read32(raceManager + kRaceManagerStage);
    snapshot.stage = stage <= static_cast<uint32_t>(Stage::Finished) ? static_cast<Stage>(stage) : Stage::Unknown;
    snapshot.raceTimer = Memory::Read32(raceManager + kRaceManagerTimer);
    if (snapshot.stage == Stage::Unknown || snapshot.stage == Stage::Intro) {
        return snapshot;
    }

    const uint32_t manager = ReadPointer(MKW_GADDR(809C18F8), kManagerSize);
    const uint8_t count = Memory::Read8(manager + kManagerCount);
    if (count == 0 || count > kMaxKarts) {
        throw InvalidData{};
    }
    const uint32_t objects = ReadPointer(manager + kManagerObjects, 4u * count);
    for (uint8_t i = 0; i < count; ++i) {
        const uint32_t object = ReadPointer(objects + 4u * i, kObjectSize);
        const uint32_t accessor = ReadPointer(object, kAccessorSize);
        const uint32_t settings = ReadPointer(accessor + kAccessorSettings, kSettingsSize);
        if (Memory::Read8(settings + kSettingsPlayerIdx) != i) {
            throw InvalidData{};
        }
        const uint32_t state = ReadPointer(accessor + kAccessorState, kStateSize);
        const bool local = Flag(state, kFlagLocal) || Flag(state, kFlagOnlineLocal);
        if (!local || Flag(state, kFlagGhost) || Flag(state, kFlagCpu) ||
            snapshot.localCount == kMaxLocalPlayers) {
            continue;
        }
        LocalKart& kart = snapshot.local[snapshot.localCount++];
        kart.playerIdx = i;
        kart.finished = ReadFinished(raceManager, i);
        kart.frame = ReadFrame(accessor, settings, state);
    }
    snapshot.valid = true;
    return snapshot;
}

bool g_reportedInvalid = false;

} // namespace

bool RegionSupported() noexcept {
    return GuestRegion::Current() == GuestRegion::Id::Pal;
}

Snapshot Read() noexcept {
    if (!RegionSupported()) {
        return {};
    }
    try {
        return ReadUnchecked();
    } catch (const InvalidData&) {
    } catch (const Memory::AccessViolation&) {
    }
    // Loading screens legitimately have half-built kart data, so only a failure during the
    // race itself is worth a line in the log.
    Snapshot snapshot;
    try {
        const uint32_t raceManager = Memory::Read32(MKW_GADDR(809BD730));
        if (raceManager != 0 && Memory::Contains(raceManager, kRaceManagerSize) &&
            Memory::Read32(raceManager + kRaceManagerStage) == static_cast<uint32_t>(Stage::Race) &&
            !g_reportedInvalid) {
            g_reportedInvalid = true;
            RT_LOGF(RT_TAG_HAPTICS, "kart data did not pass validation during a race; game-state "
                                    "effects stay off and the game's own rumble is used\n");
        }
    } catch (const Memory::AccessViolation&) {
    }
    return snapshot;
}

} // namespace MkwKartState
