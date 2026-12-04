// D3D12 command recording for draws prepared by the shared renderer code (renderer/renderDraw.cpp).

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "gpu_tiler_shaders/gpu_tiler_draw_records_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_fan_records_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_mesh_emulation_records_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_mesh_records_spv.h"
#include "gpu_blit_shaders/gpu_tess_scan_spv.h"
#include "gpu_blit_shaders/gpu_tess_tessellate_spv.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/host_gpu/frameResolution.h"
#include "graphics/host_gpu/d3d12/drawLog.h"
#include "graphics/host_gpu/d3d12/gpuTrace.h"
#include "graphics/host_gpu/frameDump.h"
#include "graphics/host_gpu/d3d12/renderContext.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/renderDraw.h"
#include "graphics/host_gpu/shaderWatch.h"
#include "graphics/host_gpu/workCounters.h"
#include "graphics/shader/recompiler/HostShaderFeatures.h"
#include "graphics/shader/recompiler/ir/MeshEmulation.h"
#include "graphics/shader/recompiler/ir/TessEmulation.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace Libs::Graphics {

namespace IR = ShaderRecompiler::IR;

namespace {

// The largest render target, which bounds rasterization without attachments.
constexpr uint32_t MaxTargetExtent = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;

void WarnOnce(std::atomic_bool& warned, const char* message) {
	if (!warned.exchange(true, std::memory_order_relaxed)) {
		LOGF("D3D12: %s\n", message);
		std::printf("Warning: D3D12: %s\n", message);
	}
}

D3D_PRIMITIVE_TOPOLOGY PrimitiveTopology(vk::PrimitiveTopology topology) {
	switch (topology) {
		case vk::PrimitiveTopology::ePointList: return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
		case vk::PrimitiveTopology::eLineList: return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
		case vk::PrimitiveTopology::eLineStrip: return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
		case vk::PrimitiveTopology::eTriangleList: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		case vk::PrimitiveTopology::eTriangleStrip: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
		// Rect lists: a geometry shader expands each triangle.
		case vk::PrimitiveTopology::ePatchList: return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
		default: EXIT("D3D12: unsupported topology %d\n", static_cast<int>(topology));
	}
	return D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
}

bool IsTriangleTopology(vk::PrimitiveTopology topology) {
	return topology == vk::PrimitiveTopology::eTriangleList ||
	       topology == vk::PrimitiveTopology::eTriangleStrip ||
	       topology == vk::PrimitiveTopology::eTriangleFan;
}

// D3D12 has no triangle fans: each fan of `vertices` (split at `restart_index` when `restart`,
// and after every `fan_length` vertices when nonzero) becomes a triangle list. Fan triangle i is
// written as (v[i+1], v[i+2], v[0]): Vulkan's first-vertex convention makes v[i+1] the
// provoking vertex of fan triangles, and the rotation keeps the winding.
std::vector<uint32_t> TriangulateFans(std::span<const uint32_t> vertices, bool restart,
                                      uint32_t restart_index, uint32_t fan_length) {
	std::vector<uint32_t> list;
	size_t                start = 0;
	for (size_t i = 0; i <= vertices.size(); i++) {
		const bool cut = i < vertices.size() && restart && vertices[i] == restart_index;
		if (i < vertices.size() && !cut && (fan_length == 0 || i - start < fan_length)) {
			continue;
		}
		for (size_t v = start + 1; v + 1 < i; v++) {
			list.insert(list.end(), {vertices[v], vertices[v + 1], vertices[start]});
		}
		start = cut ? i + 1 : i;
	}
	return list;
}

// The vertices a fan draw references: the guest indices, or consecutive numbers.
std::vector<uint32_t> FanVertices(RenderContext& context, const DrawCallInfo& draw,
                                  const DrawIndexBufferSource& index_source) {
	std::vector<uint32_t> vertices(draw.index_count);
	if (!draw.indexed) {
		for (uint32_t i = 0; i < draw.index_count; i++) {
			vertices[i] = i;
		}
		return vertices;
	}
	const auto* data = static_cast<const uint8_t*>(index_source.host_data);
	uint32_t    size = index_source.guest_element_size == 4 ? 4 : 2;
	if (data == nullptr) {
		auto& cache = context.GetBufferCache();
		if (cache.IsRegionGpuModified(index_source.address, index_source.size)) {
			cache.ReadMemory(index_source.address, index_source.size);
		}
		data = reinterpret_cast<const uint8_t*>(index_source.address);
		size = index_source.guest_element_size;
	}
	for (uint32_t i = 0; i < draw.index_count; i++) {
		uint32_t index = 0;
		std::memcpy(&index, data + static_cast<size_t>(i) * size, size);
		vertices[i] = index;
	}
	return vertices;
}

// Whether the pixel stage samples subresources of the depth target it renders to.
bool SamplesDepthTarget(const RenderDepthInfo&                 depth,
                        const std::optional<PreparedBindings>& pixel) {
	if (!depth.image_id || !pixel) {
		return false;
	}
	const auto& target = depth.desc.view_info;
	return std::ranges::any_of(pixel->images, [&](const TextureBinding& binding) {
		const auto& sampled = binding.desc.view_info;
		return binding.image_id == depth.image_id &&
		       binding.desc.type == TextureCache::BindingType::Texture &&
		       ImageRangeOverlaps(sampled.base_level, sampled.level_count, target.base_level,
		                          target.level_count) &&
		       ImageRangeOverlaps(sampled.base_layer, sampled.layer_count, target.base_layer,
		                          target.layer_count);
	});
}

// The workgroups of a mesh draw, one per `primitives_per_group` guest primitives, per instance;
// 0 when nothing is drawn.
uint32_t MeshGroupCount(CommandBuffer& buffer, const DrawCallInfo& draw,
                        const ShaderVertexInputInfo& info, bool primitive_restart_enable) {
	// D3D12 limits a mesh dispatch to 65535 groups per dimension and 2^22 in total.
	constexpr uint64_t MaxGroupsPerGrid = uint64_t {1} << 22u;
	const auto&        mesh             = info.mesh;
	if (primitive_restart_enable) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "primitive restart is not implemented for mesh shaders");
	}
	if (mesh.primitives_per_group == 0) {
		static std::atomic_bool unsupported = false;
		WarnOnce(unsupported, "a mesh draw of this primitive type is not supported; it is skipped");
		CountSkippedDraw("mesh primitive type");
		return 0;
	}
	const auto primitives = mesh.InputPrimitiveCount(draw.index_count);
	if (primitives == 0 || draw.instance_count == 0) {
		return 0;
	}
	const auto groups = (primitives - 1u) / mesh.primitives_per_group + 1u;
	// (The compute emulation draws in chunks, so the limits of one dispatch do not apply to it.)
	if (!mesh.compute_emulation &&
	    (groups > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
	     draw.instance_count > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION ||
	     uint64_t {groups} * draw.instance_count > MaxGroupsPerGrid)) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "mesh draws beyond the host dispatch limits are skipped");
		CountSkippedDraw("mesh draw size");
		return 0;
	}
	return groups;
}

// Guest viewports and scissors, and the Y flips of the runtime data. D3D12 viewports have
// positive heights, so a guest viewport that maps clip-space +Y down flips Y in the last vertex
// stage instead.
// Viewport slot `i`'s depth range as the guest maps clip space's near and far ends (not clamped to 0 to 1).
std::pair<float, float> GuestDepthRange(const HW::Context& ctx, uint32_t i) {
	const auto& guest = ctx.GetScreenViewport().viewports[i];
	return {guest.zoffset - (ctx.GetClipControl().dx_clip_space ? 0.0f : guest.zscale), guest.zscale + guest.zoffset};
}

// Whether a draw's depth range leaves 0 to 1, which D3D12 viewports cannot hold (upstream's Vulkan renderer enables
// VK_EXT_depth_range_unrestricted): its pipeline then applies the range in a geometry shader and clamps depth instead of clipping
// it (PipelineCache::GetGraphicsPipeline), as Xenia's D3D12 renderer does where the guest does not clip. Triangles and rect lists
// only (the shader's input); with a viewport index, only when all the viewports have the range. Others are clamped (SetViewports).
bool DepthRangeInShader(const HW::Context& ctx, const ShaderVertexInputInfo& vs_input_info, vk::PrimitiveTopology topology) {
	if (!IsTriangleTopology(topology) && topology != vk::PrimitiveTopology::ePatchList) {
		return false;
	}
	const auto outside = [](std::pair<float, float> range) {
		return range.first < 0.0f || range.first > 1.0f || range.second < 0.0f || range.second > 1.0f;
	};
	const auto  first   = GuestDepthRange(ctx, 0);
	const auto& outputs = vs_input_info.stage.module->info.info.outputs;
	if (std::ranges::none_of(outputs, [](const auto& output) { return output.kind == IR::StageOutputKind::ViewportIndex; })) {
		return outside(first);
	}
	const auto& viewports = ctx.GetScreenViewport().viewports;
	for (uint32_t i = 0; i < std::size(viewports); i++) {
		if (viewports[i].xscale != 0.0f && GuestDepthRange(ctx, i) != first) {
			return false;
		}
	}
	return outside(first);
}

// `depth_in_shader`: the pipeline's geometry shader applies the depth range (DepthRangeInShader): the viewports keep 0 to 1, and
// the runtime data has the range's scale and offset.
void SetViewports(const CommandBuffer& buffer, ID3D12GraphicsCommandList* list,
                  const ShaderVertexInputInfo& vs_input_info, uint32_t width, uint32_t height,
                  D3D12::VertexRuntimeData& runtime, bool depth_in_shader) {
	KYTY_PROFILER_FUNCTION();
	const auto& ctx     = buffer.GetRegisters();
	const auto& vp      = ctx.GetScreenViewport();
	const auto& clip    = ctx.GetClipControl();
	const auto& outputs = vs_input_info.stage.module->info.info.outputs;
	const bool  indexed = std::ranges::any_of(outputs, [](const auto& output) {
        return output.kind == IR::StageOutputKind::ViewportIndex;
    });
	constexpr uint32_t Slots = std::size(HW::ScreenViewport {}.viewports);
	std::array<D3D12_VIEWPORT, Slots> viewports {};
	std::array<D3D12_RECT, Slots>     scissors {};
	const uint32_t                    count = indexed ? Slots : 1;
	for (uint32_t i = 0; i < count; i++) {
		const auto& guest = vp.viewports[i];
		auto&       out   = viewports[i];
		float       x = guest.xoffset - guest.xscale, w = guest.xscale * 2.0f;
		float       y_center = guest.yoffset, y_scale = guest.yscale;
		if (clip.clip_disable) {
			x = 0.0f;
			w = static_cast<float>(MaxTargetExtent);
			y_center = y_scale = static_cast<float>(MaxTargetExtent) / 2.0f;
		}
		// One Y flip bit per viewport: the last vertex stage takes the bit of the viewport it writes (the spirv_to_dxil patch).
		const bool flip = y_scale >= 0.0f;
		if (i == 0) {
			runtime.yz_flip_mask = 0;
		}
		runtime.yz_flip_mask |= (flip ? 1u : 0u) << i;
		out.TopLeftX = x;
		out.Width    = w;
		out.TopLeftY = flip ? y_center - y_scale : y_center + y_scale;
		out.Height   = std::abs(y_scale) * 2.0f;
		std::tie(out.MinDepth, out.MaxDepth) = GuestDepthRange(ctx, i);
		if (depth_in_shader) {
			// z * (max - min) + w * min: the range from the host's 0 to 1
			runtime.depth_scale  = out.MaxDepth - out.MinDepth;
			runtime.depth_offset = out.MinDepth;
			out.MinDepth         = 0.0f;
			out.MaxDepth         = 1.0f;
		} else if (out.MinDepth < 0.0f || out.MinDepth > 1.0f || out.MaxDepth < 0.0f ||
		           out.MaxDepth > 1.0f) {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "viewport depth ranges outside [0, 1] are clamped");
			out.MinDepth = std::clamp(out.MinDepth, 0.0f, 1.0f);
			out.MaxDepth = std::clamp(out.MaxDepth, 0.0f, 1.0f);
		}

		const auto scissor =
		    calc_final_scissor(vp, ctx.GetScanModeControl(), vk::Extent2D {width, height}, i);
		scissors[i] = {scissor.left, scissor.top, scissor.right, scissor.bottom};
		if (out.Width == 0.0f) {
			// Keep empty slots at their guest index.
			out.Width   = 1.0f;
			scissors[i] = {};
		}
	}
	runtime.viewport_width  = viewports[0].Width;
	runtime.viewport_height = viewports[0].Height;
	// (Not again while they are the same on this list: CommandBuffer::DrawState.)
	static_assert(Slots <= CommandBuffer::DrawState::MaxViewports);
	auto& state = buffer.GetDrawState();
	if (state.viewport_count != count ||
	    std::memcmp(state.viewports.data(), viewports.data(), count * sizeof(D3D12_VIEWPORT)) != 0 ||
	    std::memcmp(state.scissors.data(), scissors.data(), count * sizeof(D3D12_RECT)) != 0) {
		list->RSSetViewports(count, viewports.data());
		list->RSSetScissorRects(count, scissors.data());
		state.viewport_count = count;
		std::copy_n(viewports.begin(), count, state.viewports.begin());
		std::copy_n(scissors.begin(), count, state.scissors.begin());
	}
}

