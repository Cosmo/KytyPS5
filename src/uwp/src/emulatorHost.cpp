#include "emulatorHost.h"

#include "common/archive.h"
#include "common/systemInfo.h"
#include "common/threads.h"
#include "emulator.h"
#include "fileAccess.h"
#include "gameLibrary.h"
#include "gameSource.h"
#include "input.h"
#include "graphics/host_gpu/d3d12/selfTest.h"
#include "graphics/host_gpu/frameDump.h"
#include "kernel/memory.h"
#include "log.h"
#include "macros.h"
#include "padHost.h"
#include "settings.h"

#include <windows.h>

#include <dxgi1_3.h>
#include <windows.ui.xaml.media.dxinterop.h>
#include <winrt/Windows.ApplicationModel.Core.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Display.Core.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Windows.UI.Xaml.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include <io.h>

namespace Kyty::Uwp {

namespace core = winrt::Windows::UI::Core;

namespace {

// The app's memory in the log: a line every 10 s, and below 1 GB free every half second when it moved by 8 MB (at least every 2 s), so that
// the log shows what filled the memory when a game ends at the app's limit. The system's memory events get a line each.
void StartMemoryWatch() {
	using winrt::Windows::System::AppMemoryUsageLevel;
	using winrt::Windows::System::MemoryManager;
	static std::atomic_bool started = false;
	if (started.exchange(true)) {
		return;
	}
	MemoryManager::AppMemoryUsageIncreased([](auto const&, auto const&) {
		const auto level = MemoryManager::AppMemoryUsageLevel();
		if (level == AppMemoryUsageLevel::High || level == AppMemoryUsageLevel::OverLimit) {
			Log("memory: the system reports %s usage, %llu of %llu MB\n", level == AppMemoryUsageLevel::High ? "high" : "over-limit",
			    static_cast<unsigned long long>(MemoryManager::AppMemoryUsage() >> 20u),
			    static_cast<unsigned long long>(MemoryManager::AppMemoryUsageLimit() >> 20u));
		}
	});
	MemoryManager::AppMemoryUsageLimitChanging([](auto const&, winrt::Windows::System::AppMemoryUsageLimitChangingEventArgs const& args) {
		Log("memory: the system changes the limit from %llu to %llu MB\n", static_cast<unsigned long long>(args.OldLimit() >> 20u),
		    static_cast<unsigned long long>(args.NewLimit() >> 20u));
	});
	std::thread([] {
		Common::Thread::SetCurrentName("Memory watch");
		constexpr uint64_t MiB       = uint64_t {1} << 20u;
		uint64_t           last_free = UINT64_MAX;
		uint64_t           last_ms   = 0;
		for (;;) {
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			const uint64_t limit = Config::AppMemoryLimit();
			if (limit == 0) {
				continue;
			}
			const uint64_t used  = MemoryManager::AppMemoryUsage();
			const uint64_t free  = used < limit ? limit - used : 0;
			const uint64_t now   = GetTickCount64();
			const uint64_t moved = free > last_free ? free - last_free : last_free - free;
			const bool     due   = free >= 1024 * MiB ? now - last_ms >= 10000 : (moved >= 8 * MiB || now - last_ms >= 2000);
			if (!due) {
				continue;
			}
			const auto totals = CurrentMemoryTotals();
			Log("memory: %llu MB free of %llu (game in RAM %llu MB, GPU %llu MB, swap file %llu MB)\n", static_cast<unsigned long long>(free / MiB),
			    static_cast<unsigned long long>(limit / MiB), static_cast<unsigned long long>(totals.game / MiB),
			    static_cast<unsigned long long>(totals.gpu / MiB), static_cast<unsigned long long>(totals.swapped / MiB));
			last_free = free;
			last_ms   = now;
		}
	}).detach();
}

bool IsAmdCpu() {
	return Common::GetSystemInfo().ProcessorName.find("AMD") != std::string::npos;
}

} // namespace

EmulatorHost& EmulatorHost::Get() {
	static EmulatorHost host;
	return host;
}

void EmulatorHost::Start(winrt::Windows::UI::Xaml::Controls::SwapChainPanel const& panel, std::filesystem::path game_dir) {
	if (m_started.exchange(true)) {
		return;
	}
	m_start_ms   = GetTickCount64();
	m_panel      = winrt::make_agile(panel);
	m_dispatcher = core::CoreWindow::GetForCurrentThread().Dispatcher();
	Log("starting %ls\n", game_dir.c_str());

	// The settings page's choices (LocalState\kyty-uwp.json).
	const auto settings = LoadSettings();

	// The emulator writes its own data folders (_PipelineCache, ...) relative to the working directory, LocalState. Its messages (stdout and
	// stderr) and the frame dumps go to the logs and dumps folder, LocalState when none is chosen or the C library, which writes them, can't
	// write there. The user's data (saves, patches, trophies) goes to the user data folder.
	const std::wstring local_state(winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path());
	if (!SetCurrentDirectoryW(local_state.c_str())) {
		Log("could not change to LocalState: %lu\n", GetLastError());
	}
	std::filesystem::path logs = local_state;
	if (!settings.logs_path.empty()) {
		if (DirectWriteError(settings.logs_path) != 0) {
			Log("the logs and dumps folder %ls cannot be written: the emulator's log and frame dumps are in LocalState this time\n",
			    settings.logs_path.c_str());
		} else {
			logs = settings.logs_path;
			Log("logs and dumps: %ls\n", logs.c_str());
		}
	}
	const auto log_file = logs / L"kyty-emulator.txt";
	if (_wfreopen(log_file.c_str(), L"w", stdout) != nullptr) {
		setvbuf(stdout, nullptr, _IONBF, 0);
		_dup2(_fileno(stdout), _fileno(stderr));
	}
	const auto frame_dumps = logs / L"_FrameDump";
	{
		std::lock_guard lock(m_mutex);
		m_log_file = log_file;
	}
	m_log_generation++;

	// The user data folder; LocalState when the chosen one cannot be written (a USB drive that is not plugged in, or one that only grants reading):
	// saves and trophies are written there. The settings page checks the same.
	auto user_data = UserDataFolder(settings);
	if (!settings.user_data_path.empty()) {
		if (WriteError(user_data) != 0) {
			Log("the user data folder %ls cannot be written: saves, patches and trophies are in LocalState this time\n", user_data.c_str());
			user_data = local_state;
		} else {
			Log("user data: %ls\n", user_data.c_str());
		}
	}

	// The games' compiled shaders and pipelines (Settings › Storage); LocalState's when the chosen folder cannot be written. The settings page
	// checks the same.
	auto shader_cache = ShaderCacheFolder(settings);
	if (!settings.shader_cache_path.empty()) {
		if (WriteError(settings.shader_cache_path) != 0) {
			Log("the shader cache folder %ls cannot be written: the compiled shaders are in LocalState this time\n", settings.shader_cache_path.c_str());
			shader_cache = LocalStateFolder() / L"_PipelineCache";
		} else {
			Log("shader cache: %ls\n", shader_cache.c_str());
		}
	}

	// The game's patches, as with the desktop launcher's _Patches folder: <user data>\_Patches\<title ID>.json.
	std::filesystem::path game_patch;
	const auto            title_id = ReadGame(game_dir).title_id;
	if (!title_id.empty()) {
		const auto patch = user_data / L"_Patches" / (winrt::to_hstring(title_id) + L".json").c_str();
		if (IsFile(patch)) {
			game_patch = patch;
			Log("patches: %ls\n", patch.c_str());
		}
	}
	// Macros (Settings › Testing): button presses from <user data>\_Macros, and the recording chord.
	if (settings.macros) {
		Macros::Start(user_data, title_id);
	}
	SetControllerOptions({settings.impulse_triggers, settings.haptic_rumble, settings.headset_speaker, settings.headset_mic,
	                      settings.motion_stick_up_forward});
	if (settings.headset_mic) {
		RequestMicrophoneAccess();
	}

	// The TV's refresh over its whole number (59.94 / 60), read here on the UI thread, for the games' vblank clock on the Xbox (1 when not
	// reported).
	double vblank_rate_scale = 1.0;
	if (IsXbox()) {
		try {
			const auto hdmi = winrt::Windows::Graphics::Display::Core::HdmiDisplayInformation::GetForCurrentView();
			const auto mode = hdmi != nullptr ? hdmi.GetCurrentDisplayMode() : nullptr;
			if (mode != nullptr) {
				const double hz    = mode.RefreshRate();
				const double whole = std::round(hz);
				if (whole > 0.0 && std::abs(hz - whole) < 0.2) {
					vblank_rate_scale = hz / whole;
				}
				Log("screen: the TV refreshes at %.3f Hz: the games' clock runs at %.4f times its rate\n", hz, vblank_rate_scale);
			}
		} catch (winrt::hresult_error const& error) {
			Log("screen: the TV's refresh could not be read (0x%08x)\n", static_cast<uint32_t>(error.code()));
		}
	}

	m_game_dir = game_dir;
	Libs::LibKernel::Memory::SetKnownFixedRanges(KnownFixedRanges(m_game_dir));
	Libs::LibKernel::Memory::SetAddressCollisionHandler(
	    [](uint64_t start, uint64_t size) { EmulatorHost::Get().RestartForAddressCollision(start, size); });

	m_thread = std::thread([this, game_dir = std::move(game_dir), game_patch, settings, user_data, frame_dumps, shader_cache, vblank_rate_scale] {
		// The emulator's main thread: the window logic runs here, not on the UI thread.
		Common::InitializeThreads();

		if (settings.d3d12_selftest) {
			(void)Libs::Graphics::D3D12::RunShaderSelfTest(settings.debug_layer);
		}

		Emulator::RunOptions options;
		options.app0_dir   = IsArchivePath(game_dir) ? Common::MakeArchivePath(game_dir) : game_dir;
		options.elf        = "/app0/eboot.bin";
		options.game_patch = game_patch;
		auto& config         = options.config;
		config.screen_width  = settings.screen_width;
		config.screen_height = settings.screen_height;
		// (no V-Sync on the Xbox: the games' clock keeps the TV's pace, vblank_rate_scale)
		config.present_mode  = settings.vsync && !IsXbox() ? Config::PresentMode::Fifo : Config::PresentMode::Mailbox;
		config.vblank_frequency  = std::clamp<uint32_t>(settings.vblank_frequency, 30, 360);
		config.vblank_rate_scale = vblank_rate_scale;
		config.stretch_enabled   = settings.stretch;
		if (!settings.user_name.empty() && settings.user_name.size() <= Config::MAX_USER_NAME_LENGTH) {
			config.user_name = settings.user_name;
		}
		config.console_language          = std::min(settings.console_language, Config::MAX_CONSOLE_LANGUAGE);
		config.skip_notice_screen        = settings.skip_intro_logos; // sceSystemServiceGetNoticeScreenSkipFlag
		config.audio_output              = static_cast<Config::AudioOutput>(std::min<uint32_t>(settings.audio_output, 3));
		config.audio_3d_enabled          = settings.audio_3d;
		config.launch_activity           = m_launch_activity;
		config.controller_vibration_intensity = std::min<uint32_t>(settings.controller_vibration, 100);
		config.controller_speaker_volume      = std::min<uint32_t>(settings.controller_speaker_volume, 100);
		config.trophy_enabled            = settings.trophy_notifications;
		config.network_connected         = settings.network_connected;
		config.psn_emulation_enabled     = settings.emulate_psn;
		config.pro_enabled               = settings.pro_mode;
#ifdef KYTY_HAS_FSR
		config.pssr_upscaler = settings.pssr_upscaler == "FSR" ? Config::PssrUpscaler::FSR : Config::PssrUpscaler::Linear;
		config.fsr_frame_generation = settings.fsr_frame_generation;
#endif
		config.fsr1_upscaling = settings.fsr1_upscaling == "High" ? 3 : settings.fsr1_upscaling == "Medium" ? 2 : settings.fsr1_upscaling == "Low" ? 1 : 0;
		config.guest_tsc_enabled         = settings.guest_tsc;
		config.readback_linear_images    = settings.readback_linear_images;
		config.lod_stats_enabled         = settings.lod_stats;
		config.readback_tiled_images     = settings.readback_tiled_images;
		config.readback_storage_images   = settings.readback_storage_images;
		config.sync_raw_image_buffers    = settings.accurate_texture_sync;
		config.playgo_hack_enabled       = settings.playgo_fallback;
		config.vr_enabled                = settings.virtual_vr_headset;
		config.occlusion_queries_enabled = settings.occlusion_queries;
		config.tessellation_enabled      = settings.tessellation;
		config.relaxed_shader_float      = settings.relaxed_shader_float;
		config.flush_draws               = settings.flush_draws;
		config.vulkan_validation_enabled = settings.debug_layer; // the D3D12 debug layer
		config.printf_direction          = settings.game_output ? Config::LogDirection::Console : Config::LogDirection::Silent;
		// The fonts that stand in for the console's system fonts come with the package (uwp.cmake).
		config.font_folder = std::filesystem::path(std::wstring(winrt::Windows::ApplicationModel::Package::Current().InstalledLocation().Path())) / L"fonts";
		config.user_data_folder = user_data;
		// The guest uses instructions only AMD CPUs have: on another CPU the emulator patches them (its --amd-cpu option).
		config.amd_cpu_enabled = !IsAmdCpu();
		// Guest memory is committed on first touch, so a fault can come inside any guest function, and its exception frame must not land on the
		// red zone below the guest's stack pointer (the emulator's --redzone option: the guest's code is patched to keep it clear).
		config.red_zone_protection_enabled = true;
		config.xbox_gpu_limits_enabled     = settings.xbox_gpu_limits;
		config.xbox_limits_dxil_parts      = settings.xbox_limits_dxil_parts;
		// Without relaxed format casting (the Xbox), views in a format of another family would otherwise copy the image over.
		config.shared_format_aliases       = IsXbox() || settings.xbox_gpu_limits;
		config.dump_pipeline               = settings.dump_pipeline;
		if (!settings.shader_override.empty()) {
			// A folder name is taken in LocalState (the shader dumps' folder, for one); a full path stays as it is.
			config.shader_override_folder = LocalStateFolder() / std::filesystem::path(winrt::to_hstring(settings.shader_override).c_str());
		}
		config.gpu_hang_exit_seconds       = settings.gpu_hang_exit_seconds;
		config.frame_dump_folder           = frame_dumps;
		config.pipeline_cache_folder       = shader_cache;
		config.frame_dump_snapshots        = settings.frame_dump_snapshots != 0;
		config.mesh_compute_forced         = settings.mesh_compute;
		config.guest_ram_budget_mb         = settings.guest_ram_budget_mb;
		config.guest_ram_pager_mode        = settings.guest_ram_pager_mode;
		config.guest_commit_limit_mb       = settings.guest_commit_limit_mb;
		config.texture_mip_skip            = settings.texture_mip_skip;
		config.texture_mip_skip_min_size   = settings.texture_mip_skip_min_size;
		config.texture_mip_skip_uncompressed = settings.texture_mip_skip_uncompressed;
		config.texture_lod_bias            = settings.texture_lod_bias;
		config.anisotropic_filtering       = settings.anisotropic_filtering;
		config.gpu_memory_savings          = settings.gpu_memory_savings;
		config.swap_pool_mb                = settings.swap_pool_mb;
		config.video_decode_threads        = settings.video_decode_threads;
		config.video_hardware_decode       = settings.video_hardware_decode;
		config.short_videos                = settings.short_videos;
		config.gpu_memory_log              = settings.gpu_memory_log;
		config.gpu_crash_diagnostics       = settings.gpu_crash_diagnostics;
		config.profiler_enabled            = settings.profiler;
		config.app_memory_usage            = [] { return static_cast<uint64_t>(winrt::Windows::System::MemoryManager::AppMemoryUsage()); };
		config.app_memory_limit_bytes      = settings.app_memory_limit_mb != 0 ? static_cast<uint64_t>(settings.app_memory_limit_mb) << 20u
		                                                                       : static_cast<uint64_t>(winrt::Windows::System::MemoryManager::AppMemoryUsageLimit());
		StartMemoryWatch();
		if (settings.frame_dump_after_s != 0) {
			std::thread([seconds = settings.frame_dump_after_s] {
				std::this_thread::sleep_for(std::chrono::seconds(seconds));
				Libs::Graphics::FrameDump::Request();
			}).detach();
		}
		Emulator::Run(options);

		Log("emulator stopped\n");
		(void)m_dispatcher.RunAsync(core::CoreDispatcherPriority::Normal, [] { winrt::Windows::UI::Xaml::Application::Current().Exit(); });
	});
	m_thread.detach();
}

void EmulatorHost::SetPanelSize(float width, float height, float scale_x, float scale_y) {
	std::lock_guard lock(m_mutex);
	m_width   = width;
	m_height  = height;
	m_scale_x = scale_x;
	m_scale_y = scale_y;
}

void EmulatorHost::RequestExit() {
	{
		std::lock_guard lock(m_mutex);
		m_exit_requested = true;
	}
	m_exit_changed.notify_all();
}

void EmulatorHost::SetLaunchActivity(std::string activity) {
	if (activity.size() > 32 || !std::ranges::all_of(activity, [](char c) { return c >= ' ' && c <= '~'; })) {
		Log("launch activity left out: it must be 1-32 printable ASCII characters\n");
		activity.clear();
	}
	m_launch_activity = std::move(activity);
}

void EmulatorHost::QuitToLibrary() {
	m_restart = true;
	RequestExit();
}

void EmulatorHost::RestartForAddressCollision(uint64_t start, uint64_t size) {
	constexpr uint32_t MaxAttempts = 8;
	Log("the game asks for 0x%llx bytes at 0x%llx, but host memory sits in that range\n", static_cast<unsigned long long>(size),
	    static_cast<unsigned long long>(start));
	// What sits there: the host's regions in the range (the guest's own reservations are large reserved private regions; up to 16 others).
	{
		uint32_t shown = 0;
		for (uint64_t address = start; address < start + size && shown < 16;) {
			MEMORY_BASIC_INFORMATION info {};
			if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0) {
				break;
			}
			const auto base = reinterpret_cast<uint64_t>(info.BaseAddress);
			const bool guest_placeholder = info.State == MEM_RESERVE && info.Type == MEM_PRIVATE && info.RegionSize >= (uint64_t {16} << 20u);
			if (info.State != MEM_FREE && !guest_placeholder) {
				Log("  host region 0x%llx, 0x%llx bytes, state 0x%lx, type 0x%lx, protect 0x%lx, allocated at 0x%llx\n", static_cast<unsigned long long>(base),
				    static_cast<unsigned long long>(info.RegionSize), info.State, info.Type, info.Protect,
				    static_cast<unsigned long long>(reinterpret_cast<uint64_t>(info.AllocationBase)));
				shown++;
			}
			address = base + info.RegionSize;
		}
	}
	AddKnownFixedRange(m_game_dir, start, size);
	const uint32_t attempts = m_restart_attempts;
	if (attempts >= MaxAttempts) {
		Log("the app restarted %u times already: going on, the request fails\n", attempts);
		return;
	}
	const auto arguments = winrt::hstring(L"kyty://run?game=") + winrt::Windows::Foundation::Uri::EscapeComponent(winrt::hstring(m_game_dir.wstring())) +
	                       L"&retry=" + winrt::to_hstring(attempts + 1) +
	                       (m_launch_activity.empty() ? winrt::hstring()
	                                                  : L"&activity=" + winrt::Windows::Foundation::Uri::EscapeComponent(winrt::to_hstring(m_launch_activity)));
	Log("restarting the app (restart %u): another start puts the host's memory elsewhere\n", attempts + 1);
	// The process ends when the restart goes through; this only returns when it fails.
	const auto reason = winrt::Windows::ApplicationModel::Core::CoreApplication::RequestRestartAsync(arguments).get();
	Log("restart for an address collision failed: %d\n", static_cast<int>(reason));
}

