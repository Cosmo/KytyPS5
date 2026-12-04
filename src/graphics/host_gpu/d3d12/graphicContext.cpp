#include "graphics/host_gpu/d3d12/graphicContext.h"

#include "common/assert.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "graphics/host_gpu/d3d12/d3d12Common.h"
#include "graphics/host_gpu/d3d12/formats.h"
#include "graphics/host_gpu/d3d12/dxilCompiler.h"
#include "graphics/host_gpu/d3d12/gpuTrace.h"
#include "graphics/host_gpu/d3d12/selfTest.h"
#include "graphics/shader/recompiler/HostShaderFeatures.h"
#include "kernel/memory.h"
#include "libs/videoHardware.h"

#include <D3D12MemAlloc.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <fmt/format.h>
#include <utility>

namespace Libs::Graphics {

namespace D3D12 {

static ID3D12Device* g_device = nullptr;

void Check(HRESULT result, const char* operation) {
	if (SUCCEEDED(result)) {
		return;
	}
	const bool removed = result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET ||
	                     result == DXGI_ERROR_DEVICE_HUNG;
	EXIT("D3D12: %s failed, HRESULT=0x%08" PRIx32 "\n%s", operation, static_cast<uint32_t>(result),
	     removed ? DeviceRemovedReport().c_str() : "");
}

static const char* BreadcrumbName(D3D12_AUTO_BREADCRUMB_OP op) {
	switch (op) {
		case D3D12_AUTO_BREADCRUMB_OP_SETMARKER: return "SetMarker";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT: return "BeginEvent";
		case D3D12_AUTO_BREADCRUMB_OP_ENDEVENT: return "EndEvent";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED: return "DrawInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED: return "DrawIndexedInstanced";
		case D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT: return "ExecuteIndirect";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCH: return "Dispatch";
		case D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION: return "CopyBufferRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION: return "CopyTextureRegion";
		case D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE: return "CopyResource";
		case D3D12_AUTO_BREADCRUMB_OP_RESOLVESUBRESOURCE: return "ResolveSubresource";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW: return "ClearRenderTargetView";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARUNORDEREDACCESSVIEW: return "ClearUnorderedAccessView";
		case D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW: return "ClearDepthStencilView";
		case D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER: return "ResourceBarrier";
		case D3D12_AUTO_BREADCRUMB_OP_PRESENT: return "Present";
		case D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA: return "ResolveQueryData";
		case D3D12_AUTO_BREADCRUMB_OP_BEGINSUBMISSION: return "BeginSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_ENDSUBMISSION: return "EndSubmission";
		case D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE: return "WriteBufferImmediate";
		case D3D12_AUTO_BREADCRUMB_OP_DISPATCHMESH: return "DispatchMesh";
		case D3D12_AUTO_BREADCRUMB_OP_BARRIER: return "Barrier";
		default: return nullptr;
	}
}

static std::string AllocationList(const D3D12_DRED_ALLOCATION_NODE* node) {
	std::string text;
	for (int count = 0; node != nullptr && count < 16; node = node->pNext, count++) {
		text += fmt::format("    {} (type {})\n",
		                    node->ObjectNameA != nullptr ? node->ObjectNameA : "unnamed",
		                    static_cast<int>(node->AllocationType));
	}
	return text.empty() ? "    none\n" : text;
}

std::string UnfinishedWorkReport() {
	std::string report;
	if (g_device != nullptr) {
		// S_OK while the device works; a GPU hang shows here before anything fails.
		report += fmt::format("  device removed reason: HRESULT=0x{:08x}\n",
		                      static_cast<uint32_t>(g_device->GetDeviceRemovedReason()));
	}
	// The pipeline the GPU was stuck in, from the GPU trace; its shaders are saved.
	if (!GetGpuTrace().Enabled()) {
		report += "GPU crash diagnostics are off: turn them on in the settings (Developer) to name the draw\n";
	}
	const auto unfinished = GetGpuTrace().Unfinished(4);
	for (size_t i = 0; i < unfinished.size(); i++) {
		const auto&       pipeline = *unfinished[i];
		const std::string name(pipeline.name.begin(), pipeline.name.end());
		if (i == 0) {
			std::vector<std::span<const uint8_t>>  dxil;
			std::vector<std::span<const uint32_t>> spirv;
			for (const auto* shader: pipeline.dxil) {
				dxil.emplace_back(shader->bytecode);
			}
			for (const auto& program: pipeline.spirv) {
				spirv.emplace_back(*program);
			}
			const auto file = "pipeline_" + name.substr(9, name.find(':') - 9);
			report += fmt::format("GPU stopped in {}: shaders saved to {}\\{}.*\n", name,
			                      SaveShaderDump(file, dxil, spirv), file);
		} else {
			report += fmt::format("  also started, not finished: {}\n", name);
		}
	}

	return report;
}

std::string DeviceRemovedReport() {
	if (g_device == nullptr) {
		return {};
	}
	std::string report = fmt::format("Device removed reason: HRESULT=0x{:08x}\n",
	                                 static_cast<uint32_t>(g_device->GetDeviceRemovedReason()));
	ComPtr<ID3D12DeviceRemovedExtendedData> dred;
	if (FAILED(g_device->QueryInterface(IID_PPV_ARGS(&dred)))) {
		return report + "DRED: unavailable\n";
	}

	// What the system thinks happened: the GPU hung, or it faulted on an address.
	{
		ComPtr<ID3D12DeviceRemovedExtendedData2> dred2;
		if (SUCCEEDED(dred->QueryInterface(IID_PPV_ARGS(&dred2)))) {
			const auto  state = dred2->GetDeviceState();
			const char* name  = state == D3D12_DRED_DEVICE_STATE_HUNG        ? "hung (no progress)"
			                    : state == D3D12_DRED_DEVICE_STATE_FAULT     ? "fault"
			                    : state == D3D12_DRED_DEVICE_STATE_PAGEFAULT ? "page fault"
			                                                                 : "unknown";
			report += fmt::format("DRED device state: {} ({})\n", name, static_cast<int>(state));
		} else {
			report += "DRED device state: interface 2 unavailable\n";
		}
	}

	// The command lists the GPU started but didn't finish, with the operations around the last
	// one it completed.
	D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs {};
	const HRESULT                      breadcrumbs_result = dred->GetAutoBreadcrumbsOutput(&breadcrumbs);
	if (FAILED(breadcrumbs_result)) {
		report += fmt::format("DRED breadcrumbs: not available (0x{:08x})\n", static_cast<uint32_t>(breadcrumbs_result));
	}
	if (SUCCEEDED(breadcrumbs_result)) {
		int recorded = 0;
		for (const auto* node = breadcrumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext) {
			recorded++;
		}
		report += fmt::format("DRED breadcrumbs: {} command lists recorded\n", recorded);
		int lists = 0;
		for (const auto* node = breadcrumbs.pHeadAutoBreadcrumbNode; node != nullptr && lists < 8;
		     node = node->pNext) {
			const uint32_t completed = node->pLastBreadcrumbValue != nullptr
			                               ? *node->pLastBreadcrumbValue
			                               : 0;
			if (node->pCommandHistory == nullptr || completed >= node->BreadcrumbCount) {
				continue;
			}
			lists++;
			report += fmt::format("Unfinished command list ({} of {} operations completed):\n",
			                      completed, node->BreadcrumbCount);
			const uint32_t first = completed > 4 ? completed - 4 : 0;
			const uint32_t last  = std::min(node->BreadcrumbCount, completed + 4);
			for (uint32_t index = first; index < last; index++) {
				const auto  op = node->pCommandHistory[index];
				const char* op_name = BreadcrumbName(op);
				report += fmt::format("  {}{:5} {}\n", index == completed ? "> " : "  ", index,
				                      op_name != nullptr ? op_name
				                                     : fmt::format("op {}", static_cast<int>(op)));
			}
		}
		if (lists == 0) {
			report += "DRED: no unfinished command lists\n";
		}
	}

	report += UnfinishedWorkReport();

	D3D12_DRED_PAGE_FAULT_OUTPUT page_fault {};
	const HRESULT                page_fault_result = dred->GetPageFaultAllocationOutput(&page_fault);
	report += fmt::format("DRED page fault output: 0x{:08x}, address 0x{:016x}\n", static_cast<uint32_t>(page_fault_result),
	                      SUCCEEDED(page_fault_result) ? static_cast<uint64_t>(page_fault.PageFaultVA) : 0ull);
	if (SUCCEEDED(page_fault_result) && page_fault.PageFaultVA != 0) {
		report += fmt::format("Page fault at GPU address 0x{:016x}\n  live resources there:\n{}"
		                      "  recently freed resources there:\n{}",
		                      page_fault.PageFaultVA,
		                      AllocationList(page_fault.pHeadExistingAllocationNode),
		                      AllocationList(page_fault.pHeadRecentFreedAllocationNode));
	}
	return report;
}

} // namespace D3D12

// Forwards debug-layer warnings and errors to the emulator log; the layer otherwise only writes
// them to the debugger output.
static void CALLBACK DebugMessage(D3D12_MESSAGE_CATEGORY /*category*/, D3D12_MESSAGE_SEVERITY severity,
                                  D3D12_MESSAGE_ID id, LPCSTR description, void* /*context*/) {
	// Clears of resources created without an optimized clear value are only slower.
	if (severity > D3D12_MESSAGE_SEVERITY_WARNING ||
	    id == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE ||
	    id == D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE) {
		return;
	}
	const char* kind = severity == D3D12_MESSAGE_SEVERITY_WARNING ? "warning" : "error";
	Log::WriteToConsoleAndLog(
	    fmt::format("D3D12 debug layer {} {}: {}\n", kind, static_cast<int>(id), description));
}

static std::string Utf8(const wchar_t* text) {
	const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) {
		return {};
	}
	std::string result(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
	return result;
}

// What the device supports of what the backend uses: devices differ most here (the Xbox's UWP
// games get feature level 11.0, for example).
static void LogCapabilities(ID3D12Device* device) {
	static constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1,
	                                               D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1,
	                                               D3D_FEATURE_LEVEL_12_2};
	D3D12_FEATURE_DATA_FEATURE_LEVELS feature_levels {std::size(levels), levels};
	(void)device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &feature_levels,
	                                  sizeof(feature_levels));
	D3D12_FEATURE_DATA_SHADER_MODEL model {D3D_SHADER_MODEL_6_8};
	while (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
	       model.HighestShaderModel > D3D_SHADER_MODEL_5_1) {
		model.HighestShaderModel = static_cast<D3D_SHADER_MODEL>(model.HighestShaderModel - 1);
	}
	D3D12_FEATURE_DATA_D3D12_OPTIONS  options {};
	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 {};
	D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3 {};
	D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4 {};
	D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 {};
	(void)device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
	(void)device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1));
	(void)device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options3, sizeof(options3));
	(void)device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &options4, sizeof(options4));
	(void)device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7));
	Log::WriteToConsoleAndLog(fmt::format(
	    "D3D12 features: level {:x}.{:x}, shader model {}.{}, binding tier {}, tiled resources tier "
	    "{}, typed UAV loads {}, wave ops {} ({}-{} lanes), 16-bit ops {}, barycentrics {}, mesh shaders {}\n",
	    static_cast<unsigned>(feature_levels.MaxSupportedFeatureLevel) >> 12u,
	    (static_cast<unsigned>(feature_levels.MaxSupportedFeatureLevel) >> 8u) & 0xfu,
	    static_cast<unsigned>(model.HighestShaderModel) >> 4u,
	    static_cast<unsigned>(model.HighestShaderModel) & 0xfu,
	    static_cast<int>(options.ResourceBindingTier), static_cast<int>(options.TiledResourcesTier),
	    options.TypedUAVLoadAdditionalFormats ? "yes" : "no", options1.WaveOps ? "yes" : "no",
	    options1.WaveLaneCountMin, options1.WaveLaneCountMax,
	    options4.Native16BitShaderOpsSupported ? "yes" : "no",
	    options3.BarycentricsSupported ? "yes" : "no",
	    options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED ? "yes" : "no"));
}

