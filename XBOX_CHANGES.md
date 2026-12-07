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
| UWP app: the GPU thread's own core | On the Xbox the GPU thread takes the last of the app's three cores, with its SMT sibling idle, and the other threads keep the other two (upstream's rule needs eight cores) | `common/threads.*` | Series X: 21.6 -> 23.8 and 16.1 -> 17.2-18.1 fps in two games |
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
| D3D12: formats from the PS5's description | A host format comes from the PS5's description, swapped for one with the same bits D3D12 can render to; a target the device cannot render is reported once and its draw skipped | `renderer/image/textureCommon.cpp` | PC and Series X: a game that stopped at boot runs |
| D3D12: fixes the first game tests needed | UAV-only buffers, failed translations not cached, per-vertex pixel inputs; depth-to-color and in-buffer copies, command lists that run out of descriptors, computed texel offsets; 2-sample draws without attachments, color-transform copies, the blend constant's alpha, unmaps that wait only when a cache holds the range | `renderer/image/image.h`, `spirv/spirvEmitterImage.cpp`, `spirv/spirvEmitterMemoryHelpers.cpp`, `recompiler/ir/ShaderIR.h` | PC and Series X: a second 3D game runs; the rest not tried on its own |
| D3D12: fixes a UE5 game needed | A BC texture's block-texel views have one texel per block (they took 16 times the memory); storage buffers with no memory get null views; half-to-integer conversions without 16-bit ops; non-uniform descriptor indices reach the handle (Mesa patch) | none | Series X: the game reaches its menus and play |
| D3D12: pipeline cache | The cache keeps no second copy of the pipeline descriptions, is saved while a game keeps compiling, is written outside the cache's lock and is kept across app updates, as upstream's | none | Series X: in every release since |
| D3D12: the largest pipelines first before a game starts | Where a game starts only once its known pipelines are built, those with the most shader code are built first, and the largest on the GPU thread's own core, which is idle until then | `common/threads.*` | Series X: a game's start 153.5 -> 101.8 s |
| D3D12: upstream's performance counters | The D3D12 renderer counts what upstream counts in its Vulkan renderer: submits, GPU waits and their time, pipelines made and their time, draws and instances, dispatches, swap chain resizes | none | Series X: the overlay's Detailed view shows them |
| D3D12: upstream's renderer changes | Upstream's later renderer changes, ported: tiled offsets without a surface z, sRGB transfer for linear VideoOut formats, the push data window, vertex formats in the pipeline key, GPU timeline queries only when needed, interrupt event data, tiler scratch buffers that only grow, fault records as guest addresses, waits for indirect dispatches that write memory, a sampler cache without a lock, presentation frames reused, dynamic state set only when it changes, pending depth clears before a depth target becomes a texel alias | `host_gpu/shaders/gpu_tiler_common.inc`, `shader/shader.cpp` | Series X: in every release since |

## D3D12: images and textures

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| D3D12: BC texture arrays on the Series X | The Series X's copies misplace small layers of BC texture arrays (shiny surfaces looked like mirrors); where a check at device creation finds this, the CPU writes those arrays' levels | `renderer/image/image.h` | Series X: shiny surfaces are matte again, as on the PC |
| D3D12: 96-bit textures | A 96-bit texture removed the device; they are 128-bit textures now, widened on upload and narrowed on read-back | none | No test recorded |
| D3D12: color reinterpreted as multisampled depth | A color image used as multisampled depth is converted with upstream's draw and shaders, where the game stopped before | none | No test recorded |
| D3D12: clears of shared-exponent images | E5B9G9R9 images are cleared by a copy from a buffer holding the packed color, as D3D12 can neither render to nor write them | none | No test recorded |
| D3D12: views it has no descriptor for | 2D views of a 3D image's slices and views that start at a later layer read a copy of their own, made again when the image changed | `renderer/image/image.h` | No test recorded |
| D3D12: storage views at a later layer | Shaders declare 1D and 2D storage images as arrays and write at layer 0 of a view that starts at the layer the game wants | `spirv/spirvEmitterAnalysis.cpp`, `spirv/spirvEmitterImage.cpp`, `spirv/spirvEmitterInternal.h` | Series X: a game that stopped at about 30 s reaches its character screen |
| D3D12: views in other formats share the image's memory | On the Xbox a view in another format family is a second resource placed on the image's own memory: nothing is copied, and it takes no memory | `common/emulatorConfig.*` | No test recorded |
| D3D12: copies between compressed and uncompressed images | A copy between a block-compressed image and an uncompressed one whose texel is a block goes through a buffer, one block to one texel | none | No test recorded |
| D3D12: textures read with texel positions | D3D12 samplers have no unnormalized coordinates, so the shader divides the positions by the size of the first level (3D images in all three; cubes need nothing) | `spirv/spirvEmitterImage.cpp`, `recompiler/ir/Serialize.h`, `recompiler/ir/ShaderIR.h`, `recompiler/ir/passes/ResourceMaterialization.*` | Series X: a racing game went past the shader that stopped it |
| D3D12: samples of integer images | DXIL samples no integer images: such a sample gathers the texels around the position through its sampler and keeps the one a nearest sample reads | `spirv/spirvEmitterImage.cpp` | PC and Series X: a scene draws again, no skipped draws |
| D3D12: 4_4_4_4 color targets | 4_4_4_4 color targets are 5_5_5_1 only where B4G4R4A4 cannot be rendered | `renderer/image/textureCommon.cpp` | Series X: in every release since |
| D3D12: shadow samples with a bias or gradients | Below shader model 6.8 such samples keep their comparison and lose the bias or gradients, where `spirv_to_dxil` dropped the comparison | `spirv/spirvEmitterImage.cpp` | No test recorded |
| D3D12: texture levels in compute shaders | A compute shader's texture level query takes its derivatives from its quad, as compute shaders have none below shader model 6.6 | `spirv/spirvEmitterImage.cpp`, `spirv/spirvEmitterModule.cpp`, `recompiler/ir/passes/ShaderInfoCollection.cpp` | Series X: four games run as before |
| D3D12: the texture collector frees after the read-back landed | An image the collector reads back under pressure is freed only once its copy has landed in the game's memory | `renderer/cache/textureCache.cpp` | Series X: five games run as before |
| Memory and texture options | GPU memory savings; texture detail that drops the finest levels of big textures (down to a sixteenth, uncompressed ones too), texture sharpness and anisotropic filtering; videos decoded on several threads. An image the GPU writes is never a shrunk one | `common/` (1), `kernel/` (1), `libs/` (1), `renderer/cache/` (2), `renderer/image/` (2) | PC: much less GPU memory, the picture looks the same; Series X: works |
| D3D12: upstream's stencil-only targets | A stencil-only depth target is the stencil plane of a D32+S8 resource, with upstream's image aspect helpers | none | No test recorded |
| D3D12: upstream's resident image heap | Shaders that index a guest image table by a GPU-computed offset sample one array of resident images through slot words, as upstream's Vulkan renderer does | `CMakeLists.txt`, `renderer/image/image.h`, `renderer/pipeline/imageHeap.*`, `spirv/spirvEmitterMemoryHelpers.cpp`, `spirv/spirvEmitterModule.cpp`, `recompiler/ir/ShaderIR.h` | No test recorded |
| D3D12: upstream's volume copies and stencil planes | Volume copies and stencil plane copies as upstream's | none | No test recorded |

## D3D12: shaders

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| D3D12: 64-bit atomics under a lock | Shader model 6.4 has no 64-bit atomics: image, buffer and shared memory atomics take a lock word of a 4 MB table and work on two dwords; 64-bit reads take the same lock | `recompiler/ir/` (1), `renderer/pipeline/` (1), `spirv/` (5) | Series X: a game's shader translates and runs |
| D3D12: guest buffer reads without branches | Where the shader fixes the buffer's slot, a guest buffer read runs for every lane and its value is selected afterwards, so big shaders have far fewer blocks to compile | `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterMemory.cpp` | Series X: a heavy game's pipelines compile in 39 s instead of 66 s |
| D3D12: faster pipeline compiles | The `spirv_to_dxil` patch moves code next to its uses before writing DXIL, and scalar loads read the guest buffer table without a waterfall loop | `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterMemory.cpp` | Series X: 5 heavy compute shaders 47 s down to 31 s in the driver |
| D3D12: float min/max | On AMD GPUs and the Xbox, compute programs use the GPU's own float min/max after a check at the start, as upstream on AMD; other stages keep the emulation, as they run in another float mode | `spirv/SpirvEmitter.*`, `spirv/spirvEmitterAluHelpers.cpp` | Series X: the check passes; a particle trail is right again |
| D3D12: S_MEMREALTIME without a shader clock | DXIL has no shader clock, so S_MEMREALTIME reads all ones on D3D12, where upstream now stops without a clock | `spirv/spirvEmitterFlow.cpp` | No test recorded |
| D3D12: vertex formats it has no input for | Scaled vertex formats and 10:10:10:2 SNORM come in as integers and the vertex shader converts them, as Vulkan does | `recompiler/BufferFormat.h`, `spirv/spirvEmitterHelpers.cpp`, `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterModule.cpp`, `shader/shader.cpp` | No test recorded |
| D3D12: geometry shaders as compute shaders | A game's geometry shader runs as a compute shader where the device has no mesh shaders, also for points and lines, compiled without the code motion big shaders get | `spirv/spirvEmitterMesh.cpp`, `shader/shader.h` | Series X: sprites whole; another game past its driver crash |
| D3D12: tessellation through compute passes | The Series X's tessellator emits no points, so a tessellated draw runs as compute passes with the D3D11 reference tessellator; Settings › Testing › Tessellation is upstream's switch, off by default | root (1), `renderer/` (1), `shader/` (1), `spirv/` (5) | Series X: played with the switch on |
| D3D12: object and primitive IDs from mesh programs | The object ID moves to upstream's last push dword; mesh programs run as compute shaders write each primitive's ID for the pixel stage | `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterMesh.cpp`, `spirv/spirvEmitterProgram.cpp`, `shader/shader.*` | No test recorded |

## D3D12: drawing

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| D3D12: stencil values per face | Triangle draws whose faces differ in stencil reference or masks are drawn once per face, as the Xbox has one set for both | none | No test recorded |
| D3D12: draws that sample what they render to | D3D12 has no feedback loops: a depth target a draw samples is read from a copy made right before the draw; color targets are read directly | `renderer/image/image.h` | Series X: a game at 4K 45 -> 60 fps, pictures the same |
| D3D12: viewports with different Y directions | Each viewport of a draw gets its own Y flip (spirv_to_dxil patch) | none | No test recorded |
| D3D12: viewport depth ranges outside 0 to 1 | D3D12 viewports hold 0 to 1 only: such a draw applies its range in a geometry shader, with depth clamped instead of clipped | `shader/rectListShader.*` | Series X: a game's missing shadows are back |
| D3D12: the last provoking vertex and point sizes | With the guest's last provoking vertex, a geometry shader puts each triangle's last vertex first, and points are drawn as squares of their size | `spirv/spirvEmitterFlow.cpp`, `spirv/spirvEmitterInternal.h`, `spirv/spirvEmitterModule.cpp`, `shader/rectListShader.*` | Series X: four games run as before |
| D3D12: no empty command lists | A command list with nothing in it gets only its fence signal and stays open, instead of being closed, submitted and reset | none | No test recorded |
| D3D12: color clears selected on the GPU | A compute check finds the fast clears in a target's color metadata; the selected clears are made by predication, or drawn where predication does not work (the Series X), so the CPU no longer reads the metadata back | `CMakeLists.txt`, `renderer/cache/textureCache.cpp`, `renderer/image/image.h`, `host_gpu/shaders/gpu_tiler_color_clear.comp` | Series X: a game's hub 25.5 -> 29 fps, pictures as before |
| D3D12: indirect draws from GPU-read records | ExecuteIndirect reads indirect draw records on the GPU, also for mesh programs run as compute shaders and for triangle fans, so the CPU no longer waits for records the GPU wrote | `CMakeLists.txt`, `guest_gpu/graphicsRun.cpp`, `renderer/renderDraw.cpp`, `spirv/spirvEmitterModule.cpp` | Series X: two games' indirect mesh draws run on the GPU, pictures as before |
| D3D12: upstream's occlusion queries | Upstream's occlusion queries through a D3D12 query heap; a Testing switch, off as upstream | `renderer/occlusionQueries.h` | No test recorded |
| D3D12: draw targets and mesh indices as upstream | Draw targets live on the executor and mesh draws read their indices through the guest buffer table, as upstream's renderer | `spirv/spirvEmitterMemory.cpp`, `spirv/spirvEmitterModule.cpp`, `tests/shaderCfgTests.cpp` | Series X: in every release since |
| D3D12: upstream's resolve cache | The D3D12 render context owns upstream's resolve cache and hands it to the texture cache | `CMakeLists.txt`, `renderer/resolveCache.cpp` | Series X: in every release since |
| D3D12: upstream's batched BDA uploads | Guest memory that shaders read by address is uploaded in one batch behind one barrier pair | `renderer/cache/bufferCache.cpp` | Series X: in every release since |

## Picture and frame rate

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| D3D12: FSR as the PSSR upscaler | Upstream's PSSR upscaler option on the Xbox: Linear (the default) or FSR 3.1, compiled from the FidelityFX SDK source into the app, one context per PSSR context | `CMakeLists.txt` | No test recorded |
| D3D12: FSR frame generation | FSR 3.1 frame interpolation adds a frame between two flips when a game flips at half the refresh rate with PSSR; a Testing switch, off by default | `common/emulatorConfig.*`, `presentation/presenter.h`, `presentation/videoOut.cpp`, `presentation/window/swapchain.cpp` | Series X: runs with the switch on |
| D3D12: FSR 1 upscaling | For every game, FSR 1 scales and sharpens a picture smaller than the screen instead of the plain scale; off by default | `CMakeLists.txt`, `common/emulatorConfig.*` | Series X: works |
| UWP app: the screen picture at the TV's size | The swap chain gets the size of the TV's mode, so a 4K picture reaches the screen at 4K instead of the window's 1080p | none | Series X: a 4K game reaches the screen at 3840 × 2160 |
| UWP app: the games' clock at the TV's rate, no V-Sync on the Xbox | On the Xbox the games' vblank clock runs at the TV's own refresh (59.94 Hz), and frames show as soon as they are ready | `common/emulatorConfig.*`, `presentation/videoOut.cpp` | Series X: no picture skipped in 60 to 160 s runs |

## Audio and video

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| UWP app: the controller's headset | What a game plays on the DualSense's speaker plays on the Xbox controller's headset, and the headset's microphone is the DualSense's | `libs/audio.cpp` | Series X: the headset's speaker and microphone work in a game |
| ATRAC9: room after the input of split jobs | Split decode jobs copy their input with 16 bytes to spare, as LibAtrac9 reads up to 3 bytes past it | `libs/ajm.cpp` | Series X: the crash is gone |
| Hardware video decoding | The system video player's videos are decoded by the console's video decoder through D3D12 video, with FFmpeg's D3D12 decoders from a fork of upstream's package; on in the app | `.gitmodules`, `3rdparty/ffmpeg-core`, `CMakeLists.txt`, `common/emulatorConfig.*`, `libs/avPlayer.cpp` | Series X: 1080p H.264 videos decoded in hardware, about 150 MB less memory |
| UWP app: audio output | Upstream's audio output option (TV, AV amplifier 7.1, sound bar 5.1, headphones) in Settings › System | none | No test recorded |
| UWP app: 3D audio | Upstream's 3D audio in Settings › System, off by default | `CMakeLists.txt` | No test recorded |
| UWP app: Short videos | A Testing switch: videos of the system video player end one second after they start, so intros pass quickly | `common/emulatorConfig.*`, `libs/avPlayer.cpp` | Series X: logo and loading videos end after a second |

## UWP app: games and the library

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| UWP app: local co-op | Up to four Xbox controllers play a game together, each a player with its own user and pad, on upstream's local multiplayer | `libs/audio.cpp`, `libs/controller.*`, `libs/libUserService.cpp` | Four controllers in a game, each its own player |
| UWP app: controllers and players | One list of Xbox and DSU controllers, each playing for a player, also mid-game; a controller without a chosen player plays as Player 1. DSU controllers are off by default (Remote Controllers) | `libs/audio.cpp`, `libs/controller.*` | Series X with DSU Bridge: one DualSense as player 1 works well |
| UWP app: right stick tips the motion sensors back or forward | With View held, the right stick tips the emulated DualSense back or forward, as Settings › Controller › Motion sensors says | none | No test recorded |
| UWP app: trophy notifications | A trophy a game unlocks shows as a system notification in the console language; selecting it opens the trophy | none | Series X: notifications show |
| UWP app: trophies in the game menu | Game menu › Trophies shows the running game's trophies, also for `.zar` games; Settings › Developer › Reset all trophies | none | Series X: works |
| UWP app: the game's start screen | While a game starts, its own start screen shows, until the game says it is ready | none | Series X: works |
| UWP app: text input | When a game asks for text, the Xbox's on-screen keyboard opens over it | none | Series X: works in a game's name entry |
| UWP app: update check | When the app starts, the library asks GitHub for a newer release and shows it as a note with its release notes; Settings › System › Check for updates turns it off | none | No test recorded |
| UWP app: the game's music in the library | A game's `snd0.at9` plays when its cover has the focus; Settings › System › Home screen music turns it off | none | Series X: works |
| UWP app: system dialogs | A game's PSN sign-in and error dialogs show over the game and close with A or B, or count down and close by themselves (Settings › System) | none | Series X: a game's PSN sign-in shown and closed, the game went on |
| UWP app: cheats | The desktop launcher's Cheats as a page: a game's local cheats and the patches and cheats of KytyPS5-Modules and the HEN Cheats Collection, applied when the game starts | none | No test recorded |
| UWP app: a game's details and PS5 features | Details in a game's options lists its param.json, and the library shows PRO and VR badges | none | No test recorded |
| UWP app: pipelines built ahead | The console's driver keeps no built pipelines, so the cache describes them and background workers build the known ones, alongside the game or before it starts (a game's Pipelines choice, also after a restart); Launch activity starts a game in an activity | `emulator.cpp` | Series X: compile stalls in a session about 95 s down to 5.3 s |
| UWP app: compiled shaders | The games' compiled shaders can live in a chosen folder (Settings › Storage › Shader cache), and be deleted for one game or all; after an update, the library offers to delete them until its note is closed | `common/emulatorConfig.*`, `renderer/pipeline/pipelineCache.cpp` | Series X: deleting all works; the folder and the per-game delete not tried |
| UWP app: game folders from Development Files | Game folders and the data folder can be chosen in Development Files, which the Xbox's folder picker doesn't show | none | Series X: games and a data folder in Development Files |
| UWP app: a folder for logs and dumps | Logs and frame dumps can go to internal storage or Development Files, where a PC can open them | none | Series X: both logs in a Development Files folder |