void EmulatorHost::Finish() {
	if (!m_restart) {
		return;
	}
	// Restarts only while the app is in the foreground, which it is when the player quits.
	const auto reason = winrt::Windows::ApplicationModel::Core::CoreApplication::RequestRestartAsync(L"").get();
	Log("restart to the launcher failed: %d\n", static_cast<int>(reason));
}

template <typename Task>
void EmulatorHost::RunOnUiThread(Task&& task) {
	std::promise<void> done;
	auto               finished = done.get_future();
	(void)m_dispatcher.RunAsync(core::CoreDispatcherPriority::Normal, [&] {
		try {
			task();
			done.set_value();
		} catch (...) {
			done.set_exception(std::current_exception());
		}
	});
	finished.get();
}

void EmulatorHost::AttachSwapChain(IDXGISwapChain1* swapchain) {
	ScaleSwapChain(swapchain);
	RunOnUiThread([&] {
		auto native = m_panel.get().as<ISwapChainPanelNative>();
		winrt::check_hresult(native->SetSwapChain(swapchain));
	});
}

void EmulatorHost::ScaleSwapChain(IDXGISwapChain1* swapchain) {
	// The swap chain is sized in physical pixels; the panel lays it out in view pixels.
	float scale_x = 1.0f;
	float scale_y = 1.0f;
	{
		std::lock_guard lock(m_mutex);
		scale_x = m_scale_x;
		scale_y = m_scale_y;
	}
	winrt::com_ptr<IDXGISwapChain2> swapchain2;
	if (SUCCEEDED(swapchain->QueryInterface(IID_PPV_ARGS(swapchain2.put())))) {
		DXGI_MATRIX_3X2_F inverse_scale {};
		inverse_scale._11 = 1.0f / scale_x;
		inverse_scale._22 = 1.0f / scale_y;
		(void)swapchain2->SetMatrixTransform(&inverse_scale);
	}
}

