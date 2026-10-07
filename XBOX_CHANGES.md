# Xbox changes to KytyPS5

KytyPS5 (upstream `KytyPS5/KytyPS5` at `d3e325159`) plus what it takes to run on the Xbox Series X: a UWP app with a D3D12 renderer. The series has one commit per topic, in the order of the sections below, and each commit adds its row, so it can be read and moved to a newer upstream one commit at a time.

"Checked" says how a change was checked when it was made.

## Rules

- One commit per topic: it says what it changes and adds its row here.
- No local paths, game names or title ids.
- Where in doubt, upstream is right.

## The app and its build

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| UWP app: launcher | `src/uwp`, its own CMake project: a WinUI 2 launcher with a game library (game folders and `.zar` archives, also on a USB drive), settings, a game menu, an overlay, up to four Xbox controllers with the PS5 mapping and a trophies page; `uwp.ps1` builds, packages and installs through the Device Portal | none | PC and Series X: works with the controller |
| UWP app: the emulator inside the app | `KYTY_BUILD_UWP` compiles the emulator into the app: `*FromApp` file and memory functions (never read-write-execute), a backend seam for the renderer, the Xbox controller as the guest's pad, audio through XAudio2, `kyty://run` activation | 37 files in 14 folders | PC and Series X: games boot, with sound |
