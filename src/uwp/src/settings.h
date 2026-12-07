#ifndef EMULATOR_SRC_UWP_SETTINGS_H_
#define EMULATOR_SRC_UWP_SETTINGS_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Kyty::Uwp {

// AppSettings::overlay_detail: the frame rate alone; with the frame graph, GPU time, RAM and the swap file; everything in one box; everything in
// panels along the top, grouped as the desktop's performance panel groups it.
constexpr uint32_t OVERLAY_FRAME_RATE = 0;
constexpr uint32_t OVERLAY_COMPACT    = 1;
constexpr uint32_t OVERLAY_FULL       = 2;
constexpr uint32_t OVERLAY_DETAILED   = 3;

// The app's own data folder (LocalState); it is always readable and writable, on any drive.
[[nodiscard]] std::filesystem::path LocalStateFolder();

// The user's settings, in LocalState\kyty-uwp.json (the settings page and `uwp.ps1 folders` edit
// it). They apply when a game starts.
struct AppSettings {
	// Searched for games besides LocalState\Games, which needs no setup.
	std::vector<std::filesystem::path> game_folders;
	// The settings page, User Data Path: where saves (_SaveData), patches (_Patches) and trophies (_Trophies) are kept, for one on a USB
	// drive. Empty: LocalState.
	std::filesystem::path user_data_path;
	// The settings page, Storage › Logs and dumps: where the app's and the emulator's logs (kyty-uwp.txt, kyty-emulator.txt) and the frame
	// dumps (_FrameDump) go. Empty: LocalState.
	std::filesystem::path logs_path;
	// Settings › Storage: the folder whose _PipelineCache subfolder keeps the games' compiled shaders and pipelines; empty: LocalState.
	std::filesystem::path shader_cache_path;
	uint32_t                           screen_width  = 1280; // the TV resolution the games are told: 1080p below 3840 × 2160 (the settings page)
	uint32_t                           screen_height = 720;
	bool                               vsync         = false;
	// How often the console refreshes its screen for the games, in Hz (Config::vblank_frequency, the desktop launcher's vblank frequency): the
	// settings page offers 30, 60 and 120; the file may hold any value from 30 to 360.
	uint32_t                           vblank_frequency = 60;
	bool                               stretch       = false; // fill the screen, not keeping the game's aspect ratio (Config::stretch_enabled)
	std::string                        user_name     = "Kyty";
	uint32_t                           console_language = 1; // English (United States)
	bool                               skip_intro_logos = false; // games that ask the console skip their logo videos at the start
	uint32_t                           audio_output     = 0; // the audio device games see: 0 TV, 1 AV amplifier, 2 sound bar, 3 headphones (Config::AudioOutput)
	bool                               audio_3d         = false; // games may use PS5 3D audio (upstream's --audio-3d, Config::Audio3dEnabled)
	bool                               home_screen_music = true; // a game's music in the library while its cover has the focus (titleMusic.h)
	bool                               check_for_updates = true; // the library asks GitHub for a newer release once per app start (updateCheck.h)
	bool                               trophy_notifications = true; // a notification for each trophy earned (Config::trophy_enabled)
	bool                               network_connected    = false; // games see the device's network connection (Config::network_connected)
	bool                               emulate_psn          = false; // games see a PSN sign-in (upstream's --emulate-psn, Config::psn_emulation_enabled)
	bool                               dialog_auto_close    = true;  // a game's system dialog presses its button by itself after 5 s (systemDialog.cpp)
	bool                               debug_layer      = false; // the D3D12 debug layer
	bool                               game_output      = false; // the game's printf in the log
	bool                               d3d12_selftest   = false; // translate and sign built-in shaders at start (not on the settings page)
	// The overlay's size: 0 small, 1 medium, 2 large (OverlaySizes in overlay.cpp).
	uint32_t overlay_size = 0;
	// How many of the log's last lines the overlay shows: 2 to 20 (OverlayLogLines in overlay.cpp).
	uint32_t overlay_log_lines = 20;
	// What the overlay shows while it is on (OverlayShown): OVERLAY_FRAME_RATE, OVERLAY_COMPACT, OVERLAY_FULL or OVERLAY_DETAILED.
	uint32_t overlay_detail = 2;
	// Whether the overlay shows the end of the emulator's log, and the connected controllers.
	bool overlay_log         = false;
	bool overlay_controllers = true;
	// The CPU panel at the top right (Controllers moves to its left): each core's load and the busiest threads. Not with Detailed, which lists
	// the threads itself. Off.
	bool overlay_cpu = false;
	// The hitches panel above it: the slow frames of the last 10 seconds (upstream's hitches), what the last one's time went on, and an average
	// frame's. With every overlay detail. Off.
	bool overlay_hitches = false;
	// Full's frame graph with the swap file's stripe under the frame times. Off.
	bool overlay_swap = false;
	// A notice at the bottom right while the emulator translates shaders or builds pipelines, overlay or not. On.
	bool compile_notice = true;
	// The settings page, Controller (ControllerOptions in input.h): the games' adaptive trigger effects rumble the triggers' motors. On.
	bool impulse_triggers = true;
	// The settings page, Controller: the DualSense's haptic feedback as gentle rumble. On.
	bool haptic_rumble = true;
	// The settings page, Controller › Motion sensors: with View held, the right stick up tips the controller forward instead of back.
	bool motion_stick_up_forward = false;
	// The settings page, Controller: the DualSense's speaker on a headset plugged into the controller. On.
	bool headset_speaker = true;
	// The settings page, Controller: the microphone of that headset as the DualSense's microphone. Off (Windows asks for the microphone when it
	// is turned on).
	bool headset_mic = false;
	// Settings › Controller and the game menu's Controllers (input.h, SetControllerAssignment): controllers take the lowest free player when
	// they appear (true), or play for the player `controller_players` gives for their id (0 to 3; none without one).
	bool                       controller_auto = true;
	std::map<std::string, int> controller_players;
	// There too: the DSU servers' addresses (dsu.h; with or without :port), for example a PC that serves DualSenses with DSU Bridge.
	std::vector<std::string> dsu_servers;
	// Settings › Developer › Remote Controllers: the DSU servers are asked and shown only while this is on (DsuServersInUse). Off, as it is
	// still being tested: then nothing in the app mentions DSU.
	bool dsu_enabled = false;
	// The settings page, Controller: upstream's vibration intensity and DualSense speaker volume, 0 to 100 % (Config::controller_vibration_intensity,
	// Config::controller_speaker_volume; 50 % is the game's own speaker volume, 100 % adds 6 dB).
	uint32_t controller_vibration      = 100;
	uint32_t controller_speaker_volume = 50;
	// Debugging, only in the file: the Xbox's shader limits on any GPU (Config::XboxGpuLimitsEnabled).
	bool xbox_gpu_limits = false;
	// Debugging, only in the file: which limits of the DXIL compiler xbox_gpu_limits applies (bit 0 shader model 6.4, bit 1 16-bit ops lowered; default 3).
	uint32_t xbox_limits_dxil_parts = 3;
	// Debugging, only in the file: save the shaders of the pipeline with this number when it is created (0: none).
	uint32_t dump_pipeline = 0;
	// Debugging, only in the file: a folder (in LocalState, or a full path) with DXIL files that replace shaders: <size>.ps.dxil and <size>.vs.dxil for the
	// pipelines whose pixel program's SPIR-V has that many bytes (Config::ShaderOverrideFolder). Empty: off.
	std::string shader_override;
	// Debugging, only in the file: end the emulator with the hang report once the GPU device is removed or its oldest work hangs for this many seconds
	// (Config::GpuHangExitSeconds). 0: off.
	uint32_t gpu_hang_exit_seconds = 0;
	// Debugging, only in the file: merged geometry programs run as compute shaders even where the device has mesh shaders (Config::MeshComputeForced).
	bool mesh_compute = false;
	// Only in the file: guest memory above this many MB is kept in a file, the coldest first (Config::GuestRamBudgetMb). 0: off. Not set (0xFFFFFFFF):
	// on where the app's memory limit is small (the Series X), with the limit as the cap; off on a PC.
	uint32_t guest_ram_budget_mb = 0xFFFFFFFFu;
	// Debugging the pager, only in the file: 0 normal, 1 sweep only (nothing leaves memory), 2 take a window out and page it straight back in, 3 a cap
	// of 300 views, 4 the rules of before 2026-11-10 for what leaves, to compare (Config::GuestRamPagerMode).
	uint32_t guest_ram_pager_mode = 0;
	// Debugging the pager, only in the file: a commit of guest memory fails above this many MB of guest memory (Config::GuestCommitLimitMb). 0: none.
	uint32_t guest_commit_limit_mb = 0;
	// Low quality, only in the file: sampled block-compressed textures from texture_mip_skip_min_size texels up lose their texture_mip_skip finest mip levels on the GPU
	// (Config::TextureMipSkip). 0: off.
	uint32_t texture_mip_skip          = 1;
	uint32_t texture_mip_skip_min_size = 2048;
	// The settings page: uncompressed textures lose those levels too (Config::TextureMipSkipUncompressed). Off.
	bool texture_mip_skip_uncompressed = false;
	// The settings page, for speed: textures sampled this many mip levels coarser (Config::TextureLodBias; 0: off), and anisotropic filtering
	// (Config::AnisotropicFiltering; on).
	uint32_t texture_lod_bias      = 0;
	bool     anisotropic_filtering = true;
	// The settings page, Textures: upstream's options for images the GPU writes in linear layout, and small tiled ones, read back to the game's
	// memory after each submission (Config::readback_linear_images, Config::readback_tiled_images), and for raw reads of images the GPU wrote
	// (Config::sync_raw_image_buffers). Off.
	bool readback_linear_images = false;
	// The settings page, Textures: bound textures in the GPU's mip statistics (Config::LodStatsEnabled, upstream's --lod-stats). Off.
	bool lod_stats = false;
	bool readback_tiled_images  = false;
	bool accurate_texture_sync  = false;
	// The settings page, Textures: upstream's --readback-storage-images, images shaders write read back when the game flushes the GPU cache
	// for the CPU (Config::readback_storage_images). Off.
	bool readback_storage_images = false;
	// The settings page, Testing: upstream's command-line flags --playgo-hack (Config::playgo_hack_enabled) and --vr (Config::vr_enabled). Off.
	bool playgo_fallback    = false;
	bool virtual_vr_headset = false;
	// The settings page: upstream's --trinity, the PS5 Pro mode with linear PSSR (Config::pro_enabled; Display), and --guest-tsc, the
	// guest's time stamp counter at the PS5's 1.6 GHz (Config::guest_tsc_enabled; Testing). Off.
	bool pro_mode  = false;
	bool guest_tsc = false;
	// The settings page, Testing: upstream's --occlusion-queries (Config::occlusion_queries_enabled). Off.
	bool occlusion_queries = false;
	// The settings page, Testing: upstream's --tessellation (Config::tessellation_enabled). Off, as upstream: patch draws are skipped.
	bool tessellation = false;
	// The settings page, Testing: upstream's --relaxed-shader-float, the GPU's own float operations in shaders (Config::relaxed_shader_float). Off.
	bool relaxed_shader_float = false;
	// The settings page, Display: upstream's --pssr-upscaler, how PS5 Pro mode upscales PSSR: "Linear" (upstream's default) or "FSR" (AMD
	// FSR 3.1, built from the FidelityFX SDK's MIT source). Linear.
	std::string pssr_upscaler = "Linear";
	// The settings page, Display: FSR frame generation from the PSSR hook (Config::fsr_frame_generation). Off.
	bool fsr_frame_generation = false;
	// The settings page, Display: AMD FSR 1 for pictures smaller than the screen (Config::fsr1_upscaling): "Off", "Low", "Medium" or
	// "High" sharpness. Off.
	std::string fsr1_upscaling = "Off";
	// The settings page, Display, Xbox only: the size of the picture the app sends to the TV: "Match TV" (the TV's mode, see
	// OutputScale in app.cpp) or "1080p" (the window's pixels, which the console scales to the TV). Match TV.
	std::string output_resolution = "Match TV";
	// Number of draws between host GPU submissions. Zero uses normal batching.
	uint32_t flush_draws = 0;
	// Debugging, only in the file: ask for a frame dump this many seconds after the game started (0: never; the game menu has Save frame dump).
	uint32_t frame_dump_after_s = 0;
	// Debugging, only in the file: 1 adds the average color of the large floating-point render targets after each draw to the frame dump's draw log (slow).
	uint32_t frame_dump_snapshots = 0;
	// The settings page, for testing: the GPU memory savings (Config::GpuMemorySavings) and the video decoder's threads (Config::VideoDecodeThreads). On.
	bool gpu_memory_savings   = true;
	// The size of the compressed pool in front of the swap file, in MB; 0: none (Config::SwapPoolMb).
	uint32_t swap_pool_mb     = 0;
	bool video_decode_threads = true;
	// The settings page, for testing: videos decoded by the hardware video decoder where it takes them (Config::VideoHardwareDecode). On.
	bool video_hardware_decode = true;
	// The settings page, for testing: videos end after their first second (Config::ShortVideos). Off.
	bool short_videos = false;
	// The settings page, for testing: macros, button presses for a game from the data folder's _Macros (<title ID>.txt, else default.txt), and
	// View + Menu + both bumpers records player 1's presses into such a file (macros.h). Off.
	bool macros = false;
	// The settings page, Developer: the detailed memory report in the log every 10 seconds (GPU memory by kind, the pager's counters, the game's memory
	// ranges; Config::GpuMemoryLog). Off: short lines only.
	bool gpu_memory_log = false;
	// The settings page, Developer: DRED and the GPU trace, so a GPU hang or crash names the draw (Config::GpuCrashDiagnostics). Off.
	bool gpu_crash_diagnostics = false;
	// The settings page, Developer (not in a build without Tracy): Tracy's profiler starts with the game, and its viewer on a PC connects to the
	// console's address, port 8086 (Config::ProfilerEnabled; upstream's --profile, the launcher's "Tracy profiler"). Off.
	bool profiler = false;
	// Debugging the pager, only in the file: the limit of the app's memory in MB for the pager instead of the OS's (a PC has none to speak of). 0: the OS's.
	uint32_t app_memory_limit_mb = 0;
};
[[nodiscard]] AppSettings LoadSettings();
void                      SaveSettings(const AppSettings& settings);

