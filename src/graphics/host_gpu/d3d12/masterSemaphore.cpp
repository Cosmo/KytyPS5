#include "graphics/host_gpu/d3d12/masterSemaphore.h"

#include "common/assert.h"
#include "common/profiler.h"
#include "graphics/host_gpu/d3d12/d3d12Common.h"
#include "graphics/host_gpu/d3d12/graphicContext.h"

namespace Libs::Graphics {

MasterSemaphore::MasterSemaphore(GraphicContext& graphics) {
}

MasterSemaphore::~MasterSemaphore() {
	if (m_fence != nullptr) {
		m_fence->Release();
	}
}

void MasterSemaphore::Refresh() {
	const auto counter = m_fence->GetCompletedValue();
	if (counter == UINT64_MAX) {
	}
	auto known = m_gpu_tick.load(std::memory_order_acquire);
	}
}

void MasterSemaphore::Wait(uint64_t tick) {
	if (IsFree(tick)) {
		return;
	}
	Refresh();
	if (IsFree(tick)) {
		return;
	}
	}
	Refresh();
	EXIT_IF(!IsFree(tick));
}

} // namespace Libs::Graphics
