#include "graphics/host_gpu/d3d12/graphicContext.h"

#include "common/assert.h"
#include "common/logging/log.h"
#include "graphics/host_gpu/d3d12/d3d12Common.h"
#include "kernel/memory.h"

#include <cinttypes>

namespace Libs::Graphics {

namespace D3D12 {

void Check(HRESULT result, const char* operation) {
	if (SUCCEEDED(result)) {
		return;
	}
}

} // namespace D3D12

static std::string Utf8(const wchar_t* text) {
	const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) {
		return {};
	}
	std::string result(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
	return result;
}

void GraphicContext::Create(bool enable_debug_layer) {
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


		DXGI_ADAPTER_DESC1 desc {};
		if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
			continue;
		}
		}
	}
	}

	D3D12_COMMAND_QUEUE_DESC queue_desc {};
	queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");

}

void GraphicContext::Destroy() {
	if (queue != nullptr) {
		queue->Release();
		queue = nullptr;
	}
	if (device != nullptr) {
		device->Release();
		device = nullptr;
	}
	if (factory != nullptr) {
		factory->Release();
		factory = nullptr;
	}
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

} // namespace Libs::Graphics
