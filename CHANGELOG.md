# Changelog

All notable changes to KytyPS5 for Xbox are listed here, newest first. Each version links to its release, which has the download and the install steps.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Versions are the app's package versions.

## [1.1.26341.2312] - 2026-12-07

A reworked home screen.

### Added

- Notes as cards above the games on the home screen. After an update, a card offers to delete the compiled shaders, which might fix a game that stopped working. A card shows when a newer version is out, with its release notes; the app asks GitHub once per start, and Settings › System › Check for updates turns it off. A card shows when game folders can't be read, with the steps that fix it, and goes away by itself once they can be read.
- The controller icon on the home screen shows how many controllers are connected and opens Controllers: each controller with its player, connection and battery, A to change players, then the button layout.

### Changed

- Delete compiled shaders moved to Settings › Storage, next to the shader cache folder.

### Fixed

- The button hints at the bottom of the home screen no longer slide off the screen when many controllers are connected.
- The warning about unreadable game folders no longer shows when the Xbox refuses its USB drive for a moment.

## [1.1.26338.1546] - 2026-12-04

Macros, and a core of its own for the GPU thread.

### Added

- Macros (Settings › Testing › Macros): button presses and stick moves for a game from a text file in the data folder's `_Macros` (`<title ID>.txt`, else `default.txt`), with waits, loops and conditions on the game time, a line in the log or a shader the game draws with. View + Menu + both bumpers records your own presses into such a file, to replay them. While macros are on, the overlay's Controllers panel shows the macro's file and the presses and stick moves it sends. The format: `docs/macros.md`. Off by default.

### Changed

- The GPU thread has a core of its own on the Series X. The app gets three of the console's cores (six threads) to itself; the GPU thread now takes one of them alone, and the game's threads share the other two. Two CPU-heavy games run 7 to 12% faster (21.6 → 23.8 fps, 16.1 → 17–18 fps).
- Faster starts for games set to "Build known ones first" in the library: the pipelines with the most shader code are built first, and the largest on the GPU thread's core, which is idle until the game starts. One game's start went from 153 to 102 seconds.

## [1.1.26338.1055] - 2026-12-04

Tracy profiler, and faster shaders.

### Added

- Tracy profiler (Settings › Developer): starts Tracy with a game, and Tracy's viewer on a PC connects to the console (its address, port 8086) to record where the emulator's time goes, including the Xbox's own renderer: draws, write faults, waits, texture uploads, shader translation and the swap file. Off by default.

### From upstream (30 changes)

- Shaders that pick registers by index do less work on the GPU, and shaders translate faster (after this update, games translate theirs once more).
- Shader fixes: nested if/else chains, pixel inputs interpolated across the triangle, atomic writes to images nobody reads.
- A depth buffer a game clears and then reads as a texture gets the clear value, also on the Xbox.
- Images a game rewrites at their edges are refreshed, and compute work next to texture metadata runs.
- GPU command fixes.
- System function fixes for audio, threads, voice and memory waits, and errors returned instead of closing the game.
- Other internal changes.

## [1.1.26334.1538] - 2026-11-30

Smoother sound and faster draws.

### Fixed

- Sleeps end on time on the Series X. The console's timer only wakes on whole milliseconds, so a 5 ms sleep took 6, and a game that sleeps 5 ms for each 5.33 ms block of sound stuttered.
- Draws that read the picture they draw into are fast again: they read it directly instead of copying the whole picture first, which at 4K could take most of a frame's GPU time.

## [1.1.26334.226] - 2026-11-30

Hang fix, and effects drawn right.

### Fixed

- A GPU hang on the Series X: a pixel shader loop that waited for its last pixels could freeze the game.
- Float min/max outside compute shaders give games the results they expect. One effect drew bright solid squares where a faint smear belongs.
- Full depth ranges on the Series X: draws with depth ranges beyond 0 to 1 get their full depth instead of being cut to 0 to 1.
- Frame dumps with snapshots come out complete instead of empty.

## [1.1.26332.1127] - 2026-11-28

Hitches panel, faster clears, and rendering fixes.

### Added

- Hitches panel (Settings › Overlay › Hitches on screen): the slow frames of the last 10 seconds, what the last one's time went on (compiling, waiting for the GPU, showing the frame, the game itself) and where an average frame's time goes. The frame graph marks hitches in amber, and a long frame shows for as long as it lasted. Off by default.
- Ukrainian among the console languages.

### Changed

