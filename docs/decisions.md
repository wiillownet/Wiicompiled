# Decisions: DualSense haptics

Why behind non-trivial choices for the DualSense haptics work. ADR-style, oldest first.

## 2026-12-03 — Isolated haptics module with thin hooks
Status: Accepted
Confidence: High
Decision: Haptics live in an isolated module. Game code gets a small number of thin hook points that call into it.
Reason: Minimizes diff against upstream so rebases stay cheap and the work stays upstreamable.
Revisit if: Upstream adds a general event/callback system that the module can subscribe to instead.

## 2026-12-03 — Upstreamable, opt-in, off by default
Status: Accepted
Confidence: High
Decision: Built to be upstreamable. Opt-in toggle "DualSense haptics" in F10 > Controller settings, off by default. Follows upstream CONTRIBUTING.md and code style.
Reason: Users who don't opt in must see zero behavior change.
Revisit if: Upstream asks for a different settings location or default.

## 2026-12-03 — Data-driven effects with hot reload
Status: Accepted
Confidence: High
Decision: Effects are defined in a TOML effect profile that hot reloads while the game runs.
Reason: Tuning haptics needs fast iteration without rebuilding or restarting.
Revisit if: Hot reload causes stutter or file-watching becomes a portability problem.

## 2026-12-03 — PAL RMCP01 first, decomp-named hooks
Status: Accepted
Confidence: High
Decision: Target PAL RMCP01 first. Hook addresses are mapped to names from the MKW decompilation (doldecomp/mkw) so other regions can be added later.
Reason: The decomp targets PAL, so names and offsets are verifiable there.
Revisit if: A second region is added.

## 2026-12-03 — Windows first, portable to macOS
Status: Accepted
Confidence: High
Decision: Develop and test on Windows first; keep the code portable to macOS.
Reason: Primary dev machine is Windows; upstream ships macOS too.
Revisit if: A platform-specific API becomes unavoidable.

## 2026-12-03 — Base game first, then Retro Rewind
Status: Accepted
Confidence: High
Decision: Verify on the base game first, then on the Retro Rewind profile build. Hooks must not break the Retro Rewind build.
Reason: Retro Rewind is the main way the game is played; breaking it would block upstreaming.
Revisit if: Retro Rewind changes how it loads code.

## 2026-12-03 — Output-only, physics identical
Status: Accepted
Confidence: High
Decision: The module only reads game state and sends to the controller. It never writes game state. Physics must stay identical, verified by ghost replays staying in sync.
Reason: Accuracy is upstream's bar for anything touching game behavior.
Revisit if: Never for v1.

## 2026-12-03 — Toolchain pinned to llvm-mingw 20260616 UCRT
Status: Accepted
Confidence: High
Decision: Build with llvm-mingw 20260616 UCRT, matching upstream's pin. Defender is not excluded; if incremental builds are slow, exclude only the build output folder.
Reason: Matching upstream's toolchain avoids codegen differences.
Revisit if: Upstream bumps its pin.