void GraphicContext::Create(bool enable_debug_layer) {
	KYTY_PROFILER_FUNCTION(); // (the device and its allocator: upstream's CreateAllocator zone)
	using D3D12::Check;
	EXIT_IF(device != nullptr);

	debug_layer = enable_debug_layer;
	if (debug_layer) {
		D3D12::ComPtr<ID3D12Debug> debug;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
			debug->EnableDebugLayer();
		} else {
			LOGF("D3D12 debug layer requested but unavailable\n");
			debug_layer = false;
		}
	}

	Check(CreateDXGIFactory2(debug_layer ? DXGI_CREATE_FACTORY_DEBUG : 0, IID_PPV_ARGS(&factory)),
	      "CreateDXGIFactory2");

	// DRED records the GPU's progress and page faults, so a device removal can be explained
	// (D3D12::DeviceRemovedReport). It has to be set up before the device is created. It costs time
	// on every command, so only with gpu_crash_diagnostics.
	if (Config::GpuCrashDiagnostics()) {
		D3D12::ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
		if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred)))) {
			dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
			dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
		} else {
			LOGF("D3D12: DRED unavailable; device removals won't be explained\n");
		}
	}

	D3D12::ComPtr<IDXGIFactory6> factory6;
	Check(factory->QueryInterface(IID_PPV_ARGS(&factory6)), "query IDXGIFactory6");
	D3D12::ComPtr<IDXGIAdapter1> adapter;
	for (UINT index = 0; factory6->EnumAdapterByGpuPreference(
	                         index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
	                         IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf())) != DXGI_ERROR_NOT_FOUND;
	     index++) {
		DXGI_ADAPTER_DESC1 desc {};
		adapter->GetDesc1(&desc);
		if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
			continue;
		}
		// The lowest level D3D12 has: what the backend needs are features (shader model,
		// binding tier, ...), which the device reports whatever its level. UWP games on the Xbox
		// get feature level 11.0 (with Series X|S hardware behind it).
		if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
		                                IID_PPV_ARGS(&device)))) {
			device_name = Utf8(desc.Description);
			vendor_id   = desc.VendorId;
			// Budget queries are optional; without IDXGIAdapter3 the caches use fixed limits.
			(void)adapter->QueryInterface(IID_PPV_ARGS(&this->adapter));
			break;
		}
	}
	if (device == nullptr) {
		EXIT("D3D12: no hardware adapter with D3D12\n");
	}
	D3D12::g_device = device;
	// The system video player decodes on this device (D3D12 video).
	if (Config::VideoHardwareDecode()) {
		Libs::VideoHardware::UseDevice(device);
	}
	if (Config::GpuCrashDiagnostics() || Config::GpuHangExitSeconds() != 0) {
		D3D12::GetGpuTrace().Create(device);
	}
	if (Config::GpuHangExitSeconds() != 0) {
		D3D12::GetGpuTrace().StartWatchdog(device, Config::GpuHangExitSeconds());
	}

	D3D12MA::ALLOCATOR_DESC allocator_desc {};
	// Guest data overwrites new memory before use, as with VMA in the Vulkan build.
	allocator_desc.Flags    = D3D12MA::ALLOCATOR_FLAG_DEFAULT_POOLS_NOT_ZEROED;
	// One live small allocation keeps its block: with the default of 64 MB that was 100-400 MB of GPU memory that nothing used
	if (Config::GpuMemorySavings()) {
		allocator_desc.PreferredBlockSize = 16ull * 1024 * 1024;
	}
	allocator_desc.pDevice  = device;
	allocator_desc.pAdapter = adapter.Get();
	Check(D3D12MA::CreateAllocator(&allocator_desc, &allocator), "create memory allocator");
	for (const auto& [type, pool]: {std::pair {D3D12_HEAP_TYPE_UPLOAD, &upload_pool},
	                                std::pair {D3D12_HEAP_TYPE_READBACK, &readback_pool}}) {
		D3D12MA::POOL_DESC pool_desc {};
		pool_desc.HeapProperties = device->GetCustomHeapProperties(0, type);
		pool_desc.HeapFlags      = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
		Check(allocator->CreatePool(&pool_desc, pool), "create memory pool");
	}

	D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 {};
	mesh_shaders = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7,
	                                                     sizeof(options7))) &&
	               options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
	D3D12_FEATURE_DATA_D3D12_OPTIONS options {};
	sampler_filter_minmax_enabled = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) &&
	                                options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2;
	D3D12_FEATURE_DATA_FORMAT_SUPPORT b4g4r4a4 {DXGI_FORMAT_B4G4R4A4_UNORM};
	r4g4b4a4_render_targets = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &b4g4r4a4, sizeof(b4g4r4a4))) &&
	                          (b4g4r4a4.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0;

	D3D12_COMMAND_QUEUE_DESC queue_desc {};
	queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");

	if (debug_layer) {
		D3D12::ComPtr<ID3D12InfoQueue1> info_queue;
		DWORD                           cookie = 0;
		if (FAILED(device->QueryInterface(IID_PPV_ARGS(&info_queue))) ||
		    FAILED(info_queue->RegisterMessageCallback(DebugMessage, D3D12_MESSAGE_CALLBACK_FLAG_NONE,
		                                               nullptr, &cookie))) {
			LOGF("D3D12 debug layer messages are only visible in a debugger\n");
		}
	}

	Log::WriteToConsoleAndLog(fmt::format("D3D12 device: {} (vendor 0x{:04x}, debug layer {})\n", device_name, vendor_id,
	                                      debug_layer ? "on" : "off"));
	LogCapabilities(device);
	D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3 {};
	bool barycentrics = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options3,
	                                                         sizeof(options3))) &&
	                    options3.BarycentricsSupported != FALSE;
	if (Config::XboxGpuLimitsEnabled()) {
		// (The DXIL compiler applies the rest: shader model 6.4, 16-bit ops as 32-bit.)
		mesh_shaders = false;
		barycentrics = false;
		Log::WriteToConsoleAndLog("D3D12: the Xbox's limits apply (no barycentrics, no mesh shaders)\n");
	}
	if (Config::MeshComputeForced() && mesh_shaders) {
		mesh_shaders = false;
		Log::WriteToConsoleAndLog("D3D12: merged geometry programs run as compute shaders (forced)\n");
	}
	// The BDA page table has two levels here (d3d12/bdaPageTable.h).
	ShaderRecompiler::SetHostShaderFeatures({.barycentrics = barycentrics, .bda_two_level = true});

	// (Needs the queue: the check copies a small BC array and reads it with a compute shader. The Xbox's limits force the CPU route.)
	const bool copies_work  = D3D12::BlockArrayCopiesWork(*this);
	cpu_written_block_arrays = !copies_work || Config::XboxGpuLimitsEnabled();
	if (cpu_written_block_arrays) {
		D3D12MA::POOL_DESC pool_desc {};
		pool_desc.HeapProperties = {D3D12_HEAP_TYPE_CUSTOM, D3D12_CPU_PAGE_PROPERTY_WRITE_BACK, D3D12_MEMORY_POOL_L0, 0, 0};
		pool_desc.HeapFlags      = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
		Check(allocator->CreatePool(&pool_desc, &cpu_texture_pool), "create CPU texture pool");
		Log::WriteToConsoleAndLog(fmt::format("D3D12: BC texture arrays are written by the CPU ({})\n",
		                                      copies_work ? "the Xbox's limits apply" : "this device's copies place their small layers wrongly"));
	}
	// (The Xbox's limits: its device makes a clear behind a zero predicate, so the texture cache reads the color metadata back.)
	predicated_clears = !Config::XboxGpuLimitsEnabled() && D3D12::PredicatedClearsWork(*this);
	if (Config::XboxGpuLimitsEnabled()) {
		Log::WriteToConsoleAndLog("D3D12: color clears are selected by the CPU (the Xbox's limits apply)\n");
	}
}