- Faster where games fast-clear their render targets: the GPU picks those clears itself, so the CPU no longer stops to read them back. One game's hub runs about 13% faster (25 → 29 fps).
- The CPU no longer waits for draw lists the GPU writes itself, now also for mesh shaders and for triangle fans and polygons.
- Games that pick their textures from a table on the GPU draw faster (upstream's image heap, now on the Xbox too).
- Compiled shaders stay when you install a new build (after this update, games build them once more). The switch for this in Settings › Testing is gone.
- The trophy notification shows in the console's language.
- Less CPU work per draw and per frame.

### Fixed

- Rendering: flat colours come from the corner the game asks for, points are drawn at their size, compute shaders pick the right texture detail, 3D texture and stencil copies, 64-bit image atomics.
- GPU interrupts carry the event data games expect again.

### From upstream (24 changes)

- Shader fixes: shaders find the textures, samplers and buffers they choose while running in more cases, and more of them translate.
- Depth tests a game forces before its pixel shader discards pixels are kept.
- Memory for partially resident textures, and PS5 Pro hardware reported apart from a game's Pro mode.
- GPU command fixes.
- Other internal changes.

## [1.1.26329.2343] - 2026-11-25

3D audio, and rendering and shader fixes.

### Added

- 3D audio (Settings › System): games with PS5 3D audio place their sounds around you, with headphone surround when the audio output is Headphones. Off by default.

### From upstream (35 changes)

- Game sound objects are mixed in and panned to the speaker layout.
- Stencil-only render targets are drawn (games stopped there before).
- Primitive IDs from mesh shaders reach the game's visibility buffer.
- Texture fixes: cubemap faces, mip levels, depth arrays.
- A frame no longer waits for the GPU to finish the one before.
- Shader fixes: more shaders compile instead of stopping the game, and they translate faster.
- Thread, file read and network fixes, and a system function some games need to save.
- Other internal changes.

## [1.1.26327.1822] - 2026-11-23

Short videos, audio output, and rendering and crash fixes.

### Added

- Short videos (Settings › Testing): videos that games play end after one second, so intros and logos pass quickly. Off by default.
- Audio output (Settings › System): the audio device games see: TV, AV amplifier, sound bar or headphones.

### Fixed

- Scenes where only the HUD was visible: textures with whole-number data are read correctly.
- A crash in one game when memory ran low.
- Fewer restarts at a game's start, and a game the app restarts builds its shaders first, as when started from the library.
- A game's network thread no longer keeps a CPU core busy while it waits.

### From upstream (39 changes)

- Much more accurate game audio mixing (NGS2): mastering, limiter, resampling, sound data blocks.
- Games are told the audio output and its features.
- Less GPU work per draw: data the game writes is copied once per batch, and textures and render targets that did not change are found again without searching.
- Fewer GPU waits when shaders read data next to what the GPU wrote.
- Shader fixes.
- Controller trigger effects without force are reported as off.

## [1.1.26327.915] - 2026-11-23

Storage image readback: a crash fix and much faster.

### Fixed

- Read back storage images (Settings › Memory › Textures): a crash that hit one game a few seconds in is fixed, and the readback runs much faster. That game dropped to 11–15 fps with it on and now holds 60.

## [1.1.26327.47] - 2026-11-23

Shader cache folder, game badges, and self-closing dialogs.

### Added

- Shader cache folder (Settings › Storage › Shader cache): compiled shaders in a folder of your choice, for example in Development Files or on a USB drive.
- Delete a game's compiled shaders from its options in the library.
- Game dialogs close by themselves after 5 seconds (Settings › System), so error and PSN sign-in messages no longer hold up a game.
- Library badges: PRO for games with PS5 Pro support.
- Game details list a game's features: HDR, 120 Hz, VRR, PS5 Pro, Power Saver.
- Overlay: Full shows write faults per second.

### From upstream (14 changes)

- Imports matched by library and module name.
- One handle table for files, sockets and event queues.
- Anonymous memory maps as flexible memory.
- AudioOut2 sound fixes.
- More system functions: media playback, display settings, remote play, the foreground user.
- Less CPU work for the GPU.
- Other internal changes.

## [1.1.26325.1321] - 2026-11-21

Start screen reveal, and GPU and thread fixes.

### Changed

- Start screen: a new animation.

### From upstream (47 changes)

- Many fixes to how GPU commands are written and patched, and to finding a texture's mip level and layer.
- Signals between a game's threads: no more checking for them between waits, and a thread that signals itself holds the others back.
- Sleeps and timed waits end on time, and event flags wake their waiters when set.
- 10-bit video frames come out in the right format, and decoding goes on after a flush.
- Shader fixes, and fewer shader compiles: compute shaders are shared between queues, vertex shaders between most vertex formats.
- Other internal changes.

## [1.1.26324.1819] - 2026-11-20

Animated start screen, and patches in Cheats.

### Changed

- Start screen: the game's background animates, zooming in to full size, then its logo fades in.
- Cheats (from upstream): Remote also lists patches and cheats from KytyPS5-Modules next to the HEN Cheats Collection, each marked as a patch or a cheat. Downloading over cheats you already have asks whether to replace them or keep the others.

### From upstream (4 more changes)

- The module lists games can ask the system for.
- A shader compiler fix for signed minimums in resource descriptors.
- A fix for which command buffer a memory command goes to (ampr).
- A network option some games' local lobbies set.

## [1.1.26324.4] - 2026-11-20

Upstream catch-up: thread data and texture memory.

### From upstream (20 changes)

- A game's thread data is read with one instruction instead of a call into the emulator, and is set up when each thread starts.
- Memory that games move onto partially resident texture ranges (ampr), ported to the Xbox's memory.
- Stand-ins for SSL memory statistics and font outline checks, a GPU wait-command patch, and a subscription check some games make at start (it reports no subscription).
- Other internal changes.

## [1.1.26321.2115] - 2026-11-17

Start a game in an activity.

### Added

- Launch activity… in a game's options (from upstream): starts a game straight in one of its activities, as from the PS5's home screen. An activity your save hasn't unlocked yet starts the game normally.

### Changed

- Pipelines in a game's options: when needed, known ones alongside, or known ones first. Known ones are the pipelines earlier runs of the game saved: alongside builds them while you play, first builds them before the game starts (longer start, fewer compile stutters). Remembered for all games, also used by A on a cover; replaces the three play entries.

### From upstream (13 changes)

- 10-bit and 16-bit linear pictures with the right brightness, ported to the Xbox's renderer.
- A game's own files and add-ons are read-only, as on a PS5.
- The GPU instruction V_MSAD_U8.
- Games that show their picture from a compute queue.
- Stand-ins for 3D audio propagation and for the web browser and player invitation dialogs.
- Games without PlayGo chunk data are told one chunk is installed instead of none.

## [1.1.26321.206] - 2026-11-17

CPU panel, the swap file in the graph and logs in Development Files.

### Added

- Logs and dumps (Settings › Storage › Logs and dumps): logs and frame dumps in a folder in Development Files, which you open from a PC with the Device Portal's File explorer. Handy for bug reports.
- CPU panel (Settings › Overlay › CPU on screen): a box per core with a bar per thread (games get 3 cores / 6 threads; the system's 4th core shows in grey) and up to ten of the busiest threads, so you see when a single thread holds a game back. Off by default.
- Swap file in the graph (Settings › Overlay, while Full is chosen): a stripe under the frame times, white when the swap file is used, black when the game waits for it. Off by default.

### From upstream (14 changes)

- Less CPU work per draw: shorter routines for each draw's resources, no trace code in graphics calls.
- Image sizes worked out without temporary copies.
- Whole-wave sums, minimums, maximums and bit operations as one GPU operation.
- Opus audio up to 7.1, save data that grows to a larger size, and fixes for audio output queues and the upscaler (MFSR2).

## [1.1.26320.1805] - 2026-11-16

Games and saves from Development Files.

### Added

- Development Files: Settings › Storage › Add folder offers File Explorer (as before) or Development Files, the folder the Device Portal's File explorer copies files into. It lists the folders there with how many games each has.
- The data folder (saves, patches, trophies) can be in Development Files too (Choose folder › Development Files). "Use the app's folder" is now Internal storage in the same menu.

### Fixed

- DSU motion: the clock for motion data no longer overflows when the console or PC has been running for more than about 21 days.

### From upstream

- Geometry shaders can output points and lines.
- Tessellated draws followed by a geometry shader are skipped instead of ending the game.
- 4_4_4_4 render targets are drawn as 5_5_5_1 where the GPU can't render them.

## [1.1.26319.2259] - 2026-11-15

Clear glass on the Xbox's wide waves.

### Added

- Settings › Controller › Motion sensors: whether pushing the right stick up (with View held) tips the motion sensors back or forward.

### Fixed

- Glass and other see-through surfaces that came out solid since the last release are clear again: pixel shaders take only their lane numbers and lane masks from their own half of the Xbox's 64-lane wave. The soft clouds of the last release stay.
- A crash while a level loaded its effects, when the shader translator used a lane number it had not declared.
- Saves: when the drive refuses a save for a moment, the app tries again for up to 2 seconds instead of giving up.

## [1.1.26319.1622] - 2026-11-15

Effects drawn right on the Xbox's wide waves.

### Fixed

- The Xbox runs every shader in waves of 64 lanes, so two PS5 shaders made for 32 lanes share one wave. Each now sees only its own half, and effects that came out as hard, flat patches, like soft clouds, look right.

### From upstream (8 changes)

- Shader fixes for buffer writes after loops, textures that should read as empty, and memory that compute shaders read through addresses from the game.
- Other internal changes.

## [1.1.26319.1347] - 2026-11-15

Game timing that follows your TV.

### Changed

- The games' clock matches the exact rate your TV refreshes at (HDMI TVs often run at 59.94 Hz, not a round 60), so no picture is skipped now and then. This happens on its own; there is no setting.
- PS5 refresh rate: the text says that the Xbox in Dev Mode shows apps at up to 60 pictures a second, also when the TV is set to 120 Hz.

### Removed

- V-Sync (Settings › Display and the game menu's Graphics page): with the new clock it made no difference.

### From upstream (9 changes)

- Less work per draw: scratch memory no longer cleared first, no lock for read-only buffers, fewer extra barriers.
- Flips sent to the GPU as on the console.

## [1.1.26318.2020] - 2026-11-14

Graphics settings during a game, and tessellation.

### Added

- Graphics in the game menu (View + Menu › Graphics): change FSR 1, Output resolution, V-Sync, FSR frame generation, Draws per GPU submission and the texture settings while you play, with the game in view. Changes apply at once and are saved; texture sizes reach the textures the game loads afterwards.
- Tessellation (Settings › Developer › Testing): draws the surfaces games refine on the GPU, such as water and terrain. The Xbox's own tessellator draws nothing, so the app does it in compute shaders. Off by default, as upstream; when off, the overlay's Skipped row shows "tessellation off" in games that use it.

### From upstream (11 changes)

- A shader instruction for byte permutes that some games use.
- Other internal changes.

## [1.1.26317.715] - 2026-11-13

FSR upscaling, real 4K output and a clearer Display page.

### Added

- Real 4K on a 4K TV: the app's picture has the size of your TV's mode. Before, the Xbox gave the app a 1080p picture and stretched it to 4K. Settings › Display › Output resolution can keep 1080p, which uses less memory.
- FSR for PS5 Pro games: with PS5 Pro mode on, games that upscale with PSSR can use AMD FSR 3.1 instead of a plain scale (PSSR upscaler: FSR). FSR is built into the app from AMD's open-source FidelityFX SDK, so there is nothing extra to install.
- FSR frame generation: adds a generated frame between two game frames, for PS5 Pro games that use PSSR and run at half the refresh rate.
- FSR 1: sharpens and upscales any game that renders below the output resolution, with three sharpness levels.
- Overlay: "FSR" or "FSR 1" next to the size they upscale to, a Generated row while frame generation is on, and the app's version and commit as the last line in the Full and Detailed views.

### Changed

- Settings › Display in groups: Your TV, What games see, Upscaling and Frame rate, with shorter texts. PS5 Pro mode and the FSR options moved here; Stretch to screen moved to Developer › Testing.

### From upstream (8 changes)

- MP3 frame headers for games that decode MP3 audio.
- Texture views that reach past a texture's last mip level.
- An audio alignment fix.

## [1.1.26316.1935] - 2026-11-12

Fewer crashes during heavy swapping, game details and upstream updates.

### Added

- Game details in a game's options: title ID, version, the system software it needs, content ID, where it is stored (folder or archive), whether it supports PS5 Pro mode, and every other entry of its param.json.
- Draws per GPU submission: hands work to the GPU every N draws instead of all at once. Off by default.
- Better logs for crash reports: the app's memory (free, game in RAM, GPU, swap file) every 10 seconds and more often below 1 GB free, the system's memory warnings, refused direct memory requests, and the reason when the GPU's page tracking has to stop the app.

### Changed

- Sprites and effects drawn through geometry shaders run on the console's full 64-lane waves, the proper solution in place of the last release's workaround.
- Render targets and mesh indices are handled the same way as upstream.

### Fixed

- Games could close without any message when large parts of their memory moved between RAM and the swap file, for example while a big area loaded. The memory is now protected piece by piece where needed.
- Games with compact vertex formats (8- and 16-bit scaled, one or two components) draw correctly.
- Shaders that read 64-bit values while other shaders update them no longer see half-updated values.
- Overlay: Full shows the compressed swap pool again, with its size and how often it is hit.

### From upstream (19 changes)

- Opus audio in more channel layouts, such as surround.
- Less locking when the emulator reads game memory and tracks GPU writes.
- Memory that shaders read by address is uploaded in batches.
- Smaller fixes in shader analysis, mesh shader indices, depth/stencil images and frame-rate counting.

## [1.1.26314.2302] - 2026-11-10

Smarter memory swapping, two crashes fixed and graphics fixes.

### Changed

- The pager swaps out what a game has not touched for the longest time, instead of anything untouched for a second. Memory that comes straight back is left alone for a while, memory that holds only zeros is not written to the swap file, memory the GPU caches watch for writes can be swapped too, swapped memory the emulator keeps reading is brought back, and the reserve below the app's memory limit stays free for the GPU and the heap.

### Fixed

- A freeze at a game's start (black screen after the first frames, no error): a page of game memory could stay read-only after a GPU image was copied back into it.
- A crash when a game drew into a texture that was loaded at a lower resolution (Texture detail below Full).
- Shaders that read 3D or cube textures by texel position no longer stop the game.
- Sprites drawn through a geometry shader draw whole (each one had a wedge missing).
- Under memory pressure, a texture copied back to the game's memory is freed only after the copy has arrived, so newer game data is no longer overwritten.

## [1.1.26313.1409] - 2026-11-09

Newer KytyPS5 code.

### From upstream

- Game threads run with the PS5's floating-point settings, as on the console. Float math with very small numbers no longer slows the CPU down.
- Several indirect draws in a row are drawn as one, so the GPU thread makes fewer draw calls.
- Depth textures with leftover compression settings are accepted.

## [1.1.26313.1320] - 2026-11-09

Hardware video decoding, faster pipeline builds and newer KytyPS5 code.

### Added

- Hardware video decoding: videos that games play through the system video player are decoded by the console's video decoder, so the CPU stays free for the game. Videos it can't take are still decoded on the CPU. On by default (Settings › Testing).
- "Build known pipelines, then play" in the library: the game starts once its known pipelines are built, four at a time.
- Two options from upstream, both off by default: Read back storage images (Textures) and Relaxed shader float math (Testing).

### Changed

- "Play and build known pipelines" and "Compile pipelines" build two pipelines at a time, so they finish sooner.
- The pipeline cache is also saved while a game keeps compiling at its start, so a long first start is not lost.
- Large shaders compile faster in the console's driver.
- The pipeline cache file is no longer copied whole into memory when it loads, and the settings page frees its controls when it closes.

### Fixed

- Shaders in which each lane picks its own buffer read the right one.
- The pager is safer when part of a swapped range is freed.

### From upstream

- Draws that can't show anything are skipped, video output no longer holds its locks while a frame is shown, texture cleanup frees memory when it runs low, and more texture setups and shader instructions are supported.

## [1.1.26312.200] - 2026-11-08

Pipelines built ahead, memory fixes and newer KytyPS5 code.

### Added

- "Play and build known pipelines" in the library and "Compile pipelines" in the game menu build a game's known pipelines in the background, so it stalls less when it first needs them. The overlay shows how many are ready.
- Compressed swap pool (Memory settings): keeps some swapped memory compressed in RAM, which is then not available to the game. Off by default.

### Changed

- Game threads run at normal priority, with the GPU threads above them. This removes freezes of about 5 seconds when worker threads filled every CPU.
- Overlay: digits no longer shift as values change, and numbers use your region's thousands separator and decimal point.
- Cheats: the explanation sits under the categories, so long cheat names get the rest of the page's width.

### Fixed

- While a game swaps hard, the pager keeps fewer windows mapped so it stays under the console's mapping limit. If loading a page fails, it frees mapped windows first instead of stopping right away with "out of commit".
- Standard256B color targets no longer stop with "unknown tile mode", cube textures always get six faces, and depth targets keep their clear state when an older image is freed.

### From upstream

- Reworked guest memory handling with stricter checks, lighter GPU memory tracking and voice chat stubs.

## [1.1.26310.1316] - 2026-11-06

Shader fixes, texture cleanup and newer KytyPS5 code.

### Changed

- Images that overlap newer ones are aged in frames instead of GPU submissions, so cleanup no longer depends on how much work a game submits per frame.

### Fixed

- Shaders with tangled control flow go back to the fallback path they used before the last release, as in upstream.
- Very long shaders can no longer overflow the stack while being translated.
- Ray tracing shaders treat memory with nothing behind it as "no node", so they stop instead of walking empty entries forever.
- Writes to indexed registers no longer run over a register that holds saved values.

### From upstream

- Fixes across the shader translator.

## [1.1.26310.1152] - 2026-11-06

Graphics fixes, less CPU work and newer KytyPS5 code.

### Added

- A few more system functions, including timer events, text-to-speech stubs and memory pool stats.

### Changed

- 1D textures and render targets work as 2D images one texel high, as in upstream.
- Less CPU work when threads wake each other and when checking for signals. Shaders translate faster, which helps first runs and new areas.
- Repeated GPU and video events no longer pile up in a queue while a game isn't reading them.

### Fixed

- Depth textures with one kind of leftover metadata setting are sampled correctly.
- One type of instanced draw reads its fields in the right order.
- Unbound textures match the kind of texture the shader expects.
- Linear 10-bit video output formats are supported.
- Saving to and removing folders behaves as on the console.

### From upstream

- Fixes and cleanups across the emulator.

## [1.1.26308.1901] - 2026-11-04

Sound effects, video fixes and newer KytyPS5 code.

### Fixed

- Sound: the game's panning, 3D positioning and reverb effects are applied. Before, these sounds played without them.
- A depth fix that brings back full speed in a game that had dropped from 60 to 10 fps.
- Compute shaders that read memory directly see the game's data instead of zeros, and shader timers count at the right rate.
- Video: VP9 videos get their picture size and format, and AVC videos get frame buffers sized to the video instead of a fixed 16 MB each.
- A game that looks for a wheel, guitar or other special controller gets "not connected", instead of a broken controller or a handle that doesn't exist.
- Trophies: progress and maximum stats that some games keep across sessions are saved.

### From upstream

- Cleanups across the emulator, with slightly less CPU work for logging, locks and caches.

## [1.1.26307.2250] - 2026-11-03

PSN sign-in dialog, fewer start-up crashes and newer KytyPS5 code.

### Added

- The PlayStation Network sign-in and error dialogs: games that open them no longer wait forever. A closes them, and B also closes the sign-in.

### Changed

- When the app reaches its memory limit, the emulator's own allocations move some game memory to the swap file and try again, instead of stopping the app.

### Fixed

- Textures a game compresses while it runs no longer take 16 times their memory, which crashed a game at its start.
- Shaders that turn half-precision values into integers are no longer rejected by the Xbox.
- A storage buffer with no memory no longer stops the game.
- 8 and 8_8 sRGB textures are decoded.

### From upstream

- A little less CPU work per draw, a text layout fix, and shader fixes for GDS and 16-bit buffer loads.

## [1.1.26307.1633] - 2026-11-03

PS5 Pro mode, HDR10 to SDR and newer KytyPS5 code.

### Added

- PS5 Pro mode and Guest clock at PS5 speed (Settings › Testing), and Emulate PSN sign-in (Settings › System), all off by default.

### Changed

- HDR10 games are converted to SDR on the way to the screen. Before, their HDR pixels were shown unconverted.

### Fixed

- Render targets: 10-bit color with low alpha, fast clears of mipmapped targets, depth read through color formats.
- A shader fix for the Xbox's 64-lane waves.
- Audio: NGS2 fixes for mastering voices, reverb and voice routing.

### From upstream

- Many shader translator fixes and new instructions, faster shader translation, save and network fixes, and more system functions.

## [1.1.26301.2318] - 2026-10-28

Opus audio fix and newer KytyPS5 code.

### Fixed

- The Opus decoder can return less than a whole packet at a time, which some games need to play their sound.
- Correct vertex and instance numbers for some indirect draws, which could draw geometry wrong before.
- The screen accepts video buffers that use a compression layout it used to reject.

## [1.1.26301.2214] - 2026-10-28

Controller players, new settings pages and newer KytyPS5 code.

### Added

- Settings › Display › Stretch to screen: when it's off, games keep their aspect ratio.
- Remote Controllers (Settings › Developer): use controllers shared over your network by DSU-compatible apps.

### Changed

- All controllers are in one list, each playing as a player. Players are assigned automatically or by hand, also during a game, and a controller with no player chosen plays as Player 1.
- Redesigned settings pages, and the game menu is a side panel with Controllers and Trophies.
- The overlay starts small and without the log.

### Fixed

- The game menu shows trophies for a running .zar game.

### From upstream

- Memory rework, many shader fixes, fewer crashes on depth copies, AudioOut2 audio fixes, and the Noto Sans font.

## [1.1.26299.2248] - 2026-10-26

Newer KytyPS5 code with graphics and shader fixes.

### From upstream

- More clear colour formats, MSAA resolves, and mesh draws skipped instead of stopping.
- Shader fixes: LOD clamp, integer render targets, helper lanes.
- Save data: sceSaveDataConvert checks, fewer log lines.

## [1.1.26298.1205] - 2026-10-25

Overlay shows stalls and shader builds.

### Added

- While shaders are translated or pipelines are built, a box at the bottom right says which, for how long and how many so far. "Compile notice" in the overlay settings turns it off.

### Changed

- The overlay keeps moving while a game waits; before, the whole app looked frozen. A stall turns the frame rate red, the frame time counts how long it lasts, and the graph shows the last 10 seconds with stalls as red blocks.

## [1.1.26298.1050] - 2026-10-25

Newer KytyPS5 code with shader fixes.

### From upstream (18 changes)

- Shader translation fixes: 16-bit pack conversions clamp instead of wrapping, fraction results stay below one, lane-swap instructions ignore lanes that are switched off, and 11/10-bit float buffer stores are written correctly.
- Three C library functions (strcmp, strncmp, strcpy) were bound to the wrong code and now run the right one.
- What a game prints to its console reaches the log instead of being dropped.

## [1.1.26298.908] - 2026-10-25

Cheats that run their own code work on the Xbox.

### Fixed

- Cheats with their own code (code caves) no longer stop the game at the start. The Xbox never lets memory be writable and executable at once, so code that keeps its variables next to it could never finish writing them; the emulator now makes those writes itself.

## [1.1.26297.2252] - 2026-10-24

Newer KytyPS5 code.

### From upstream (10 changes)

- Less CPU work per draw: shader resources are found by compiled code, vertex data is read once per shader, and cache lookups are faster.
- Memory protections wait on each other less.
- A shader that reads unmapped memory gets zeros instead of a crash.

## [1.1.26297.1945] - 2026-10-24

Newer KytyPS5 code, occlusion queries and GPU-side indirect draws.

### Added

- Occlusion queries (Settings › Testing): games can count on the GPU what is hidden, so hidden lights and objects stay hidden. Off by default because it costs some speed.
- Overlay: two more rows in the Detailed view's GPU panel.

### Changed

- Draws that a game sets up on the GPU are read there too, so the CPU no longer has to fetch them first.

### From upstream

- JPEG decoding and encoding for games that use them, shader fixes, and fixes for games that stopped at network or USB checks.

## [1.1.26296.1957] - 2026-10-23

GPU freeze fixed and faster game starts.

### Changed

- Faster game starts: graphics compile up to twice as fast.
- After updating, remove the compiled shaders once (Settings › Developer › Remove compiled shaders).

### Fixed

- Games could freeze the GPU after a few minutes of play.

## [1.1.26296.1456] - 2026-10-23

Newer KytyPS5 code, quicker shader math and a new logo.

### Added

- Cheats › Local: Turn all on and Turn all off.
- Settings › Memory and quality › Read back small tiled images, off by default, for games that read results back from the GPU, for example for water physics.

### Changed

- Min/max calculations in the games' shaders run as the Xbox GPU's own instructions instead of a dozen emulated ones. A check when a game starts makes sure the results are exact; otherwise the app keeps the emulated version.
- The app's tiles and splash screen show the Kyty logo.
- After updating, remove the compiled shaders once (Settings › Developer › Remove compiled shaders).

### From upstream (46 changes)

- Many shader fixes.
- Audio fixes: games with several audio outputs no longer hold each other up, and more sounds play.
- Cutout edges such as leaves and fences are drawn as the game intends with anti-aliasing.
- More of the PS5's 16-bit formats.

## [1.1.26294.2311] - 2026-10-21

Cheats and newer KytyPS5 code.

### Added

- Cheats: open a game's options in the library (Menu button › Cheats), download the game's cheats from the HEN Cheats Collection, then turn each one on or off. They apply when the game starts.

### Changed

- Cosmetic changes.
- After updating, remove the compiled shaders once (Settings › Developer › Remove compiled shaders).

### From upstream (10 changes)

- Shader fixes (exact min/max results, fewer repeated loads), a new way of keeping GPU work in order, and logging that needs less stack space in games.

## [1.1.26293.2037] - 2026-10-20

User clip planes, audio fixes and newer KytyPS5 code.

### Changed

- After updating, remove the compiled shaders once (Settings › Developer › Remove compiled shaders).

### Fixed

- Games that use the PS5's user clip planes no longer stop there.
- Compute passes that must run in order keep their order on the Xbox too.

### From upstream (24 changes)

- Shader fixes, NGS2 audio fixes (mastering voices, looping sounds, side-chain effects) and more of the PS5's web functions.

## [1.1.26292.1807] - 2026-10-19

Fix: black screenshots in games.

### Fixed

- Screenshots of a running game came out black since the 18 October build.

## [1.1.26292.1138] - 2026-10-19

Detailed overlay, co-op on upstream's base and newer shader code.

### Added

- Detailed overlay (Settings › Overlay): next to the frame rate, three panels show the frames and CPU, the GPU and its memory, and where the RAM goes (guest memory, app memory, swap file).

### Changed

- Local co-op is built on upstream's local multiplayer: up to four controllers as before, players 2 to 4 keep their own saves, and only player 1 earns trophies.
- After updating, remove the compiled shaders once (Settings › Developer › Remove compiled shaders).

### Fixed

- Fewer GPU crashes in copies: copies between images of different sizes no longer write past the smaller one.

### From upstream (34 changes)

- Mostly shader fixes.

## [1.1.26291.1739] - 2026-10-18

Faster game loading, home screen music and fewer stopped games.

### Added

- Home screen music: a moment after a game's cover gets the focus, the game's own music plays. Settings › System › Home screen music turns it off.
- More settings with upstream's defaults: vibration strength and DualSense speaker volume (Controller), trophy notifications and the network connection (System), and two texture options.

### Changed

- .zar games load faster.
- The GPU memory savings and the video decoding threads are on by default.
- Faster rendering: cheaper lane shuffles, no empty command lists, and views in other formats share the image's memory.

### Fixed

- The D3D12 renderer handles about 15 cases it stopped the game on before, such as depth-to-color copies, 64-bit atomics, 96-bit textures, some vertex formats, shadow samples and draws that read what they render to.
- Start-up fixes: some games that didn't work before might work now.

### From upstream (173 changes)

- Including many shader fixes.

## [1.1.26286.857] - 2026-10-13

On-screen keyboard, trophies in the game menu and 120 Hz.

### Added

- On-screen keyboard: when a game asks for text, such as a name, the Xbox's on-screen keyboard opens. Done gives the text to the game, B cancels.
- Trophies in the game menu (View + Menu › Trophies) show the running game's trophies. Settings › Developer › Reset all trophies removes the trophies earned in all games, after asking.
- Refresh rate (Settings › Display): 30, 60 or 120 Hz.
- Skip intro logos (Settings › System): games that support it skip their logo videos.
- The game's own start screen shows while it starts.

### Changed

- Settings in clearer categories: Display, Overlay, Controller, System, Storage, Memory and quality, Developer.
- Overlay: the resolutions are called Internal, Scaled and Display.

### Fixed

- A crash in ATRAC9 audio decoding.

### From upstream

- Fixes including streamed music that sounded distorted.

## [1.1.26284.2244] - 2026-10-11

Overlay settings and trophy notifications.

### Added

- Overlay settings in the game menu (View + Menu › Settings): Off, Frame rate, Compact or Full, the log on screen (Off or 2 to 20 lines), the controllers on screen and its size, changed at once during a game. The Settings page has the same options under Display.
- Trophy notifications: a trophy a game unlocks shows as an Xbox notification. Select it to see the trophy's details, over the game while one runs, otherwise on the Trophies page.

## [1.1.26284.1505] - 2026-10-11

The first release: a fresh start of the experimental Xbox port formerly known as PS5X.

### Added

- KytyPS5 for the Xbox Series X|S in Developer Mode: a UWP app with a game library, settings, a game menu, an overlay and its own D3D12 renderer, built on current KytyPS5. PS5X ran an older Kyty's Vulkan renderer through Mesa's Dozen layer.

[1.1.26341.2312]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26341.2312
[1.1.26338.1546]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26338.1546
[1.1.26338.1055]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26338.1055
[1.1.26334.1538]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26334.1538
[1.1.26334.226]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26334.226
[1.1.26332.1127]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26332.1127
[1.1.26329.2343]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26329.2343
[1.1.26327.1822]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26327.1822
[1.1.26327.915]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26327.915
[1.1.26327.47]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26327.47
[1.1.26325.1321]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26325.1321
[1.1.26324.1819]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26324.1819
[1.1.26324.4]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26324.4
[1.1.26321.2115]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26321.2115
[1.1.26321.206]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26321.206
[1.1.26320.1805]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26320.1805
[1.1.26319.2259]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26319.2259
[1.1.26319.1622]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26319.1622
[1.1.26319.1347]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26319.1347
[1.1.26318.2020]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26318.2020
[1.1.26317.715]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26317.715
[1.1.26316.1935]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26316.1935
[1.1.26314.2302]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26314.2302
[1.1.26313.1409]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26313.1409
[1.1.26313.1320]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26313.1320
[1.1.26312.200]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26312.200
[1.1.26310.1316]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26310.1316
[1.1.26310.1152]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26310.1152
[1.1.26308.1901]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26308.1901
[1.1.26307.2250]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26307.2250
[1.1.26307.1633]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26307.1633
[1.1.26301.2318]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26301.2318
[1.1.26301.2214]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26301.2214
[1.1.26299.2248]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26299.2248
[1.1.26298.1205]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26298.1205
[1.1.26298.1050]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26298.1050
[1.1.26298.908]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26298.908
[1.1.26297.2252]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26297.2252
[1.1.26297.1945]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26297.1945
[1.1.26296.1957]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26296.1957
[1.1.26296.1456]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26296.1456
[1.1.26294.2311]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26294.2311
[1.1.26293.2037]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26293.2037
[1.1.26292.1807]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26292.1807
[1.1.26292.1138]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26292.1138
[1.1.26291.1739]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26291.1739
[1.1.26286.857]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26286.857
[1.1.26284.2244]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26284.2244
[1.1.26284.1505]: https://github.com/Cosmo/KytyPS5/releases/tag/xbox-1.1.26284.1505
