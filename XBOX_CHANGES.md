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
| UWP app: running games | The controller works in a game, with rumble, adaptive triggers (on the Impulse Triggers) and haptics; the pipeline cache is saved when a game ends; guest code is executable before it runs; the app restarts itself when host memory sits in a range the game asks for; the guest's red zone is protected | `common/emulatorConfig.cpp`, `common/platform/sysWindowsVirtual.cpp`, `kernel/memory.*`, `libs/audio.cpp`, `libs/controller.*`, `loader/runtimeLinker.cpp` | Series X: games that crashed at start now start; rumble, triggers and haptics work |
| UWP app: built for the Series X's CPU | The UWP build and the libraries built with it target x86-64-v3 (AVX2, FMA, BMI), tuned for Zen 2, with ThinLTO in release builds. The desktop build is unchanged | `CMakeLists.txt` | PC: the app starts |
| Xbox builds on GitHub | A workflow, started by hand, builds the Xbox package and publishes it as a release with a title, What's new and the install steps. Packages are signed with a public test key, so each build installs over the last; glslang and AMD's FidelityFX SDK are fetched once and cached | none | Series X: an update installs over an older build and keeps the app's data |

## Memory and the system

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| Lazy guest memory | Guest memory is reserved and each 64 KiB window committed on first touch, instead of one 13.8 GiB section the Series X cannot reserve; page watchers protect allocation by allocation. Always on in the UWP app, `KYTY_LAZY_MEMORY=1` on the desktop | 13 files in 7 folders | PC and Series X: games run with far less memory committed |
| Host copies over protected pages | A host copy into protected guest pages opens them for the copy and gives them their protections back afterwards (a page whose watcher left gets the game's); a fault during the copy opens the page for it, so an image's write-back no longer waits for itself | `kernel/memory.cpp`, `kernel/memoryAddressSpace.inc` | Series X: a game that froze in its first seconds (11 of 28 starts) ran 30 of 30; PC with readback on: runs into play |
| Pager | Above its budget the game's coldest 64 KiB windows go to a swap file and come back on a touch; the emulator's own allocations make room instead of failing, and the console's limit of mapped views is kept. On where the app's limit is 8 GiB or less (`guest_ram_budget_mb`) | `common/` (1), `kernel/` (4), `libs/` (3), `loader/` (1) | Series X: heavy games run at the memory wall; a heavy start 3,850 against 3,152 frames with the current eviction rules |
| Pager: compressed pool | Swapped windows can stay LZ4-compressed in RAM in front of the swap file, a read cache: a window comes back in about 20 us instead of about 600 us. Off by default; its size is in the Memory settings | `common/emulatorConfig.*`, `kernel/memory.h`, `kernel/memoryAddressSpace.inc` | Series X: a heavy game's menu 17.2 fps with 512 MB, 9.6 without; 0 bad copies |
| UWP app: the guest's address ranges | The app reserves the guest's address ranges before any of its threads exist. Where host memory still splits the user range or sits in a fixed range a game maps (kept per game, checked before the pipelines are built), the app restarts with the same game | `emulator.cpp`, `kernel/memory.*`, `kernel/memoryAddressSpace.inc` | Series X: a game's 768 GB reservation went through after one restart |
| UWP app: code memory the Xbox runs | The SRT walker's generated code takes whole pages from the emulator's memory functions, made executable once complete; a store into the write-or-execute page its code runs from is made by the instruction emulator | `common/hostException.cpp`, `common/platform/sysWindowsVirtual.cpp`, `recompiler/ir/passes/SrtWalker.cpp`, `loader/runtimeLinker.cpp`, `loader/x64InstructionEmulator.*` | Series X: the crash at the first SRT call is gone; a game with a code-cave cheat runs past its start |
| Kernel: backed reads and PRT ranges as upstream | Reads of section-backed guest memory go through upstream's page table without a lock, and PRT reservations are a range type of their own, as upstream; lazy memory keeps the pager's paths | `kernel/memory.cpp`, `kernel/memoryAddressSpace.inc`, `tests/VirtualMemoryAllocationTests.cpp` | Series X: in every release since |
| Memory in the log | Short memory lines: the swap file and its traffic, the GPU's memory when it moved by 50 MB, the app's free memory and its parts, the system's memory warnings, and every direct memory call the kernel refuses | `kernel/memory.cpp`, `kernel/memoryAddressSpace.inc` | PC and Series X: the lines show |
| Loader: zero root frames and red zones | Module init and fini functions run on a zero root frame, as the entry point and threads do; locals that leaf functions keep below rsp through rbp get the red zone protection too | `loader/guestInstructionPatcher.cpp`, `loader/runtimeLinker.cpp` | Series X: a game gets past its start; 9 minutes without the crashes |
| Windows: signals hand over from the APC | A signal's APC only queues the signal for a dispatcher thread instead of creating the handler's thread itself, which could take a Windows wait's wake-up and freeze a game whose garbage collector stops threads by signals | `libs/libKernel.cpp` | Series X: a game that froze after 2 to 4 minutes kept running |
| Windows: guest sleeps end on time | Where the host timer wakes on whole ticks, a guest sleep of two ticks or more sleeps until one tick before its end and yields for the rest, so a 5 ms sleep no longer takes 6 | `common/threads.*`, `kernel/pthread.cpp` | Series X: a game's main audio stream 42,700 -> 48,000 frames a second |
| Threads named on Windows too | The game's threads and the emulator's main ones (GPU, Present, Main, Pager, Page faults) are named on Windows, for debuggers and the overlay | `common/threads.*`, `guest_gpu/graphicsRun.cpp`, `presentation/videoOut.cpp`, `kernel/memoryAddressSpace.inc`, `kernel/pthread.cpp`, `loader/runtimeLinker.cpp` | PC: desktop and UWP build |
| UWP app: thread priorities | In the app all guest threads run at normal priority, and the GPU thread and the interrupt thread above them: guest workers at the highest priority starved whoever held a kernel lock | `common/threads.*`, `guest_gpu/graphicsRun.cpp`, `kernel/pthread.cpp` | Series X: a heavy game's menu 1.3 to 17.2 fps, no freezes |
| Save data: written again when the drive refuses | Writing a save file and making its folder are tried again for up to 2 seconds when the Xbox's USB drive refuses for a moment | `libs/libSaveData.cpp` | No test recorded |
| Network: sceHttpWaitRequest waits | sceHttpWaitRequest sleeps for its timeout (100 ms without one) instead of returning at once, so a game polling it no longer takes a whole core | `libs/network.cpp` | PC: the worker left the busy threads |
| UWP app: User Data Path | Saves, patches and trophies can live in a folder of the user's choice, such as a USB drive (`Config::user_data_folder`); LocalState when it cannot be written | `common/emulatorConfig.*`, `common/file.cpp`, `common/trophies.cpp`, `libs/libSaveData.cpp`, `libs/libTrophy.cpp`, `loader/gamePatch.cpp` | PC and Series X: saves and patches in the chosen folder work, also on a USB drive |
| UWP app: `.zar` games load faster | Archives are read through a 64 KB stream buffer with Windows' read-ahead, one read per block instead of 16 | `common/platform/sysWindowsFileIO.cpp` | Series X: a loading screen 50 to 100 s instead of about 190 s |

## Shader translator

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| Shader fixes for the Series X | Read first lane and lane shuffles work at shader model 6.4 (an empty ballot gives the lane its own value; shuffles loop over the source lanes, only as far as needed), and DXIL atomics are kept by the driver | `spirv/spirvEmitterFlow.cpp`, `spirv/spirvEmitterHelpers.cpp`, `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterMemory.cpp`, `spirv/spirvEmitterModule.cpp`, `spirv/spirvEmitterProgram.cpp` | Series X: no more GPU hang |
| 32-lane programs in 64-lane waves | The Xbox runs every shader in 64-lane waves, so one wave holds two waves of a 32-lane program. Lane numbers, masks, reads, ballots and live lanes now come from the program's own half; pixel programs keep the whole wave's branches | `spirv/spirvEmitterFlow.cpp`, `spirv/spirvEmitterHelpers.cpp`, `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterMemory.cpp`, `spirv/spirvEmitterProgram.cpp`, `recompiler/ir/passes/ShaderInfoCollection.cpp` | Series X: a level that hung the GPU runs; a cloud layer and a glass look as on the PC |
| Pixel shader EXEC words without the helper lanes WQM adds | Where wave operations leave out helper lanes (shader model 6.4), S_WQM's 64-bit EXEC words leave them out too, so waterfall loops end | `recompiler/frontend/translate/Control.cpp` | Series X: the GPU hang is gone |

## The D3D12 renderer

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| Renderer: shared logic | The guest shader translation and cache and the renderer logic that does not call Vulkan (caches, bindings, render targets, draw and dispatch preparation, pipeline state) are shared by both backends; the Vulkan calls move to Vulkan-only files | 32 files in 7 folders | Desktop: built |
| D3D12 renderer | `host_gpu/d3d12/`: SPIR-V to DXIL through Mesa's `spirv_to_dxil`, pipelines, pooled buffers, images, samplers, GPU tiling, draws, dispatches and presentation, within the Series X's limits (shader model 6.4, no barycentrics, mesh shaders or 16-bit ops; `xbox_gpu_limits` applies them on a PC) | 19 files in 10 folders | PC and Series X: 3D games draw correctly, videos play |
| D3D12: missing device features | Merged geometry (NGG) programs run as compute shaders where the device has no mesh shaders, and below shader model 6.6 shaders read guest memory through a table of 65,536 buffers | `common/` (1), `recompiler/frontend/translate/` (1), `recompiler/ir/` (1), `shader/` (1), `spirv/` (7) | Series X: the shaders that need them work |
| Speed: lazy memory faults and D3D12 samplers | Lazy memory answers page-watcher faults and host copies from per-window flags instead of `VirtualQuery`, and D3D12 writes a set of samplers once per command list instead of per draw | `kernel/memoryAddressSpace.inc` | PC and Series X: a busy scene 1-2 to 4 fps in the app; no more sampler errors |
| D3D12 debugging and GPU crash diagnostics | A device removal reports the DRED state; `dump_pipeline` and `shader_override` save or replace a pipeline's shaders. DRED and the GPU trace need Settings › Developer › GPU crash diagnostics (off), as they cost time on every draw | `common/emulatorConfig.*` | PC and Series X: used to find a GPU hang |