void SetDynamicState(const CommandBuffer& buffer, ID3D12GraphicsCommandList* list,
                     const RenderDepthInfo& depth, bool depth_bounds, bool alpha_blend_factor) {
	KYTY_PROFILER_FUNCTION();
	const auto&       ctx   = buffer.GetRegisters();
	const auto&       blend = ctx.GetBlendColor();
	float             blend_constants[] {blend.red, blend.green, blend.blue, blend.alpha};
	if (!alpha_blend_factor) {
		// Without blend factors for the constant's alpha on color channels, the pipelines use the constant color there
		// (BlendFactor in pipelineCache.cpp): with the alpha in all four channels that is exact, unless the draw also blends
		// a color channel with the constant color.
		using F             = Prospero::BlendFactor;
		bool constant_alpha = false;
		bool constant_color = false;
		for (uint32_t slot = 0; slot < 8; slot++) {
			const auto& control = ctx.GetBlendControl(slot);
			if (!control.enable) {
				continue;
			}
			for (const auto factor: {control.color_srcblend, control.color_destblend}) {
				const auto f = static_cast<F>(factor);
				constant_alpha |= f == F::kConstantAlpha || f == F::kOneMinusConstantAlpha;
				constant_color |= f == F::kConstantColor || f == F::kOneMinusConstantColor;
			}
		}
		if (constant_alpha && !constant_color) {
			blend_constants[0] = blend_constants[1] = blend_constants[2] = blend.alpha;
		} else if (constant_alpha) {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "a draw blends color channels with both the constant's alpha and its color; the alpha uses the color");
		}
	}
	// (Each not again while it is the same on this list: CommandBuffer::DrawState.)
	auto& state = buffer.GetDrawState();
	if (!state.blend_set || std::memcmp(state.blend.data(), blend_constants, sizeof(blend_constants)) != 0) {
		list->OMSetBlendFactor(blend_constants);
		state.blend_set = true;
		std::copy_n(blend_constants, 4, state.blend.begin());
	}
	if (depth.stencil_test_enable) {
		// (A draw whose faces have different references is drawn once per face: ExecutePreparedDraw.)
		const UINT reference = depth.stencil_front.reference;
		if (!state.stencil_set || state.stencil_ref != reference) {
			list->OMSetStencilRef(reference);
			state.stencil_set = true;
			state.stencil_ref = reference;
		}
	}
	if (depth_bounds) {
		const float min = ctx.GetDepthBoundsMin();
		const float max = ctx.GetDepthBoundsMax();
		if (!state.bounds_set || std::memcmp(&state.bounds_min, &min, sizeof(min)) != 0 ||
		    std::memcmp(&state.bounds_max, &max, sizeof(max)) != 0) {
			buffer.Handle1()->OMSetDepthBounds(min, max);
			state.bounds_set = true;
			state.bounds_min = min;
			state.bounds_max = max;
		}
	}
	if (ctx.GetLineWidth() != 1.0f) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "wide lines are unsupported; drawing 1 pixel wide lines");
	}
}

// Debugging (frame_dump_snapshots): the draw log gets the statistics of the first color target after a draw that writes a large floating-point one.
void LogSnapshot(RenderContext& context, const DrawTargets& targets) {
	if (!Config::FrameDumpSnapshots() || !FrameDump::LogActive() || targets.color_count == 0 || !targets.colors[0].image_id) {
		return;
	}
	const auto& desc = targets.colors[0].desc;
	if (desc.info.extent.width < 1920) {
		return;
	}
	const auto stats = context.GetTextureCache().SnapshotStats(targets.colors[0].image_id);
	if (!stats.empty()) {
		FrameDump::LogEvent(fmt::format("    after that draw, the average of 0x{:x} (every 4th texel): {}", desc.info.data.address, stats));
	}
}

// Debugging (the frame dump's draw log): what a draw is made of, as text. The pipeline's name starts with its number ("pipeline 57: ...").
std::string DescribeDraw(const GraphicContext& graphics, const CommandBuffer& buffer, const DrawCallInfo& draw, const DrawRenderState& state,
                         const DrawTargets& targets, vk::PrimitiveTopology topology,
                         bool primitive_restart_enable, bool mesh, bool emulated_mesh, const PipelineCache::Pipeline& pipeline, const PreparedBindings& vertex_bindings,
                         const PreparedBindings* pixel_bindings) {
	std::string pipeline_name(pipeline.trace.name.begin(), pipeline.trace.name.end());
	pipeline_name.resize(pipeline_name.find(':') != std::string::npos ? pipeline_name.find(':') : pipeline_name.size());
	const auto& vs_program = state.vertex_info[0].stage.module->info;
	std::string text = fmt::format("{} idx={} inst={} guest-prim={} topology={}{}{} pipeline=\"{}\" vs=0x{:016x}", draw.Name(), draw.index_count, draw.instance_count,
	                               static_cast<uint32_t>(buffer.GetUserConfig().GetPrimType()), vk::to_string(topology), primitive_restart_enable ? " restart" : "",
	                               mesh ? (emulated_mesh ? " mesh(emulated)" : " mesh(native)") : "", pipeline_name, vs_program.shader_hash);
	if (state.ps_active) {
		text += fmt::format(" ps=0x{:016x}", state.ps_input_info.stage.module->info.shader_hash);
	} else {
		text += " ps=none";
	}
	text += "\n";

	std::array<uint64_t, 3> vertex_ids {};
	for (uint32_t i = 0; i < state.VertexStages().size(); i++) {
		vertex_ids[i] = state.vertex_info[i].stage.module->id;
	}
	const auto key = MakeGraphicsPipelineKey(graphics, std::span {targets.colors, targets.color_count}, targets.depth, std::span {state.vertex_info.data(), 1}, buffer,
	                                         state.ps_active ? &state.ps_input_info : nullptr, topology, primitive_restart_enable, vertex_ids,
	                                         state.ps_active ? state.ps_input_info.stage.module->id : 0);
	const auto& params = key.static_params;
	for (uint32_t i = 0; i < targets.color_count; i++) {
		const auto& color = targets.colors[i];
		const auto  slot  = color.target_slot;
		text += fmt::format("    color target {}: {} | write mask 0x{:x} blend {}", slot, DrawLog::Target(color.desc, color.guest_mip_level, color.guest_array_layer), params.color_mask[slot],
		                    params.blend_enable[slot] ? "on" : "off");
		if (params.blend_enable[slot]) {
			text += fmt::format(" (color src {} dst {} fn {}; alpha src {} dst {} fn {}{})", params.color_srcblend[slot], params.color_destblend[slot], params.color_comb_fcn[slot],
			                    params.alpha_srcblend[slot], params.alpha_destblend[slot], params.alpha_comb_fcn[slot], params.separate_alpha_blend[slot] ? "" : ", alpha like color");
		}
		text += "\n";
	}
	if (targets.depth.image_id) {
		const auto& depth = targets.depth;
		text += fmt::format("    depth target: {} | test {} {} write {} stencil {}{}\n", DrawLog::Target(depth.desc, depth.desc.view_info.base_level, depth.desc.view_info.base_layer),
		                    depth.depth_test_enable ? "on" : "off", vk::to_string(depth.depth_compare_op), depth.depth_write_enable ? "on" : "off", depth.stencil_test_enable ? "on" : "off",
		                    depth.load_clear_aspects ? " | cleared by this draw" : "");
	} else {
		text += "    no depth target\n";
	}
	text += fmt::format("    cull front {} back {} | samples {}\n", params.cull_front ? "on" : "off", params.cull_back ? "on" : "off", params.samples);
	text += DrawLog::Textures("vs", vertex_bindings);
	text += DrawLog::WrittenBuffers("vs", vertex_bindings);
	if (pixel_bindings != nullptr) {
		text += DrawLog::Textures("ps", *pixel_bindings);
		text += DrawLog::WrittenBuffers("ps", *pixel_bindings);
	}
	return text;
}

// What one draw of a mesh program run as a compute shader may use of the device's memory; a bigger draw takes more chunks.
constexpr uint64_t MeshRecordBytes = uint64_t {32} << 20u;
constexpr uint64_t MeshIndexBytes  = uint64_t {8} << 20u;
constexpr uint32_t MaxDispatch     = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
// The chunks one indirect draw of it may take on the GPU (RenderExecutor::EmulatedMeshIndirectChunks); a bigger one goes to the CPU.
constexpr uint32_t MaxMeshIndirectChunks = 1024;

// The scratch a mesh program run as a compute shader takes per group, and the groups (times instances) one chunk holds; nullopt
// when a group does not fit.
struct MeshScratch {
	uint32_t primitive_slots = 0;
	uint32_t primitive_size  = 0; // points, lines or triangles: 1, 2 or 3 indices, as the program outputs them
	uint64_t group_records   = 0;
	uint64_t group_indices   = 0;
	uint64_t budget          = 0;
};
std::optional<MeshScratch> MeshScratchFor(const ShaderVertexInputInfo& vs_input_info) {
	const auto& mesh   = vs_input_info.mesh;
	const auto  layout = IR::MeshEmulation::LayoutFor(vs_input_info.stage.module->info.info.outputs);
	MeshScratch scratch;
	scratch.primitive_slots = mesh.EmulatedPrimitiveSlots();
	scratch.primitive_size  = mesh.output_primitive_size;
	scratch.group_records   = uint64_t {mesh.EmulatedVertexSlots()} * layout.StrideDwords() * sizeof(uint32_t);
	scratch.group_indices   = uint64_t {scratch.primitive_slots} * scratch.primitive_size * sizeof(uint32_t);
	if (scratch.group_records == 0 || scratch.group_indices == 0 || scratch.group_records > MeshRecordBytes ||
	    scratch.group_indices > MeshIndexBytes) {
		return std::nullopt;
	}
	scratch.budget = std::min(MeshRecordBytes / scratch.group_records, MeshIndexBytes / scratch.group_indices);
	return scratch;
}
} // namespace