// The DSU servers to ask: the settings' while DSU controllers is on, none otherwise.
[[nodiscard]] std::vector<std::string> DsuServersInUse(const AppSettings& settings);

// AppSettings::logs_path as the settings file has it, read without logging: the app's log opens with it. Empty when none is set.
[[nodiscard]] std::filesystem::path LogsPathSetting();

// The folder of the user's data: AppSettings::user_data_path, or LocalState when none is set.
[[nodiscard]] std::filesystem::path UserDataFolder(const AppSettings& settings);

// The folder of the games' compiled shaders and pipelines (a file or two per game, named after its title ID): _PipelineCache in
// AppSettings::shader_cache_path, or in LocalState when none is set.
[[nodiscard]] std::filesystem::path ShaderCacheFolder(const AppSettings& settings);
// The files of the games' compiled shaders: in ShaderCacheFolder, and in LocalState's _PipelineCache, where a game keeps them when the chosen
// folder can't be written as it starts.
[[nodiscard]] std::vector<std::filesystem::path> CompiledShaderFiles(const AppSettings& settings);

// The folders games are searched in: LocalState\Games, then AppSettings::game_folders.
[[nodiscard]] std::vector<std::filesystem::path> GameFolders();

// The app's own state, kept in LocalStatepp-state.json (kyty-uwp.json is the user's):
// the title ID of the game started last, for the launcher to start on (empty when there is none),
// and whether the overlay shows over games.
[[nodiscard]] std::string LastPlayed();
void                      SetLastPlayed(const std::string& title_id);
[[nodiscard]] bool        OverlayShown();
void                      SetOverlayShown(bool shown);

