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

## 2026-12-03 — v1 scope: adaptive triggers and custom rumble through SDL
Status: Accepted
Confidence: High
Decision: v1 is DualSense adaptive-trigger effects plus custom rumble, over USB and Bluetooth, using the SDL gamepad handle the runtime already owns. No separate HID library, nothing Windows-specific. HD audio-driven haptics are out of scope for v1.
Reason: SDL already owns the device and supports DualSense effect reports over both transports; a second HID path would fight SDL for the device.
Alternatives considered: Separate HID library (rejected: device contention, extra dependency). Audio-driven HD haptics (deferred: USB-only, much larger scope).
Revisit if: v2 takes on HD haptics.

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