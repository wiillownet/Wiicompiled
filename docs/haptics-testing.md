# DualSense haptics: build and test

Everything here builds and runs from `D:\Developer\Wiicompiled` into
`D:\Developer\WiiCompiled-haptics`. Nothing reads from or writes to the Wheel Wizard install
except where a step says to copy something out of it, and copying only reads.

## 1. One-time setup

All commands are PowerShell, run from `D:\Developer\Wiicompiled` unless a step says otherwise.

**1a. Toolkit folder.** `Launcher\LocalBuild.ps1` wants one folder with the translator, CMake,
Ninja and llvm-mingw in it. Junctions point at the tools you already have (nothing is installed),
plus a self-contained translator build. These exact commands were run and checked.

```powershell
New-Item -ItemType Directory -Force D:\Developer\WiiCompiled-haptics\Toolkit
```
```powershell
New-Item -ItemType Junction -Path D:\Developer\WiiCompiled-haptics\Toolkit\llvm-mingw -Target D:\Developer\_tools\llvm-mingw-20260616-ucrt-x86_64
```
```powershell
New-Item -ItemType Junction -Path D:\Developer\WiiCompiled-haptics\Toolkit\CMake -Target "C:\Program Files\CMake"
```
```powershell
New-Item -ItemType Junction -Path D:\Developer\WiiCompiled-haptics\Toolkit\Ninja -Target "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe"
```
```powershell
dotnet publish translator\src\Translator.Cli\Translator.Cli.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -p:PublishReadyToRun=true -p:DebugType=None -o D:\Developer\WiiCompiled-haptics\Toolkit\Translator
```

Note: the `ninja` on your PATH is Anaconda's. The junction above points at the winget Ninja
1.13.2 instead. CMake is your 4.4.4; upstream's installer pins 4.3.3, which matters only for
upstream's release reproducibility, not for a local build.

**1b. Disc files.** You need your PAL disc extracted once. Upstream's helper downloads the
pinned `nodtool` (encounter/nod v2.0.0-alpha.10) into `Launcher\artifacts` and prints its path:

```powershell
dotnet run --project Launcher\WiiCompiled.Setup.Common.Cli -c Release -- --workspace D:\Developer\Wiicompiled
```

Then extract, using the path it printed if it differs from the one below (replace the disc
path; ISO, WBFS and RVZ all work):

```powershell
& D:\Developer\Wiicompiled\Launcher\artifacts\nodtool.exe extract "D:\path\to\RMCP01.iso" D:\Developer\WiiCompiled-haptics\GameData
```