bool WritesMemory(const ShaderStageRuntime& runtime) {
	const auto& info = runtime.module->info.info;
	// Address writes reach memory outside the bound buffer descriptors.
	return runtime.module->info.has_address_writes ||
	       std::ranges::any_of(info.buffers, [](const auto& buffer) { return buffer.written; }) ||
	       std::ranges::any_of(info.images, [](const auto& image) {
		       return image.written && image.resource_class == IR::ImageResourceClass::Storage;
	       });
}

RenderExecutor::RenderTargets RenderExecutor::AcquireRenderTargets(CommandBuffer&   buffer,
                                                                   RenderColorInfo* colors,
                                                                   uint32_t         color_count,
                                                                   RenderDepthInfo& depth,
                                                                   bool read_only_depth) {
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(colors == nullptr || color_count > RENDER_COLOR_ATTACHMENTS_MAX);
	auto&         cache = m_context.GetTextureCache();
	RenderTargets targets;
	targets.width  = std::numeric_limits<uint32_t>::max();
	targets.height = std::numeric_limits<uint32_t>::max();
	for (uint32_t i = 0; i < color_count; i++) {
		auto& target = colors[i];
		EXIT_IF(!target.image_id);
		const auto& owner = cache.m_slot_images[target.image_id];
		if ((!owner.registered && !owner.info.data.Empty()) || owner.binding.needs_rebind) {
			EXIT("color target changed after render-state discovery\n");
		}
		const auto  view  = cache.FindRenderTarget(target.image_id, target.desc);
		auto&       image = cache.GetImage(target.image_id);
		const auto& info  = target.desc.view_info;
		EXIT_IF(image.backing.samples != target.desc.info.samples);
		// Before the state change: an image the device cannot render to may not enter the render target state.
		const auto rtv = image.RenderTargetView(view);
		if (rtv.ptr == 0) {
			targets.unrenderable = true;
			continue;
		}
		image.Use(buffer, D3D12_RESOURCE_STATE_RENDER_TARGET,
		          ImageSubresourceRange {info.base_level, info.level_count, info.base_layer,
		                                 info.layer_count},
		          view);
		const auto extent                      = target.Extent();
		targets.width                          = std::min(targets.width, extent.width);
		targets.height                         = std::min(targets.height, extent.height);
		targets.colors[target.target_slot]     = rtv;
		targets.color_count = std::max(targets.color_count, target.target_slot + 1);
	}
	if (targets.unrenderable) {
		return targets; // the draw is skipped: the depth target's pending clear stays for the next draw
	}
	for (uint32_t slot = 0; slot < targets.color_count; slot++) {
		if (targets.colors[slot].ptr != 0) {
			continue;
		}
		if (m_null_render_target.ptr == 0) {
			m_null_render_target = m_context.GetDescriptorHeap().AllocateCpu(
			    D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
			D3D12_RENDER_TARGET_VIEW_DESC desc {};
			desc.Format        = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
			m_context.GetGraphics().device->CreateRenderTargetView(nullptr, &desc,
			                                                       m_null_render_target);
		}
		targets.colors[slot] = m_null_render_target;
	}
	if (depth.image_id) {
		const auto& owner = cache.m_slot_images[depth.image_id];
		if (!owner.registered || owner.binding.needs_rebind) {
			EXIT("depth target changed after render-state discovery\n");
		}
		// The image keeps the clear value for pending HTile clears applied outside a depth bind (as upstream's 0f5133f51).
		depth.desc.info.metadata.clear_word = std::bit_cast<uint32_t>(depth.depth_clear_value);
		const auto view = cache.FindDepthTarget(depth.image_id, depth.desc);
		ConsumeDepthClearState(cache, depth);
		auto&       image = cache.GetImage(depth.image_id);
		const auto& info  = depth.desc.view_info;
		EXIT_IF(image.backing.samples != depth.desc.info.samples);
		// A writable attachment is written even when guest depth/stencil tests do not write.
		image.Use(buffer, read_only_depth ? ReadOnlyDepthState : D3D12_RESOURCE_STATE_DEPTH_WRITE,
		          ImageSubresourceRange {info.base_level, info.level_count, info.base_layer,
		                                 info.layer_count},
		          view);
		const auto aspects = info.aspect; // (a stencil-only target's view has the stencil aspect only)
		targets.depth      = image.DepthStencilView(view, read_only_depth);
		targets.has_depth  = true;
		if ((depth.load_clear_aspects & aspects & vk::ImageAspectFlagBits::eDepth) != vk::ImageAspectFlags {}) {
			targets.depth_clears |= D3D12_CLEAR_FLAG_DEPTH;
		}
		if ((depth.load_clear_aspects & aspects & vk::ImageAspectFlagBits::eStencil) != vk::ImageAspectFlags {}) {
			targets.depth_clears |= D3D12_CLEAR_FLAG_STENCIL;
		}
		if (read_only_depth && targets.depth_clears != 0) {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "a depth target sampled by the same draw is not cleared");
			targets.depth_clears = {};
		}
		targets.depth_clear   = depth.depth_clear_value;
		targets.stencil_clear = depth.stencil_clear_value;
		targets.width         = std::min(targets.width, depth.desc.info.extent.width);
		targets.height        = std::min(targets.height, depth.desc.info.extent.height);
	}
	if (color_count == 0 && !depth.image_id) {
		targets.width  = MaxTargetExtent;
		targets.height = MaxTargetExtent;
	}
	EXIT_IF(targets.width == 0 || targets.height == 0 ||
	        targets.width == std::numeric_limits<uint32_t>::max() ||
	        targets.height == std::numeric_limits<uint32_t>::max());
	return targets;
}

void RenderExecutor::RecordEmulatedMeshDraw(CommandBuffer&                 buffer,
                                            const ShaderVertexInputInfo&   vs_input_info,
                                            const PipelineCache::Pipeline& compute,
                                            const PipelineCache::Pipeline& graphics,
                                            std::span<const uint32_t> draw_data, uint32_t groups,
                                            uint32_t instances) {
	const auto scratch = MeshScratchFor(vs_input_info);
	if (!scratch) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "a mesh group is too big for the compute emulation; its draws are skipped");
		CountSkippedDraw("mesh group size");
		return;
	}
	EXIT_IF(draw_data.size() != IR::PushData::MeshDrawDwordCount);
	const auto primitive_slots = scratch->primitive_slots;
	const auto primitive_size  = scratch->primitive_size;
	// The primitive IDs: one dword per primitive slot, no more slots than indices. A program without them has the records bound
	// there (its shaders do not read that register).
	const bool primitive_ids = vs_input_info.mesh.output_primitive_id;
	PrepareMeshScratchBuffers(primitive_ids);
	auto*      list    = buffer.Handle();
	auto&      trace   = D3D12::GetGpuTrace();
	const auto records = m_mesh_records->GpuAddress();
	const auto indices = m_mesh_indices->GpuAddress();
	const auto ids     = primitive_ids ? m_mesh_primitive_ids->GpuAddress() : records;

	// The chunk: `chunk_groups` groups of each of `chunk_instances` instances, as many as fit.
	const uint64_t budget = scratch->budget;
	const uint32_t chunk_instances_max =
	    static_cast<uint32_t>(std::min<uint64_t>({instances, budget, MaxDispatch}));
	const uint32_t chunk_groups_max = static_cast<uint32_t>(
	    std::min<uint64_t>({groups, std::max<uint64_t>(1, budget / chunk_instances_max), MaxDispatch}));

	const auto& compute_layout = compute.layout;
	list->IASetPrimitiveTopology(primitive_size == 1u   ? D3D_PRIMITIVE_TOPOLOGY_POINTLIST
	                             : primitive_size == 2u ? D3D_PRIMITIVE_TOPOLOGY_LINELIST
	                                                    : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	uint32_t parameters[IR::MeshEmulation::DrawDwordCount] {};
	std::ranges::copy(draw_data, parameters);
	for (uint32_t instance_base = 0; instance_base < instances; instance_base += chunk_instances_max) {
		const uint32_t chunk_instances = std::min(chunk_instances_max, instances - instance_base);
		for (uint32_t group_base = 0; group_base < groups; group_base += chunk_groups_max) {
			const uint32_t chunk_groups = std::min(chunk_groups_max, groups - group_base);
			parameters[IR::MeshEmulation::GroupBaseParameter]    = group_base;
			parameters[IR::MeshEmulation::InstanceBaseParameter] = instance_base;
			parameters[IR::MeshEmulation::ChunkWidthParameter]   = chunk_groups;

			// The compute shader writes the chunk's vertices and triangles.
			m_mesh_records->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			m_mesh_indices->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			if (primitive_ids) {
				m_mesh_primitive_ids->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
			}
			// (Root descriptors are set after the transitions: the debug layer takes a buffer's state
			// at its first use from the first descriptor set for it.)
			list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter(), records);
			list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter() + 1, indices);
			list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter() + 2, ids);
			list->SetComputeRoot32BitConstants(0, IR::MeshEmulation::DrawDwordCount, parameters, 0);
			if (compute_layout.runtime_data) {
				// spirv_to_dxil's compute runtime data: the group counts.
				const uint32_t runtime[7] = {chunk_groups, chunk_instances, 1, 0, 0, 0, 0};
				list->SetComputeRoot32BitConstants(compute_layout.RuntimeDataParameter(),
				                                   static_cast<UINT>(std::size(runtime)), runtime, 0);
			}
			auto slot = trace.Begin(list, &compute.trace);
			list->SetPipelineState(compute.pipeline);
			list->Dispatch(chunk_groups, chunk_instances, 1);
			trace.End(list, slot);
			m_statistics.dispatches++;
			buffer.GlobalMemoryBarrier();

			// One indexed draw of every slot of the chunk.
			m_mesh_records->Use(buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			m_mesh_indices->Use(buffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
			if (primitive_ids) {
				m_mesh_primitive_ids->Use(buffer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
			}
			list->SetGraphicsRootShaderResourceView(graphics.layout.MeshScratchParameter(), records);
			list->SetGraphicsRootShaderResourceView(graphics.layout.MeshScratchParameter() + 1, ids);
			const auto                     index_count = chunk_groups * chunk_instances * primitive_slots * primitive_size;
			const D3D12_INDEX_BUFFER_VIEW  view {indices, static_cast<UINT>(index_count * sizeof(uint32_t)),
			                                     DXGI_FORMAT_R32_UINT};
			list->IASetIndexBuffer(&view);
			slot = trace.Begin(list, &graphics.trace);
			list->SetPipelineState(graphics.pipeline);
			list->DrawIndexedInstanced(index_count, 1, 0, 0, 0);
			trace.End(list, slot);
		}
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DrawInstances, instances);
}
void RenderExecutor::PrepareMeshScratchBuffers(bool primitive_ids) {
	if (m_mesh_records == nullptr) {
		m_mesh_records = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(),
		                                          MemoryUsage::DeviceLocal, 0, MeshRecordBytes);
		m_mesh_indices = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(),
		                                          MemoryUsage::DeviceLocal, 0, MeshIndexBytes);
	}
	if (primitive_ids && m_mesh_primitive_ids == nullptr) {
		m_mesh_primitive_ids = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(),
		                                                MemoryUsage::DeviceLocal, 0, MeshIndexBytes);
	}
}