std::pair<uint32_t, uint32_t> EmulatorHost::PanelPixelSize() const {
	std::lock_guard lock(m_mutex);
	const auto      pixels = [](float size, float scale) { return std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(size * scale))); };
	return {pixels(m_width, m_scale_x), pixels(m_height, m_scale_y)};
}

bool EmulatorHost::WaitForExit(uint32_t milliseconds) {
	std::unique_lock lock(m_mutex);
	return m_exit_changed.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] { return m_exit_requested; });
}

void EmulatorHost::OnGameVisible(std::function<void()> handler) {
	m_game_visible = std::move(handler);
}

// The work counters' totals now (FrameWork).
static EmulatorHost::FrameWork WorkTotalsNow() {
	using Common::DebugCounters::Counter;
	using Common::DebugCounters::Get;
	return {.compile_ns     = Get(Counter::ShaderCompileNs) + Get(Counter::PipelineCreateNs),
	        .gpu_wait_ns    = Get(Counter::GpuWaitNs),
	        .readback_ns    = Get(Counter::ColorMetadataReadbackNs),
	        .screen_wait_ns = Get(Counter::PresentAcquireNs),
	        .present_ns     = Get(Counter::PresentNs),
	        .gpu_thread_ns  = Get(Counter::GpuThreadBusyNs)};
}

