#include "graphics/host_gpu/d3d12/renderContext.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/emulatorConfig.h"
#include "common/profiler.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/frameDump.h"
#include "graphics/host_gpu/regionDefinitions.h"
#include "graphics/presentation/videoOut.h"
#include "libs/errno.h"

#include <algorithm>
#include <cinttypes>
#include <ctime>
#include <fstream>
#include <fmt/format.h>

namespace Libs::Graphics {

RenderContext::RenderContext(GraphicContext& graphics)
    : m_graphics(graphics), m_render_executor(*this), m_command_scheduler(*this, graphics), m_descriptor_heap(graphics, m_command_scheduler),
      m_image_heap(*this, m_page_manager), m_pipeline_cache(graphics, &m_image_heap),
      m_compute_kernels(graphics, m_pipeline_cache.GetCompiler()), m_sampler_cache(graphics, m_descriptor_heap),
      m_resolve_cache(*this),
      m_buffer_cache(graphics, m_command_scheduler, m_page_manager, m_texture_cache),
      m_texture_cache(graphics, m_command_scheduler, m_page_manager, m_buffer_cache, m_resolve_cache),
      m_occlusion_queries(graphics, m_command_scheduler) {
	EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
}

RenderContext::~RenderContext() {
	ShutdownGpu();
	m_command_scheduler.Shutdown();
}

void RenderContext::InitializeGpu(VideoOut::VideoOutDriver* video_out) {
	EXIT_IF(m_gpu != nullptr);
#ifdef KYTY_HAS_FSR
	if (Config::GetPssrUpscaler() == Config::PssrUpscaler::FSR || Config::FsrFrameGenerationEnabled()) {
		m_fidelityfx = std::make_unique<FidelityFx>(*this);
	}
#endif
	m_video_out = video_out;
	m_gpu       = std::make_unique<GuestGpu>(*this);
}

void RenderContext::ShutdownGpu() {
	if (m_gpu != nullptr) {
		m_gpu->Shutdown();
		m_gpu.reset();
	}
	if (m_video_out != nullptr) {
		if (m_command_scheduler.Active()) {
			m_command_scheduler.Finish();
		}
		m_command_scheduler.DrainPriorityOperations();
#ifdef KYTY_HAS_FSR
		m_fidelityfx.reset();
#endif
		m_video_out = nullptr;
	}
}

GuestGpu& RenderContext::GetGpu() const {
	EXIT_IF(m_gpu == nullptr);
	return *m_gpu;
}

VideoOut::VideoOutDriver& RenderContext::GetVideoOut() const {
	EXIT_IF(m_video_out == nullptr);
	return *m_video_out;
}

bool RenderContext::HandleFault(PageFaultAccess access, uint64_t fault_vaddr) noexcept {
	KYTY_PROFILER_FUNCTION();
	// The host reports the faulting byte, not the access width; its page is what counts.
	constexpr uint64_t fault_size = 1;
	if (!IsMapped(fault_vaddr, fault_size)) {
		return false;
	}
	// The access retries once the image write-backs over its page land.
	if (WaitWriteBacks(fault_vaddr, fault_size)) {
		return true;
	}
	if (access == PageFaultAccess::Write) {
		{
			KYTY_PROFILER_BLOCK("HandleFault: buffers");
			m_buffer_cache.InvalidateMemory(fault_vaddr, fault_size);
		}
		{
			KYTY_PROFILER_BLOCK("HandleFault: textures (with their lock)");
			m_texture_cache.InvalidateMemory(fault_vaddr, fault_size);
		}
		KYTY_PROFILER_BLOCK("HandleFault: image heap");
		m_image_heap.InvalidateMemory(fault_vaddr, fault_size);
	} else {
		m_buffer_cache.ReadMemory(fault_vaddr, fault_size);
	}
	return true;
}

bool RenderContext::WaitWriteBacks(uint64_t vaddr, uint64_t size) {
	const auto tick = m_texture_cache.WriteBackTick(vaddr, size);
	if (tick == 0) {
		return false;
	}
	// The GPU thread can fault inside a draw, so it submits without running deferred operations.
	if (GuestGpu::IsGpuThread()) {
		m_command_scheduler.Wait(tick);
	} else if (tick == m_command_scheduler.CurrentTick()) {
		GetGpu().SendCommandSync([this, tick] { m_command_scheduler.Wait(tick); });
	}
	m_command_scheduler.WaitPriorityOperations(tick);
	return true;
}

bool RenderContext::InvalidateMemory(uint64_t vaddr, uint64_t size) {
	// Host I/O into the range, even one running past its mapping, would fail on its inaccessible
	// pages, and a later write-back would overwrite it.
	(void)WaitWriteBacks(vaddr, size);
	if (!IsMapped(vaddr, size)) {
		return false;
	}
	m_buffer_cache.InvalidateMemory(vaddr, size);
	m_texture_cache.InvalidateMemory(vaddr, size);
	m_image_heap.InvalidateMemory(vaddr, size);
	return true;
}

bool RenderContext::IsMapped(uint64_t vaddr, uint64_t size) const noexcept {
	if (!GuestRange {vaddr, size}.Valid()) {
		return false;
	}
	std::shared_lock lock(m_mapped_ranges_mutex);
	return m_mapped_ranges.Contains(vaddr, size);
}

void RenderContext::MapMemory(uint64_t vaddr, uint64_t size) {
	std::lock_guard lock(m_mapped_ranges_mutex);
	m_mapped_ranges.Add(vaddr, size);
	m_buffer_cache.QueueBdaSync(vaddr, size);
}

void RenderContext::UnmapMemory(uint64_t vaddr, uint64_t size) {
	if (CommandScheduler::InDeferredOperation()) {
		EXIT("unsupported memory unmap from an asynchronous GPU completion, addr=0x%016" PRIx64 " size=0x%016" PRIx64 "\n", vaddr, size);
	}
	const auto unmap = [this, vaddr, size] {
		// As upstream's renderer: check cache ownership on the GPU thread. Guest-memory callbacks can still access a range with no
		// cached data, so they must finish before it is unmapped.
		if (m_command_scheduler.Active() &&
		    (m_buffer_cache.IsRegionRegistered(vaddr, size) || m_texture_cache.IsRegionRegistered(vaddr, size) ||
		     m_command_scheduler.HasPendingPriorityOperations())) {
			const auto tick = m_command_scheduler.CurrentTick();
			m_command_scheduler.Finish();
			m_command_scheduler.WaitPriorityOperations(tick);
		}
		m_buffer_cache.InvalidateMemory(vaddr, size);
		m_texture_cache.UnmapMemory(vaddr, size);
		m_image_heap.UnmapMemory(vaddr, size);
		std::lock_guard lock(m_mapped_ranges_mutex);
		m_mapped_ranges.Subtract(vaddr, size);
	};
	// Shutdown still owns the GPU while queued rendering drains, but its command lane no longer accepts external work: use the guest GPU's state for the
	// teardown route.
	if (m_gpu == nullptr || m_gpu->IsStopping()) {
		unmap();
		return;
	}
	m_gpu->SendCommandSync(unmap);
}

void RenderContext::PrepareBda() {
	[[maybe_unused]] static const bool logged = [] {
		Log::WriteToConsoleAndLog("GPU: using buffer device address (BDA) shader memory access.\n");
		return true;
	}();
	std::shared_lock lock(m_mapped_ranges_mutex);
	m_buffer_cache.SynchronizeBda(m_mapped_ranges);
	m_fault_process_pending = true;
}

void RenderContext::DumpFrameIfRequested(uint32_t max_wait_ms) {
	if (!FrameDump::TakeRequest(max_wait_ms)) {
		return;
	}
	const auto draw_log = FrameDump::TakeLog(); // (before anything slow: a new request clears it)
	Log::WriteToConsoleAndLog("Frame dump: saving the render targets\n");
	const auto root = Config::FrameDumpFolder();
	if (root.empty()) {
		FrameDump::SetStatus("Frame dump failed: no folder");
		return;
	}
	FrameDump::SetStatus("Saving the frame dump...");
	const std::time_t now = std::time(nullptr);
	char              stamp[32] {};
	std::tm           local {};
	localtime_s(&local, &now);
	std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
	const auto result = m_texture_cache.DumpRenderTargets(root / stamp);
	{
		std::ofstream log_file(root / stamp / "drawlog.txt", std::ios::binary | std::ios::trunc);
		log_file << draw_log;
		Log::WriteToConsoleAndLog(fmt::format("Frame dump: draw log of {} KiB\n", draw_log.size() / 1024));
	}
	FrameDump::SetStatus(result.empty() ? "Frame dump failed: not supported here" : result);
	Log::WriteToConsoleAndLog(fmt::format("Frame dump: {}\n", FrameDump::GetStatus()));
}

void RenderContext::RunGarbageCollector() {
	// A request that no flip took for 3 seconds, or a frame that hasn't ended 3 seconds after it began; with frame_dump_snapshots a frame reads
	// its target back after every draw and takes seconds, so then 2 minutes.
	DumpFrameIfRequested(Config::FrameDumpSnapshots() ? 120000 : 3000);
	if (m_fault_process_pending) {
		m_fault_process_pending = false;
		m_buffer_cache.ProcessFaultBuffer();
	}
	m_image_heap.RunGarbageCollector();
	m_texture_cache.ProcessDownloadImages();
	m_texture_cache.RunGarbageCollector();
	m_buffer_cache.RunGarbageCollector();
	// Debugging (gpu_memory_log): where the GPU memory is, every 10 seconds.
	static uint64_t last_breakdown_ms = 0;
	if (!Config::GpuMemoryLog()) {
		return;
	}
	const auto now_ms = GetTickCount64();
	if (now_ms - last_breakdown_ms >= 10000) {
		last_breakdown_ms = now_ms;
		m_texture_cache.LogMemoryBreakdown();
		m_buffer_cache.LogMemoryBreakdown();
	}
}

void RenderContext::AddInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);
	const auto        found = std::find_if(m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	                                       [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (found == m_interrupt_eqs.end()) {
		m_interrupt_eqs.push_back({eq, event_id});
	}
}

void RenderContext::DeleteInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);
	const auto        found = std::find_if(m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	                                       [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (found != m_interrupt_eqs.end()) {
		m_interrupt_eqs.erase(found);
	}
}

void RenderContext::TriggerInterrupt(int event_id, uint32_t context_id) {
	std::vector<InterruptEqRegistration> registrations;
	{
		Common::LockGuard lock(m_interrupt_mutex);
		for (const auto& registration: m_interrupt_eqs) {
			if (registration.event_id == event_id) {
				registrations.push_back(registration);
			}
		}
	}
	// As upstream's (8adeaa1e1): the event data is the context id << 16 | the event id (AgcDriverGetEqEventType/GetEqContextId).
	const auto ident = static_cast<uintptr_t>(event_id);
	auto*      data  = reinterpret_cast<void*>((static_cast<uintptr_t>(context_id) << 16u) | ident);
	for (const auto& registration: registrations) {
		const auto result = LibKernel::EventQueue::KernelTriggerEvent(registration.eq, ident, LibKernel::EventQueue::KERNEL_EVFILT_GRAPHICS, data);
		if (result == LibKernel::KERNEL_ERROR_EBADF || result == LibKernel::KERNEL_ERROR_ENOENT) {
			DeleteInterruptEq(registration.eq, registration.event_id);
			continue;
		}
		EXIT_NOT_IMPLEMENTED(result != OK);
	}
}

} // namespace Libs::Graphics