Check that `D:\Developer\WiiCompiled-haptics\GameData\sys\main.dol` and
`...\GameData\files\rel\StaticR.rel` exist. If nodtool put them one folder deeper (for
example under `DATA\`), use that folder as `GameData` below. Then give the build its inputs:

```powershell
New-Item -ItemType Directory -Force Assets; Copy-Item D:\Developer\WiiCompiled-haptics\GameData\sys\main.dol Assets\; Copy-Item D:\Developer\WiiCompiled-haptics\GameData\files\rel\StaticR.rel Assets\
```

`Assets\` is gitignored, so the game files never end up in a commit.

**1c. Retro Rewind package.** Copy your Retro Rewind folder (the one containing
`Binaries\Code.pul`) out of Wheel Wizard's folder into
`D:\Developer\WiiCompiled-haptics\RetroRewind6`, with Explorer or `Copy-Item -Recurse`. The
build and the game then use the copy only.

**1d. Separate user data.** The runtime keeps Config.toml, NAND, Cache and Logs in
`<folder with portable.txt>\UserData` when `portable.txt` sits next to the exe or up to four
folders above it. This puts everything in `D:\Developer\WiiCompiled-haptics\UserData`:

```powershell
Set-Content -Encoding utf8 D:\Developer\WiiCompiled-haptics\portable.txt "WiiCompiled haptics test build"
```
```powershell
New-Item -ItemType Directory -Force D:\Developer\WiiCompiled-haptics\UserData; [IO.File]::WriteAllText('D:\Developer\WiiCompiled-haptics\UserData\Config.toml', "[paths]`ndvd_root = 'D:\Developer\WiiCompiled-haptics\GameData'`nretro_rewind_root = 'D:\Developer\WiiCompiled-haptics\RetroRewind6'`n")
```

(`WriteAllText` writes UTF-8 without a byte-order mark; PowerShell 5.1's `Set-Content -Encoding utf8` would add one.)

The game fills in every other setting on first launch.

## 2. Build

From the repo root, with the branch checked out:

```powershell
git -C D:\Developer\Wiicompiled switch feature/dualsense-haptics
```

The native build runs offline (`FETCHCONTENT_FULLY_DISCONNECTED`), so the pinned third-party
sources must be fetched once into `Dependencies\` first. Every download is checked against its
SHA-256 pin. The folder is not in the repo's `.gitignore`, so exclude it locally:

```powershell
& .\Launcher\Prepare-Dependencies.ps1 -Destination D:\Developer\Wiicompiled\Dependencies
```
```powershell
Add-Content -Encoding ascii .git\info\exclude "/Dependencies/"
```

Then build:

```powershell
& .\Launcher\LocalBuild.ps1 -Workspace D:\Developer\Wiicompiled -Toolkit D:\Developer\WiiCompiled-haptics\Toolkit -Profile both -BaseOutputDirectory D:\Developer\WiiCompiled-haptics\Base -OutputDirectory D:\Developer\WiiCompiled-haptics\RetroRewind -RetroRewindPackageDirectory D:\Developer\WiiCompiled-haptics\RetroRewind6 -SkipRetroWfcPayload
```

`-Profile both` translates once and builds `Base\WiiCompiled.exe` and
`RetroRewind\RetroRewind.exe`. `-SkipRetroWfcPayload` leaves out the Retro-WFC online payload,
so Retro Rewind runs offline only; that is enough for every test here. The first build takes a
while (translation, then Dawn and the game). Later builds after a runtime-only change reuse
the translation and recompile only what changed.

If incremental builds feel slow, Defender scanning the build output is the likely cause.
Excluding just `D:\Developer\Wiicompiled\native-build` is enough; tell me first and I'll give
the exact command.

Unit tests for the effect engine and the config key (no disc needed):

```powershell
$env:PATH = "D:\Developer\_tools\llvm-mingw-20260616-ucrt-x86_64\bin;$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe;$env:PATH"; cmake -S runtime -B D:\Developer\WiiCompiled-haptics\tests-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++ -DMKW_BUILD_PRODUCTS=OFF -DMKW_PLATFORM_TESTS_ONLY=ON; cmake --build D:\Developer\WiiCompiled-haptics\tests-build --target mkw_dualsense_effects_tests mkw_runtime_config_tests; D:\Developer\WiiCompiled-haptics\tests-build\mkw_dualsense_effects_tests.exe; D:\Developer\WiiCompiled-haptics\tests-build\mkw_runtime_config_tests.exe
```

## 3. Run

```powershell
& D:\Developer\WiiCompiled-haptics\Base\WiiCompiled.exe
```
```powershell
& D:\Developer\WiiCompiled-haptics\RetroRewind\RetroRewind.exe
```

First check that it is really separate: press F10 and hover "DualSense haptics"; the tooltip
names the profile path, which must be `D:\Developer\WiiCompiled-haptics\UserData\DualSenseHaptics.toml`.

Turn it on in **F10 > Controller settings > DualSense haptics**. The default profile is written
on first use. Open it in an editor beside the game; every save applies within a second, and a
broken edit shows "Effect profile not applied" in F10 while the last good profile stays active.

## 4. Test checklist

Run each block four times: base game over Bluetooth, base over USB, Retro Rewind over
Bluetooth, Retro Rewind over USB. Unplugging or re-pairing mid-session is part of the test.
Time Trial is the easiest mode for most items; use Grand Prix or VS for items and walls you
can't reach alone.

**Toggle and fallback**
- [ ] Toggle off (default): triggers stay free in a race, vibration feels exactly like before.
- [ ] Toggle on with a non-DualSense controller: "(no DualSense assigned)" shows and that pad
      vibrates as before.
- [ ] "Controller vibration" off with haptics on: no rumble at all, triggers still work.

**1. Drift trigger (R2 by default; set `drift.trigger = "left"` if you drift with L2)**
- [ ] Kart: resistance starts light when the drift begins and stiffens as it charges.
- [ ] A short buzz when blue sparks appear, a second (stronger, lower) buzz at orange.
- [ ] Bike: one buzz at blue, full stiffness there, no second buzz.
- [ ] Trigger goes free the moment the drift ends (released, cancelled, or bumped out).
- [ ] Change `max_strength` and `start_zone` in the profile mid-race: the feel changes on save.

**2. Surfaces**
- [ ] Road: no rumble (default `road` is zero).
- [ ] Grass, dirt and sand off-road (e.g. Luigi Circuit grass, Desert Hills sand off the road):
      gritty rumble that grows with speed and stops when you stop.
- [ ] Heavy off-road (deep water or mud edges): stronger rumble.
- [ ] Ice (Sherbet Land, DK Summit icy patches): faint, smooth.
- [ ] Dirt roads you can drive at full speed (Mushroom Gorge, Moo Moo Meadows dirt): light grit.
- [ ] Nothing while airborne.

**3. Boosts**
- [ ] Boost panel: one sharp pulse as you hit it, no second pulse from the speed-up.
- [ ] Mushroom: one pulse.
- [ ] Mini-turbo release: pulse; super mini-turbo: stronger pulse.

**4. Hits and walls**
- [ ] Hit by a shell, banana or bomb: strong pulse. Spin-out and flip both count.
- [ ] Wall at speed: pulse sized by speed. A slow scrape: nothing.
- [ ] Trick landing or a long jump: short thump. A small hop: nothing.

**5. HD haptics (USB only)**
- [ ] On USB in a race, F10 shows "HD haptics: on" under the toggle; on Bluetooth it says to
      plug in a cable and the plain rumble is used.
- [ ] Nothing comes out of the controller speaker. No constant buzz while driving straight (the
      engine loop is off by default; `[hd.engine]` turns it on). Drifting adds a light slip
      texture that changes with the ground (`[hd.slip_*]`).
- [ ] Drift: one pulse when blue sparks appear, another at orange.
- [ ] Boost panel, mushroom, ramp, mini-turbo, wall, item box, Mega Mushroom and hits each play
      once, in step with the game's own sound. Rubbing another kart gives a light repeating knock.
- [ ] Menus (USB): a short tick each time the cursor moves onto a button; no plain rumble on
      top of it. Pause and results screens tick too.
- [ ] Spiny Shell homing in: an alarm on the motors until it lands. An item coming at you (the
      warning icon): a lighter alarm.
- [ ] `[hd] game_events = false`: the one-shots come back from kart state (`[hd.boost]` and so on),
      the menu tick and alarms stay.
- [ ] Pause, F10, finish and toggle off silence the motors at once.
- [ ] `[hd] enabled = false` in the profile: plain rumble back on save.
- [ ] Set a sound name to something that does not exist: F10 names it as not usable, the
      rest keep playing.

**Release (the controller must never be left stiff)**
- [ ] Pause during a drift: trigger goes free; resume and re-drift: works again.
- [ ] F10 open during a drift: trigger goes free.
- [ ] Finish line during a drift: trigger goes free, stays free on the results screen.
- [ ] Toggle off in F10 mid-race: free immediately.
- [ ] Close the window during a drift: free after exit.
- [ ] Split screen (two pads, if you have them): each DualSense follows its own kart.

If triggers ever stay stiff after a crash: turn the controller off and on (hold PS for 10 s),
or replug USB. The controller resets its trigger state when it reconnects.

## 5. Ghost replay sync check (physics unchanged)

The module never writes game memory; this checks it end to end. A ghost replays recorded
inputs through the game's physics, so any change in physics makes it drift off its line and
finish with a different time.

1. Base game, haptics **on**. Time Trial on a course with drifts, off-road cuts, walls and boost
   panels (Mushroom Gorge or Moonview Highway). Use all three mushrooms. Save the ghost and
   note the time.
2. Turn haptics **off**. Time Trial, same course, "race a ghost", pick that ghost. Drive anything;
   watch the ghost. It must take the same line and finish with exactly the saved time (shown
   when it crosses the line).
3. Repeat the other way: record with haptics off, race it with haptics on.
4. Repeat 1 to 3 in Retro Rewind on one of its own tracks.

Any time difference or visible desync is a bug: send it to me with the log.

## 6. Event trace (research)

Logs every sound the game starts, every Wii Remote speaker routing and every rumble request,
with the game functions that called them, to
`D:\Developer\WiiCompiled-haptics\UserData\EventTrace\trace_<time>.csv`. Off unless the
environment variable is set for that launch:

```powershell
$env:MKW_EVENT_TRACE = '1'; & D:\Developer\WiiCompiled-haptics\Base\WiiCompiled.exe
```

The log gets an `event trace: writing ...` line. Run `Remove-Item Env:MKW_EVENT_TRACE` (or open
a new PowerShell window) to launch without it again. Play the menus (move between options,
confirm, go back) and a few races with item hits, walls and boosts, then summarize:

```powershell
python D:\Developer\WiiCompiled-haptics\hdtest\trace_report.py (Get-ChildItem D:\Developer\WiiCompiled-haptics\UserData\EventTrace\*.csv | Sort-Object LastWriteTime | Select-Object -Last 1).FullName D:\Developer\Wiicompiled\projects\mkwii\MAP.txt
```

The report lands next to the trace as `trace_<time>_report.md`. Trace and report name game
sounds and functions only; they stay local.

## 7. Logs and what to send

Logs go to `D:\Developer\WiiCompiled-haptics\UserData\Logs\<base|retro_rewind>_<time>_pid<pid>\`
(older than four days are pruned). The module's lines start with `[haptics]`:
- `effect profile loaded from ...` on each successful load.
- `effect profile not applied (...)` with the parse error.
- `HD haptics on <device>` and `HD haptics stopped` when the motor audio opens and closes;
  `HD haptics: ...` lines for an audio device or sound that could not be used.
- `kart data did not pass validation during a race` means the inferred kart-manager layout was
  wrong for that build; game-state effects stay off and the game's own rumble is used.

If something breaks, send:
1. The newest log folder (zip it).
2. `UserData\DualSenseHaptics.toml` and the `[controller]` section of `UserData\Config.toml`.
3. Base or Retro Rewind, USB or Bluetooth, the course, kart or bike, and what you did.
4. For stiff triggers or missing effects: whether F10 showed "(no DualSense assigned)".