// The work between two totals (the counters may have restarted: then none).
static EmulatorHost::FrameWork WorkBetween(const EmulatorHost::FrameWork& older, const EmulatorHost::FrameWork& newer) {
	const auto delta = [](uint64_t before, uint64_t after) { return after >= before ? after - before : 0; };
	return {.compile_ns     = delta(older.compile_ns, newer.compile_ns),
	        .gpu_wait_ns    = delta(older.gpu_wait_ns, newer.gpu_wait_ns),
	        .readback_ns    = delta(older.readback_ns, newer.readback_ns),
	        .screen_wait_ns = delta(older.screen_wait_ns, newer.screen_wait_ns),
	        .present_ns     = delta(older.present_ns, newer.present_ns),
	        .gpu_thread_ns  = delta(older.gpu_thread_ns, newer.gpu_thread_ns)};
}

void EmulatorHost::FramePresented() {
	LARGE_INTEGER counter {};
	QueryPerformanceCounter(&counter);
	const auto work = WorkTotalsNow();
	{
		std::lock_guard lock(m_presents_mutex);
		m_present_work[m_presents % m_present_work.size()]       = work;
		m_present_counters[m_presents++ % m_present_counters.size()] = counter.QuadPart;
	}

	if (m_game_shown) {
		return;
	}
	// Games often present a few black frames early, then load: wait for a steady frame rate.
	const uint64_t now                         = GetTickCount64();
	const uint64_t oldest                      = m_frame_ms[m_frames % m_frame_ms.size()];
	m_frame_ms[m_frames++ % m_frame_ms.size()] = now;
	if (m_frames > m_frame_ms.size() && now - oldest < 1000) {
		m_game_shown = true;
		if (m_game_visible) {
			(void)m_dispatcher.RunAsync(core::CoreDispatcherPriority::Normal, [handler = m_game_visible] { handler(); });
		}
	}
}

