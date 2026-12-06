# DualSense haptics: investigation and plan

Scope and constraints are in [decisions.md](decisions.md). This file records what the
investigation found and how v1 is built. Paths are relative to the repo root. "Verified" means
read in this repo, the doldecomp/mkw repo, or SDL 3.4.10 source. "Inferred" means not provable
from source available here and checked at runtime instead.

## 1. SDL and the existing controller path

**SDL version.** SDL3 3.4.10, pinned in `aurora-main/cmake/AuroraDependencyVersions.cmake`
(`AURORA_SDL3_REF refs/tags/release-3.4.10`), fetched by FetchContent through
`aurora-main/cmake/AuroraSDL3Provider.cmake` (`-DAURORA_SDL3_PROVIDER=vendor` in
`Launcher/NativeBuildFlags.ps1`). HIDAPI and the PS5 driver keep SDL's defaults (enabled).
No PS5-specific hints are set.

**Open and close.** `aurora-main/lib/window.cpp` pumps SDL events. `SDL_EVENT_GAMEPAD_ADDED`
goes to `aurora::gamepad::add_controller` (`aurora-main/lib/gamepad.cpp`), which calls
`SDL_OpenGamepad` and stores the handle in `g_GameControllers`. Removal calls
`SDL_CloseGamepad`. Port assignment is per player index with saved port preferences.

**Handle access.** Runtime code gets the handle per GameCube port with
`PADGetIndexForPort(port)` then `PADGetSDLGamepadForIndex(index)` (declared in
`aurora-main/include/dolphin/pad.h`). `runtime/src/motion_trick.cpp` already does this, and
skips ports driven by the keyboard (`PADGetKeyButtonBindings`).

**Threading.** Guest code runs as fibers on one guest thread. VI retrace, `PADRead` HLE and
the game's rumble calls all run on it. SDL sends HIDAPI output reports on its own rumble
thread. So the haptics module runs entirely on the guest thread with no extra locking against
the game.

**Button mapping.** Aurora maps SDL buttons to GameCube buttons per port.
`runtime/src/settings_overlay.cpp` offers presets: GameCube (`PADRestoreDefaultMapping`),
Classic Controller Pro and PlayStation (`kClassicProPreset`, `kPlayStationPreset`).
`runtime/src/hle/input/pad.cpp` then fills full analog L/R for digital trigger bindings,
applies `InputBindings::Apply` and `MotionTrick::Apply`.

**Rumble, end to end.**
1. The game calls `PADControlMotor` (PAL 0x801AF908). `PPC_NATIVE_OVERRIDE` replaces it
   with `PAD__ControlMotor_HLE` in `runtime/src/hle/input/pad.cpp`.
2. That function turns `PAD_MOTOR_RUMBLE` into `PAD_MOTOR_STOP` when "Controller vibration"
   is off (`g_rumbleEnabled`), then calls aurora `PADControlMotor`.
3. Aurora (`aurora-main/lib/dolphin/pad/pad.cpp`) calls
   `aurora::gamepad::controller_rumble`, which calls `SDL_RumbleGamepad` with duration 0
   (runs until the game sends stop).
4. On exit, `ReleaseControllers` in `settings_overlay.cpp` hard-stops every motor.

There is no existing use of `SDL_SendGamepadEffect` or trigger rumble.

**Per-frame point.** `PAD__Read_HLE` (PAL 0x801AF44C) runs once per guest `PADRead`, on the
guest thread, after every input source is merged. It is the established per-frame hook for
input-side features (Shake to trick uses it).

## 2. F10 UI and Config.toml

All F10 UI is ImGui in `runtime/src/settings_overlay.cpp`. `DrawControllerSettings()` ends
with `DrawRumbleSettings()`, which draws "Controller vibration". Settings that live in a module
(Shake to trick) read the module's getter and call its setter from the checkbox; the setter
persists through `RuntimeConfigFile`.

`runtime/include/runtime_config.h` holds `RuntimeUserConfig` (one `std::optional` per key),
`ParseConfigDocument` (toml11, vendored in `runtime/third_party/toml11`), and a getter and
setter per key. Setters call `WriteSetting(section, key, literal)`, which rewrites one key in
place, keeping comments, under a mutex. There is no whole-file save.

