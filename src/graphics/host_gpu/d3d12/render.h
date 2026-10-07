#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_RENDER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_RENDER_H_

#include "common/common.h"
#include "graphics/host_gpu/renderArgs.h"

#include <cstdint>

struct ID3D12GraphicsCommandList;

namespace Libs::Graphics {

namespace Pssr {
struct Request;
} // namespace Pssr

namespace HW {
class Context;
class UserConfig;
class Shader;
} // namespace HW

struct GraphicContext;
class RenderContext;
class CommandScheduler;

class CommandBuffer {
public:
	~CommandBuffer() = default;
	KYTY_CLASS_NO_COPY(CommandBuffer);

	[[nodiscard]] bool IsInvalid() const noexcept { return m_list == nullptr; }

	void EndRendering() const {}
	// Makes all prior writes visible to all later reads and writes.
	void GlobalMemoryBarrier() const;

	[[nodiscard]] ID3D12GraphicsCommandList* Handle() const;

private:
	explicit CommandBuffer(CommandScheduler& scheduler);
	void Bind(HW::Context& registers, HW::UserConfig& user_config, HW::Shader& shaders) noexcept {
		m_registers   = &registers;
		m_user_config = &user_config;
		m_shaders     = &shaders;
	}

	RenderContext&             m_context;
	GraphicContext&            m_graphics;
	ID3D12GraphicsCommandList* m_list                  = nullptr;
	bool                       m_contains_encoded_draw = false;
	HW::Context*               m_registers             = nullptr;
	HW::UserConfig*            m_user_config           = nullptr;
	HW::Shader*                m_shaders               = nullptr;

	friend class CommandScheduler;
};

class RenderExecutor {
public:
	explicit RenderExecutor(RenderContext& context): m_context(context) {}
	KYTY_CLASS_NO_COPY(RenderExecutor);


	struct Statistics {
		uint64_t draws      = 0;
		uint64_t dispatches = 0;
	};
	[[nodiscard]] const Statistics& GetStatistics() const noexcept { return m_statistics; }

private:


	friend class CommandProcessor;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_RENDER_H_