uint32_t RenderExecutor::EmulatedMeshIndirectChunks(const ShaderVertexInputInfo& vs, uint32_t records, uint32_t index_limit) {
	const auto& mesh    = vs.mesh;
	const auto  scratch = MeshScratchFor(vs);
	if (index_limit == 0 || !scratch || mesh.primitives_per_group == 0) {
		return 0;
	}
	const uint64_t primitives = mesh.InputPrimitiveCount(index_limit);
	const uint64_t groups     = primitives == 0 ? 0 : (primitives - 1u) / mesh.primitives_per_group + 1u;
	const uint64_t per_chunk  = std::min<uint64_t>(scratch->budget, MaxDispatch);
	const uint64_t chunks     = std::max<uint64_t>(1, (groups + per_chunk - 1u) / per_chunk);
	return uint64_t {records} * chunks > MaxMeshIndirectChunks ? 0u : static_cast<uint32_t>(chunks);
}

// The commands of the mesh_emulation_records kernel (gpu_tiler_mesh_emulation_records.comp): per chunk a dispatch command, then
// per chunk a draw command.
constexpr uint32_t MeshDispatchWords = IR::MeshEmulation::DrawDwordCount + 6u;
constexpr uint32_t MeshChunkDrawWords = 7u;
static_assert(MeshDispatchWords == 14u);