The new toggle follows the Shake to trick pattern:
- `[controller] dualsense_haptics = false` (default off), parsed in `ParseConfigDocument`,
  with `DualSenseHapticsEnabled()` / `SetDualSenseHapticsEnabled()`.
- Checkbox "DualSense haptics" in `DrawRumbleSettings()`, below "Controller vibration".
- `ReleaseControllers` also releases trigger effects.

F10 does not pause the game. The overlay state is visible outside the overlay only through
`InputBindings::InputBlocked()`, true while the bar or any input-grabbing prompt is open. The
module uses that to release effects while F10 is open.

## 3. Building on Windows, and keeping it separate from Wheel Wizard

The game's C++ is generated on the user's machine from their own `main.dol` and
`StaticR.rel`. It is never in the repo. So the game exe can only be built where the disc is.

`Launcher/LocalBuild.ps1` is the whole pipeline:
1. Checks `<Workspace>\Assets\main.dol` and `StaticR.rel` and picks the project by DOL SHA-256
   (`projects/mkwii/recomp.yml` is PAL).
2. `Translator.Cli translate-recursive`, `emit-base-manifest`, and for Retro Rewind
   `translate-mod` on `Code.pul`, then `generate-data-init` and `emit-build-shards`.
3. CMake configure and Ninja build of target `WiiCompiled` and/or `RetroRewind`, then copies the
   exe and DLLs to `-OutputDirectory`.

`-Workspace` is the repo root. `-Toolkit` is a folder with `Translator\Translator.Cli.exe`,
`CMake\bin\cmake.exe`, `Ninja\ninja.exe`, `llvm-mingw\bin\...`. A local toolkit can be built
from directory junctions to the tools already installed plus a `dotnet publish` of the
translator, so nothing new is installed. Exact commands are in the test instructions. The
`ninja` on PATH on this machine is Anaconda's; the toolkit junction points at the winget one.

Native overrides are found by the translator scanning `runtime/src` for
`PPC_NATIVE_OVERRIDE`. v1 adds none, so translation inputs do not change.

**Separate data folder.** `runtime_config.h` resolves user data as `<root>\UserData` when a
`portable.txt` exists in the exe's folder or up to 4 parents above it, else
`%LOCALAPPDATA%\WiiCompiled`. Wheel Wizard's install is portable at
`%APPDATA%\CT-MKWII\Recomp`. The fork's build goes to `D:\Developer\WiiCompiled-haptics\`
with its own `portable.txt`, so Config.toml, NAND, Cache and Logs live in
`D:\Developer\WiiCompiled-haptics\UserData`. Nothing touches the Wheel Wizard tree.

## 4. Naming, calling and hooking game code

Translated functions are `func_XXXXXXXX` (PAL address), registered in bulk tables. Native code
replaces a guest function with `PPC_NATIVE_OVERRIDE(addr, ...)` or wraps it with
`REGISTER_NATIVE_WRAPPER_AS` plus `MKW_GUEST_NEXT(addr)` (`runtime/include/abi_bridge.h`,
`runtime/include/guest_function_imports.h`). Addresses are PAL; `MKW_GADDR(pal)` converts
to the running region.

Retro Rewind's `Code.pul` is statically translated (`translate-mod`) into a separate
`RetroRewind.exe`. Dispatch priority is Native > ModTranslated > BaseTranslated, so a native
hook at a base address also fires in Retro Rewind and would hide Pulsar's override at the same
address unless it chains with `MKW_GUEST_NEXT`.

**Choice for v1: no game-function hooks.** The module is called from the existing
`PAD__Read_HLE` and reads game state with `Memory::Read*` once per frame. Every event (MT
ready, boost, hit, wall, landing) is found by comparing this frame's state with the last one.
This keeps the diff to three one-line call sites, cannot change dispatch for Retro Rewind,
needs no retranslation, and is output-only by construction (reads only).

## 5. Where game state lives (PAL RMCP01)

Names are from doldecomp/mkw (`src/kart`, `src/system`, `config/RMCP01/module/symbols.txt`).
Offsets marked (h) come from headers with `static_assert` sizes; (i) is inferred.