std::filesystem::path EmulatorHost::LogFile() const {
	std::lock_guard lock(m_mutex);
	return m_log_file.empty() ? LocalStateFolder() / L"kyty-emulator.txt" : m_log_file;
}

uint64_t EmulatorHost::RunTimeMs() const {
	const uint64_t start = m_start_ms.load();
	return start == 0 ? 0 : GetTickCount64() - start;
}

uint64_t EmulatorHost::FramesPresented() const {
	std::lock_guard lock(m_presents_mutex);
	return m_presents;
}

std::vector<double> EmulatorHost::RecentFrameTimes(size_t count) const {
	LARGE_INTEGER frequency {};
	QueryPerformanceFrequency(&frequency);
	std::lock_guard lock(m_presents_mutex);
	const size_t    ring = m_present_counters.size();
	count                = std::min({count, ring - 1, m_presents > 0 ? static_cast<size_t>(m_presents - 1) : 0});
	std::vector<double> times;
	times.reserve(count);
	for (size_t age = count; age > 0; age--) {
		const auto newer = m_present_counters[(m_presents - age) % ring];
		const auto older = m_present_counters[(m_presents - age - 1) % ring];
		times.push_back(static_cast<double>(newer - older) * 1000.0 / static_cast<double>(frequency.QuadPart));
	}
	return times;
}