## 2026-12-03 — Poll game state from the existing PADRead hook, no game-function hooks
Status: Accepted
Confidence: Medium
Decision: The module runs from `PAD__Read_HLE` (already overridden upstream) and reads kart and race state from guest memory once per frame. Events (MT ready, boosts, hits, walls, landings) come from comparing consecutive frames. No new `PPC_NATIVE_OVERRIDE` or wrapper.
Reason: Three one-line call sites, no retranslation, no change to dispatch priority (so Retro Rewind's Pulsar overrides are untouched), and output-only by construction.
Alternatives considered: Wrappers on KartMove/KartCollide functions (rejected: new dispatch entries at addresses Pulsar may patch, and retranslation for every change). Writing a per-frame callback into VI retrace (rejected: no advantage over PADRead, which already runs on the guest thread).
Revisit if: An event cannot be derived from state diffs, or the inferred kart-manager layout fails validation in practice.

## 2026-12-03 — Own rumble only on DualSense ports during a race, blend by default
Status: Accepted
Confidence: Medium
Decision: With the toggle on, the module takes over rumble only on ports whose pad is a DualSense, only while a race is live. The game's own rumble is blended in at `game_rumble_scale` (profile can switch to replace). Other controllers and all menus keep the game's rumble unchanged.
Reason: Clean fallback for controllers without adaptive triggers, and no surprise outside races.
Alternatives considered: Custom rumble on every controller type (deferred: different motors need different tuning).
Revisit if: Players want the custom rumble on other controllers.

## 2026-12-03 — Map local players to ports by order for v1
Status: Accepted
Confidence: Low
Decision: Local human karts, in player-index order, map to active GameCube ports in port order.
Reason: Exact for one local player. The game's own per-player controller link (`RaceConfig::Player::mControllerId`) has no verified offset yet.
Revisit if: Split-screen testing shows a DualSense following the wrong kart.

## 2026-12-06 — HD haptics in scope: audio to the DualSense motors over USB
Status: Accepted
Confidence: Medium
Decision: Supersedes the 2026-12-03 v1 scope entry. HD haptics are in scope. Over USB the DualSense is a 4-channel 48 kHz audio device whose channels 3 and 4 drive the left and right motors; the module opens it through SDL audio and plays processed waveforms there. Adaptive triggers and the HID rumble path stay; HID rumble is turned off on a port while HD haptics drive it. Bluetooth keeps the HID rumble path.
Reason: A standalone test on real hardware confirmed the channel mapping and the user found audio-driven haptics far richer than rumble. SDL audio is already linked, so no new dependency.
Alternatives considered: Bluetooth HD haptics (rejected for now: undocumented HID audio reports). Rumble only (rejected: the user's main interest is HD haptics).
Revisit if: SDL gains a DualSense haptics API, or Bluetooth haptics get documented.

## 2026-12-06 — HD haptics from the game's own sounds, decoded at runtime from the user's disc
Status: Accepted
Confidence: Medium
Decision: Each effect plays a sound effect from the game's revo_kart.brsar, read through the runtime's DVD root and decoded in memory at startup, then shaped per effect: "textured" (low-passed sound) or "smooth" (its loudness on a carrier tone), with pitch, strength and side from the TOML profile. Effects are triggered by the same game-state diffs as the rest of the module. Nothing ripped or derived from game data is committed or written to disk.
Reason: In a blind-ish tour on hardware the user preferred the game's own sounds over synthesized ones, mostly textured. Decoding at runtime keeps the repo free of Nintendo audio, needs no setup step, and follows the project's model of building from user-owned assets.
Alternatives considered: Live tap of the game's voices in the AX mixer (rejected by the user: needs a hook in ax_mix.cpp and voice identification). An offline ripping step that writes WAVs (rejected: extra setup, derived audio on disk). Synthesized waveforms (rejected: did not match the game's feel).
Revisit if: Effects driven by state diffs drift out of sync with the game's audio, or Retro Rewind's sound replacements are not picked up.

## 2026-12-06 — Trace-only exception to "no game-function hooks"
Status: Accepted
Confidence: Medium
Decision: An event trace may wrap game functions to log what the game does: sound starts (`SoundStartable::detail_StartSound`), Wii Remote speaker routing (`BasicSound::SetOutputLine`, `SetRemoteOutVolume`) and rumble requests (`ControllerHolder::RequestRumble`, `RequestRumbleByDuration`). Every wrapper registers with `REGISTER_NATIVE_WRAPPER_AS` and calls through with `MKW_GUEST_NEXT`, so a Retro Rewind overlay at the same address still runs. Wrappers only read: arguments, return values and the guest call stack. The trace is off unless the `MKW_EVENT_TRACE` environment variable is set and then writes a CSV to the user data folder. The 2026-12-03 entry still holds for the effects themselves: they run from PADRead and state diffs.
Reason: The user wants every event that rumbles the Wii Remote or plays a sound on its speaker, paired with the full-quality sound the game starts beside it, to design DualSense effects from. Rumble call sites could be listed statically, but speaker routing is only reached through function pointers, so only a runtime trace can list it.
Alternatives considered: Static scan of the translated code only (kept for rumble, cannot cover the speaker). Listening in Dolphin with speaker emulation (manual, and gives no sound ids).
Revisit if: The effects themselves should be driven by these hooks (a separate decision), or a wrapper measurably slows the game with the trace off.

## 2026-12-06 — Event trace also wraps detail_HoldSound
Status: Accepted
Confidence: High
Decision: The trace from the entry above also wraps `SoundStartable::detail_HoldSound`, under the same rules (chained, read-only, off unless `MKW_EVENT_TRACE` is set). It logs a held sound when its handle starts holding it, not on every frame it is held.
Reason: The Wii Remote's Spiny Shell warning is a held sound. Without this wrapper the trace attributed its speaker routing to whatever sound last used the same sound object.
Revisit if: Held sounds start through yet another function.

## 2026-12-06 — HD one-shots and menu haptics from the game's own signals
Status: Accepted
Confidence: Medium
Decision: Narrows the 2026-12-03 "no game-function hooks" entry for HD haptics. The trace's wrappers on `ControllerHolder::RequestRumble`, `RequestRumbleByDuration` and `SoundStartable::detail_HoldSound` also feed a small signal queue while HD haptics are on: each game rumble request plays the sound the profile maps to its pattern number, the menu's timed rumble plays a menu tick, and the Wii Remote's held warnings (`SE_ITM_ALARM`, `SE_ITM_ALARM_VCL`) play while the game holds them. The wrappers stay chained and read-only. Continuous effects (engine, drift slip, sparks) and the triggers and rumble keep using state diffs from PADRead. The state-diff one-shots stay available with `[hd] game_events = false`. HD haptics now also run in menus on the wired DualSense, which then owns that pad's rumble.
Reason: Traces showed the game's rumble requests mark each event exactly (pattern number per event kind) and cover menus, which state diffs cannot see. The Remote-only warnings are the game's own "in your hands" cues.
Alternatives considered: Mirroring the game's sound starts directly (rejected for kart sounds: other karts' sounds start too, and only rumble requests are known to be the local player's). Keeping state diffs only (rejected by the user: no menu haptics, guessed timing).
Revisit if: Split-screen needs per-player routing (rumble requests are not yet mapped to a port, so they go to the one HD pad), or the pattern numbers turn out to differ in Retro Rewind.

# History

## 2026-12-03 — v1 scope: adaptive triggers and custom rumble through SDL
Status: Superseded by 2026-12-06
Confidence: High
Decision: v1 is DualSense adaptive-trigger effects plus custom rumble, over USB and Bluetooth, using the SDL gamepad handle the runtime already owns. No separate HID library, nothing Windows-specific. HD audio-driven haptics are out of scope for v1.
Reason: SDL already owns the device and supports DualSense effect reports over both transports; a second HID path would fight SDL for the device.
Alternatives considered: Separate HID library (rejected: device contention, extra dependency). Audio-driven HD haptics (deferred: USB-only, much larger scope).
Revisit if: v2 takes on HD haptics.