void GraphicContext::Destroy() {
	D3D12::GetGpuTrace().StopWatchdog();
	for (auto** pool: {&upload_pool, &readback_pool, &cpu_texture_pool}) {
		if (*pool != nullptr) {
			(*pool)->Release();
			*pool = nullptr;
		}
	}
	if (allocator != nullptr) {
		allocator->Release();
		allocator = nullptr;
	}
	if (queue != nullptr) {
		queue->Release();
		queue = nullptr;
	}
	if (device != nullptr) {
		D3D12::g_device = nullptr;
		D3D12::GetGpuTrace().Destroy();
		device->Release();
		device = nullptr;
	}
	if (adapter != nullptr) {
		adapter->Release();
		adapter = nullptr;
	}
	if (factory != nullptr) {
		factory->Release();
		factory = nullptr;
	}
}

static DXGI_QUERY_VIDEO_MEMORY_INFO LocalMemory(IDXGIAdapter3* adapter) {
	DXGI_QUERY_VIDEO_MEMORY_INFO info {};
	if (adapter != nullptr) {
		(void)adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
	}
	return info;
}

bool GraphicContext::SupportsDepthTargetFormat(vk::Format format, uint32_t samples) const {
	const auto info = D3D12::GetFormatInfo(format);
	if (!info.IsDepth()) {
		return false;
	}
	D3D12_FEATURE_DATA_FORMAT_SUPPORT support {info.depth_view};
	if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support,
	                                       sizeof(support))) ||
	    (support.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) == 0) {
		return false;
	}
	if (samples <= 1) {
		return true;
	}
	D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels {info.depth_view, samples};
	return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
	                                             sizeof(levels))) &&
	       levels.NumQualityLevels > 0;
}

