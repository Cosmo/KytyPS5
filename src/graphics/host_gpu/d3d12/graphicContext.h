#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_GRAPHICCONTEXT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_GRAPHICCONTEXT_H_

#include "common/common.h"
#include "common/threads.h"

#include <cstdint>
#include <string>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct IDXGIFactory4;

namespace Libs::Graphics {

struct GraphicContext {
	GraphicContext() = default;
	KYTY_CLASS_NO_COPY(GraphicContext);

	void Create(bool debug_layer);
	void Destroy();

	[[nodiscard]] const char* DeviceName() const { return device_name.c_str(); }

	// A resource of about `size` bytes that `create` (returning its HRESULT) could not create for lack of memory: the app's limit, which lazy
	// guest memory shares on the Xbox. Some of the guest's memory leaves for the pager's store (LibKernel::Memory::MakeRoomForHost) and it is
	// tried again, until it is created or nothing more can leave.
	template <typename Create>
	[[nodiscard]] auto CreateMakingRoom(uint64_t size, Create&& create) const {
		auto result = create();
		for (int attempt = 0; result == static_cast<decltype(result)>(0x8007000EL) && attempt < 16 && MakeRoomForResource(size); ++attempt) {
			result = create();
		}
		return result;
	}
	// (CreateMakingRoom) Whether some of the guest's memory could leave to make room for `size` bytes.
	[[nodiscard]] bool     MakeRoomForResource(uint64_t size) const;
	IDXGIFactory4*      factory = nullptr;
	ID3D12Device*       device  = nullptr;
	ID3D12CommandQueue* queue   = nullptr;

	uint32_t screen_width  = 0;
	uint32_t screen_height = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_GRAPHICCONTEXT_H_