| What | Path |
|---|---|
| Kart manager | `KartObjectManager::spInstance` (symbols.txt `PlayerHolder`, slot `lbl_1_bss_4218`) at 0x809C18F8 (i). `objects` (KartObject**) +0x20, `count` u8 +0x24 (i). |
| Kart object | `KartObject` is a `KartObjectProxy`: `mAccessor` (KartAccessor*) at +0x0 (h). |
| KartAccessor | `kartSettings` +0x00, `mKartState` +0x04, `mBody` +0x08, `mMove` +0x28, `mCollide` +0x30 (h). |
| KartSettings | `isBike` u32 +0x00, `playerIdx` u8 +0x10 (h). |
| KartState flags | `RKBitField<160>` at +0x04; flag n is word n/32, bit n%32 (h). LOCAL 0x81, ONLINE_LOCAL 0x82, CPU 0x80, GHOST 0x86, TOUCHING_GROUND 18, LARGE_FLIP_HIT 25, HIT_ITEM_OR_OBJ 32, DRIFTING_ON_GROUND 61. `mAirtime` u32 +0x1C (h). |
| Drift and MT | KartMove `mDriftState` s16 +0xFC, `mMtCharge` s16 +0xFE, `mSmtCharge` s16 +0x100 (h). Updated in `KartMove::updateMtCharge` 0x8057EE50. Thresholds from `getMaxMtCharge` 0x8057EFE0 / `getMaxSmtCharge` 0x8057EFEC; values 270 and 300 are community-documented (i), so they are profile settings. Bikes have no SMT. |
| Speed | KartMove `mSpeed` f32 +0x20, `mSpeedRatio` f32 +0xB4 (h). |
| Boost panel | KartMove `mPadType` u32 +0x250, bit 1 = boost panel (h). |
| Surface | KartCollide `surfaceFlags` u32 +0x2C (h): WALL 0x1, BOOST_RAMP 0x10, OFFROAD 0x40, BOOST_PANEL 0x100, set in `KartCollide::processFloor` 0x8056EA04. Floor KCL type: body `KartCollisionInfo.floorKclTypeMask` (+0x6C) via KartBody +0x90 `mpPhysics`, KartPhysics +0x8 `mpHitboxGroup`, HitboxGroup +0x8 `colInfo` (h). Mask bit = `1 << COL_TYPE`: ROAD 0, SLIPPERY_ROAD 1, WEAK_OFF_ROAD 2, OFF_ROAD 3, HEAVY_OFF_ROAD 4, SLIPPERY_ROAD_2 5, BOOST_PAD 6, BOOST_RAMP 7. |
| Race state | `RaceManager::spInstance` 0x809BD730: `players` +0x0C, `timer` u32 +0x20 (frames since countdown), `stage` +0x28: INTRO 0, COUNTDOWN 1, RACE 2, FINISHED 3 (h, size 0x4C asserted). `RaceManagerPlayer.flags` +0x38, FINISHED 0x2 (h). |

**Events, all from per-frame diffs:**
- Drift charge: `mMtCharge`, `mSmtCharge` while `mDriftState != 0`.
- MT ready: `mMtCharge` crosses its threshold; SMT ready: `mSmtCharge` crosses its threshold
  (karts only).
- MT release boost: drift ends while charge was at or above the MT threshold.
- Boost panel: `mPadType` boost bit or `SURF_FLAG_BOOST_PANEL` rising edge.
- Mushroom and other boosts: `mSpeedRatio` rising above the profile's surge ratio with no MT
  release or panel in the last few frames. KartBoost's offset in KartMove is not in the decomp,
  so this is a heuristic.
- Item hit: `HIT_ITEM_OR_OBJ` or `LARGE_FLIP_HIT` rising edge.
- Wall bump: `SURF_FLAG_WALL` rising edge, scaled by speed.
- Landing (tricks and big jumps): `TOUCHING_GROUND` rising edge after `mAirtime` above a
  profile threshold.
- Pause: stage is RACE but `timer` stops advancing for several reads.