## UWP app: settings

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| UWP app: the Xbox's look | Screens measured on the Series X's own: one hint bar, the Xbox's text size, settings as tiles with an explanation next to them, upstream's Kyty logo on the tiles and the splash screen | none | Series X: matches the Xbox's own screens |
| UWP app: settings pages and game menu as on the Xbox | Settings in clear categories (Display, Overlay, Controller, System, Storage, Memory and quality, Developer), the Controller pages full screen, and the game menu as a side panel over the dimmed game | none | Series X: looked at by the user |
| UWP app: upstream's options | The desktop launcher's options that apply on the Xbox, with upstream's defaults: Skip intro logos, the refresh rate games see, vibration and speaker volume, texture readback, network, draws per GPU submission, relaxed float math and more; Ukrainian among the console languages | none | Defaults as upstream; no test of the switches recorded |
| UWP app: Display settings in groups | Settings › Display groups Your TV, What games see, Upscaling (with Output resolution) and Frame rate | none | Series X: looked at by the user |
| UWP app: graphics settings during a game | The game menu's Graphics page changes FSR 1, Output resolution, frame generation, draws per submission and the texture settings during a game | `common/emulatorConfig.*`, `guest_gpu/command_processor/commandProcessor.h`, `guest_gpu/graphicsRun.cpp` | PC and Series X: changes apply at once |