void GraphicContext::LogMemoryBudget() const {
	const auto info = LocalMemory(adapter);
	LOGF("D3D12 local memory: usage=%" PRIu64 ", budget=%" PRIu64 "\n", info.CurrentUsage,
	     info.Budget);
}

bool GraphicContext::MakeRoomForResource(uint64_t size) const {
	// (and a margin: the allocator takes whole blocks of its heaps)
	constexpr uint64_t kMargin = uint64_t {64} << 20u;
	const auto         freed   = LibKernel::Memory::MakeRoomForHost(size + kMargin);
	static std::atomic<uint32_t> logged {0};
	if (logged.fetch_add(1, std::memory_order_relaxed) < 16) {
		Log::WriteToConsoleAndLog(fmt::format("D3D12: no memory for a {} MB resource: {} MB of guest memory went to the swap file\n", size >> 20u,
		                                      freed >> 20u));
	}
	return freed != 0;
}

void GraphicContext::LogAllocatorMemory() const {
	static std::atomic<int64_t> last_log {0};
	const auto                  now = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
	                                  .count();
	auto expected = last_log.load();
	if (now - expected < 10 || !last_log.compare_exchange_strong(expected, now) || allocator == nullptr) {
		return;
	}
	D3D12MA::TotalStatistics stats {};
	allocator->CalculateStatistics(&stats);
	const auto heap = [&](size_t type) {
		const auto& s = stats.HeapType[type];
		return fmt::format("{} MB in {} heaps, {} MB used by {} allocations (largest {} MB)",
		                   s.Stats.BlockBytes >> 20u, s.Stats.BlockCount,
		                   s.Stats.AllocationBytes >> 20u, s.Stats.AllocationCount,
		                   s.Stats.AllocationCount != 0 ? s.AllocationSizeMax >> 20u : 0);
	};
	const auto info = LocalMemory(adapter);
	// What a person reads, when the usage moved by 50 MB or more since it was last written.
	static std::atomic<uint64_t> last_written {0};
	const uint64_t               written = last_written.load();
	if ((info.CurrentUsage > written ? info.CurrentUsage - written : written - info.CurrentUsage) >= (uint64_t {50} << 20u)) {
		last_written.store(info.CurrentUsage);
		const auto& images = stats.HeapType[0].Stats;
		Log::WriteToConsoleAndLog(fmt::format("GPU: {} MB of {} MB; {} MB in {} textures and buffers\n", info.CurrentUsage >> 20u, info.Budget >> 20u,
		                                      images.AllocationBytes >> 20u, images.AllocationCount));
	}
	// Everything, with the developer setting's memory report.
	if (Config::GpuMemoryLog()) {
		Log::WriteToConsoleAndLog(fmt::format(
		    "GPU memory: usage {} MB, budget {} MB; default {}; upload {}; readback {}; custom {}\n",
		    info.CurrentUsage >> 20u, info.Budget >> 20u, heap(0), heap(1), heap(2), heap(3)));
	}
}

uint64_t GraphicContext::GetDeviceMemoryUsage() const {
	LogAllocatorMemory();
	return LocalMemory(adapter).CurrentUsage;
}

uint64_t GraphicContext::GetLocalMemoryUsage() const {
	return LocalMemory(adapter).CurrentUsage;
}

uint64_t GraphicContext::GetTotalMemoryBudget() const {
	// Leave headroom for the rest of the system, like the Vulkan backend.
	const auto budget = LocalMemory(adapter).Budget;
	return budget - std::min<uint64_t>(budget / 8, 1024ull * 1024 * 1024);
}

} // namespace Libs::Graphics