// The launcher's note after an update, which offers to delete the compiled shaders of earlier versions. Notes the app's version: when it
// changed while compiled shaders were there, the note shows until it is closed. Nothing on a first install, which has no compiled shaders.
[[nodiscard]] bool UpdateNoteOpen(const std::string& version, bool compiled_shaders);
void               CloseUpdateNote();
// The launcher's note about a newer release: the version whose note was closed shows no note again; a later one does.
[[nodiscard]] bool NewVersionNoteClosed(const std::string& version);
void               CloseNewVersionNote(const std::string& version);

// Games hidden from the launcher (by folder) until the next scan.
[[nodiscard]] std::vector<std::filesystem::path> HiddenGames();
void                                             HideGame(const std::filesystem::path& folder);
void                                             ShowAllGames();

// How the launcher starts a game (the game options' Pipelines, one choice for every game): builds the pipelines when the game needs them, builds
// the ones earlier runs saved alongside the game (Common::PipelinePrewarm::Request), or builds those first (RequestBeforeStart).
enum class PipelineMode { WhenNeeded, Alongside, First };
[[nodiscard]] PipelineMode LibraryPipelineMode();
void                       SetLibraryPipelineMode(PipelineMode mode);
// Asks the pipeline cache for what the library's pipeline mode wants, before a game starts: from the library, and from a run request (a
// shortcut, or the app's restart after an address collision).
void RequestLibraryPipelines();

// Fixed address ranges a game asked for where host memory sat (EmulatorHost::RestartForAddressCollision), by the game's folder or file.
[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> KnownFixedRanges(const std::filesystem::path& game);
void                                                     AddKnownFixedRange(const std::filesystem::path& game, uint64_t start, uint64_t size);

} // namespace Kyty::Uwp

#endif // EMULATOR_SRC_UWP_SETTINGS_H_
