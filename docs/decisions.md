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