**Port to kart mapping.** Local, non-ghost, non-CPU karts (LOCAL or ONLINE_LOCAL flag) in
`playerIdx` order map to active GameCube ports in port order. This is exact for one local
player. For split screen it matches the usual setup (player 1 on the first active port). The
exact per-player controller link (`RaceConfig::Player::mControllerId`) has no verified offset,
so it is left for later.

**Runtime safety.** The kart manager address and layout are inferred, so the module validates
before trusting it: count at most 12, every pointer inside guest RAM, and every kart's
`KartSettings.playerIdx` equal to its slot. If the check fails, game-state effects turn off
for that race, the game's own rumble passes through unchanged, and one line is logged. Reads
use `Memory::Read*` under a catch of `Memory::AccessViolation`. NTSC regions are not
supported in v1: the module checks the region and stays idle outside PAL.

## 6. Coexisting with the game's rumble

With the toggle on, the module owns rumble only on ports whose pad is a DualSense
(`SDL_GetGamepadType == SDL_GAMEPAD_TYPE_PS5`) during a race. On those ports
`PAD__ControlMotor_HLE` records the game's motor command instead of sending it, and the module
blends it in: output = max of each custom effect layer and `game_rumble_scale` times the game's
request. The profile can set `game_rumble = "replace"` to drop the game's rumble on owned ports.
"Controller vibration" off still silences all rumble, custom included; triggers are independent
of that switch.

Everything else is untouched: non-DualSense pads, keyboard ports, Wii Remotes, menus, and the
whole game when the toggle is off. The module tracks the game's last motor command on every
port, owned or not. Taking a port over hard-stops the native motor once (the game's later STOP
would otherwise be absorbed and leave it running). Handing a port back stops the custom rumble
and, if the game's motor is still meant to run, re-sends the game's RUMBLE.

## 7. DualSense trigger effects through SDL

`SDL_SendGamepadEffect(gamepad, data, size)` on a PS5 pad reaches
`HIDAPI_DriverPS5_InternalSendJoystickEffect` (SDL 3.4.10 `src/joystick/hidapi/SDL_hidapi_ps5.c`).
It copies the payload after the report header (USB: report 0x02, 48 bytes; Bluetooth: report
0x31, 78 bytes with sequence tag and CRC32), so the same payload works on both transports.
SDL puts the pad into enhanced mode on first use. Rumble through `SDL_RumbleGamepad` sends its
own report with only rumble enable bits, so the two never overwrite each other.

Payload, `DS5EffectsState_t`, 47 bytes, zeroed except:

| Byte | Field | v1 use |
|---|---|---|
| 0 | `ucEnableBits1` | 0x04 right trigger, 0x08 left trigger |
| 10..20 | `rgucRightTriggerEffect[11]` | R2 effect |
| 21..31 | `rgucLeftTriggerEffect[11]` | L2 effect |

Trigger effect blocks (11 bytes; zones are 0..9 along the travel):
- Off: `[0x05, 0...]`.
- Feedback (resistance from a zone onward): `[0x21, zones lo, zones hi, f0, f1, f2, f3, 0...]`
  where bit z of `zones` marks active zones and `f` packs `(strength-1) & 7` in 3 bits per
  active zone, strength 1..8.
- Vibration (pulse from a zone onward): `[0x26, zones lo, zones hi, a0, a1, a2, a3, 0, 0, freq, 0]`
  with amplitude packed the same way and `freq` in Hz.

Effects are only sent when the bytes change, so steady state costs nothing.

## 8. v1 design

New files, all in `runtime/`:
- `include/dualsense_effects.h`, `src/dualsense_effects.cpp`: pure logic, no SDL or guest
  memory. Trigger block encoders, the effect profile (defaults, TOML parse with toml11), and
  the per-port effect engine that turns a kart snapshot into an output (trigger blocks plus
  rumble low/high). Unit tested in `tests/dualsense_effects_tests.cpp`.
- `include/mkw_kart_state.h`, `src/mkw_kart_state.cpp`: read-only snapshot of race state and
  local karts from guest memory, with the validation above.
- `include/dualsense_haptics.h`, `src/dualsense_haptics.cpp`: the toggle, port ownership,
  profile file hot reload, SDL output, release logic.