void RenderExecutor::RecordEmulatedMeshChunks(CommandBuffer& buffer, const ShaderVertexInputInfo& vs_input_info, const Buffer& records,
                                              uint64_t records_offset, const DrawIndirectArgs& indirect, uint32_t chunks,
                                              uint32_t index_size, uint32_t index_limit, uint64_t index_data) {
	const auto&    mesh    = vs_input_info.mesh;
	const auto     scratch = MeshScratchFor(vs_input_info);
	const uint32_t count   = indirect.count * chunks;
	EXIT_IF(!scratch || chunks == 0);
	auto& commands = GrowBuffer(m_mesh_draw_commands, uint64_t {count} * (MeshDispatchWords + MeshChunkDrawWords) * sizeof(uint32_t),
	                            "indirect mesh draw records");
	auto&          kernels = m_context.GetComputeKernels();
	const auto     base    = records_offset & ~uint64_t {15}; // (root descriptor alignment)
	const uint32_t constants[] {static_cast<uint32_t>((records_offset - base) / 4),
	                            indirect.count,
	                            indirect.stride / 4,
	                            index_size,
	                            index_limit,
	                            mesh.InputPrimitiveSize(),
	                            mesh.primitives_per_group * mesh.InputPrimitiveStep(),
	                            static_cast<uint32_t>(std::min<uint64_t>(scratch->budget, UINT32_MAX)),
	                            chunks,
	                            scratch->primitive_slots * scratch->primitive_size,
	                            static_cast<uint32_t>(index_data),
	                            static_cast<uint32_t>(index_data >> 32u)};
	ComputeKernels::Bindings bindings;
	bindings.input        = &records;
	bindings.input_offset = base;
	bindings.output       = &commands;
	bindings.constants    = constants;
	kernels.Dispatch(buffer, kernels.Get(GPU_TILER_MESH_EMULATION_RECORDS_SPV), bindings, (count + 63u) / 64u, 1, 1);
	commands.Use(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
}

void RenderExecutor::RecordEmulatedMeshDrawIndirect(CommandBuffer& buffer, const ShaderVertexInputInfo& vs_input_info,
                                                    const PipelineCache::Pipeline& compute, const PipelineCache::Pipeline& graphics,
                                                    uint32_t chunk_count) {
	const auto scratch = MeshScratchFor(vs_input_info);
	EXIT_IF(!scratch || m_mesh_draw_commands == nullptr);
	const auto primitive_size = scratch->primitive_size;
	const bool primitive_ids  = vs_input_info.mesh.output_primitive_id;
	PrepareMeshScratchBuffers(primitive_ids);
	auto*      list     = buffer.Handle();
	auto&      trace    = D3D12::GetGpuTrace();
	const auto records  = m_mesh_records->GpuAddress();
	const auto indices  = m_mesh_indices->GpuAddress();
	const auto ids      = primitive_ids ? m_mesh_primitive_ids->GpuAddress() : records;
	auto*      commands = m_mesh_draw_commands->Resource();

	list->IASetPrimitiveTopology(primitive_size == 1u   ? D3D_PRIMITIVE_TOPOLOGY_POINTLIST
	                             : primitive_size == 2u ? D3D_PRIMITIVE_TOPOLOGY_LINELIST
	                                                    : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	auto*          dispatch_signature = MeshEmulationDispatchSignature(compute);
	auto*          draw_signature     = DrawSignature(graphics, true, MeshChunkDrawWords * sizeof(uint32_t));
	const uint64_t draws              = uint64_t {chunk_count} * MeshDispatchWords * sizeof(uint32_t);
	// A draw command starts with the runtime data, which a pipeline without it skips.
	const uint64_t skip = graphics.layout.runtime_data ? 0u : 2u * sizeof(uint32_t);
	// As many indices as a chunk can have.
	const D3D12_INDEX_BUFFER_VIEW view {indices, static_cast<UINT>(std::min(scratch->budget * scratch->group_indices, MeshIndexBytes)),
	                                    DXGI_FORMAT_R32_UINT};
	const auto& compute_layout = compute.layout;
	for (uint32_t chunk = 0; chunk < chunk_count; chunk++) {
		// The compute shader writes the chunk's vertices and triangles (a chunk past the record's has no groups).
		m_mesh_records->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		m_mesh_indices->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		if (primitive_ids) {
			m_mesh_primitive_ids->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		}
		// (Root descriptors are set after the transitions, as in RecordEmulatedMeshDraw.)
		list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter(), records);
		list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter() + 1, indices);
		list->SetComputeRootUnorderedAccessView(compute_layout.MeshScratchParameter() + 2, ids);
		auto slot = trace.Begin(list, &compute.trace);
		list->SetPipelineState(compute.pipeline);
		list->ExecuteIndirect(dispatch_signature, 1, commands, uint64_t {chunk} * MeshDispatchWords * sizeof(uint32_t), nullptr, 0);
		trace.End(list, slot);
		m_statistics.dispatches++;
		buffer.GlobalMemoryBarrier();

		// One indexed draw of the chunk's slots.
		m_mesh_records->Use(buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		m_mesh_indices->Use(buffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
		if (primitive_ids) {
			m_mesh_primitive_ids->Use(buffer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
		}
		list->SetGraphicsRootShaderResourceView(graphics.layout.MeshScratchParameter(), records);
		list->SetGraphicsRootShaderResourceView(graphics.layout.MeshScratchParameter() + 1, ids);
		list->IASetIndexBuffer(&view);
		slot = trace.Begin(list, &graphics.trace);
		list->SetPipelineState(graphics.pipeline);
		list->ExecuteIndirect(draw_signature, 1, commands, draws + uint64_t {chunk} * MeshChunkDrawWords * sizeof(uint32_t) + skip,
		                      nullptr, 0);
		trace.End(list, slot);
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws);
}

// Non-indexed indirect fans draw the pattern's indices (m_fan_pattern), for fans of this many vertices at most: a longer one draws
// its first ones.
constexpr uint32_t FanPatternVertices = 65536;
// What the index regions of an indirect draw of indexed fans may take together (a region per record, room for the triangles of
// INDEX_BUFFER_SIZE indices); a bigger draw goes to the CPU.
constexpr uint64_t FanRegionBytes = uint64_t {16} << 20u;
constexpr uint32_t FanCommandWords = 7u;

bool RenderExecutor::IndirectFansOnGpu(uint32_t records, uint32_t index_limit, uint32_t index_element_size) {
	if (index_limit == 0) {
		return true;
	}
	return (index_element_size == 2 || index_element_size == 4) &&
	       uint64_t {records} * 3u * index_limit * sizeof(uint32_t) <= FanRegionBytes;
}

RenderExecutor::IndirectFans RenderExecutor::RecordIndirectFans(CommandBuffer& buffer, const DrawCallInfo& draw, const DrawEmitInfo& emit,
                                                                const Buffer& records, uint64_t records_offset,
                                                                const PreparedIndexBuffer& guest_indices, uint32_t index_element_size,
                                                                bool restart) {
	KYTY_PROFILER_FUNCTION();
	auto&          kernels  = m_context.GetComputeKernels();
	auto*          pipeline = kernels.Get(GPU_TILER_FAN_RECORDS_SPV);
	const auto&    indirect = emit.indirect;
	const uint32_t count    = indirect.count;
	IndirectFans   fans;
	if (!draw.indexed) {
		constexpr uint32_t Triangles = FanPatternVertices - 2u;
		if (m_fan_pattern == nullptr) {
			m_fan_pattern = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(), MemoryUsage::DeviceLocal, 0,
			                                         uint64_t {Triangles} * 3u * sizeof(uint32_t));
			m_fan_pattern->SetName("indirect fan pattern");
			const uint32_t           constants[] {2u, Triangles};
			ComputeKernels::Bindings pattern;
			pattern.input     = &records; // (not read)
			pattern.output    = m_fan_pattern.get();
			pattern.constants = constants;
			kernels.Dispatch(buffer, pipeline, pattern, (Triangles + 63u) / 64u, 1, 1);
		}
		auto&          commands = GrowBuffer(m_draw_records, uint64_t {count} * FanCommandWords * sizeof(uint32_t), "indirect draw records");
		const auto     base     = records_offset & ~uint64_t {15}; // (root descriptor alignment)
		const uint32_t constants[] {0u, count, static_cast<uint32_t>((records_offset - base) / 4), indirect.stride / 4, 0u, FanPatternVertices};
		ComputeKernels::Bindings bindings;
		bindings.input        = &records;
		bindings.input_offset = base;
		bindings.output       = &commands;
		bindings.constants    = constants;
		kernels.Dispatch(buffer, pipeline, bindings, (count + 63u) / 64u, 1, 1);
		commands.Use(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
		m_fan_pattern->Use(buffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
		fans.commands = &commands;
		fans.indices  = {m_fan_pattern->GpuAddress(), static_cast<UINT>(m_fan_pattern->Size()), DXGI_FORMAT_R32_UINT};
		return fans;
	}
	// Indexed: the records are copied to the start of the output (the kernel's input is the guest's indices), the commands follow,
	// then a region of triangles per record.
	EXIT_IF(guest_indices.buffer == nullptr || (index_element_size != 2 && index_element_size != 4));
	const uint32_t record_dwords = (count - 1u) * (indirect.stride / 4) + 5u;
	const uint32_t command_base  = (record_dwords + 3u) & ~3u;
	const uint32_t index_base    = (command_base + count * FanCommandWords + 3u) & ~3u;
	const uint32_t region        = 3u * draw.index_count;
	auto&          output        = GrowBuffer(m_draw_records, (uint64_t {index_base} + uint64_t {count} * region) * sizeof(uint32_t),
	                                          "indirect draw records");
	output.CopyFrom(buffer, records, records_offset, 0, uint64_t {record_dwords} * sizeof(uint32_t));
	const auto     base = guest_indices.offset & ~uint64_t {15}; // (root descriptor alignment)
	const uint32_t constants[] {1u,
	                            count,
	                            0u,
	                            indirect.stride / 4,
	                            command_base,
	                            0u,
	                            static_cast<uint32_t>((guest_indices.offset - base) / index_element_size),
	                            index_element_size,
	                            draw.index_count,
	                            restart ? 1u : 0u,
	                            index_element_size == 2 ? 0xffffu : UINT32_MAX,
	                            index_base,
	                            region};
	ComputeKernels::Bindings bindings;
	bindings.input        = guest_indices.buffer;
	bindings.input_offset = base;
	bindings.output       = &output;
	bindings.constants    = constants;
	kernels.Dispatch(buffer, pipeline, bindings, (count + 63u) / 64u, 1, 1);
	output.Use(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_INDEX_BUFFER);
	fans.commands = &output;
	fans.offset   = uint64_t {command_base} * sizeof(uint32_t);
	fans.indices  = {output.GpuAddress() + uint64_t {index_base} * sizeof(uint32_t),
	                 static_cast<UINT>(uint64_t {count} * region * sizeof(uint32_t)), DXGI_FORMAT_R32_UINT};
	return fans;
}

// As upstream's Vulkan renderer (renderer/renderCommands.cpp): a rect-list draw with copy_depth_to_color copies the depth target's
// values into its R32 float color target within the scissor, instead of drawing. The depth target's pending clear comes first.
bool RenderExecutor::CopyDepthToColor(CommandBuffer& buffer, const DrawCallInfo& draw,
                                      const DrawEmitInfo& emit, DrawRenderState& state) {
	if (!buffer.GetRegisters().GetRenderControl().copy_depth_to_color) {
		return false;
	}
	auto&       ucfg  = buffer.GetUserConfig();
	const auto& hw    = buffer.GetRegisters();
	auto&       depth = m_targets.depth;
	auto&       color = m_targets.colors[0];
	EXIT_NOT_IMPLEMENTED(!Prospero::IsRectList(ucfg.GetPrimType()) ||
	                     draw.indexed || draw.index_count != 3 || draw.instance_count != 1 ||
	                     emit.vertex_offset != 0 || emit.first_instance != 0 ||
	                     m_targets.color_count != 1 || color.target_slot != 0 || !depth.image_id ||
	                     color.desc.info.samples != 1 ||
	                     depth.desc.info.extent.width != color.Extent().width ||
	                     depth.desc.info.extent.height != color.Extent().height ||
	                     depth.desc.view_info.layer_count != 1 ||
	                     color.desc.view_info.layer_count != 1 ||
	                     hw.GetBlendControl(0).enable || state.ps_input_info.ps_pixel_kill_enable ||
	                     state.ps_input_info.ps_depth_export_enable ||
	                     state.ps_input_info.ps_sample_mask_export_enable);
	const auto targets = AcquireRenderTargets(buffer, &color, 1, depth, false);
	EXIT_NOT_IMPLEMENTED(targets.unrenderable);
	auto& cache       = m_context.GetTextureCache();
	auto& source      = cache.GetImage(depth.image_id);
	auto& destination = cache.GetImage(color.image_id);
	EXIT_NOT_IMPLEMENTED((source.backing.format != vk::Format::eD32Sfloat &&
	                      source.backing.format != vk::Format::eD32SfloatS8Uint) ||
	                     destination.backing.format != vk::Format::eR32Sfloat);
	if (depth.load_clear_aspects && targets.depth_clears != 0) {
		buffer.Handle()->ClearDepthStencilView(targets.depth, targets.depth_clears, targets.depth_clear,
		                                       targets.stencil_clear, 0, nullptr);
	}
	const auto rect = calc_final_scissor(hw.GetScreenViewport(), hw.GetScanModeControl(),
	                                     vk::Extent2D {targets.width, targets.height}, 0);
	if (rect.right > rect.left && rect.bottom > rect.top) {
		const auto& from = depth.desc.view_info;
		const auto& to   = color.desc.view_info;
		destination.CopyDepthToColor(buffer, source, ImageSubresourceRange {from.base_level, 1, from.base_layer, 1},
		                             ImageSubresourceRange {to.base_level, 1, to.base_layer, 1},
		                             D3D12_RECT {rect.left, rect.top, rect.right, rect.bottom});
	}
	return true;
}

const char* RenderExecutor::PrepareTessDraw(const DrawCallInfo& draw, const DrawEmitInfo& emit, const DrawIndexBufferSource& index_source,
                                            const DrawRenderState& state, TessDraw& tess) {
	using Emulation  = IR::TessEmulation;
	const auto& info = state.vertex_info[1].tess;
	if (!ShaderRecompiler::GetHostShaderFeatures().tess_compute_emulation) {
		return "tessellation is not supported";
	}
	if (info.domain != 1u && info.domain != 2u) {
		return "isoline tessellation";
	}
	const uint32_t patches = draw.index_count / info.input_control_points;
	if (patches == 0 || draw.instance_count == 0) {
		return "a tessellated draw without patches";
	}
	// Each control point position's capture slot: its vertex index from the smallest one (the vertex offset adds to both).
	const uint32_t positions = patches * info.input_control_points;
	auto           slots     = FanVertices(m_context, draw, index_source);
	slots.resize(positions);
	const auto [low, high] = std::ranges::minmax(slots);
	for (auto& slot: slots) {
		slot -= low;
	}
	tess.patch_total   = patches * draw.instance_count;
	tess.capture_count = positions;
	tess.groups_x      = std::min<uint32_t>(tess.patch_total, D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION);
	tess.groups_y      = (tess.patch_total + tess.groups_x - 1u) / tess.groups_x;
	tess.record_dwords = Emulation::RecordDwords(info);
	// What one draw may use for its points and triangles: a patch has at most 65 x 65 points and 64 x 64 x 2 triangles (factor 64);
	// the patches past the capacity are dropped.
	constexpr uint32_t PointBudget = (uint32_t {8} << 20u) / (Emulation::PointDwords * sizeof(uint32_t));
	constexpr uint32_t IndexBudget = (uint32_t {24} << 20u) / sizeof(uint32_t);
	tess.point_capacity = static_cast<uint32_t>(std::min<uint64_t>(uint64_t {tess.patch_total} * 65u * 65u, PointBudget));
	tess.index_capacity = static_cast<uint32_t>(std::min<uint64_t>(uint64_t {tess.patch_total} * 64u * 64u * 6u, IndexBudget));
	tess.counts         = 0;
	tess.offsets        = tess.counts + tess.patch_total * 2u;
	tess.args           = (tess.offsets + tess.patch_total * 3u + 3u) & ~3u;
	tess.point_base     = tess.args + 8u;
	tess.index_base     = tess.point_base + tess.point_capacity * Emulation::PointDwords;
	const uint64_t output_bytes = (uint64_t {tess.index_base} + tess.index_capacity) * sizeof(uint32_t);
	auto& params                       = tess.params;
	params[Emulation::CaptureBase]     = static_cast<uint32_t>(emit.vertex_offset) + low;
	params[Emulation::CaptureVertices] = high - low + 1u;
	params[Emulation::BaseInstance]    = emit.first_instance;
	params[Emulation::PatchCount]      = patches;
	params[Emulation::Indexed]         = 1u; // (the slots are always given)
	params[Emulation::GroupsX]         = tess.groups_x;
	params[Emulation::PatchTotal]      = tess.patch_total;
	const uint64_t capture_bytes =
	    uint64_t {params[Emulation::CaptureVertices]} * draw.instance_count * Emulation::CaptureDwords(info) * sizeof(uint32_t);
	const uint64_t record_bytes = uint64_t {tess.patch_total} * tess.record_dwords * sizeof(uint32_t);
	constexpr uint64_t Limit    = uint64_t {256} << 20u;
	if (tess.groups_y > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION || capture_bytes > Limit || record_bytes > Limit ||
	    output_bytes > Limit) {
		return "a tessellated draw too big for the emulation";
	}
	const auto ensure = [this](std::unique_ptr<Buffer>& target, uint64_t size, const char* name) {
		size = std::max<uint64_t>(size, 4096);
		if (target == nullptr || target->Size() < size) {
			if (target != nullptr) {
				// (The list may still use the old one.)
				m_context.GetCommandScheduler().DeferOperation([old = std::move(target)]() mutable { old.reset(); });
			}
			target = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(), MemoryUsage::DeviceLocal, 0,
			                                  size + size / 2u);
			target->SetName("{}", name);
		}
	};
	ensure(m_tess_capture, capture_bytes, "tessellation capture");
	ensure(m_tess_records, record_bytes, "tessellation records");
	ensure(m_tess_output, output_bytes, "tessellation points and indices");
	auto& stream        = m_context.GetBufferCache().GetUtilityBuffer(MemoryUsage::Stream);
	tess.params_address = stream.GpuAddress() + stream.Copy(params.data(), sizeof(params), 256);
	tess.slots_address  = stream.GpuAddress() + stream.Copy(slots.data(), slots.size() * sizeof(uint32_t), 256);
	return nullptr;
}

void RenderExecutor::RecordTessPasses(CommandBuffer& buffer, const DrawCallInfo& draw, const DrawEmitInfo& emit,
                                      const DrawRenderState& state, const TessDraw& tess, const PipelineCache::Pipeline& capture,
                                      const PipelineCache::Pipeline& hull) {
	KYTY_PROFILER_FUNCTION();
	auto* list  = buffer.Handle();
	auto& trace = D3D12::GetGpuTrace();
	auto& bindings = m_graphics_bindings;

	// 1. The capture draw: the LS stores its outputs per vertex (points that rasterize nothing).
	m_tess_capture->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	D3D12::VertexRuntimeData runtime {};
	runtime.first_vertex    = static_cast<uint32_t>(emit.vertex_offset);
	runtime.base_instance   = emit.first_instance;
	runtime.is_indexed_draw = draw.indexed ? 1u : 0u;
	PreparedBindings* local = &bindings.vertex[0];
	CommitBindings(buffer, true, capture, {&local, 1}, {reinterpret_cast<const uint8_t*>(&runtime), sizeof(runtime)});
	const auto capture_parameter = capture.layout.TessScratchParameter();
	list->SetGraphicsRootShaderResourceView(capture_parameter, tess.params_address);
	list->SetGraphicsRootUnorderedAccessView(capture_parameter + 1, m_tess_capture->GpuAddress());
	list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
	const D3D12_VIEWPORT viewport {0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
	const D3D12_RECT     scissor {0, 0, 1, 1};
	list->RSSetViewports(1, &viewport);
	list->RSSetScissorRects(1, &scissor);
	buffer.InvalidateDrawState(); // (the domain draw sets its own again)
	list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
	auto slot = trace.Begin(list, &capture.trace);
	list->SetPipelineState(capture.pipeline);
	if (draw.indexed) {
		list->DrawIndexedInstanced(tess.capture_count, draw.instance_count, 0, emit.vertex_offset, emit.first_instance);
	} else {
		list->DrawInstanced(tess.capture_count, draw.instance_count, static_cast<uint32_t>(emit.vertex_offset), emit.first_instance);
	}
	trace.End(list, slot);
	buffer.GlobalMemoryBarrier();

	// 2. The hull pass: one workgroup per patch writes the patch's record.
	m_tess_capture->Use(buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	m_tess_records->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	const uint32_t    compute_runtime[7] {tess.groups_x, tess.groups_y, 1, 0, 0, 0, 0};
	PreparedBindings* control = &bindings.vertex[1];
	CommitBindings(buffer, false, hull, {&control, 1}, {reinterpret_cast<const uint8_t*>(compute_runtime), sizeof(compute_runtime)});
	const auto hull_parameter = hull.layout.TessScratchParameter();
	list->SetComputeRootShaderResourceView(hull_parameter, tess.params_address);
	list->SetComputeRootShaderResourceView(hull_parameter + 1, m_tess_capture->GpuAddress());
	list->SetComputeRootShaderResourceView(hull_parameter + 2, tess.slots_address);
	list->SetComputeRootUnorderedAccessView(hull_parameter + 3, m_tess_records->GpuAddress());
	slot = trace.Begin(list, &hull.trace);
	list->SetPipelineState(hull.pipeline);
	list->Dispatch(tess.groups_x, tess.groups_y, 1);
	trace.End(list, slot);
	m_statistics.dispatches++;
	buffer.GlobalMemoryBarrier();

	// 3. The tessellator: each patch's point and index counts, their places (the patches past the buffer dropped) and the indirect
	// record, then the points and triangles.
	const auto&    info    = state.vertex_info[1].tess;
	auto&          kernels = m_context.GetComputeKernels();
	const uint32_t groups  = (tess.patch_total + 63u) / 64u;
	const auto     pass    = [&](uint32_t mode) {
		const uint32_t constants[] {tess.patch_total, tess.record_dwords, info.domain == 2u ? 1u : 0u, info.partitioning,
		                            info.output_topology == 3u ? 1u : 0u, mode, tess.counts, tess.offsets, tess.point_base, tess.index_base};
		ComputeKernels::Bindings bindings;
		bindings.input     = m_tess_records.get();
		bindings.output    = m_tess_output.get();
		bindings.constants = constants;
		kernels.Dispatch(buffer, kernels.Get(GPU_TESS_TESSELLATE_SPV), bindings, groups, 1, 1);
	};
	pass(0);
	const uint32_t scan_constants[] {tess.patch_total, tess.counts, tess.offsets, tess.args, tess.point_capacity, tess.index_capacity};
	ComputeKernels::Bindings scan;
	scan.input     = m_tess_records.get();
	scan.output    = m_tess_output.get();
	scan.constants = scan_constants;
	kernels.Dispatch(buffer, kernels.Get(GPU_TESS_SCAN_SPV), scan, 1, 1, 1);
	pass(1);
}

void RenderExecutor::ExecutePreparedDraw(CommandBuffer& buffer, const DrawCallInfo& draw,
                                         DrawRenderState& state, const DrawEmitInfo& emit,
                                         const DrawIndexBufferSource& index_source) {
	KYTY_PROFILER_FUNCTION();
	if (CopyDepthToColor(buffer, draw, emit, state)) {
		return;
	}
	// (What is drawn may become a triangle list below; the pipeline takes these from the state.)
	auto& topology                 = state.topology;
	auto& primitive_restart_enable = state.primitive_restart_enable;
	const auto& vs_input_info = state.vertex_info[0];
	// (The draw log notes a draw that is skipped, and why.)
	const auto log_skip = [&draw](const char* reason) {
		if (FrameDump::LogActive()) {
			FrameDump::LogDraw(fmt::format("{} idx={} inst={} -> {}", draw.Name(), draw.index_count, draw.instance_count, reason), true);
		}
	};
	// A tessellated draw runs as a capture draw, compute passes and a draw of their triangles (IR::TessEmulation). Its indices are
	// read here, before any resource preparation.
	const bool tessellation = state.VertexStages().size() == 3;
	TessDraw   tess;
	if (tessellation) {
		if (const char* reason = PrepareTessDraw(draw, emit, index_source, state, tess); reason != nullptr) {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "a tessellated draw is skipped (the draw log and the overlay say why)");
			log_skip(reason);
			CountSkippedDraw(reason);
			return;
		}
	}
	const bool mesh = vs_input_info.stage.module->info.stage == ShaderType::Mesh;
	// A mesh program the device cannot run as a mesh shader runs as a compute shader whose output a
	// vertex stage draws (ShaderRecompiler::IR::MeshEmulation).
	const bool emulated_mesh = mesh && vs_input_info.mesh.compute_emulation;
	const auto& mode = buffer.GetRegisters().GetModeControl();
	if (mode.cull_front && mode.cull_back && (mesh || IsTriangleTopology(topology))) {
		// D3D12 cannot cull both faces, which draws nothing.
		log_skip("both faces are culled (draws nothing)");
		return;
	}
	// An indirect mesh draw reads its records on the GPU (the mesh_records kernel below), which counts each one's groups.
	const bool     mesh_indirect = mesh && emit.indirect.address != 0;
	const uint32_t mesh_groups =
	    mesh && !mesh_indirect ? MeshGroupCount(buffer, draw, vs_input_info, primitive_restart_enable) : 0;
	if (mesh && !mesh_indirect && mesh_groups == 0) {
		log_skip("a mesh draw without groups");
		return;
	}
	if (mesh_indirect && vs_input_info.mesh.primitives_per_group == 0) {
		static std::atomic_bool unsupported = false;
		WarnOnce(unsupported, "a mesh draw of this primitive type is not supported; it is skipped");
		CountSkippedDraw("mesh primitive type");
		log_skip("a mesh draw without groups");
		return;
	}
	// An indirect draw of a mesh program run as a compute shader: its records' chunks, which the mesh_emulation_records kernel works
	// out on the GPU (RecordEmulatedMeshChunks). (ResolveDrawEmit sends records that need more to the CPU.)
	const uint32_t mesh_chunks =
	    emulated_mesh && mesh_indirect ? EmulatedMeshIndirectChunks(vs_input_info, emit.indirect.count, draw.index_count) : 0;
	if (emulated_mesh && mesh_indirect && mesh_chunks == 0) {
		log_skip("an indirect mesh draw too big for the compute emulation's chunks");
		CountSkippedDraw("mesh draw size");
		return;
	}
	m_statistics.draws++;

	// What is drawn: the guest draw, or the triangle list replacing its fans. Reading guest
	// indices can finish GPU work, so this precedes all resource preparation.
	bool                  indexed       = draw.indexed;
	uint32_t              count         = draw.index_count;
	int32_t               vertex_offset = emit.vertex_offset;
	DrawIndexBufferSource indices       = index_source;
	std::vector<uint32_t> fan_list;
	// An indirect draw of fans: the fan_records kernel makes each record a triangle list's (RecordIndirectFans, below).
	const bool indirect_fans = !mesh && topology == vk::PrimitiveTopology::eTriangleFan && emit.indirect.address != 0;
	const bool fan_restart   = indirect_fans && primitive_restart_enable;
	if (indirect_fans) {
		indexed                  = true;
		topology                 = vk::PrimitiveTopology::eTriangleList;
		primitive_restart_enable = false;
	} else if (!mesh && topology == vk::PrimitiveTopology::eTriangleFan) {
		// Legacy quads are drawn as fans of 4 vertices each.
		const bool quads = buffer.GetUserConfig().GetPrimType() ==
		                   Prospero::PrimitiveType::kQuadListLegacy;
		if (quads && (draw.index_count & 0x3u) != 0) {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "a quad list draw with a partial quad is skipped");
			log_skip("a quad list with a partial quad");
			CountSkippedDraw("partial quads");
			return;
		}
		const bool restart_16 = index_source.host_data != nullptr ||
		                        index_source.guest_element_size == 2;
		fan_list      = TriangulateFans(FanVertices(m_context, draw, index_source),
		                                primitive_restart_enable,
		                                restart_16 ? 0xffffu : UINT32_MAX, quads ? 4 : 0);
		indices       = {.host_data          = fan_list.data(),
		                 .size               = fan_list.size() * sizeof(uint32_t),
		                 .guest_element_size = sizeof(uint32_t)};
		indexed       = true;
		count         = static_cast<uint32_t>(fan_list.size());
		topology      = vk::PrimitiveTopology::eTriangleList;
		primitive_restart_enable = false;
		if (count == 0) {
			log_skip("the fans have no triangles");
			return;
		}
	}

	// Register the aligned index span before preparing descriptors, since creating a cached
	// buffer can merge buffers that the draw binds. The shader fetches whole dwords.
	uint64_t mesh_index_begin = 0;
	uint64_t mesh_index_end   = 0;
	if (mesh && draw.indexed) {
		const auto size = static_cast<uint64_t>(draw.index_count) * index_source.guest_element_size;
		mesh_index_begin = index_source.address & ~uint64_t {3};
		mesh_index_end   = (index_source.address + size + 3u) & ~uint64_t {3};
		(void)m_context.GetBufferCache().FindBuffer(mesh_index_begin, mesh_index_end - mesh_index_begin);
	}
	auto&                            bindings = m_graphics_bindings;
	std::array<PreparedBindings*, 4> descriptor_stages {};
	uint32_t                         stage_count = 0;
	PrepareBindings(vs_input_info.stage, bindings.vertex[0]);
	descriptor_stages[stage_count++] = &bindings.vertex[0];
	if (tessellation) {
		// The HS and the TES (the LS is vertex[0]).
		PrepareBindings(state.vertex_info[1].stage, bindings.vertex[1]);
		PrepareBindings(state.vertex_info[2].stage, bindings.vertex[2]);
		descriptor_stages[stage_count++] = &bindings.vertex[1];
		descriptor_stages[stage_count++] = &bindings.vertex[2];
	}
	if (state.ps_active) {
		if (!bindings.pixel) {
			bindings.pixel.emplace();
		}
		PrepareBindings(state.ps_input_info.stage, *bindings.pixel);
		descriptor_stages[stage_count++] = &*bindings.pixel;
	}
	const auto stages = std::span {descriptor_stages.data(), stage_count};
	PrepareGraphicsBindings(stages, m_targets);
	PreparedVertexBuffers vertex_bindings;
	PreparedIndexBuffer   index_binding;
	Buffer*               mesh_index_buffer = nullptr;
	uint64_t              mesh_index_data   = 0;
	if (!mesh) {
		KYTY_PROFILER_BLOCK("Draw: vertex and index buffers");
		AcquireVertexBuffers(buffer, vs_input_info, vertex_bindings);
		index_binding   = PrepareIndexBuffer(buffer, indices);
	} else if (draw.indexed) {
		const auto [indices_buffer, offset] = m_context.GetBufferCache().ObtainBuffer(
		    mesh_index_begin, mesh_index_end - mesh_index_begin, false);
		const auto byte_offset = offset + (index_source.address & 3u);
		EXIT_IF(byte_offset > UINT32_MAX);
		mesh_index_buffer = indices_buffer;
		mesh_index_data   = (uint64_t {mesh_index_buffer->BindlessIndex()} << 32u) | byte_offset;
	}
	// Indirect records the GPU reads (DrawEmitInfo::indirect), which have the layout of D3D12's draw arguments.
	std::pair<Buffer*, uint64_t> indirect_records {};
	if (emit.indirect.address != 0) {
		const auto size = static_cast<uint64_t>(emit.indirect.count - 1) * emit.indirect.stride +
		                  (draw.indexed ? sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) : sizeof(D3D12_DRAW_ARGUMENTS));
		indirect_records = m_context.GetBufferCache().ObtainBuffer(emit.indirect.address, size, false);
		EXIT_IF(indirect_records.first == nullptr || (indirect_records.second & 3u) != 0);
	}

	// D3D12 has no feedback loops. A depth target the pixel stage samples while the draw writes neither depth nor stencil (nor clears
	// them) is bound read-only, so it can be a depth-read target and a shader resource at once. A depth target the draw samples and
	// writes reads a copy taken now, before the targets are bound: the image as it was before the draw, while the target stays
	// writable (bound read-only, the draw lost its depth and stencil writes). A color target the draw samples is read directly, as
	// upstream's renderer reads it in the general layout: a copy of it for every such draw took a game ~55 full-screen copies a frame
	// at 4K on the Series X, 60 -> 45 fps, and reading it directly showed no difference there. (The reused pixel bindings are the last
	// pixel shader's when this draw has none.)
	const bool read_only_depth = state.ps_active && !m_targets.depth.AttachmentWriteAspects() &&
	                             SamplesDepthTarget(m_targets.depth, bindings.pixel);
	m_read_only_depth = read_only_depth ? m_targets.depth.image_id : ImageId {};
	m_snapshots.clear();
	for (auto* prepared: stages) {
		for (const auto& binding: prepared->images) {
			if (!binding.image_id || binding.desc.type != TextureCache::BindingType::Texture) {
				continue;
			}
			const auto& sampled  = binding.desc.view_info;
			const auto  overlaps = [&](const ImageViewInfo& target) {
				return ImageRangeOverlaps(sampled.base_level, sampled.level_count, target.base_level, target.level_count) &&
				       ImageRangeOverlaps(sampled.base_layer, sampled.layer_count, target.base_layer, target.layer_count);
			};
			const bool rendered = !read_only_depth && binding.image_id == m_targets.depth.image_id &&
			                      overlaps(m_targets.depth.desc.view_info);
			if (!rendered) {
				continue;
			}
			auto& image = m_context.GetTextureCache().GetImage(binding.image_id);
			// (The copy is a 2D texture or array: Image::UseCopy.)
			if (image.backing.image_type == vk::ImageType::e3D ||
			    !(sampled.type == vk::ImageViewType::e2D ||
			      (image.backing.samples == 1 && (sampled.type == vk::ImageViewType::e2DArray || sampled.type == vk::ImageViewType::eCube)))) {
				static std::atomic_bool warned = false;
				WarnOnce(warned, "a draw samples a target it renders to through a kind of view that has no copy; it reads the target itself");
				continue;
			}
			for (const auto view: binding.mip_views.empty() ? std::span {&binding.image_view, 1} : std::span {binding.mip_views}) {
				image.UseSnapshot(buffer, view, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
			}
			m_snapshots.push_back(&binding);
		}
	}

	if (emulated_mesh) {
		// What is drawn is the list of triangles the compute shader wrote.
		topology                 = vk::PrimitiveTopology::eTriangleList;
		primitive_restart_enable = false;
	}
	const bool index16   = indices.guest_element_size != 4;
	const auto strip_cut = !primitive_restart_enable ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED
	                       : index16 ? D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFF
	                                 : D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF;
	// D3D12 below OPTIONS14 has one stencil reference and one pair of stencil masks for both faces: a triangle draw whose faces
	// differ in them is drawn once per face, each time with that face's values (a draw that culls its front faces, only with the
	// back faces' values).
	const auto& stencil  = m_targets.depth;
	const bool  per_face = !mesh && IsTriangleTopology(topology) && stencil.stencil_test_enable && !mode.cull_back &&
	                      (stencil.stencil_front.reference != stencil.stencil_back.reference ||
	                       stencil.stencil_front.compareMask != stencil.stencil_back.compareMask ||
	                       stencil.stencil_front.writeMask != stencil.stencil_back.writeMask);
	const bool      only_back  = per_face && mode.cull_front;
	RenderDepthInfo back_faces = m_targets.depth;
	back_faces.stencil_front   = back_faces.stencil_back;
	const bool depth_in_shader = !mesh && !tessellation && DepthRangeInShader(buffer.GetRegisters(), vs_input_info, topology);
	const auto get_pipeline    = [&](const RenderDepthInfo& depth, PipelineCache::FacePass faces) -> PipelineCache::Pipeline& {
		return m_context.GetPipelineCache().GetGraphicsPipeline(
		    buffer, state, std::span {m_targets.colors, m_targets.color_count}, depth, strip_cut, faces, depth_in_shader);
	};
	auto& pipeline = get_pipeline(only_back ? back_faces : m_targets.depth,
	                              per_face && !only_back ? PipelineCache::FacePass::Front : PipelineCache::FacePass::Guest);
	PipelineCache::Pipeline* back_pass =
	    per_face && !only_back ? &get_pipeline(back_faces, PipelineCache::FacePass::Back) : nullptr;
	if (back_pass != nullptr && (back_pass->pipeline == nullptr || back_pass->root_signature != pipeline.root_signature)) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "the back faces of a draw with per-face stencil values could not get their own pipeline; they are not drawn");
		back_pass = nullptr;
	}
	// A macro that waits for a game shader (ShaderWatch): this draw's vertex and pixel shader.
	if (ShaderWatch::Active()) {
		const auto& vs_module = state.vertex_info[0].stage.module;
		const auto& ps_module = state.ps_input_info.stage.module;
		ShaderWatch::NoteDraw(vs_module != nullptr ? vs_module->info.shader_hash : 0,
		                      state.ps_active && ps_module != nullptr ? ps_module->info.shader_hash : 0);
	}
	if (FrameDump::LogActive()) {
		FrameDump::LogDraw(DescribeDraw(m_context.GetGraphics(), buffer, draw, state, m_targets, topology, primitive_restart_enable, mesh, emulated_mesh, pipeline, bindings.vertex[0],
		                                state.ps_active && bindings.pixel ? &*bindings.pixel : nullptr) +
		                   (pipeline.pipeline == nullptr ? "    -> SKIPPED: the pipeline could not be made\n" : ""));
	}
	if (pipeline.pipeline == nullptr) {
		// Could not be made (reported where it failed): this draw is skipped.
		CountSkippedDraw("pipeline failed");
		m_read_only_depth = {};
		return;
	}
	const PipelineCache::Pipeline* mesh_compute = nullptr;
	if (emulated_mesh) {
		mesh_compute = &m_context.GetPipelineCache().GetMeshComputePipeline(vs_input_info,
		                                                                    *vs_input_info.stage.module);
		if (mesh_compute->pipeline == nullptr) {
			log_skip("the compute pipeline of the mesh program could not be made");
			CountSkippedDraw("pipeline failed");
			m_read_only_depth = {};
			return;
		}
	}
	const PipelineCache::Pipeline* tess_capture = nullptr;
	const PipelineCache::Pipeline* tess_hull    = nullptr;
	if (tessellation) {
		tess_capture = &m_context.GetPipelineCache().GetTessCapturePipeline(buffer, state);
		tess_hull    = &m_context.GetPipelineCache().GetTessHullPipeline(state.vertex_info[1]);
		if (tess_capture->pipeline == nullptr || tess_hull->pipeline == nullptr) {
			log_skip("a pipeline of the tessellation emulation could not be made");
			CountSkippedDraw("pipeline failed");
			m_read_only_depth = {};
			return;
		}
	}
	const auto targets = AcquireRenderTargets(buffer, m_targets.colors, m_targets.color_count,
	                                          m_targets.depth, read_only_depth);
	if (targets.unrenderable) {
		log_skip("a color target's format cannot be rendered to on this device");
		CountSkippedDraw("target format");
		m_read_only_depth = {};
		return;
	}

	// (From here to the draw call.)
	KYTY_PROFILER_BLOCK("Draw: record");
	MakeRoomForDescriptors({&pipeline, mesh_compute, tess_capture, tess_hull});
	// Resource preparation above may finish and restart the command list. From here on, every
	// operation records into the current list and cannot touch guest memory.
	auto* list = buffer.Handle();

	std::array<D3D12_VERTEX_BUFFER_VIEW, PreparedVertexBuffers::MaxBuffers> vertex_views {};
	for (uint32_t i = 0; i < vertex_bindings.count; i++) {
		const auto* vertex = vertex_bindings.buffers[i];
		EXIT_IF(vertex == nullptr);
		vertex->Use(buffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
		vertex_views[i] = {vertex->GpuAddress() + vertex_bindings.offsets[i],
		                   static_cast<UINT>(vertex_bindings.sizes[i]),
		                   vs_input_info.buffers[i].stride};
	}
	if (vertex_bindings.count != 0) {
		list->IASetVertexBuffers(0, vertex_bindings.count, vertex_views.data());
	}
	// (The guest indices of indirect fans are the fan_records kernel's input; the draw has the kernel's indices.)
	if (index_binding.buffer != nullptr && !indirect_fans) {
		index_binding.buffer->Use(buffer, D3D12_RESOURCE_STATE_INDEX_BUFFER);
		const D3D12_INDEX_BUFFER_VIEW view {index_binding.buffer->GpuAddress() + index_binding.offset,
		                                    static_cast<UINT>(indices.size),
		                                    index16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT};
		list->IASetIndexBuffer(&view);
	}
	if (mesh_index_buffer != nullptr) {
		mesh_index_buffer->Use(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}
	if (tessellation) {
		RecordTessPasses(buffer, draw, emit, state, tess, *tess_capture, *tess_hull);
	}

	// spirv_to_dxil's vertex index is SV_VertexID plus first_vertex.
	D3D12::VertexRuntimeData runtime {};
	// (The vertex stage of a mesh draw run as a compute shader reads its vertices from the records:
	// its draw has no vertex offset or first instance.)
	// (Nor has the domain draw of a tessellated draw: its vertices are the tessellator's domain points.)
	runtime.first_vertex = emulated_mesh || tessellation ? 0u : static_cast<uint32_t>(vertex_offset);
	runtime.base_instance   = emulated_mesh || tessellation ? 0u : emit.first_instance;
	runtime.is_indexed_draw = (draw.indexed || emulated_mesh || tessellation) ? 1u : 0u;
	if (emulated_mesh && mesh_indirect) {
		// (Before the compute shader's bindings: the kernel's dispatch sets its own.)
		RecordEmulatedMeshChunks(buffer, vs_input_info, *indirect_records.first, indirect_records.second, emit.indirect, mesh_chunks,
		                         index_source.guest_element_size, draw.index_count, mesh_index_data);
	}
	if (emulated_mesh) {
		// The compute shader is the mesh program's own stage: its bindings go to the compute root
		// signature; the pixel stage's go to the graphics one below.
		const uint32_t    compute_runtime[7] {};
		PreparedBindings* vertex_stage = &bindings.vertex[0];
		CommitBindings(buffer, false, *mesh_compute, {&vertex_stage, 1},
		               {reinterpret_cast<const uint8_t*>(compute_runtime), sizeof(compute_runtime)});
	}
	// (The last vertex stage's clip space: the TES's in a tessellated draw.)
	SetViewports(buffer, list, tessellation ? state.vertex_info[2] : vs_input_info, targets.width, targets.height, runtime,
	             pipeline.depth_in_shader);
	// The scene's size for the overlay: draws with color targets and a depth target, within the targets.
	if (targets.color_count > 0 && targets.has_depth) {
		FrameResolution::NoteRender(static_cast<uint32_t>(std::clamp(runtime.viewport_width, 0.0f, static_cast<float>(targets.width))),
		                            static_cast<uint32_t>(std::clamp(runtime.viewport_height, 0.0f, static_cast<float>(targets.height))));
	}
	// A tessellated draw's domain draw: the TES and the pixel stage.
	std::array<PreparedBindings*, 2> domain_stages {&bindings.vertex[2], state.ps_active && bindings.pixel ? &*bindings.pixel : nullptr};
	const auto                       draw_stages = tessellation    ? std::span {domain_stages.data(), domain_stages[1] != nullptr ? 2u : 1u}
	                                               : emulated_mesh ? stages.subspan(1)
	                                                               : stages;
	CommitBindings(buffer, true, pipeline, draw_stages, {reinterpret_cast<const uint8_t*>(&runtime), sizeof(runtime)});
	// The draw parameters of a mesh program start its push constants, the first root parameter.
	const uint32_t draw_data[] {
	    draw.index_count,
	    static_cast<uint32_t>(emit.vertex_offset), index_source.guest_element_size,
	    static_cast<uint32_t>(mesh_index_data),
	    static_cast<uint32_t>(mesh_index_data >> 32u)};
	static_assert(std::size(draw_data) == IR::PushData::MeshDrawDwordCount);
	if (mesh && !emulated_mesh) {
		list->SetGraphicsRoot32BitConstants(0, static_cast<UINT>(std::size(draw_data)), draw_data,
		                                    0);
	}
	if (state.ps_input_info.object_primitive_id) {
		// The object ID (CxObjectIdMode) takes the last push dword (upstream's PushData::ObjectIdDword); the pixel program adds
		// the primitive ID.
		const uint32_t object_id = buffer.GetUserConfig().GetObjectId();
		list->SetGraphicsRoot32BitConstants(0, 1, &object_id, IR::PushData::ObjectIdDword);
	}
	// The user clip planes follow (the vertex stage, or the one of a mesh program run as a compute shader, makes the clip distances).
	if (const auto planes = vs_input_info.user_clip_planes; planes != 0) {
		list->SetGraphicsRoot32BitConstants(0, static_cast<UINT>(std::bit_width(planes)) * 4u,
		                                    buffer.GetRegisters().GetUserClipPlanes().data(),
		                                    IR::PushData::UserClipPlaneDword);
	}
	SetDynamicState(buffer, list, only_back ? back_faces : m_targets.depth,
	                m_targets.depth.depth_bounds_test_enable && targets.has_depth,
	                m_context.GetPipelineCache().AlphaBlendFactor());

	list->OMSetRenderTargets(targets.color_count, targets.colors.data(), FALSE,
	                         targets.has_depth ? &targets.depth : nullptr);
	if (targets.depth_clears != 0) {
		list->ClearDepthStencilView(targets.depth, targets.depth_clears, targets.depth_clear,
		                            targets.stencil_clear, 0, nullptr);
	}
	// As for dispatches, memory writes wait for earlier accesses to the memory, and later work reads what they wrote (the guest's flush
	// events order nothing: upstream's renderer orders by these barriers).
	const bool writes_memory =
	    WritesMemory(vs_input_info.stage) || (state.ps_active && WritesMemory(state.ps_input_info.stage));
	if (writes_memory) {
		buffer.GlobalMemoryBarrier();
	}
	auto& occlusion_queries = m_context.GetOcclusionQueries();
	if (emulated_mesh) {
		const int32_t occlusion_query = occlusion_queries.Begin(list);
		if (mesh_indirect) {
			RecordEmulatedMeshDrawIndirect(buffer, vs_input_info, *mesh_compute, pipeline, emit.indirect.count * mesh_chunks);
		} else {
			RecordEmulatedMeshDraw(buffer, vs_input_info, *mesh_compute, pipeline, draw_data, mesh_groups, draw.instance_count);
		}
		occlusion_queries.End(list, occlusion_query);
		if (writes_memory) {
			buffer.GlobalMemoryBarrier();
		}
		m_read_only_depth = {};
		LogSnapshot(m_context, m_targets);
		return;
	}
	// An indirect draw: ExecuteIndirect reads the guest's records. A pipeline with spirv_to_dxil's runtime data also takes each
	// draw's first vertex and base instance from them, from a copy where they precede each record (the draw_records kernel).
	ID3D12CommandSignature* indirect_signature = nullptr;
	const Buffer*           indirect_buffer    = indirect_records.first;
	uint64_t                indirect_offset    = indirect_records.second;
	if (indirect_buffer != nullptr && mesh) {
		// An indirect mesh draw, as upstream's task shader draws it (gpu_mesh_indirect.task): the mesh_records kernel writes each
		// record's draw parameters and groups, which ExecuteIndirect sets and launches (MeshDrawSignature).
		constexpr uint32_t CommandWords = IR::PushData::MeshDrawDwordCount + 3u;
		const uint64_t     size         = uint64_t {emit.indirect.count} * CommandWords * sizeof(uint32_t);
		if (m_mesh_draw_commands == nullptr || m_mesh_draw_commands->Size() < size) {
			if (m_mesh_draw_commands != nullptr) {
				// (The list may still read the old one.)
				m_context.GetCommandScheduler().DeferOperation([old = std::move(m_mesh_draw_commands)]() mutable { old.reset(); });
			}
			m_mesh_draw_commands = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(), MemoryUsage::DeviceLocal, 0,
			                                          std::max<uint64_t>(size, 4096));
			m_mesh_draw_commands->SetName("indirect mesh draw records");
		}
		// D3D12 limits a mesh dispatch to 65535 groups per dimension and 2^22 in total (MeshGroupCount).
		const auto&    mesh_info  = vs_input_info.mesh;
		auto&          kernels    = m_context.GetComputeKernels();
		const auto     base       = indirect_offset & ~uint64_t {15}; // (root descriptor alignment)
		const uint32_t constants[] {static_cast<uint32_t>((indirect_offset - base) / 4),
		                            emit.indirect.count,
		                            emit.indirect.stride / 4,
		                            index_source.guest_element_size,
		                            draw.index_count,
		                            mesh_info.InputPrimitiveSize(),
		                            mesh_info.primitives_per_group * mesh_info.InputPrimitiveStep(),
		                            D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION,
		                            D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION,
		                            1u << 22u,
		                            static_cast<uint32_t>(mesh_index_data),
		                            static_cast<uint32_t>(mesh_index_data >> 32u)};
		ComputeKernels::Bindings records;
		records.input        = indirect_buffer;
		records.input_offset = base;
		records.output       = m_mesh_draw_commands.get();
		records.constants    = constants;
		kernels.Dispatch(buffer, kernels.Get(GPU_TILER_MESH_RECORDS_SPV), records, (emit.indirect.count + 63u) / 64u, 1, 1);
		indirect_buffer    = m_mesh_draw_commands.get();
		indirect_offset    = 0;
		indirect_signature = MeshDrawSignature(pipeline);
		indirect_buffer->Use(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
	} else if (indirect_buffer != nullptr && indirect_fans) {
		// Fans as triangle lists: the kernel's records (each after its runtime data, which a pipeline without it skips) and indices.
		const auto fans = RecordIndirectFans(buffer, draw, emit, *indirect_buffer, indirect_offset, index_binding,
		                                     index_source.guest_element_size, fan_restart);
		list->IASetIndexBuffer(&fans.indices);
		indirect_buffer    = fans.commands;
		indirect_offset    = fans.offset + (pipeline.layout.runtime_data ? 0u : 2u * sizeof(uint32_t));
		indirect_signature = DrawSignature(pipeline, true, 7u * sizeof(uint32_t));
	} else if (indirect_buffer != nullptr) {
		const uint32_t words = draw.indexed ? 5u : 4u;
		if (pipeline.layout.runtime_data) {
			const uint64_t size = uint64_t {emit.indirect.count} * (words + 2u) * sizeof(uint32_t);
			if (m_draw_records == nullptr || m_draw_records->Size() < size) {
				if (m_draw_records != nullptr) {
					// (The list may still read the old one.)
					m_context.GetCommandScheduler().DeferOperation([old = std::move(m_draw_records)]() mutable { old.reset(); });
				}
				m_draw_records = std::make_unique<Buffer>(m_context.GetGraphics(), m_context.GetCommandScheduler(),
				                                          MemoryUsage::DeviceLocal, 0, std::max<uint64_t>(size, 4096));
				m_draw_records->SetName("indirect draw records");
			}
			auto&          kernels    = m_context.GetComputeKernels();
			const auto     base       = indirect_offset & ~uint64_t {15}; // (root descriptor alignment)
			const uint32_t constants[] {static_cast<uint32_t>((indirect_offset - base) / 4), emit.indirect.count,
			                            emit.indirect.stride / 4, draw.indexed ? 1u : 0u};
			ComputeKernels::Bindings records;
			records.input        = indirect_buffer;
			records.input_offset = base;
			records.output       = m_draw_records.get();
			records.constants    = constants;
			kernels.Dispatch(buffer, kernels.Get(GPU_TILER_DRAW_RECORDS_SPV), records, (emit.indirect.count + 63u) / 64u, 1, 1);
			indirect_buffer = m_draw_records.get();
			indirect_offset = 0;
			indirect_signature = DrawSignature(pipeline, draw.indexed, (words + 2u) * sizeof(uint32_t));
		} else {
			indirect_signature = DrawSignature(pipeline, draw.indexed, emit.indirect.stride);
		}
		indirect_buffer->Use(buffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
	}
	auto&      trace = D3D12::GetGpuTrace();
	const auto slot  = trace.Begin(list, &pipeline.trace);
	list->SetPipelineState(pipeline.pipeline);
	const int32_t occlusion_query = occlusion_queries.Begin(list);
	if (mesh && indirect_signature != nullptr) {
		list->ExecuteIndirect(indirect_signature, emit.indirect.count, indirect_buffer->Resource(), indirect_offset, nullptr, 0);
	} else if (mesh) {
		buffer.MeshHandle()->DispatchMesh(mesh_groups, draw.instance_count, 1);
	} else if (tessellation) {
		// The domain draw: the TES reads its domain point and its patch's record.
		m_tess_records->Use(buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
		m_tess_output->Use(buffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_INDEX_BUFFER |
		                               D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
		const auto parameter = pipeline.layout.TessScratchParameter();
		list->SetGraphicsRootShaderResourceView(parameter, tess.params_address);
		list->SetGraphicsRootShaderResourceView(parameter + 1, m_tess_records->GpuAddress());
		list->SetGraphicsRootShaderResourceView(parameter + 2, m_tess_output->GpuAddress() + uint64_t {tess.point_base} * sizeof(uint32_t));
		const D3D12_INDEX_BUFFER_VIEW view {m_tess_output->GpuAddress() + uint64_t {tess.index_base} * sizeof(uint32_t),
		                                    static_cast<UINT>(uint64_t {tess.index_capacity} * sizeof(uint32_t)), DXGI_FORMAT_R32_UINT};
		list->IASetIndexBuffer(&view);
		list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		// The count is the scan kernel's (the record starts with the runtime data, which a pipeline without it skips).
		constexpr uint32_t RecordBytes = 7u * sizeof(uint32_t);
		const uint64_t     record      = uint64_t {tess.args} * sizeof(uint32_t) + (pipeline.layout.runtime_data ? 0u : 2u * sizeof(uint32_t));
		list->ExecuteIndirect(DrawSignature(pipeline, true, RecordBytes), 1, m_tess_output->Resource(), record, nullptr, 0);
	} else {
		list->IASetPrimitiveTopology(PrimitiveTopology(topology));
		const auto record = [&]() {
			if (indirect_signature != nullptr) {
				list->ExecuteIndirect(indirect_signature, emit.indirect.count, indirect_buffer->Resource(), indirect_offset,
				                      nullptr, 0);
			} else if (indexed) {
				list->DrawIndexedInstanced(count, draw.instance_count, 0, vertex_offset, emit.first_instance);
			} else {
				list->DrawInstanced(count, draw.instance_count, static_cast<uint32_t>(vertex_offset), emit.first_instance);
			}
		};
		record();
		if (back_pass != nullptr) {
			// The back faces, with their stencil values.
			list->SetPipelineState(back_pass->pipeline);
			list->OMSetStencilRef(back_faces.stencil_front.reference);
			buffer.GetDrawState().stencil_ref = back_faces.stencil_front.reference;
			record();
		}
	}
	occlusion_queries.End(list, occlusion_query);
	trace.End(list, slot);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DrawInstances, draw.instance_count);

	if (writes_memory) {
		// Later work reads what this draw wrote.
		buffer.GlobalMemoryBarrier();
	}
	m_read_only_depth = {};
	LogSnapshot(m_context, m_targets);
}

} // namespace Libs::Graphics