## UWP app: overlay

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| UWP app: what is going on, in the overlay | The overlay's sections: Frame, Resolution (Internal, Scaled, Display), System, RAM in its parts, Swap file, Shaders, Pipelines and Waiting; small and without the log by default, tabular digits | `kernel/memory.*`, `kernel/memoryAddressSpace.inc` | Series X: works |
| UWP app: the overlay's settings in the game menu | The game menu changes the overlay during a game with the settings page's tiles | none | Series X: works |
| UWP app: the overlay's Detailed view | A Detailed view with three panels as upstream's performance panel groups them, all figures from upstream's counters | `libs/libAmpr.cpp` | Series X: looked at by the user |
| UWP app: stalls you can see in the overlay | The overlay keeps moving while the game waits: stalls show red in the frame rate and the graph, and a notice says what is compiling | none | Series X: through a game's start the overlay keeps moving |
| UWP app: CPU panel in the overlay | A panel with the app's CPU share, the cores and the busiest threads (Settings › Overlay › CPU on screen) | none | Series X: works in a game |
| UWP app: swap file and write faults in the overlay | Full's frame graph can show the swap file's traffic and waits, and Full counts write faults | none | No test recorded |
| UWP app: version and commit in the overlay | Full and Detailed show the app's version and commit on their last line | none | Series X: looked at by the user |
| UWP app: hitches panel | A panel with upstream's hitches of the last 10 s and where a frame's time goes; the frame graph marks hitches and holds long frames | none | Series X: shows in a game |