Hook points (one line each): `PAD__Read_HLE` calls `DualSenseHaptics::Update(statuses)`;
`PAD__ControlMotor_HLE` asks `DualSenseHaptics::TakeGameRumble(chan, command)` before
sending; `ReleaseControllers` calls `DualSenseHaptics::ReleaseAll()`. Plus the checkbox and the
config key.

**Profile.** `UserData\DualSenseHaptics.toml`, written with commented defaults the first time
the toggle is turned on. The module checks its modification time about twice a second and
reloads on change; a parse error keeps the last good profile and logs the error.

**Release.** Triggers go to Off and custom rumble stops when: the toggle is off, the stage
leaves RACE or the player finished, the race is paused, F10 or another input prompt is open,
the pad disconnects or stops being a DualSense, and on exit.

**Verification.** Unit tests cover encoders, profile parsing and the engine. Physics staying
identical is checked by ghost replays with haptics on and off (test instructions). No
game-state write exists in the module; `Memory::Write*` is not used anywhere in it.

## 9. HD haptics (USB)

Scope and source are in `decisions.md` (2026-12-06 entries). Over USB the DualSense is also a
4-channel 48 kHz audio device; channels 3 and 4 drive the left and right motors directly, so
the motors can play real waveforms instead of the rumble's two speed values. Bluetooth audio
is not reachable through SDL, so HD haptics are USB only and a wireless pad keeps the rumble.

New files, all in `runtime/`:
- `include/game_sound_archive.h`, `src/game_sound_archive.cpp`: reads `revo_kart.brsar` from
  the user's extracted disc and decodes one sound effect (sequence, bank, wave archive, DSP
  ADPCM) to a mono float wave, in memory. Only the archive's index stays in memory; nothing is
  written to disk. Unit tested with a synthetic archive in `tests/game_sound_archive_tests.cpp`;
  `MKW_TEST_BRSAR` points the optional real-file test at a user's own archive.
- `include/dualsense_hd.h`, `src/dualsense_hd.cpp`: the mixer (three loops for engine, drift
  slip and sparks, eight one-shots) and the director that maps each game frame to what plays.
  Two modes per sound: textured (the sound itself, low-passed) and smooth (its loudness on a
  steady carrier tone). Tested in `tests/dualsense_hd_tests.cpp`.

`dualsense_haptics.cpp` owns the device. With `[hd] enabled`, "Controller vibration" on, and a
DualSense in a race on a USB cable, it opens the first 4-channel playback device named after
the controller, decodes the profile's sounds on a worker thread, and calls the director each
guest frame with the stream locked. That pad's rumble stays at zero while HD plays; triggers
are unchanged. The first wired DualSense gets HD; other pads keep the rumble. The event bits
(boost panel, ramp, mushroom, mini-turbo and super mini-turbo release, hit, wall, landing)
come from the same effect engine that drives the rumble, so both stay in step.

**Game signals** (decisions.md, 2026-12-06). One-shots follow the game's own requests: the
trace wrappers in `src/game_event_trace.cpp` also push to `GameSignals` (`include/game_signals.h`)
while HD is on. `ControllerHolder::RequestRumble` gives a pattern number per event kind, mapped
to a sound by `[hd.rumble]`; `RequestRumbleByDuration` is the menu's cursor rumble (`[hd.menu]`);
`detail_HoldSound` of the Wii Remote's warnings (`SE_ITM_ALARM`, `SE_ITM_ALARM_VCL`) plays an
alarm loop while held. A pattern the game repeats every frame (boost panels, Bullet Bill) does
not restart its sound until it ends. In menus, pause and results the wired DualSense keeps HD
on and owns its rumble, so the game's menu rumble does not double the tick. Rumble requests are
not mapped to a port yet: in split-screen they all go to the one HD pad. Pattern meanings and
the sound pairings came from event traces (`MKW_EVENT_TRACE`).

Open: whether SDL's own rumble path can override the audio haptics on some firmware (the module
sends no rumble while HD plays, apart from the one stop when it takes the port); drift direction
is not in the kart snapshot, so sparks play on both motors.