double EmulatorHost::MsSinceLastPresent() const {
	LARGE_INTEGER frequency {};
	LARGE_INTEGER counter {};
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	std::lock_guard lock(m_presents_mutex);
	if (m_presents == 0) {
		return 0.0;
	}
	const auto last = m_present_counters[(m_presents - 1) % m_present_counters.size()];
	return static_cast<double>(counter.QuadPart - last) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

double EmulatorHost::ClockMs() {
	LARGE_INTEGER frequency {};
	LARGE_INTEGER counter {};
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	return static_cast<double>(counter.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

std::vector<EmulatorHost::RecentFrame> EmulatorHost::FramesSince(double since_ms) const {
	LARGE_INTEGER frequency {};
	QueryPerformanceFrequency(&frequency);
	const double              to_ms = 1000.0 / static_cast<double>(frequency.QuadPart);
	std::vector<RecentFrame> frames;
	std::lock_guard          lock(m_presents_mutex);
	const size_t             ring  = m_present_counters.size();
	const size_t             count = std::min(ring - 1, m_presents > 0 ? static_cast<size_t>(m_presents - 1) : 0);
	for (size_t age = 1; age <= count; age++) {
		const auto newer = m_present_counters[(m_presents - age) % ring];
		const auto older = m_present_counters[(m_presents - age - 1) % ring];
		if (static_cast<double>(newer) * to_ms < since_ms) {
			break;
		}
		frames.push_back({static_cast<double>(newer) * to_ms, static_cast<double>(newer - older) * to_ms,
		                  WorkBetween(m_present_work[(m_presents - age - 1) % ring], m_present_work[(m_presents - age) % ring])});
	}
	std::reverse(frames.begin(), frames.end());
	return frames;
}

EmulatorHost::FrameWork EmulatorHost::WorkSinceLastPresent() const {
	const auto      now = WorkTotalsNow();
	std::lock_guard lock(m_presents_mutex);
	return m_presents == 0 ? FrameWork {} : WorkBetween(m_present_work[(m_presents - 1) % m_present_work.size()], now);
}

void EmulatorHost::SetTitle(std::string text) {
	// The title changes every frame; the view title is updated a few times a second.
	const uint64_t now  = GetTickCount64();
	uint64_t       last = m_last_title_ms.load(std::memory_order_relaxed);
	if (now - last < 250 || !m_last_title_ms.compare_exchange_strong(last, now)) {
		return;
	}
	(void)m_dispatcher.RunAsync(core::CoreDispatcherPriority::Low, [text = std::move(text)] {
		winrt::Windows::UI::ViewManagement::ApplicationView::GetForCurrentView().Title(winrt::to_hstring(text));
	});
}

} // namespace Kyty::Uwp