## Tools

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| Debug tools | Game menu › Save frame dump (a frame's targets and a draw log), the GPU memory report (Developer, off), crash reports with the last library calls, and a log line for draws the Xbox handles another way; none of it costs time while off | 22 files in 11 folders | PC and Series X: frame dumps and crash reports work |
| UWP app: Tracy profiler | Tracy is built in, as in the desktop build: Settings › Developer › Tracy profiler (off) starts it with a game, and its viewer on a PC connects to the console's address, port 8086. The D3D12 renderer's own zones, frame marks and thread names; `-DKYTY_PROFILER=OFF` builds without Tracy | 13 files in 9 folders | Series X: a capture from a PC has the zones and thread names |
| UWP app: macros | Settings › Testing › Macros (off): button presses for a game from the data folder's `_Macros` (`<title ID>.txt`, else `default.txt`), with waits, loops and conditions on the game time, log text and shaders; View + Menu + both bumpers records player 1's presses into such a file. The overlay's Controllers panel then has a Macro section: the file and the presses and stick moves it last sent the game, as PS5 symbols. Replaces the settings file's `auto_press_*` keys. The format: `docs/macros.md` | none | No test recorded |

## Documentation

| Change | What | Upstream files touched | Checked |
| --- | --- | --- | --- |
| README and the changes list | The README for the Xbox version (what it adds, screenshots, getting started, development, how the branches follow upstream), this list's known limits and notes, and CHANGELOG.md with every release's changes | `README.md` | — |

## Known limits on the Series X

- **Vertex values in pixel shaders**: the Series X has no barycentrics, so a pixel shader that reads its triangle's three vertex values (P0, P10, P20) gets the interpolated value and zeros; surfaces whose shaders need them show black speckles. On a PC the Mesa patch reads them with `AttributeAtVertex`.
- **DLSS for PSSR**: upstream's DLSS options apply to its NVIDIA Vulkan path; D3D12 uses linear PSSR or FSR.
- **Multisampled storage images**: a shader that writes a multisampled image stops the game; D3D12 below shader model 6.7 cannot write them.
- **Fractional depth bias**: D3D12 takes a constant depth bias in whole depth units, so a guest polygon offset between them is rounded.
- **Tessellation**: runs as compute passes behind a Testing switch, off by default as upstream; isoline patches are skipped.
- **Native ray tracing**: upstream's `--native-rt` is not in the D3D12 renderer: UWP apps on the Xbox have no DirectX Raytracing.

## Notes on running the CPU tests

- The tests that start the guest memory each reserve 13.8 GB of address space on the desktop; run in parallel, several fail with "could not reserve 13824 MB". Run them one at a time (`ctest -j 1`) and they pass.
- `shader_recompiler_compute` and `pm4_context_state` fail in `Pm4NativeTargetGeometry` ("legacy register holes"), as before these changes.

## Research guards the D3D12 renderer does not apply

Guards G1 to G15 of the research are applied as `docs/d3d12-backend.md` lists, except: **G6** (loops with `break` need `[loop]`: there is no HLSL, shaders go through `spirv_to_dxil`), **G3** and **G7** (not handled specially, not run on the console), **G5** and **G13** (nothing needed them).
