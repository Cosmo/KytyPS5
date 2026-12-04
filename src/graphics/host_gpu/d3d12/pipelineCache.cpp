#include "graphics/host_gpu/d3d12/pipelineCache.h"

#include "common/assert.h"
#include "common/compileActivity.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/pipelinePrewarm.h"
#include "common/profiler.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/shader/recompiler/HostShaderFeatures.h"
#include "graphics/host_gpu/d3d12/d3d12Common.h"
#include "graphics/host_gpu/d3d12/descriptorHeap.h"
#include "graphics/host_gpu/d3d12/formats.h"
#include "graphics/host_gpu/d3d12/graphicContext.h"
#include "graphics/host_gpu/d3d12/render.h"
#include "graphics/host_gpu/d3d12/selfTest.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/renderDraw.h"
#include "graphics/shader/recompiler/ir/MeshEmulation.h"
#include "graphics/shader/recompiler/ir/TessEmulation.h"
#include "graphics/shader/rectListShader.h"
#include "xbox/lazyCounters.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <fmt/format.h>
#include <string>
#include <type_traits>
#include <xxhash.h>

namespace Libs::Graphics {

namespace IR = ShaderRecompiler::IR;

namespace {

// Adds its lifetime to one of upstream's time counters (common/debugCounters.h) without counting another shader or pipeline: the steps D3D12
// adds to them, the translation of a shader to DXIL and the linking of a pipeline's shaders. The compile notice shows them as shader work.
class CompileStepTimer {
public:
	explicit CompileStepTimer(Common::DebugCounters::Counter duration)
	    : m_duration(duration), m_start(Common::DebugCounters::Enabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {}) {}
	~CompileStepTimer() {
		if (m_start != std::chrono::steady_clock::time_point {}) {
			Common::DebugCounters::Add(m_duration, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
			                                                                std::chrono::steady_clock::now() - m_start)
			                                                                .count()));
		}
	}
	CompileStepTimer(const CompileStepTimer&)            = delete;
	CompileStepTimer& operator=(const CompileStepTimer&) = delete;

private:
	Common::DebugCounters::Counter        m_duration;
	std::chrono::steady_clock::time_point m_start;
	Common::CompileActivity::Scope        m_activity {Common::CompileActivity::Kind::Shader};
};

// As in the Vulkan build, AMD GPUs run the guest's float min/max as their own instructions: vendor 0x1002, and the Xbox, whose adapter reports
// Microsoft's vendor (0x1414) for its AMD GPU (software adapters are not used). Here the shaders also pass through DXIL, so a check on the device
// confirms the results first; otherwise the min/max stay emulated.
bool NativeFloatMinMax(GraphicContext& graphics, const D3D12::DxilCompiler& compiler) {
	if (graphics.vendor_id != 0x1002u && graphics.vendor_id != 0x1414u) {
		return false;
	}
	const bool exact = D3D12::NativeFloatMinMaxExact(graphics, compiler);
	Log::WriteToConsoleAndLog(exact ? "D3D12: float min/max run as the GPU's own instructions\n"
	                                : "D3D12: float min/max stay emulated (the GPU's own instructions differ from the guest's)\n");
	return exact;
}

HostShaderLimits ShaderLimits(GraphicContext& graphics, const D3D12::DxilCompiler& compiler) {
	D3D12_FEATURE_DATA_D3D12_OPTIONS1 options {};
	D3D12::Check(graphics.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options,
	                                                  sizeof(options)),
	             "query wave lane counts");
	return {
	    // Guest wave64 compute needs a host that runs every wave with 64 lanes.
	    .compute_wave64         = options.WaveLaneCountMin >= 64,
	    .subgroup_size          = options.WaveLaneCountMin,
	    .max_viewport_width     = D3D12_VIEWPORT_BOUNDS_MAX,
	    .max_viewport_height    = D3D12_VIEWPORT_BOUNDS_MAX,
	    .mesh_shader_enabled    = graphics.mesh_shaders && compiler.SupportsMeshShaders(),
	    // Without mesh shaders, merged geometry programs run as compute shaders.
	    .mesh_compute_emulation = true,
	    // D3D12 fixes the mesh shader limits.
	    .max_mesh_invocations   = 128,
	    .max_mesh_group_size_x  = 128,
	    .max_mesh_vertices      = 256,
	    .max_mesh_primitives    = 256,
	    .max_mesh_shared_memory = 28 * 1024,
	    // D3D12 allows 32 KiB of group shared memory; a program that needs more keeps its shared memory in a buffer.
	    .max_compute_shared_memory = D3D12_CS_TGSM_REGISTER_COUNT * sizeof(uint32_t),
	    .native_float_min_max      = NativeFloatMinMax(graphics, compiler),
	    .relaxed_float             = Config::RelaxedShaderFloatEnabled(),
	};
}

RootLayout::RangeType RangeTypeOf(const IR::CompiledShaderInfo& program,
                                  IR::DescriptorBindingKind     kind) {
	if (kind == IR::DescriptorBindingKind::Samplers) {
		return RootLayout::RangeType::Sampler;
	}
	// Buffers the program only reads are declared NonWritable, which spirv_to_dxil emits as SRVs.
	return IR::ImageBindingResourceClass(kind) == IR::ImageResourceClass::Sampled ||
	               IR::IsReadOnlyBufferBinding(program.info, kind)
	           ? RootLayout::RangeType::Srv
	           : RootLayout::RangeType::Uav;
}

void Mix(std::size_t& hash, std::size_t value) {
	hash ^= value + static_cast<std::size_t>(0x9e3779b97f4a7c15ull) + (hash << 6u) + (hash >> 2u);
}

void UnsupportedOnce(const std::string& what) {
	static std::mutex           mutex;
	static std::set<std::string> reported;
	std::lock_guard             lock(mutex);
	if (reported.insert(what).second) {
		Log::WriteToConsoleAndLog(fmt::format("D3D12: {} is not supported; the draws that need it are skipped\n", what));
	}
}

void WarnOnce(std::atomic_bool& warned, const char* message) {
	if (!warned.exchange(true, std::memory_order_relaxed)) {
		LOGF("D3D12: %s\n", message);
		std::printf("Warning: D3D12: %s\n", message);
	}
}

D3D12_COMPARISON_FUNC ComparisonFunc(vk::CompareOp op) {
	switch (op) {
		case vk::CompareOp::eNever: return D3D12_COMPARISON_FUNC_NEVER;
		case vk::CompareOp::eLess: return D3D12_COMPARISON_FUNC_LESS;
		case vk::CompareOp::eEqual: return D3D12_COMPARISON_FUNC_EQUAL;
		case vk::CompareOp::eLessOrEqual: return D3D12_COMPARISON_FUNC_LESS_EQUAL;
		case vk::CompareOp::eGreater: return D3D12_COMPARISON_FUNC_GREATER;
		case vk::CompareOp::eNotEqual: return D3D12_COMPARISON_FUNC_NOT_EQUAL;
		case vk::CompareOp::eGreaterOrEqual: return D3D12_COMPARISON_FUNC_GREATER_EQUAL;
		case vk::CompareOp::eAlways: return D3D12_COMPARISON_FUNC_ALWAYS;
	}
	EXIT("D3D12: unknown compare op %d\n", static_cast<int>(op));
	return D3D12_COMPARISON_FUNC_ALWAYS;
}

D3D12_STENCIL_OP StencilOp(vk::StencilOp op) {
	switch (op) {
		case vk::StencilOp::eKeep: return D3D12_STENCIL_OP_KEEP;
		case vk::StencilOp::eZero: return D3D12_STENCIL_OP_ZERO;
		case vk::StencilOp::eReplace: return D3D12_STENCIL_OP_REPLACE;
		case vk::StencilOp::eIncrementAndClamp: return D3D12_STENCIL_OP_INCR_SAT;
		case vk::StencilOp::eDecrementAndClamp: return D3D12_STENCIL_OP_DECR_SAT;
		case vk::StencilOp::eInvert: return D3D12_STENCIL_OP_INVERT;
		case vk::StencilOp::eIncrementAndWrap: return D3D12_STENCIL_OP_INCR;
		case vk::StencilOp::eDecrementAndWrap: return D3D12_STENCIL_OP_DECR;
	}
	EXIT("D3D12: unknown stencil op %d\n", static_cast<int>(op));
	return D3D12_STENCIL_OP_KEEP;
}

D3D12_DEPTH_STENCILOP_DESC StencilFace(const vk::StencilOpState& state) {
	return {StencilOp(state.failOp), StencilOp(state.depthFailOp), StencilOp(state.passOp),
	        ComparisonFunc(state.compareOp)};
}

D3D12_DEPTH_STENCIL_DESC1 DepthStencilDesc(const RenderDepthInfo&        depth,
                                           const PipelineRenderingState& rendering) {
	D3D12_DEPTH_STENCIL_DESC1 desc {};
	desc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
	desc.DepthFunc      = D3D12_COMPARISON_FUNC_ALWAYS;
	desc.FrontFace      = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
	                       D3D12_COMPARISON_FUNC_ALWAYS};
	desc.BackFace       = desc.FrontFace;
	if (rendering.depth_format != vk::Format::eUndefined && depth.depth_test_enable) {
		desc.DepthEnable    = TRUE;
		desc.DepthWriteMask = depth.depth_write_enable ? D3D12_DEPTH_WRITE_MASK_ALL
		                                               : D3D12_DEPTH_WRITE_MASK_ZERO;
		desc.DepthFunc      = ComparisonFunc(depth.depth_compare_op);
	}
	if (rendering.stencil_format != vk::Format::eUndefined && depth.stencil_test_enable) {
		const auto& front = depth.stencil_front;
		const auto& back  = depth.stencil_back;
		// One pair of masks for both faces: a draw whose faces differ in them is drawn once per face (RenderExecutor).
		desc.StencilEnable    = TRUE;
		desc.StencilReadMask  = static_cast<UINT8>(front.compareMask);
		desc.StencilWriteMask = static_cast<UINT8>(front.writeMask);
		desc.FrontFace        = StencilFace(front);
		desc.BackFace         = StencilFace(back);
	}
	desc.DepthBoundsTestEnable =
	    rendering.depth_format != vk::Format::eUndefined && depth.depth_bounds_test_enable;
	return desc;
}

bool operator==(const D3D12_DEPTH_STENCILOP_DESC& a, const D3D12_DEPTH_STENCILOP_DESC& b) {
	return a.StencilFailOp == b.StencilFailOp && a.StencilDepthFailOp == b.StencilDepthFailOp &&
	       a.StencilPassOp == b.StencilPassOp && a.StencilFunc == b.StencilFunc;
}

bool operator==(const D3D12_DEPTH_STENCIL_DESC1& a, const D3D12_DEPTH_STENCIL_DESC1& b) {
	return a.DepthEnable == b.DepthEnable && a.DepthWriteMask == b.DepthWriteMask &&
	       a.DepthFunc == b.DepthFunc && a.StencilEnable == b.StencilEnable &&
	       a.StencilReadMask == b.StencilReadMask && a.StencilWriteMask == b.StencilWriteMask &&
	       a.FrontFace == b.FrontFace && a.BackFace == b.BackFace &&
	       a.DepthBoundsTestEnable == b.DepthBoundsTestEnable;
}

// `alpha` selects the factor of the alpha channel, where D3D12 only accepts alpha factors.
D3D12_BLEND BlendFactor(uint32_t factor, bool alpha, bool alpha_blend_factor) {
	using F = Prospero::BlendFactor;
	switch (static_cast<F>(factor)) {
		case F::kZero: return D3D12_BLEND_ZERO;
		case F::kOne: return D3D12_BLEND_ONE;
		case F::kSrcColor: return alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
		case F::kOneMinusSrcColor: return alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
		case F::kSrcAlpha: return D3D12_BLEND_SRC_ALPHA;
		case F::kOneMinusSrcAlpha: return D3D12_BLEND_INV_SRC_ALPHA;
		case F::kDstAlpha: return D3D12_BLEND_DEST_ALPHA;
		case F::kOneMinusDstAlpha: return D3D12_BLEND_INV_DEST_ALPHA;
		case F::kDstColor: return alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
		case F::kOneMinusDstColor:
			return alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
		case F::kSrcAlphaSaturate: return D3D12_BLEND_SRC_ALPHA_SAT;
		case F::kConstantColor: return D3D12_BLEND_BLEND_FACTOR;
		case F::kOneMinusConstantColor: return D3D12_BLEND_INV_BLEND_FACTOR;
		case F::kSrc1Color: return alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
		case F::kOneMinusSrc1Color:
			return alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
		case F::kSrc1Alpha: return D3D12_BLEND_SRC1_ALPHA;
		case F::kOneMinusSrc1Alpha: return D3D12_BLEND_INV_SRC1_ALPHA;
		case F::kConstantAlpha:
		case F::kOneMinusConstantAlpha: {
			const bool inverse = static_cast<F>(factor) == F::kOneMinusConstantAlpha;
			// The alpha channel of the blend factor is the constant alpha.
			if (alpha || !alpha_blend_factor) {
				if (!alpha) {
					static std::atomic_bool warned = false;
					WarnOnce(warned, "constant alpha blend factors of color channels use the constant color, "
					                 "set to the constant's alpha where the draw needs no constant color");
				}
				return inverse ? D3D12_BLEND_INV_BLEND_FACTOR : D3D12_BLEND_BLEND_FACTOR;
			}
			return inverse ? D3D12_BLEND_INV_ALPHA_FACTOR : D3D12_BLEND_ALPHA_FACTOR;
		}
	}
	EXIT("D3D12: unknown blend factor %u\n", factor);
	return D3D12_BLEND_ZERO;
}

D3D12_BLEND_OP BlendOp(uint32_t op) {
	switch (static_cast<Prospero::BlendOp>(op)) {
		case Prospero::BlendOp::kAdd: return D3D12_BLEND_OP_ADD;
		case Prospero::BlendOp::kSubtract: return D3D12_BLEND_OP_SUBTRACT;
		case Prospero::BlendOp::kMin: return D3D12_BLEND_OP_MIN;
		case Prospero::BlendOp::kMax: return D3D12_BLEND_OP_MAX;
		case Prospero::BlendOp::kReverseSubtract: return D3D12_BLEND_OP_REV_SUBTRACT;
	}
	EXIT("D3D12: unknown blend op %u\n", op);
	return D3D12_BLEND_OP_ADD;
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyType(vk::PrimitiveTopology topology) {
	switch (topology) {
		case vk::PrimitiveTopology::ePointList: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
		case vk::PrimitiveTopology::eLineList:
		case vk::PrimitiveTopology::eLineStrip: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
		case vk::PrimitiveTopology::eTriangleList:
		case vk::PrimitiveTopology::eTriangleStrip:
		case vk::PrimitiveTopology::ePatchList: // rect lists: triangles expanded by a GS
			return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		default: EXIT("D3D12: unsupported topology %d\n", static_cast<int>(topology));
	}
	return D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
}

DXGI_FORMAT DepthViewFormat(const PipelineRenderingState& rendering) {
	const auto format = rendering.depth_format != vk::Format::eUndefined ? rendering.depth_format
	                                                                     : rendering.stencil_format;
	return format == vk::Format::eUndefined ? DXGI_FORMAT_UNKNOWN
	                                        : D3D12::GetFormatInfo(format).depth_view;
}

// A pipeline state stream subobject (d3dx12's CD3DX12_PIPELINE_STATE_STREAM_SUBOBJECT).
template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename T>
struct alignas(void*) StreamSubobject {
	D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
	T                                   value {};
};

// Stream subobjects are used for the depth bounds test, which the plain desc lacks.
struct GraphicsPipelineStream {
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, D3D12_SHADER_BYTECODE>          vs;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS, D3D12_SHADER_BYTECODE>          gs;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE>          ps;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC>            blend;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC>
	    rasterizer;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1, D3D12_DEPTH_STENCIL_DESC1>
	    depth_stencil;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC>
	    input_layout;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE,
	                D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>
	    strip_cut;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY,
	                D3D12_PRIMITIVE_TOPOLOGY_TYPE>
	    topology;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS,
	                D3D12_RT_FORMAT_ARRAY>
	    render_targets;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT>
	    depth_format;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> samples;
};

// Mesh shader pipelines have no input assembler state.
struct MeshPipelineStream {
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE>          ms;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE>          ps;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC>            blend;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC>
	    rasterizer;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1, D3D12_DEPTH_STENCIL_DESC1>
	    depth_stencil;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS,
	                D3D12_RT_FORMAT_ARRAY>
	    render_targets;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT>
	    depth_format;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> samples;
};

struct ComputePipelineStream {
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root;
	StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS, D3D12_SHADER_BYTECODE>          cs;
};

D3D12_SHADER_BYTECODE Bytecode(const D3D12::DxilShader& shader) {
	return {shader.bytecode.data(), shader.bytecode.size()};
}

// A pipeline library name: a hash of everything the pipeline description contains, so a saved
// pipeline is only found for an identical description.
class PipelineName {
public:
	template <typename T>
	void Add(T value) {
		m_parts.push_back(static_cast<uint64_t>(value));
	}
	void Add(float value) { Add(std::bit_cast<uint32_t>(value)); }
	void Add(const D3D12_SHADER_BYTECODE& code) {
		Add(code.BytecodeLength == 0 ? 0 : XXH3_64bits(code.pShaderBytecode, code.BytecodeLength));
	}
	[[nodiscard]] std::wstring Get(wchar_t kind) const {
		wchar_t name[32] {};
		std::swprintf(name, std::size(name), L"%c%016llx", kind,
		              static_cast<unsigned long long>(
		                  XXH3_64bits(m_parts.data(), m_parts.size() * sizeof(uint64_t))));
		return name;
	}

private:
	std::vector<uint64_t> m_parts;
};

template <typename Stream>
std::wstring GraphicsPipelineName(const Stream&                             stream,
                                  std::span<const D3D12_INPUT_ELEMENT_DESC> elements,
                                  uint64_t                                  root_layout_hash) {
	constexpr bool mesh = std::is_same_v<Stream, MeshPipelineStream>;
	PipelineName   name;
	name.Add(root_layout_hash);
	if constexpr (mesh) {
		name.Add(stream.ms.value);
	} else {
		name.Add(stream.vs.value);
		name.Add(stream.gs.value);
	}
	name.Add(stream.ps.value);
	const auto& blend = stream.blend.value;
	name.Add(blend.AlphaToCoverageEnable);
	name.Add(blend.IndependentBlendEnable);
	for (const auto& target: blend.RenderTarget) {
		name.Add(target.BlendEnable);
		name.Add(target.LogicOpEnable);
		name.Add(target.SrcBlend);
		name.Add(target.DestBlend);
		name.Add(target.BlendOp);
		name.Add(target.SrcBlendAlpha);
		name.Add(target.DestBlendAlpha);
		name.Add(target.BlendOpAlpha);
		name.Add(target.LogicOp);
		name.Add(target.RenderTargetWriteMask);
	}
	name.Add(stream.sample_mask.value);
	const auto& rasterizer = stream.rasterizer.value;
	name.Add(rasterizer.FillMode);
	name.Add(rasterizer.CullMode);
	name.Add(rasterizer.FrontCounterClockwise);
	name.Add(rasterizer.DepthBias);
	name.Add(rasterizer.DepthBiasClamp);
	name.Add(rasterizer.SlopeScaledDepthBias);
	name.Add(rasterizer.DepthClipEnable);
	name.Add(rasterizer.MultisampleEnable);
	name.Add(rasterizer.AntialiasedLineEnable);
	name.Add(rasterizer.ForcedSampleCount);
	name.Add(rasterizer.ConservativeRaster);
	const auto& depth = stream.depth_stencil.value;
	name.Add(depth.DepthEnable);
	name.Add(depth.DepthWriteMask);
	name.Add(depth.DepthFunc);
	name.Add(depth.StencilEnable);
	name.Add(depth.StencilReadMask);
	name.Add(depth.StencilWriteMask);
	for (const auto& face: {depth.FrontFace, depth.BackFace}) {
		name.Add(face.StencilFailOp);
		name.Add(face.StencilDepthFailOp);
		name.Add(face.StencilPassOp);
		name.Add(face.StencilFunc);
	}
	name.Add(depth.DepthBoundsTestEnable);
	name.Add(elements.size());
	for (const auto& element: elements) {
		name.Add(element.SemanticIndex);
		name.Add(element.Format);
		name.Add(element.InputSlot);
		name.Add(element.AlignedByteOffset);
		name.Add(element.InputSlotClass);
		name.Add(element.InstanceDataStepRate);
	}
	if constexpr (!mesh) {
		name.Add(stream.strip_cut.value);
		name.Add(stream.topology.value);
	}
	name.Add(stream.render_targets.value.NumRenderTargets);
	for (const auto format: stream.render_targets.value.RTFormats) {
		name.Add(format);
	}
	name.Add(stream.depth_format.value);
	name.Add(stream.samples.value.Count);
	name.Add(stream.samples.value.Quality);
	return name.Get(mesh ? L'M' : L'G');
}

} // namespace

void RootLayout::Add(const IR::CompiledShaderInfo& program, bool program_runtime_data) {
	push_constants = push_constants || UsesPushConstants(program);
	runtime_data   = runtime_data || program_runtime_data;
	// Guest memory by address: through the descriptor heap, or the guest buffer table.
	const bool table = ShaderRecompiler::GetHostShaderFeatures().guest_pointer_table;
	// (Resident image heaps read their slot words by address too.)
	const bool reads_address = program.info.uses_dma || program.info.uses_device_address || program.info.uses_image_heap;
	heap_indexing = heap_indexing || (reads_address && !table);
	guest_table   = guest_table || (reads_address && table);
	// The lock words of emulated 64-bit image atomics are in the guest buffer table too.
	if (ShaderRecompiler::GetHostShaderFeatures().image_atomic64_lock) {
		guest_table = guest_table || std::ranges::any_of(program.info.images, [](const IR::ImageResource& image) { return image.atomic64; });
	}
	// (So are those of 64-bit buffer and group shared memory atomics.)
	if (ShaderRecompiler::GetHostShaderFeatures().int64_atomics_lock) {
		guest_table = guest_table || program.info.buffer_int64_atomics || program.info.shared_int64_atomics;
	}
	// The image heap's arrays, which the SPIR-V emitter's DefineDescriptors declares per kind.
	for (const auto& image: program.info.images) {
		if (image.heap && image.indirect_resources.empty()) {
			image_heap_kinds |= uint64_t {1} << IR::ImageBindingIndex(*IR::DescriptorBindingForImage(image));
		}
	}
	// The bindings in kind order, each sized as the SPIR-V emitter's DefineDescriptors declares
	// it: buffers, images and samplers are arrays, every other kind is a single descriptor.
	for (auto mask = program.bindings.descriptor_mask; mask != 0; mask &= mask - 1) {
		const auto index = std::countr_zero(mask);
		const auto kind  = static_cast<IR::DescriptorBindingKind>(index);
		const auto count = program.bindings.descriptor_counts[index];
		EXIT_IF(count == 0);
		const Range range {IR::NativeBinding(program.stage, kind), count,
		                   RangeTypeOf(program, kind)};
		(range.type == RangeType::Sampler ? samplers : views).push_back(range);
		if (HasComparisonSamplers(program, kind)) {
			samplers.push_back({range.space + D3D12::ComparisonSamplerSpaceOffset, count,
			                    RangeType::Sampler});
		}
	}
}

bool UsesPushConstants(const IR::CompiledShaderInfo& program) {
	// (A pixel program that writes the object and primitive IDs reads the object ID from the first push dword.)
	return program.bindings.UsesPushData() || program.stage == ShaderType::Mesh ||
	       std::ranges::any_of(program.info.outputs, [](const auto& output) { return output.kind == IR::StageOutputKind::ObjectPrimitiveId; });
}

bool HasComparisonSamplers(const IR::CompiledShaderInfo& program, IR::DescriptorBindingKind kind) {
	return kind == IR::DescriptorBindingKind::Samplers &&
	       std::ranges::any_of(program.info.samplers,
	                           [](const IR::SamplerResource& sampler) { return sampler.depth_compare; });
}

std::size_t PipelineCache::RootLayoutHash::operator()(const RootLayout& layout) const {
	std::size_t hash = 0;
	for (const auto* ranges: {&layout.views, &layout.samplers}) {
		Mix(hash, ranges->size());
		for (const auto& range: *ranges) {
			Mix(hash, range.space);
			Mix(hash, range.count);
			Mix(hash, static_cast<std::size_t>(range.type));
		}
	}
	Mix(hash, (layout.push_constants ? 1u : 0u) | (layout.runtime_data ? 2u : 0u) |
	              (layout.graphics ? 4u : 0u) | (layout.heap_indexing ? 8u : 0u) |
	              (layout.guest_table ? 16u : 0u) |
	              (static_cast<uint32_t>(layout.mesh_scratch) << 5u) |
	              (static_cast<uint32_t>(layout.tess_scratch) << 7u));
	// (Only where there is one: the names of the other pipelines in the driver's library stay.)
	if (layout.image_heap_kinds != 0) {
		Mix(hash, static_cast<std::size_t>(layout.image_heap_kinds));
	}
	return hash;
}

bool PipelineCache::GraphicsKey::operator==(const GraphicsKey& other) const {
	return state == other.state && depth_stencil == other.depth_stencil &&
	       depth_bias == other.depth_bias && depth_bias_clamp == other.depth_bias_clamp &&
	       slope_scaled == other.slope_scaled && strip_cut == other.strip_cut && depth_in_shader == other.depth_in_shader;
}

std::size_t PipelineCache::GraphicsKeyHash::operator()(const GraphicsKey& key) const {
	auto        hash = GraphicsPipelineKeyHash {}(key.state);
	const auto& ds   = key.depth_stencil;
	Mix(hash, ds.DepthEnable | (ds.DepthWriteMask << 1u) | (ds.DepthFunc << 2u) |
	              (ds.StencilEnable << 6u) | (ds.DepthBoundsTestEnable << 7u) |
	              (ds.StencilReadMask << 8u) | (ds.StencilWriteMask << 16u));
	for (const auto& face: {ds.FrontFace, ds.BackFace}) {
		Mix(hash, face.StencilFailOp | (face.StencilDepthFailOp << 4u) |
		              (face.StencilPassOp << 8u) | (face.StencilFunc << 12u));
	}
	Mix(hash, static_cast<uint32_t>(key.depth_bias));
	Mix(hash, std::hash<float> {}(key.depth_bias_clamp));
	Mix(hash, std::hash<float> {}(key.slope_scaled));
	Mix(hash, key.strip_cut);
	Mix(hash, key.depth_in_shader ? 1u : 0u);
	return hash;
}

PipelineCache::PipelineCache(GraphicContext& graphics, IR::ImageHeapSource* image_heap)
    : m_graphics(graphics), m_compiler(graphics.device),
      m_programs(ShaderLimits(graphics, m_compiler), image_heap, graphics) {
	D3D12::Check(graphics.device->QueryInterface(IID_PPV_ARGS(&m_device)),
	             "query ID3D12Device2");
	// Shaders can only index the descriptor heap from shader model 6.6 (not on the Series X): below
	// it, guest memory is read through a table of buffers. (Set before any shader is translated.)
	auto features                = ShaderRecompiler::GetHostShaderFeatures();
	features.guest_pointer_table = !m_compiler.SupportsHeapIndexing();
	{
		// A program of 32 lanes runs in a wave of up to WaveLaneCountMax lanes (64 on the Series X), where its active lanes can all be
		// past the first 32: the first active lane then has to be looked for in all of them (a waterfall loop that reads an inactive
		// lane never ends and hangs the GPU).
		D3D12_FEATURE_DATA_D3D12_OPTIONS1 options {};
		// (With the Xbox's limits on another GPU the shaders are the Xbox's too, although the waves here stay narrow.)
		features.wave32_in_wider_waves =
		    FAILED(graphics.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options, sizeof(options))) ||
		    options.WaveLaneCountMax > 32 || Config::XboxGpuLimitsEnabled();
	}
	features.native_float_min_max_compute_only = true; // (NativeFloatMinMax checks with a compute program)
	features.lane_shuffle_loop   = !m_compiler.SupportsDivergentLaneIndex(); // (below shader model 6.7 a lane shuffle needs the same lane number in every lane)
	features.indirect_mesh_parameters_in_push_data = true; // (no task shaders: RenderExecutor::ExecutePreparedDraw)
	features.wave_ops_without_helper_lanes = !m_compiler.SupportsHelperLanesInWaveOps();
	features.sample_offset_by_coordinates = true; // texel offsets the shader computes (Vulkan's maintenance8 is not available here)
	features.vertex_formats_as_integers   = true; // scaled and 10:10:10:2 SNORM vertex input (D3D12::VertexFormat)
	features.unnormalized_samplers_in_shader = true; // D3D12 samplers have no unnormalized coordinates
	features.sample_compare_without_bias_grad = !m_compiler.SupportsCompareBiasGrad();
	features.integer_sample_as_fetch          = true; // (DXIL samples float, unorm and snorm resources only)
	features.storage_images_as_arrays         = true; // (a 1D or 2D storage view starts at the first layer: Image::UnorderedAccessView)
	features.realtime_clock_placeholder       = true; // (no shader clock in DXIL)
	features.speculative_buffer_loads         = true; // (buffer views read 0 past their end: far fewer blocks for the driver to compile)
	features.tess_compute_emulation           = true; // (the Series X's tessellator emits no domain points: compute passes on both devices, one path)
	features.compute_lod_from_quads           = !m_compiler.SupportsComputeDerivatives(); // (derivatives in compute shaders: shader model 6.6)
	features.point_size_parameter             = true; // (D3D12 has no point sizes: GeometryStage::PointSquares)
	// 64-bit image atomics under a lock; they would need shader model 6.6 and its typed 64-bit atomics. (The lock words are in the
	// guest buffer table.)
	features.image_atomic64_lock = features.guest_pointer_table;
	features.int64_atomics_lock  = features.guest_pointer_table; // (buffers and group shared memory, likewise)
	ShaderRecompiler::SetHostShaderFeatures(features);
#if defined(KYTY_PLATFORM_UWP)
	// Constant-alpha blend factors fail at pipeline creation on the Xbox (E_INVALIDARG, guard G4): the constant color factors stand in.
	m_alpha_blend_factor = false;
#else
	D3D12_FEATURE_DATA_D3D12_OPTIONS13 options13 {};
	m_alpha_blend_factor =
	    SUCCEEDED(graphics.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS13, &options13,
	                                                   sizeof(options13))) &&
	    options13.AlphaBlendFactorSupported;
#endif
	InitializeDiskCache();
	Common::PipelinePrewarm::Detail::build_and_wait = [this](uint32_t workers) { BuildBeforeStart(workers); };
}

std::string PipelineCache::CacheSignature() const {
	// Kept across builds of the app, as upstream's (d58aefde4): the translations are keyed by their SPIR-V and the translator's
	// signature, and a pipeline's name holds its shaders' and root signature's hashes, so a build that translates or binds
	// differently looks up other entries. The number goes up when the file's layout changes.
	return fmt::format("KytyD3D12PC4:{}\n", m_compiler.CacheSignature());
}

// The cache file holds a u64 count of its pipelines, a u64 size and the saved translations
// (DxilCompiler), then the serialized pipeline library.
void PipelineCache::InitializeDiskCache() {
	m_cache_file = PipelineCacheFile("D3D12 pipeline cache", ".d3d12.bin", PipelineCacheFile::Builds::Any);
	if (!m_cache_file.Enabled()) {
		return;
	}
	// This driver removes the device in CreatePipelineLibrary. Read its pipeline records directly
	// from the cache payload so we don't keep another copy of the whole record section.
	const bool use_records = std::string_view(m_graphics.DeviceName()).starts_with("SraKmd");
	const auto payload = m_cache_file.Load(CacheSignature());
	if (!payload.empty()) {
		uint64_t         pipelines    = 0;
		uint64_t         translations = 0;
		constexpr size_t header       = sizeof(pipelines) + sizeof(translations);
		if (payload.size() >= header) {
			std::memcpy(&pipelines, payload.data(), sizeof(pipelines));
			std::memcpy(&translations, payload.data() + sizeof(pipelines), sizeof(translations));
		}
		const auto rest = std::span {payload}.subspan(std::min(payload.size(), header));
		if (payload.size() < header || translations > rest.size() ||
		    !m_compiler.LoadCache(rest.first(translations))) {
			m_cache_file.Log("invalidating the saved data (malformed)");
		} else {
			const auto library = rest.subspan(translations);
			if (use_records) {
				if (!library.empty() && ParseRecords(library)) {
					m_cache_file.Log("{} pipeline descriptions", m_file_records.size());
				}
				m_saved_pipelines = m_file_records.size();
			} else {
				m_library_data.assign(library.begin(), library.end());
				m_saved_pipelines = pipelines;
			}
			m_file_pipelines = pipelines;
			m_cache_file.Log("loaded {} bytes of translated shaders ({} pipelines)", translations,
			                 pipelines);
		}
	}

	if (use_records) {
		m_cache_file.Log("pipeline library off (this driver removes the device with one)");
		return;
	}
	D3D12::ComPtr<ID3D12Device1> device;
	if (FAILED(m_graphics.device->QueryInterface(IID_PPV_ARGS(&device)))) {
		m_cache_file.Log("pipeline libraries are not supported");
		return;
	}
	auto result = device->CreatePipelineLibrary(
	    m_library_data.empty() ? nullptr : m_library_data.data(), m_library_data.size(),
	    IID_PPV_ARGS(&m_library));
	if (FAILED(result) && !m_library_data.empty()) {
		// E.g. another driver version: the translations stay valid, the pipelines do not.
		m_cache_file.Log("driver rejected the saved pipelines (0x{:08x}); starting empty",
		                 static_cast<uint32_t>(result));
		m_library_data.clear();
		result = device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&m_library));
	}
	if (FAILED(result)) {
		m_cache_file.Log("pipeline library disabled (0x{:08x})", static_cast<uint32_t>(result));
		m_library.Reset();
		return;
	}
	if (!m_library_data.empty()) {
		m_cache_file.Log("loaded {} bytes of pipelines", m_library_data.size());
	}
}

void PipelineCache::Save() {
	// Draws and dispatches look their pipelines up under m_mutex: only the payload is made under it,
	// and the file is written after, so frames don't wait for the disk (as upstream's 1b7ea3680,
	// which writes on its store thread). Saves never overlap (ScheduleSave, the destructor).
	std::vector<uint8_t> payload;
	std::string          signature;
	uint64_t             pipelines = 0;
	uint64_t             changes   = 0;
	{
		Common::LockGuard lock(m_mutex);
		changes = m_changes.load();
		if (!m_cache_file.Enabled() || changes == m_saved_changes) {
			return;
		}
		const auto     translations = m_compiler.SaveCache();
		const uint64_t size         = translations.size();
		// The pipelines the file had, and those made since without it.
		pipelines = m_file_pipelines + m_compute_pipelines.size() + m_graphics_pipelines.size() - m_cached_pipelines;
		payload.resize(sizeof(pipelines) + sizeof(size));
		std::memcpy(payload.data(), &pipelines, sizeof(pipelines));
		std::memcpy(payload.data() + sizeof(pipelines), &size, sizeof(size));
		payload.insert(payload.end(), translations.begin(), translations.end());
		if (m_library != nullptr) {
			const auto offset       = payload.size();
			const auto library_size = m_library->GetSerializedSize();
			payload.resize(offset + library_size);
			if (FAILED(m_library->Serialize(payload.data() + offset, library_size))) {
				m_cache_file.Log("failed to serialize the pipeline library");
				payload.resize(offset);
			}
		} else {
			pipelines = AppendRecords(payload); // the pipelines' descriptions instead
			std::memcpy(payload.data(), &pipelines, sizeof(pipelines));
		}
		m_cache_file.Log("saving {} bytes of translated shaders and {} pipelines ({} were loaded)",
		                 translations.size(), m_compute_pipelines.size() + m_graphics_pipelines.size(),
		                 m_loaded_pipelines);
		signature = std::string(CacheSignature());
	}
	if (m_cache_file.Save(signature, payload)) {
		Common::LockGuard lock(m_mutex);
		m_saved_changes   = changes;
		m_saved_pipelines = pipelines;
	}
}

void PipelineCache::SaveWhenIdle() {
	// Pipelines are compiled in bursts (a game's start, new areas): the save follows one, in the
	// background. Frames don't wait for it; only a new pipeline meanwhile would.
	PrewarmTick();
	ScheduleSave(SAVE_IDLE_MS, SAVE_EVERY_MS);
}

// Saves in the background once nothing new has come for `idle_ms`, or `every_ms` after the last save: a game can compile for minutes
// without a pause (a start of hundreds of pipelines), presenting next to no frames, and the app can end without closing. Called at each
// present (SaveWhenIdle) and after each new pipeline (LoadOrCreate).
void PipelineCache::ScheduleSave(uint64_t idle_ms, uint64_t every_ms) {
	std::unique_lock schedule(m_save_schedule_mutex, std::try_to_lock);
	if (!schedule.owns_lock()) {
		return;
	}
	const auto     changes = m_changes.load();
	const uint64_t now     = GetTickCount64();
	if (m_last_save_ms == 0) {
		m_last_save_ms = now;
	}
	if (changes == 0 || changes == m_saved_changes || m_saving ||
	    (now - m_last_change_ms.load() < idle_ms && now - m_last_save_ms < every_ms)) {
		return;
	}
	m_last_save_ms = now;
	if (m_save_thread.joinable()) {
		m_save_thread.join(); // finished: m_saving is false
	}
	m_saving      = true;
	m_save_thread = std::thread([this] {
		Save();
		m_saving = false;
	});
}

// The features a DXIL shader requires (the container's SFI0 part), by name.
static std::string RequiredFeatures(const std::vector<uint8_t>& dxil) {
	static constexpr const char* names[] = {
	    "doubles", "raw/structured buffers (FL 10)", "UAVs at every stage (FL 11.1)",
	    "64 UAVs (FL 11.1)", "minimum precision", "11.1 double extensions", "11.1 shader extensions",
	    "level 9 comparison filtering", "tiled resources", "stencil ref", "inner coverage",
	    "typed UAV load formats", "ROVs", "viewport/RT array index from any stage", "wave ops",
	    "int64 ops", "view ID", "barycentrics", "native 16-bit ops", "shading rate",
	    "raytracing 1.1", "sampler feedback", "int64 atomics (typed)", "int64 atomics (groupshared)",
	    "derivatives in mesh/amplification", "resource descriptor heap indexing",
	    "sampler descriptor heap indexing", "wave MMA", "int64 atomics (heap)",
	    "advanced texture ops", "writable MSAA textures", "sample-compare gradient/bias",
	    "extended command info"};
	// DXBC header: fourCC, digest (16), version (4), size, part count; then the part offsets.
	const auto read32 = [&](size_t offset) {
		uint32_t value = 0;
		if (offset + sizeof(value) <= dxil.size()) {
			std::memcpy(&value, dxil.data() + offset, sizeof(value));
		}
		return value;
	};
	const auto parts = read32(28);
	for (uint32_t i = 0; i < parts; i++) {
		const auto part = read32(32 + 4 * i);
		if (read32(part) != 0x30494653u /* SFI0 */ || part + 16 > dxil.size()) {
			continue;
		}
		uint64_t flags = 0;
		std::memcpy(&flags, dxil.data() + part + 8, sizeof(flags));
		std::string text;
		for (size_t bit = 0; bit < 64; bit++) {
			if ((flags >> bit & 1u) != 0) {
				text += (text.empty() ? "" : ", ") +
				        (bit < std::size(names) ? std::string(names[bit]) : fmt::format("bit {}", bit));
			}
		}
		return text.empty() ? "none" : text;
	}
	return "unknown (no SFI0 part)";
}

ID3D12PipelineState* PipelineCache::LoadOrCreate(const std::wstring&                    name,
                                                 const D3D12_PIPELINE_STATE_STREAM_DESC& desc,
                                                 std::initializer_list<const D3D12::DxilShader*> shaders) {
	ID3D12PipelineState* pipeline = nullptr;
	if (m_library != nullptr &&
	    SUCCEEDED(m_library->LoadPipeline(name.c_str(), &desc, IID_PPV_ARGS(&pipeline)))) {
		m_loaded_pipelines++;
		return pipeline;
	}
	if (auto* prewarmed = TakePrewarmed(name); prewarmed != nullptr) {
		RecordPipeline(name, desc);
		return prewarmed;
	}
	const HRESULT result = [&] {
		std::lock_guard                    create_lock(m_create_mutex);
		Common::DebugCounters::ScopedTimer timer(Common::DebugCounters::Counter::PipelinesCreated,
		                                         Common::DebugCounters::Counter::PipelineCreateNs,
		                                         Common::DebugCounters::Peak::PipelineCreateNs);
		const Common::CompileActivity::Scope activity(Common::CompileActivity::Kind::Pipeline);
		return m_device->CreatePipelineState(&desc, IID_PPV_ARGS(&pipeline));
	}();
	if (FAILED(result)) {
		// The device's limits are the usual reason (the Xbox's UWP games get feature level 11.0). The pipeline is skipped, its shaders' required features
		// are reported and the shaders saved.
		std::string                           report;
		std::vector<std::span<const uint8_t>> dxil;
		for (const auto* shader: shaders) {
			if (shader != nullptr && !shader->bytecode.empty()) {
				report += fmt::format("  shader {} ({} bytes) requires: {}\n", dxil.size(), shader->bytecode.size(), RequiredFeatures(shader->bytecode));
				dxil.emplace_back(shader->bytecode);
			}
		}
		Log::WriteToConsoleAndLog(fmt::format("D3D12: CreatePipelineState failed (0x{:08x}); the draws that need this pipeline are skipped. Shaders saved to {}:\n{}",
		                                      static_cast<uint32_t>(result),
		                                      D3D12::SaveShaderDump(fmt::format("rejected_pipeline_{}", ++m_rejected_pipelines), dxil, {}), report));
		return nullptr;
	}
	// Fails only for a name already stored, which then describes another pipeline: the file
	// wouldn't change, so that's no reason to save it.
	if (m_library == nullptr || SUCCEEDED(m_library->StorePipeline(name.c_str(), pipeline))) {
		m_last_change_ms = GetTickCount64();
		m_changes++;
	}
	RecordPipeline(name, desc);
	ScheduleSave(UINT64_MAX, SAVE_EVERY_MS); // a long compile presents no frames (ScheduleSave)
	return pipeline;
}

namespace {

// The pointers in a stream this file builds; each kind of stream has a size of its own.
static_assert(sizeof(ComputePipelineStream) != sizeof(GraphicsPipelineStream) &&
              sizeof(ComputePipelineStream) != sizeof(MeshPipelineStream) &&
              sizeof(GraphicsPipelineStream) != sizeof(MeshPipelineStream));
struct StreamPointers {
	ID3D12RootSignature**                  root = nullptr;
	std::array<D3D12_SHADER_BYTECODE*, 3> code {};
	D3D12_INPUT_LAYOUT_DESC*               layout = nullptr;
};

StreamPointers PointersOf(std::vector<uint8_t>& stream) {
	StreamPointers pointers;
	if (stream.size() == sizeof(ComputePipelineStream)) {
		auto* s       = reinterpret_cast<ComputePipelineStream*>(stream.data());
		pointers.root = &s->root.value;
		pointers.code = {&s->cs.value, nullptr, nullptr};
	} else if (stream.size() == sizeof(GraphicsPipelineStream)) {
		auto* s         = reinterpret_cast<GraphicsPipelineStream*>(stream.data());
		pointers.root   = &s->root.value;
		pointers.code   = {&s->vs.value, &s->gs.value, &s->ps.value};
		pointers.layout = &s->input_layout.value;
	} else if (stream.size() == sizeof(MeshPipelineStream)) {
		auto* s       = reinterpret_cast<MeshPipelineStream*>(stream.data());
		pointers.root = &s->root.value;
		pointers.code = {&s->ms.value, &s->ps.value, nullptr};
	}
	return pointers;
}

// The records' part of the cache file: "KPR1", the three stream sizes, the blobs (hash, size, bytes), then the records (name, stream, root
// blob, three shader blobs, input elements).
constexpr uint32_t RecordsMagic = 0x3152504Bu;

class Writer {
public:
	explicit Writer(std::vector<uint8_t>& out): m_out(out) {}
	template <typename T>
	void Put(const T& value) {
		const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
		m_out.insert(m_out.end(), bytes, bytes + sizeof(T));
	}
	void Bytes(std::span<const uint8_t> bytes) {
		Put(static_cast<uint32_t>(bytes.size()));
		m_out.insert(m_out.end(), bytes.begin(), bytes.end());
	}

private:
	std::vector<uint8_t>& m_out;
};

class Reader {
public:
	explicit Reader(std::span<const uint8_t> data): m_data(data) {}
	template <typename T>
	bool Get(T& value) {
		if (m_data.size() - m_offset < sizeof(T)) {
			return false;
		}
		std::memcpy(&value, m_data.data() + m_offset, sizeof(T));
		m_offset += sizeof(T);
		return true;
	}
	bool Bytes(std::vector<uint8_t>& bytes) {
		uint32_t size = 0;
		if (!Get(size) || m_data.size() - m_offset < size) {
			return false;
		}
		bytes.assign(m_data.begin() + static_cast<ptrdiff_t>(m_offset), m_data.begin() + static_cast<ptrdiff_t>(m_offset + size));
		m_offset += size;
		return true;
	}

private:
	std::span<const uint8_t> m_data;
	size_t                   m_offset = 0;
};

} // namespace

ID3D12RootSignature* PipelineCache::RootSignatureFromBlob(uint64_t hash, std::span<const uint8_t> blob) {
	{
		std::lock_guard lock(m_record_mutex);
		if (const auto found = m_root_by_blob.find(hash); found != m_root_by_blob.end()) {
			found->second->AddRef();
			return found->second;
		}
	}
	ID3D12RootSignature* created = nullptr;
	if (FAILED(m_graphics.device->CreateRootSignature(0, blob.data(), blob.size(), IID_PPV_ARGS(&created)))) {
		return nullptr;
	}
	std::lock_guard lock(m_record_mutex);
	const auto [found, inserted] = m_root_by_blob.try_emplace(hash, created);
	if (!inserted) {
		created->Release(); // another thread made it meanwhile
	} else {
		m_root_blob_of[created] = hash; // (pipeline names hold it: RootBlobHash)
		if (m_library == nullptr && m_cache_file.Enabled()) {
			m_blobs.try_emplace(hash, blob.begin(), blob.end());
		}
	}
	found->second->AddRef(); // the caller's
	return found->second;
}

uint64_t PipelineCache::RootNameHash(const RootLayout& layout, ID3D12RootSignature* root) {
	auto            hash = static_cast<uint64_t>(RootLayoutHash {}(layout));
	std::lock_guard lock(m_record_mutex);
	if (const auto found = m_root_blob_of.find(root); found != m_root_blob_of.end()) {
		hash ^= found->second + 0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
	}
	return hash;
}

void PipelineCache::RecordPipeline(const std::wstring& name, const D3D12_PIPELINE_STATE_STREAM_DESC& desc) {
	if (m_library != nullptr || !m_cache_file.Enabled()) {
		return;
	}
	std::lock_guard lock(m_record_mutex);
	if (m_record_index.contains(name)) {
		return;
	}
	PipelineRecord record;
	record.name         = name;
	const auto* stream = static_cast<const uint8_t*>(desc.pPipelineStateSubobjectStream);
	record.stream.assign(stream, stream + desc.SizeInBytes);
	const auto pointers = PointersOf(record.stream);
	if (pointers.root == nullptr) {
		return;
	}
	const auto root = m_root_blob_of.find(*pointers.root);
	if (root == m_root_blob_of.end()) {
		return;
	}
	record.root_blob = root->second;
	for (size_t i = 0; i < pointers.code.size(); i++) {
		const auto* code = pointers.code[i];
		if (code == nullptr || code->BytecodeLength == 0) {
			continue;
		}
		const auto* bytes  = static_cast<const uint8_t*>(code->pShaderBytecode);
		record.shaders[i] = XXH3_64bits(bytes, code->BytecodeLength);
		m_blobs.try_emplace(record.shaders[i], bytes, bytes + code->BytecodeLength);
	}
	if (pointers.layout != nullptr && pointers.layout->NumElements != 0) {
		record.elements.assign(pointers.layout->pInputElementDescs, pointers.layout->pInputElementDescs + pointers.layout->NumElements);
	}
	m_record_index.emplace(name, m_records.size());
	m_records.push_back(std::move(record));
}

ID3D12PipelineState* PipelineCache::BuildFromRecord(const PipelineRecord& record) {
	std::vector<uint8_t> stream   = record.stream;
	const auto           pointers = PointersOf(stream);
	if (pointers.root == nullptr) {
		return nullptr;
	}
	const std::vector<uint8_t>*                root_blob = nullptr;
	std::array<const std::vector<uint8_t>*, 3> code {};
	{
		// (The blobs' nodes stay where they are while others are added.)
		std::lock_guard lock(m_record_mutex);
		const auto      root = m_blobs.find(record.root_blob);
		if (root == m_blobs.end()) {
			return nullptr;
		}
		root_blob = &root->second;
		for (size_t i = 0; i < code.size(); i++) {
			if (record.shaders[i] == 0) {
				continue;
			}
			const auto found = m_blobs.find(record.shaders[i]);
			if (found == m_blobs.end()) {
				return nullptr;
			}
			code[i] = &found->second;
		}
	}
	auto* root = RootSignatureFromBlob(record.root_blob, *root_blob);
	if (root == nullptr) {
		return nullptr;
	}
	*pointers.root = root;
	for (size_t i = 0; i < code.size(); i++) {
		if (pointers.code[i] != nullptr) {
			*pointers.code[i] = code[i] != nullptr ? D3D12_SHADER_BYTECODE {code[i]->data(), code[i]->size()} : D3D12_SHADER_BYTECODE {};
		}
	}
	auto elements = record.elements;
	for (auto& element: elements) {
		element.SemanticName = "TEXCOORD";
	}
	if (pointers.layout != nullptr) {
		*pointers.layout = {elements.empty() ? nullptr : elements.data(), static_cast<UINT>(elements.size())};
	}
	const D3D12_PIPELINE_STATE_STREAM_DESC desc {stream.size(), stream.data()};
	ID3D12PipelineState*                   pipeline = nullptr;
	const HRESULT                          result   = [&] {
		  std::lock_guard                      create_lock(m_create_mutex); // (one at a time: see m_create_mutex)
		  const Common::CompileActivity::Scope activity(Common::CompileActivity::Kind::Pipeline);
		  return m_device->CreatePipelineState(&desc, IID_PPV_ARGS(&pipeline));
	}();
	root->Release();
	return SUCCEEDED(result) ? pipeline : nullptr;
}

uint64_t PipelineCache::AppendRecords(std::vector<uint8_t>& payload) {
	std::lock_guard lock(m_record_mutex);
	// This session's first, then the file's others; the prewarm builds them in this order.
	std::vector<const PipelineRecord*> records;
	for (const auto& record: m_records) {
		records.push_back(&record);
	}
	for (const auto& record: m_file_records) {
		if (records.size() < 4096 && !m_record_index.contains(record.name)) {
			records.push_back(&record);
		}
	}
	std::set<uint64_t> blobs;
	for (const auto* record: records) {
		blobs.insert(record->root_blob);
		for (const auto shader: record->shaders) {
			if (shader != 0) {
				blobs.insert(shader);
			}
		}
	}
	Writer out(payload);
	out.Put(RecordsMagic);
	out.Put(static_cast<uint32_t>(sizeof(ComputePipelineStream)));
	out.Put(static_cast<uint32_t>(sizeof(GraphicsPipelineStream)));
	out.Put(static_cast<uint32_t>(sizeof(MeshPipelineStream)));
	out.Put(static_cast<uint32_t>(blobs.size()));
	for (const auto hash: blobs) {
		const auto found = m_blobs.find(hash);
		out.Put(hash);
		out.Bytes(found != m_blobs.end() ? std::span<const uint8_t> {found->second} : std::span<const uint8_t> {});
	}
	out.Put(static_cast<uint32_t>(records.size()));
	for (const auto* record: records) {
		out.Put(static_cast<uint32_t>(record->name.size()));
		for (const auto c: record->name) {
			out.Put(static_cast<uint16_t>(c));
		}
		out.Bytes(record->stream);
		out.Put(record->root_blob);
		for (const auto shader: record->shaders) {
			out.Put(shader);
		}
		out.Put(static_cast<uint32_t>(record->elements.size()));
		for (const auto& element: record->elements) {
			for (const uint32_t value: {static_cast<uint32_t>(element.SemanticIndex), static_cast<uint32_t>(element.Format),
			                            static_cast<uint32_t>(element.InputSlot), static_cast<uint32_t>(element.AlignedByteOffset),
			                            static_cast<uint32_t>(element.InputSlotClass), static_cast<uint32_t>(element.InstanceDataStepRate)}) {
				out.Put(value);
			}
		}
	}
	return records.size();
}

bool PipelineCache::ParseRecords(std::span<const uint8_t> data) {
	Reader   in(data);
	uint32_t magic   = 0;
	uint32_t sizes[3] {};
	uint32_t count   = 0;
	if (!in.Get(magic) || magic != RecordsMagic || !in.Get(sizes[0]) || !in.Get(sizes[1]) || !in.Get(sizes[2]) ||
	    sizes[0] != sizeof(ComputePipelineStream) || sizes[1] != sizeof(GraphicsPipelineStream) || sizes[2] != sizeof(MeshPipelineStream) ||
	    !in.Get(count)) {
		return false;
	}
	std::unordered_map<uint64_t, std::vector<uint8_t>> blobs;
	for (uint32_t i = 0; i < count; i++) {
		uint64_t             hash = 0;
		std::vector<uint8_t> bytes;
		if (!in.Get(hash) || !in.Bytes(bytes)) {
			return false;
		}
		blobs.emplace(hash, std::move(bytes));
	}
	std::vector<PipelineRecord> records;
	if (!in.Get(count)) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		PipelineRecord record;
		uint32_t       length = 0;
		if (!in.Get(length) || length > 64) {
			return false;
		}
		for (uint32_t c = 0; c < length; c++) {
			uint16_t value = 0;
			if (!in.Get(value)) {
				return false;
			}
			record.name.push_back(static_cast<wchar_t>(value));
		}
		uint32_t elements = 0;
		if (!in.Bytes(record.stream) || !in.Get(record.root_blob) || !in.Get(record.shaders[0]) || !in.Get(record.shaders[1]) ||
		    !in.Get(record.shaders[2]) || !in.Get(elements) || elements > 64) {
			return false;
		}
		for (uint32_t e = 0; e < elements; e++) {
			uint32_t values[6] {};
			for (auto& value: values) {
				if (!in.Get(value)) {
					return false;
				}
			}
			record.elements.push_back({nullptr, values[0], static_cast<DXGI_FORMAT>(values[1]), values[2], values[3],
			                           static_cast<D3D12_INPUT_CLASSIFICATION>(values[4]), values[5]});
		}
		records.push_back(std::move(record));
	}
	std::lock_guard lock(m_record_mutex);
	for (auto& [hash, bytes]: blobs) {
		m_blobs.try_emplace(hash, std::move(bytes));
	}
	m_file_records = std::move(records);
	return true;
}

uint64_t PipelineCache::PrewarmGameRoom() const {
	constexpr uint64_t PagerHeadroom = uint64_t {768} << 20u;
	const auto         limit         = Config::AppMemoryLimit();
	if (limit == 0) {
		return UINT64_MAX;
	}
	const auto app   = Config::AppMemoryUsage();
	const auto game  = Xbox::Lazy::GetCounters().committed.load(std::memory_order_relaxed);
	const auto taken = (app > game ? app - game : 0) + PagerHeadroom;
	return limit > taken ? limit - taken : 0;
}

void PipelineCache::PrewarmTick() {
	if (m_library == nullptr && Common::PipelinePrewarm::TakeRequest()) {
		StartPrewarm();
	}
}

void PipelineCache::BuildBeforeStart(uint32_t workers) {
	if (m_library != nullptr) {
		return; // (a pipeline library keeps the built pipelines itself)
	}
	workers           = std::clamp<uint32_t>(workers, PREWARM_WORKERS, static_cast<uint32_t>(CreateSlots::Most));
	const auto extra  = static_cast<ptrdiff_t>(workers - PREWARM_WORKERS);
	const auto start  = GetTickCount64();
	m_create_mutex.Widen(extra);
	StartPrewarm(workers, true);
	while (m_prewarm_running.load() && !m_prewarm_stop.load()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	m_create_mutex.Narrow(extra);
	m_cache_file.Log("prewarm: the game started after {:.1f} s of building", static_cast<double>(GetTickCount64() - start) / 1000.0);
}

void PipelineCache::StartPrewarm(uint32_t workers, bool largest_first) {
	namespace Prewarm = Common::PipelinePrewarm;
	if (m_prewarm_running.load()) {
		return;
	}
	for (auto& thread: m_prewarm_threads) {
		thread.join();
	}
	m_prewarm_threads.clear();
	uint32_t queued = 0;
	{
		std::scoped_lock lock(m_prewarm_mutex, m_record_mutex);
		for (const auto& record: m_file_records) {
			if (m_record_index.contains(record.name)) {
				continue; // the game has made it in this run
			}
			queued += m_prewarm.try_emplace(record.name).first->second.state == PrewarmState::Queued ? 1 : 0;
		}
		m_prewarm_next    = 0;
		m_prewarm_largest = SIZE_MAX;
		m_prewarm_order.resize(m_file_records.size());
		for (size_t i = 0; i < m_prewarm_order.size(); i++) {
			m_prewarm_order[i] = i;
		}
		if (largest_first) {
			// The game starts when the last pipeline is built, and the driver's time follows the shader code's size: on the Series X a
			// game's largest pipeline alone took 92 s, and coming late in the file's order it made the start take 153.5 s. Begun first,
			// it builds beside the others.
			std::vector<uint64_t> bytes(m_file_records.size(), 0);
			for (size_t i = 0; i < bytes.size(); i++) {
				for (const auto shader: m_file_records[i].shaders) {
					if (const auto found = m_blobs.find(shader); shader != 0 && found != m_blobs.end()) {
						bytes[i] += found->second.size();
					}
				}
			}
			std::ranges::stable_sort(m_prewarm_order, [&](size_t a, size_t b) { return bytes[a] > bytes[b]; });
			if (!m_prewarm_order.empty()) {
				m_prewarm_largest = m_prewarm_order.front();
				m_cache_file.Log("prewarm: the largest pipelines first (the largest has {} KB of shader code)", bytes[m_prewarm_largest] / 1024);
			}
		}
	}
	Prewarm::Detail::built  = 0;
	Prewarm::Detail::failed = 0;
	Prewarm::Detail::total  = queued;
	if (queued == 0) {
		Prewarm::SetState(m_file_records.empty() ? Prewarm::State::NothingKnown : Prewarm::State::AllReady);
		m_cache_file.Log("prewarm: nothing to build ({} pipelines described)", m_file_records.size());
		return;
	}
	Prewarm::SetState(Prewarm::State::Running);
	m_prewarm_running  = true;
	m_prewarm_start_ms = GetTickCount64();
	m_cache_file.Log("prewarm: building {} of the {} described pipelines, {} at a time", queued, m_file_records.size(), workers);
	m_prewarm_active = workers;
	for (uint32_t i = 0; i < workers; i++) {
		m_prewarm_threads.emplace_back([this] { PrewarmWorker(); });
	}
}

void PipelineCache::PrewarmWorker() {
	namespace Prewarm = Common::PipelinePrewarm;
	Common::Thread::SetCurrentName("Pipeline prewarm");
	constexpr uint64_t PauseBelow = uint64_t {512} << 20u; // what the pager leaves the game
	uint32_t           paused     = 0;
	for (;;) {
		// The game's room in RAM comes first: the work waits while it is short, and goes on by itself. (Before a record is taken: the game would wait for one
		// that is being built. Built pipelines hold next to no memory, so this is for what their compiling needs.)
		while (!m_prewarm_stop && PrewarmGameRoom() < PauseBelow) {
			paused++;
			std::this_thread::sleep_for(std::chrono::seconds(1));
		}
		const PipelineRecord* record  = nullptr;
		bool                  largest = false;
		{
			std::lock_guard lock(m_prewarm_mutex);
			while (record == nullptr && m_prewarm_next < m_prewarm_order.size()) {
				largest               = m_prewarm_order[m_prewarm_next] == m_prewarm_largest;
				const auto& candidate = m_file_records[m_prewarm_order[m_prewarm_next++]];
				const auto  entry     = m_prewarm.find(candidate.name);
				if (entry != m_prewarm.end() && entry->second.state == PrewarmState::Queued) {
					entry->second.state = PrewarmState::Building;
					record              = &candidate;
				}
			}
		}
		if (record == nullptr || m_prewarm_stop) {
			break;
		}
		// The largest pipeline (built first before a game starts) compiles on the GPU thread's own core, idle until the game starts, instead
		// of sharing a core with another build (on the Series X the largest took 92 s alone and 123 s shared).
		const bool borrowed = largest && Common::Thread::BorrowReservedCore();
		const auto start    = std::chrono::steady_clock::now();
		auto*      pipeline = BuildFromRecord(*record);
		if (borrowed) {
			Common::Thread::ReturnReservedCore();
		}
		const auto us       = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		{
			std::lock_guard lock(m_prewarm_mutex);
			auto&           entry = m_prewarm.find(record->name)->second;
			entry.state           = PrewarmState::Done;
			entry.pipeline        = pipeline;
			m_prewarm_built++;
			m_prewarm_build_us += us;
			m_prewarm_peak_us = std::max(m_prewarm_peak_us, us);
		}
		(pipeline != nullptr ? Prewarm::Detail::built : Prewarm::Detail::failed)++;
		m_prewarm_done.notify_all();
	}
	if (m_prewarm_active.fetch_sub(1) != 1) {
		return; // the last worker reports
	}
	{
		std::lock_guard lock(m_prewarm_mutex);
		m_cache_file.Log("prewarm: {} pipelines built in {:.1f} s (driver time {:.1f} s, average {} ms, peak {} ms){}; {} taken so far, {:.1f} s waited for", m_prewarm_built,
		                 static_cast<double>(GetTickCount64() - m_prewarm_start_ms) / 1000.0, static_cast<double>(m_prewarm_build_us) / 1e6,
		                 m_prewarm_built != 0 ? m_prewarm_build_us / m_prewarm_built / 1000 : 0, m_prewarm_peak_us / 1000,
		                 paused != 0 ? fmt::format(", paused for {} s", paused) : std::string(), m_taken_prewarmed, static_cast<double>(m_waited_us) / 1e6);
	}
	Prewarm::SetState(Prewarm::State::Done);
	m_prewarm_running = false;
}

ID3D12PipelineState* PipelineCache::TakePrewarmed(const std::wstring& name) {
	std::unique_lock lock(m_prewarm_mutex);
	const auto       found = m_prewarm.find(name);
	if (found == m_prewarm.end() || found->second.state == PrewarmState::Taken) {
		return nullptr;
	}
	auto& entry = found->second;
	if (entry.state == PrewarmState::Queued) {
		entry.state = PrewarmState::Taken; // the caller builds it now
		return nullptr;
	}
	const auto start = std::chrono::steady_clock::now();
	m_prewarm_done.wait(lock, [&] { return entry.state == PrewarmState::Done; });
	m_waited_us += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
	entry.state    = PrewarmState::Taken;
	auto* pipeline = entry.pipeline;
	entry.pipeline = nullptr;
	m_taken_prewarmed += pipeline != nullptr ? 1 : 0;
	return pipeline;
}

PipelineCache::~PipelineCache() {
	Common::PipelinePrewarm::Detail::build_and_wait = nullptr;
	m_prewarm_stop = true;
	for (auto& thread: m_prewarm_threads) {
		thread.join();
	}
	for (auto& [name, entry]: m_prewarm) {
		(void)name;
		if (entry.pipeline != nullptr) {
			entry.pipeline->Release();
		}
	}
	if (m_save_thread.joinable()) {
		m_save_thread.join();
	}
	Save();
	for (const auto& [id, pipeline]: m_compute_pipelines) {
		(void)id;
		if (pipeline->pipeline != nullptr) {
			pipeline->pipeline->Release();
		}
	}
	for (const auto& [key, pipeline]: m_graphics_pipelines) {
		(void)key;
		if (pipeline->pipeline != nullptr) {
			pipeline->pipeline->Release();
		}
	}
	for (const auto& [layout, root_signature]: m_root_signatures) {
		(void)layout;
		root_signature->Release();
	}
	for (const auto& [hash, root_signature]: m_root_by_blob) {
		(void)hash;
		root_signature->Release();
	}
}

const PipelineCache::Shader* PipelineCache::Translate(const CompiledProgram& program,
                                                      ShaderType             stage) {
	if (!program) {
		return nullptr;
	}
	Common::LockGuard lock(m_mutex);
	auto [found, inserted] = m_shaders.try_emplace(program.id);
	if (inserted) {
		KYTY_PROFILER_BLOCK("D3D12 translate shader");
		const CompileStepTimer step_timer(Common::DebugCounters::Counter::ShaderCompileNs);
		auto shader   = std::make_unique<Shader>();
		shader->id    = program.id;
		shader->stage = stage;
		shader->dxil  = m_compiler.Compile(*program.spirv, stage, program.id, false, {},
		                                   &shader->from_cache);
		m_new_shaders += shader->from_cache ? 0 : 1;
		Log::WriteToConsoleAndLog(fmt::format(
		    "D3D12 shader {}: stage={} SPIR-V={} bytes DXIL={} bytes\n", program.id,
		    static_cast<int>(stage), program.spirv->size() * sizeof(uint32_t),
		    shader->dxil.bytecode.size()));
		found->second = std::move(shader);
	}
	return found->second.get();
}

void PipelineCache::GetGraphicsPrograms(const CommandBuffer& command, DrawRenderState& state) {
	const auto programs = m_programs.GetGraphicsPrograms(command.GetShaders(), command.GetRegisters(), command.GetUserConfig(),
	                                                     state.vertex_info, state.ps_input_info, state.ps_active, state.mrt_mask,
	                                                     state.indirect_offsets, state.indirect_draw);
	// (The program cache gave the stages with a program their module.)
	for (uint32_t i = 0; i < programs.vertex.size(); i++) {
		if (!programs.vertex[i]) state.vertex_info[i].stage.module = nullptr;
	}
	if (!programs.pixel) state.ps_input_info.stage.module = nullptr;
}

const PipelineCache::Shader& PipelineCache::GetComputeProgram(const HW::ComputeShaderInfo& regs, ShaderComputeInputInfo& input_info) {
	const auto program = m_programs.GetComputeProgram(regs, input_info);
	if (!program) input_info.stage.module = nullptr;
	if (program && input_info.stage.module->info.info.compute_derivatives && ShaderRecompiler::GetHostShaderFeatures().compute_lod_from_quads) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "a compute shader queries texture levels: its quads' coordinates stand in for the derivatives (shader model 6.6 has them)");
	}
	const auto* shader = Translate(program, ShaderType::Compute);
	// No program: the dispatch is skipped (ray tracing isn't implemented).
	static const Shader skipped;
	return shader != nullptr ? *shader : skipped;
}

ID3D12RootSignature* PipelineCache::GetRootSignature(const RootLayout& layout) {
	auto [found, inserted] = m_root_signatures.try_emplace(layout, nullptr);
	if (!inserted) {
		return found->second;
	}

	const auto to_ranges = [](const std::vector<RootLayout::Range>& ranges) {
		std::vector<D3D12_DESCRIPTOR_RANGE1> result;
		result.reserve(ranges.size());
		for (const auto& range: ranges) {
			D3D12_DESCRIPTOR_RANGE1 d3d {};
			switch (range.type) {
				case RootLayout::RangeType::Srv: d3d.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; break;
				case RootLayout::RangeType::Uav: d3d.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; break;
				case RootLayout::RangeType::Sampler:
					d3d.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
					break;
			}
			d3d.NumDescriptors                    = range.count;
			d3d.BaseShaderRegister                = 0;
			d3d.RegisterSpace                     = range.space;
			d3d.Flags                             = range.type == RootLayout::RangeType::Sampler
			                                            ? D3D12_DESCRIPTOR_RANGE_FLAG_NONE
			                                            : D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
			d3d.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
			result.push_back(d3d);
		}
		return result;
	};
	const auto view_ranges    = to_ranges(layout.views);
	const auto sampler_ranges = to_ranges(layout.samplers);

	std::vector<D3D12_ROOT_PARAMETER1> parameters;
	if (layout.push_constants) {
		D3D12_ROOT_PARAMETER1 parameter {};
		parameter.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameter.Constants.Num32BitValues = IR::PushData::DwordCount;
		parameter.Constants.RegisterSpace  = D3D12::PushConstantSpace;
		parameters.push_back(parameter);
	}
	if (layout.runtime_data) {
		D3D12_ROOT_PARAMETER1 parameter {};
		parameter.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
		parameter.Constants.Num32BitValues = D3D12::RuntimeDataDwords;
		parameter.Constants.RegisterSpace  = D3D12::RuntimeDataSpace;
		parameters.push_back(parameter);
	}
	for (const auto* ranges: {&view_ranges, &sampler_ranges}) {
		if (ranges->empty()) {
			continue;
		}
		D3D12_ROOT_PARAMETER1 parameter {};
		parameter.ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(ranges->size());
		parameter.DescriptorTable.pDescriptorRanges   = ranges->data();
		parameters.push_back(parameter);
	}
	// The guest buffer table: UAV views over the persistent descriptors at the start of the view
	// heap, which change as buffers come and go (a table that reads through them while the CPU
	// writes new ones is what volatile descriptors are for).
	D3D12_DESCRIPTOR_RANGE1 guest_range {};
	if (layout.guest_table) {
		guest_range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
		static_assert(IR::GuestBufferTableSize == DescriptorHeap::BindlessViews);
		guest_range.NumDescriptors     = IR::GuestBufferTableSize;
		guest_range.BaseShaderRegister = 0;
		guest_range.RegisterSpace      = IR::GuestBufferTableSpace;
		guest_range.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE |
		                                 D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
		guest_range.OffsetInDescriptorsFromTableStart = 0;
		D3D12_ROOT_PARAMETER1 parameter {};
		parameter.ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = 1;
		parameter.DescriptorTable.pDescriptorRanges   = &guest_range;
		parameters.push_back(parameter);
	}
	// The resident image heap: an SRV range per image binding kind, each in its own space and all
	// over the same descriptors (DescriptorHeap::ImageHeapView), which change as images come and go.
	std::vector<D3D12_DESCRIPTOR_RANGE1> heap_ranges;
	if (layout.image_heap_kinds != 0) {
		static_assert(IR::ImageHeapCapacity == DescriptorHeap::ImageHeapViews);
		for (auto kinds = layout.image_heap_kinds; kinds != 0; kinds &= kinds - 1) {
			D3D12_DESCRIPTOR_RANGE1 range {};
			range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			range.NumDescriptors     = IR::ImageHeapCapacity;
			range.BaseShaderRegister = 0;
			range.RegisterSpace      = IR::ImageHeapSpace + static_cast<uint32_t>(std::countr_zero(kinds));
			range.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
			range.OffsetInDescriptorsFromTableStart = 0;
			heap_ranges.push_back(range);
		}
		D3D12_ROOT_PARAMETER1 parameter {};
		parameter.ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
		parameter.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(heap_ranges.size());
		parameter.DescriptorTable.pDescriptorRanges   = heap_ranges.data();
		parameters.push_back(parameter);
	}
	// The buffers of a mesh program run as a compute shader: root descriptors, whose registers
	// are the ones the emitter gives them (IR::MeshEmulation).
	// The compute pass writes the records, the indices and the primitive IDs; the draw reads the records (vertex stage) and the
	// primitive IDs (pixel stage, for the object/primitive ID target).
	if (layout.mesh_scratch != RootLayout::MeshScratch::None) {
		const bool write = layout.mesh_scratch == RootLayout::MeshScratch::Write;
		for (const auto space: {IR::MeshEmulation::RecordSpace, IR::MeshEmulation::IndexSpace,
		                        IR::MeshEmulation::PrimitiveIdSpace}) {
			if (!write && space == IR::MeshEmulation::IndexSpace) {
				continue;
			}
			D3D12_ROOT_PARAMETER1 parameter {};
			parameter.ParameterType = write ? D3D12_ROOT_PARAMETER_TYPE_UAV
			                                : D3D12_ROOT_PARAMETER_TYPE_SRV;
			parameter.Descriptor.ShaderRegister = 0;
			parameter.Descriptor.RegisterSpace  = space;
			// The buffers go from written to read and back between the chunks of a draw.
			parameter.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			parameter.ShaderVisibility = write                                         ? D3D12_SHADER_VISIBILITY_ALL
			                             : space == IR::MeshEmulation::PrimitiveIdSpace ? D3D12_SHADER_VISIBILITY_PIXEL
			                                                                            : D3D12_SHADER_VISIBILITY_VERTEX;
			parameters.push_back(parameter);
		}
	}
	// The buffers of a tessellated draw: root descriptors at the registers the emitter gives them (IR::TessEmulation).
	if (layout.tess_scratch != RootLayout::TessScratch::None) {
		using Emulation = IR::TessEmulation;
		using Scratch   = RootLayout::TessScratch;
		const auto add  = [&](uint32_t space, bool write) {
			D3D12_ROOT_PARAMETER1 parameter {};
			parameter.ParameterType             = write ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV;
			parameter.Descriptor.ShaderRegister = 0;
			parameter.Descriptor.RegisterSpace  = space;
			parameter.Descriptor.Flags          = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
			// (The graphics pipelines' buffers are read or written by their vertex stage only.)
			parameter.ShaderVisibility = layout.tess_scratch == Scratch::Hull ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_VERTEX;
			parameters.push_back(parameter);
		};
		add(Emulation::ParamSpace, false);
		switch (layout.tess_scratch) {
			case Scratch::Capture: add(Emulation::CaptureSpace, true); break;
			case Scratch::Hull:
				add(Emulation::CaptureSpace, false);
				add(Emulation::SlotSpace, false);
				add(Emulation::RecordSpace, true);
				break;
			case Scratch::Domain:
				add(Emulation::RecordSpace, false);
				add(Emulation::PointSpace, false);
				break;
			case Scratch::None: break;
		}
	}

	D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc {};
	desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
	desc.Desc_1_1.NumParameters = static_cast<UINT>(parameters.size());
	desc.Desc_1_1.pParameters   = parameters.data();
	desc.Desc_1_1.Flags = layout.graphics ? D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
	                                      : D3D12_ROOT_SIGNATURE_FLAG_NONE;
	if (layout.heap_indexing) {
		desc.Desc_1_1.Flags |= D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
	}

	D3D12::ComPtr<ID3DBlob> blob;
	D3D12::ComPtr<ID3DBlob> error;
	HRESULT result = D3D12SerializeVersionedRootSignature(&desc, &blob, &error);
	if (SUCCEEDED(result)) {
		// One root signature per blob, shared with the pipelines the prewarm threads build.
		const std::span<const uint8_t> bytes {static_cast<const uint8_t*>(blob->GetBufferPointer()), blob->GetBufferSize()};
		found->second = RootSignatureFromBlob(XXH3_64bits(bytes.data(), bytes.size()), bytes);
		result        = found->second != nullptr ? S_OK : E_FAIL;
	}
	if (FAILED(result)) {
		// E.g. shaders that index the descriptor heap directly (shader model 6.6) on a device without it: reported once, their pipelines are skipped.
		Log::WriteToConsoleAndLog(fmt::format("D3D12: a root signature could not be created (0x{:08x}{}{}); the pipelines that need it are skipped\n",
		                                      static_cast<uint32_t>(result), error != nullptr ? ": " : "",
		                                      error != nullptr ? static_cast<const char*>(error->GetBufferPointer()) : ""));
		found->second = nullptr;
	}
	return found->second;
}

PipelineCache::Pipeline& PipelineCache::GetComputePipeline(const ShaderComputeInputInfo& input_info) {
	EXIT_IF(input_info.stage.module == nullptr);
	// (The program was translated by GetComputeProgram; Translate locks the cache itself.)
	const auto* translated = Translate(*input_info.stage.module, ShaderType::Compute);
	EXIT_IF(translated == nullptr);
	const auto&       shader = *translated;
	Common::LockGuard lock(m_mutex);
	auto [found, inserted] = m_compute_pipelines.try_emplace(shader.id);
	if (!inserted) {
		return *found->second;
	}
	KYTY_PROFILER_BLOCK("D3D12 create compute pipeline");
	auto pipeline = std::make_unique<Pipeline>();
	NameNewPipeline(*pipeline, fmt::format("cs {:x}", shader.id));
	pipeline->trace.dxil = {&shader.dxil};
	// debugging (dump_pipeline in kyty-uwp.json): this pipeline's DXIL when its number is asked for, or every compute pipeline's for 99999 (named by the pipeline's number and the guest shader's hash)
	if (const uint32_t dump_what = Config::DumpPipeline(); dump_what == 99999 || (dump_what != 0 && dump_what == m_pipeline_count)) {
		const std::span<const uint8_t> dxil[] {shader.dxil.bytecode};
		Log::WriteToConsoleAndLog(fmt::format("compute pipeline {} (guest shader 0x{:016x}) saved to {}\n", m_pipeline_count, input_info.stage.module->info.shader_hash,
		                                      D3D12::SaveShaderDump(fmt::format("cs_{}_{:016x}", m_pipeline_count, input_info.stage.module->info.shader_hash), dxil, {})));
	}
	pipeline->layout.Add(input_info.stage.module->info, shader.dxil.requires_runtime_data);
	pipeline->root_signature = GetRootSignature(pipeline->layout);
	if (!shader.dxil.IsValid() || pipeline->root_signature == nullptr) {
		found->second = std::move(pipeline);
		return *found->second;
	}

	ComputePipelineStream stream {};
	stream.root.value = pipeline->root_signature;
	stream.cs.value   = Bytecode(shader.dxil);
	PipelineName name;
	name.Add(RootNameHash(pipeline->layout, pipeline->root_signature));
	name.Add(stream.cs.value);
	const auto loaded_before = m_loaded_pipelines;
	pipeline->pipeline = LoadOrCreate(name.Get(L'C'), {sizeof(stream), &stream}, {&shader.dxil});
	CountNewPipeline(loaded_before, shader.from_cache);
	found->second = std::move(pipeline);
	return *found->second;
}

PipelineCache::Pipeline& PipelineCache::GetMeshComputePipeline(const ShaderVertexInputInfo& vertex_info,
                                                               const CompiledProgram&       program) {
	// (Translate locks the cache itself.)
	const auto* shader_ptr = Translate(program, ShaderType::Mesh);
	static const Shader skipped;
	const auto&         shader = shader_ptr != nullptr ? *shader_ptr : skipped;
	Common::LockGuard   lock(m_mutex);
	auto [found, inserted] = m_compute_pipelines.try_emplace(program.id);
	if (!inserted) {
		return *found->second;
	}
	KYTY_PROFILER_BLOCK("D3D12 create mesh compute pipeline");
	auto pipeline = std::make_unique<Pipeline>();
	NameNewPipeline(*pipeline, fmt::format("ms as cs {:x}", program.id));
	pipeline->trace.dxil = {&shader.dxil};
	pipeline->layout.Add(vertex_info.stage.module->info, shader.dxil.requires_runtime_data);
	pipeline->layout.mesh_scratch = RootLayout::MeshScratch::Write;
	pipeline->root_signature      = GetRootSignature(pipeline->layout);
	if (!shader.dxil.IsValid() || pipeline->root_signature == nullptr) {
		found->second = std::move(pipeline);
		return *found->second;
	}

	ComputePipelineStream stream {};
	stream.root.value = pipeline->root_signature;
	stream.cs.value   = Bytecode(shader.dxil);
	PipelineName name;
	name.Add(RootNameHash(pipeline->layout, pipeline->root_signature));
	name.Add(stream.cs.value);
	const auto loaded_before = m_loaded_pipelines;
	pipeline->pipeline = LoadOrCreate(name.Get(L'C'), {sizeof(stream), &stream}, {&shader.dxil});
	CountNewPipeline(loaded_before, shader.from_cache);
	found->second = std::move(pipeline);
	return *found->second;
}

PipelineCache::Pipeline& PipelineCache::GetTessHullPipeline(const ShaderVertexInputInfo& hull_info) {
	const auto& program = *hull_info.stage.module;
	// (Translate locks the cache itself. The emitter made the HS a compute shader.)
	const auto*         shader_ptr = Translate(program, ShaderType::Compute);
	static const Shader skipped;
	const auto&         shader = shader_ptr != nullptr ? *shader_ptr : skipped;
	Common::LockGuard   lock(m_mutex);
	auto [found, inserted] = m_compute_pipelines.try_emplace(program.id);
	if (!inserted) {
		return *found->second;
	}
	KYTY_PROFILER_BLOCK("D3D12 create hull compute pipeline");
	auto pipeline = std::make_unique<Pipeline>();
	NameNewPipeline(*pipeline, fmt::format("hs as cs {:x}", program.id));
	pipeline->trace.dxil = {&shader.dxil};
	pipeline->layout.Add(program.info, shader.dxil.requires_runtime_data);
	pipeline->layout.tess_scratch = RootLayout::TessScratch::Hull;
	pipeline->root_signature      = GetRootSignature(pipeline->layout);
	if (!shader.dxil.IsValid() || pipeline->root_signature == nullptr) {
		found->second = std::move(pipeline);
		return *found->second;
	}

	ComputePipelineStream stream {};
	stream.root.value = pipeline->root_signature;
	stream.cs.value   = Bytecode(shader.dxil);
	PipelineName name;
	name.Add(RootNameHash(pipeline->layout, pipeline->root_signature));
	name.Add(stream.cs.value);
	const auto loaded_before = m_loaded_pipelines;
	pipeline->pipeline = LoadOrCreate(name.Get(L'C'), {sizeof(stream), &stream}, {&shader.dxil});
	CountNewPipeline(loaded_before, shader.from_cache);
	found->second = std::move(pipeline);
	return *found->second;
}

// Debugging (shader_override in kyty-uwp.json): the file <size>.<stage>.dxil of the folder, when there is one, replaces `shader`; <size> is the size in
// bytes of the pipeline's pixel program's SPIR-V. True when it did.
static bool OverrideShader(const D3D12::DxilCompiler& compiler, const std::filesystem::path& folder, size_t size, const char* stage,
                           D3D12::DxilShader& shader, uint64_t hash) {
	const auto    path = folder / fmt::format("{}.{}.dxil", size, stage);
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return false;
	}
	const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const size_t               translated = shader.bytecode.size();
	if (!compiler.Override(shader, bytes, hash)) {
		Log::WriteToConsoleAndLog(fmt::format("shader override: {} was not accepted (the translated {} shader stays)\n", path.string(), stage));
		return false;
	}
	Log::WriteToConsoleAndLog(fmt::format("shader override: {} stage of the pipelines with a {} byte pixel program is {} ({} bytes; translated: {} bytes)\n",
	                                      stage, size, path.string(), shader.bytecode.size(), translated));
	return true;
}

// Does the SPIR-V use OpGroupNonUniformBallot or OpGroupNonUniformBallotFindLSB (the waterfall loops of the pixel shaders that hung the GPU)?
static bool UsesBallot(std::span<const uint32_t> spirv) {
	for (size_t i = 5; i < spirv.size();) {
		const uint32_t opcode = spirv[i] & 0xffffu;
		const uint32_t count  = spirv[i] >> 16u;
		if (opcode == 339u || opcode == 343u) {
			return true;
		}
		if (count == 0) {
			break;
		}
		i += count;
	}
	return false;
}

const PipelineCache::LinkedPrograms& PipelineCache::Link(const GraphicsPrograms& programs,
                                                         GeometryStage geometry_stage, bool depth_in_shader,
                                                         bool                         sample_rate_shading,
                                                         bool                         clip_halfz,
                                                         const ShaderVertexInputInfo& vertex_info,
                                                         const ShaderPixelInputInfo*  ps_input_info) {
	const auto& vertex = programs.vertex[0];
	const auto& pixel  = programs.pixel;
	const bool  ps     = ps_input_info != nullptr;
	auto [found, inserted] = m_linked.try_emplace(
	    LinkKey {vertex.id, ps ? pixel.id : 0, geometry_stage, sample_rate_shading, clip_halfz, depth_in_shader});
	if (!inserted) {
		return found->second;
	}
	KYTY_PROFILER_BLOCK("D3D12 link shaders");
	const CompileStepTimer step_timer(Common::DebugCounters::Counter::PipelineCreateNs);
	using Kind = D3D12::LinkedStage::Kind;
	const bool mesh = vertex_info.stage.module->info.stage == ShaderType::Mesh;
	// A mesh program run as a compute shader is drawn by its vertex stage, which reads its records.
	const bool emulated = mesh && vertex_info.mesh.compute_emulation;
	EXIT_IF(emulated && vertex.mesh_fetch == nullptr);
	// The vertex stage flips Y/Z; the rect-list corners a GS adds are affine combinations of
	// flipped positions, so they are flipped as well.
	std::vector<D3D12::LinkedStage> stages {
	    {emulated ? *vertex.mesh_fetch : *vertex.spirv, mesh && !emulated ? Kind::Mesh : Kind::Vertex,
	     true, false, clip_halfz}};
	std::vector<uint32_t>           geometry;
	if (geometry_stage != GeometryStage::None) {
		const auto parameters = ps_input_info != nullptr
		                            ? RectListParameters(*ps_input_info, ps_input_info->stage.module->info)
		                            : std::vector<RectListParameter> {};
		const auto export_mask = vertex_info.stage.module->info.param_export_mask;
		const auto depth_set   = depth_in_shader ? D3D12::RuntimeDataSpace : NoDepthTransform;
		switch (geometry_stage) {
			case GeometryStage::None: break;
			case GeometryStage::RectList: geometry = BuildRectListGeometryShader(parameters, export_mask, depth_set); break;
			case GeometryStage::LastVertexFirst:
			case GeometryStage::LastVertexFirstStrip:
				geometry = BuildLastVertexFirstGeometryShader(parameters, export_mask, geometry_stage == GeometryStage::LastVertexFirstStrip,
				                                              depth_set);
				break;
			case GeometryStage::PointSquares:
				geometry = BuildPointSquareGeometryShader(parameters, export_mask, D3D12::RuntimeDataSpace, depth_in_shader);
				break;
			case GeometryStage::PassThrough: geometry = BuildPassThroughGeometryShader(parameters, export_mask, depth_set); break;
		}
		stages.push_back({geometry, Kind::Geometry});
	}
	if (ps) {
		stages.push_back({*pixel.spirv, Kind::Pixel, false, sample_rate_shading});
	}
	auto& linked  = found->second;
	auto  dxil    = m_compiler.CompileLinked(stages, vertex.id ^ (pixel.id * 31), &linked.from_cache);
	m_new_shaders += linked.from_cache ? 0 : dxil.size();
	linked.vertex = std::move(dxil[0]);
	if (geometry_stage != GeometryStage::None) {
		linked.geometry = std::move(dxil[1]);
	}
	if (ps) {
		linked.pixel = std::move(dxil.back());
	}
	if (ps && !Config::ShaderOverrideFolder().empty()) {
		const auto     folder = Config::ShaderOverrideFolder();
		const auto     size   = pixel.spirv->size() * sizeof(uint32_t);
		const uint64_t hash   = vertex.id ^ (pixel.id * 31);
		const bool     replaced_pixel  = OverrideShader(m_compiler, folder, size, "ps", linked.pixel, hash);
		const bool     replaced_vertex = OverrideShader(m_compiler, folder, size, "vs", linked.vertex, hash);
		linked.overridden = replaced_pixel || replaced_vertex;
	}
	linked.watched = linked.overridden || (ps && Config::GpuHangExitSeconds() != 0 && UsesBallot(*pixel.spirv));
	return linked;
}

std::unique_ptr<PipelineCache::Pipeline>
PipelineCache::CreateGraphicsPipeline(const GraphicsKey& key, const ShaderVertexInputInfo& vs_input_info,
                                      const ShaderPixelInputInfo* ps_input_info,
                                      const GraphicsPrograms& programs, TessRole role) {
	const auto& params    = key.state.static_params;
	const bool  mesh      = vs_input_info.stage.module->info.stage == ShaderType::Mesh;
	// A mesh program run as a compute shader is drawn like any vertex stage (the one that reads its
	// records), from a pipeline of its own.
	const bool  emulated  = mesh && vs_input_info.mesh.compute_emulation;
	const bool  native_mesh = mesh && !emulated;
	// Mesh programs expand rect lists themselves. (A tessellated draw's topology is a patch list too.)
	const bool  rect_list = !mesh && role == TessRole::None && params.topology == vk::PrimitiveTopology::ePatchList;
	auto        geometry_stage = rect_list ? GeometryStage::RectList : GeometryStage::None;
	// The geometry shaders below forward the position and the parameters only: a vertex stage with other outputs or user clip planes, or
	// a pixel stage that reads the primitive ID, keeps the host's behaviour (as do mesh and tessellated draws).
	const auto& vertex_outputs = vs_input_info.stage.module->info.info.outputs;
	const bool  plain_stages =
	    !mesh && role == TessRole::None && vs_input_info.user_clip_planes == 0 &&
	    std::ranges::all_of(vertex_outputs,
	                        [](const auto& output) {
		                        return output.kind == IR::StageOutputKind::Position || output.kind == IR::StageOutputKind::Parameter ||
		                               output.kind == IR::StageOutputKind::PointSize;
	                        }) &&
	    (ps_input_info == nullptr || std::ranges::none_of(ps_input_info->stage.module->info.info.inputs, [](const auto& input) {
		     return input.kind == IR::StageInputKind::PrimitiveId;
	     }));
	// The guest's point sizes: D3D12 draws points 1 pixel wide, so a geometry shader draws each point as a square of its size, which
	// the vertex stage also exports as a parameter (HostShaderFeatures::point_size_parameter; not where it exports one there itself).
	if (params.topology == vk::PrimitiveTopology::ePointList &&
	    std::ranges::any_of(vertex_outputs, [](const auto& output) { return output.kind == IR::StageOutputKind::PointSize; })) {
		const bool size_exported = std::ranges::none_of(vertex_outputs, [](const auto& output) {
			return output.kind == IR::StageOutputKind::Parameter && output.index == ShaderRecompiler::PointSizeParameterLocation;
		});
		if (plain_stages && size_exported) {
			geometry_stage = GeometryStage::PointSquares;
			static std::atomic_bool noted = false;
			WarnOnce(noted, "point sizes: a geometry shader draws each point as a square of its size");
		} else {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "point sizes are unsupported for this draw's stages; points are drawn 1 pixel wide");
		}
	}
	// The guest's last provoking vertex: D3D12 takes flat values from a primitive's first vertex, so a geometry shader passes each
	// triangle on with its last vertex first. Lines, fans and rect lists keep the first vertex.
	if (params.provoking_vtx_last && ps_input_info != nullptr && params.topology != vk::PrimitiveTopology::ePointList &&
	    std::ranges::any_of(RectListParameters(*ps_input_info, ps_input_info->stage.module->info), &RectListParameter::flat)) {
		const bool list  = params.topology == vk::PrimitiveTopology::eTriangleList;
		const bool strip = params.topology == vk::PrimitiveTopology::eTriangleStrip;
		if (plain_stages && (list || strip)) {
			geometry_stage = strip ? GeometryStage::LastVertexFirstStrip : GeometryStage::LastVertexFirst;
			static std::atomic_bool noted = false;
			WarnOnce(noted, "the last provoking vertex: a geometry shader puts each triangle's last vertex first");
		} else {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "the last provoking vertex is unsupported for this draw's stages or topology; using the first");
		}
	}
	// A depth range the viewport cannot hold (key.depth_in_shader): the draw's geometry shader, or one that passes its triangles on,
	// applies it, and depth is clamped instead of clipped (the guest clamps to its 0 to 1; clipping at the host's 0 to 1 would cut what
	// the guest keeps, so beyond the far plane is drawn at it). Stages a geometry shader cannot take keep the clamped range.
	bool depth_in_shader = false;
	if (key.depth_in_shader) {
		if (geometry_stage == GeometryStage::None && plain_stages) {
			geometry_stage = GeometryStage::PassThrough;
		}
		depth_in_shader = geometry_stage == GeometryStage::RectList || geometry_stage == GeometryStage::LastVertexFirst ||
		                  geometry_stage == GeometryStage::LastVertexFirstStrip || geometry_stage == GeometryStage::PassThrough;
		if (depth_in_shader) {
			static std::atomic_bool noted = false;
			WarnOnce(noted, "a viewport depth range outside [0, 1]: a geometry shader applies it");
		} else {
			static std::atomic_bool warned = false;
			WarnOnce(warned, "a viewport depth range outside [0, 1] is clamped for this draw's stages");
		}
	}
	const auto& linked = Link(programs, geometry_stage, depth_in_shader, params.sample_shading_enable, params.negative_one_to_one,
	                          vs_input_info, ps_input_info);
	const bool  has_geometry = geometry_stage != GeometryStage::None;
	auto pipeline             = std::make_unique<Pipeline>();
	pipeline->layout.graphics = true;
	pipeline->depth_in_shader = depth_in_shader;
	const char* vertex_name = mesh ? "ms" : role == TessRole::Capture ? "ls" : role == TessRole::Domain ? "ds" : "vs";
	NameNewPipeline(*pipeline, ps_input_info != nullptr
	                               ? fmt::format("{} {:x} ps {:x}", vertex_name, programs.vertex[0].id, programs.pixel.id)
	                               : fmt::format("{} {:x}", vertex_name, programs.vertex[0].id));
	pipeline->trace.dxil  = {&linked.vertex};
	pipeline->trace.spirv = {emulated ? programs.vertex[0].mesh_fetch : programs.vertex[0].spirv};
	if (linked.watched) {
		// the watchdog (gpu_hang_exit_seconds) logs how many draws of this pipeline finished
		D3D12::GetGpuTrace().Watch(&pipeline->trace);
		Log::WriteToConsoleAndLog(fmt::format("GPU watchdog: watching {}{}\n", std::string(pipeline->trace.name.begin(), pipeline->trace.name.end()),
		                                      linked.overridden ? " (shader override)" : " (its pixel shader uses a ballot)"));
	}
	if (has_geometry) {
		pipeline->trace.dxil.push_back(&linked.geometry);
	}
	if (ps_input_info != nullptr) {
		pipeline->trace.dxil.push_back(&linked.pixel);
		pipeline->trace.spirv.push_back(programs.pixel.spirv);
	}
	// a number up to 9999 is the number of the pipeline, a bigger one the size in bytes of its pixel shader's SPIR-V (the same shader in another mode has another number)
	const uint32_t dump_what = Config::DumpPipeline();
	if (dump_what != 0 && (dump_what < 10000 ? dump_what == m_pipeline_count : (pipeline->trace.spirv.size() > 1 && pipeline->trace.spirv[1]->size() * sizeof(uint32_t) == dump_what))) {
		// debugging (dump_pipeline in kyty-uwp.json): the shaders of this pipeline, as they are, for comparing builds of the same shader
		std::vector<std::span<const uint8_t>>  dxil;
		std::vector<std::span<const uint32_t>> spirv;
		for (const auto* shader: pipeline->trace.dxil) {
			dxil.emplace_back(shader->bytecode);
		}
		for (const auto& program: pipeline->trace.spirv) {
			spirv.emplace_back(*program);
		}
		Log::WriteToConsoleAndLog(fmt::format("pipeline {} shaders saved to {} (\"dump_{}\")\n", m_pipeline_count,
		                                      D3D12::SaveShaderDump(fmt::format("dump_{}", m_pipeline_count), dxil, spirv), m_pipeline_count));
	}
	if (emulated) {
		// Only the pixel stage has resources; the vertex stage reads the records, a root SRV.
		pipeline->layout.runtime_data = linked.vertex.requires_runtime_data;
		pipeline->layout.mesh_scratch = RootLayout::MeshScratch::Read;
	} else {
		pipeline->layout.Add(vs_input_info.stage.module->info,
		                     linked.vertex.requires_runtime_data ||
		                         linked.geometry.requires_runtime_data);
	}
	if (ps_input_info != nullptr) {
		pipeline->layout.Add(ps_input_info->stage.module->info, linked.pixel.requires_runtime_data);
	}
	pipeline->layout.tess_scratch = role == TessRole::Capture  ? RootLayout::TessScratch::Capture
	                                : role == TessRole::Domain ? RootLayout::TessScratch::Domain
	                                                           : RootLayout::TessScratch::None;
	// The vertex stage reads the user clip planes from the push constants (PushData::UserClipPlaneDword).
	pipeline->layout.push_constants = pipeline->layout.push_constants || vs_input_info.user_clip_planes != 0;
	pipeline->root_signature = GetRootSignature(pipeline->layout);
	if (pipeline->root_signature == nullptr || !linked.vertex.IsValid() || (ps_input_info != nullptr && !linked.pixel.IsValid()) || (has_geometry && !linked.geometry.IsValid())) {
		return pipeline; // reported where it failed; the draws that need it are skipped
	}

	// Vertex attributes: spirv_to_dxil names the input at location N TEXCOORD<N>. (A domain draw has none: the TES reads its
	// domain point and its patch's record.)
	const auto&                           vertex_input = key.state.vertex_input;
	std::vector<D3D12_INPUT_ELEMENT_DESC> elements(role == TessRole::Domain ? 0u : vertex_input.attribute_count);
	for (uint32_t index = 0; index < elements.size(); index++) {
		const auto& attribute = vertex_input.attributes[index];
		const auto  registers = vs_input_info.resources_dst[index].registers_num;
		const auto  compiled  = vs_input_info.stage.module->info.info.vertex_fetch_components[index];
		const auto  used      = compiled > 0 ? static_cast<uint32_t>(compiled)
		                                     : static_cast<uint32_t>(registers);
		vk::Format format     = vk::Format::eUndefined;
		uint32_t   size       = 0;
		GetInputFormat(vs_input_info.resources[index], format, size, used);
		if (vs_input_info.resources[index].AddTid() || vs_input_info.resources[index].SwizzleEnabled()) {
			UnsupportedOnce("vertex fetch with an index or thread id offset or a swizzle");
			return pipeline;
		}
		const bool instance = vertex_input.bindings[attribute.binding].instance;
		auto&      element  = elements[index];
		element.SemanticName         = "TEXCOORD";
		element.SemanticIndex        = index;
		element.Format               = D3D12::VertexFormat(format);
		element.InputSlot            = attribute.binding;
		element.AlignedByteOffset    = attribute.offset;
		element.InputSlotClass       = instance ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
		                                        : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
		element.InstanceDataStepRate = instance ? 1 : 0;
		if (element.Format == DXGI_FORMAT_UNKNOWN) {
			UnsupportedOnce(fmt::format("vertex format {}", vk::to_string(format)));
			return pipeline;
		}
	}

	const auto root_layout_hash = RootNameHash(pipeline->layout, pipeline->root_signature);
	if (native_mesh) {
		MeshPipelineStream stream {};
		stream.root.value = pipeline->root_signature;
		stream.ms.value   = Bytecode(linked.vertex);
		stream.ps.value   = Bytecode(linked.pixel);
		SetOutputState(stream, key);
		const auto loaded_before = m_loaded_pipelines;
		pipeline->pipeline = LoadOrCreate(GraphicsPipelineName(stream, elements, root_layout_hash),
		                                  {sizeof(stream), &stream}, {&linked.vertex, &linked.pixel});
		CountNewPipeline(loaded_before, linked.from_cache);
		return pipeline;
	}

	GraphicsPipelineStream stream {};
	stream.root.value = pipeline->root_signature;
	stream.vs.value   = Bytecode(linked.vertex);
	stream.gs.value   = Bytecode(linked.geometry);
	stream.ps.value   = Bytecode(linked.pixel);
	SetOutputState(stream, key);
	if (depth_in_shader) {
		stream.rasterizer.value.DepthClipEnable = FALSE;
	}
	if (geometry_stage == GeometryStage::PointSquares) {
		// The guest does not cull points (nor fill them as lines): their squares face whichever way the strip winds.
		stream.rasterizer.value.CullMode = D3D12_CULL_MODE_NONE;
		stream.rasterizer.value.FillMode = D3D12_FILL_MODE_SOLID;
	}
	stream.input_layout.value = {elements.data(), static_cast<UINT>(elements.size())};
	stream.strip_cut.value    = static_cast<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(key.strip_cut);
	// An emulated mesh program's draw takes the primitives it outputs (RecordEmulatedMeshDraw), not the guest's input topology.
	const auto emulated_topology = vs_input_info.mesh.output_primitive_size == 1u ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
	                               : vs_input_info.mesh.output_primitive_size == 2u ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE
	                                                                                : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	stream.topology.value     = role == TessRole::Capture  ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
	                            : role == TessRole::Domain ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
	                            : emulated                 ? emulated_topology
	                                                       : TopologyType(params.topology);

	const auto loaded_before = m_loaded_pipelines;
	pipeline->pipeline = LoadOrCreate(GraphicsPipelineName(stream, elements, root_layout_hash),
	                                  {sizeof(stream), &stream}, {&linked.vertex, &linked.geometry, &linked.pixel});
	CountNewPipeline(loaded_before, linked.from_cache);
	return pipeline;
}

template <typename Stream>
void PipelineCache::SetOutputState(Stream& stream, const GraphicsKey& key) const {
	const auto& rendering = key.state.rendering;
	const auto& params    = key.state.static_params;

	auto& blend                  = stream.blend.value;
	blend.AlphaToCoverageEnable  = params.alpha_to_coverage_enable ? TRUE : FALSE;
	blend.IndependentBlendEnable = TRUE;
	for (auto& target: blend.RenderTarget) {
		target = {FALSE,          FALSE,           D3D12_BLEND_ONE,  D3D12_BLEND_ZERO,
		          D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
		          D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
	}
	for (uint32_t i = 0; i < rendering.color_count; i++) {
		auto& target = blend.RenderTarget[i];
		// D3D12 and Vulkan share the channel bit order.
		target.RenderTargetWriteMask = static_cast<UINT8>(params.color_mask[i] & 0x0fu);
		target.BlendEnable           = params.blend_enable[i] ? TRUE : FALSE;
		target.SrcBlend  = BlendFactor(params.color_srcblend[i], false, m_alpha_blend_factor);
		target.DestBlend = BlendFactor(params.color_destblend[i], false, m_alpha_blend_factor);
		target.BlendOp   = BlendOp(params.color_comb_fcn[i]);
		const bool separate = params.separate_alpha_blend[i];
		target.SrcBlendAlpha = BlendFactor(
		    separate ? params.alpha_srcblend[i] : params.color_srcblend[i], true, false);
		target.DestBlendAlpha = BlendFactor(
		    separate ? params.alpha_destblend[i] : params.color_destblend[i], true, false);
		target.BlendOpAlpha = BlendOp(separate ? params.alpha_comb_fcn[i] : params.color_comb_fcn[i]);
		stream.render_targets.value.RTFormats[i] =
		    rendering.color_formats[i] == vk::Format::eUndefined
		        ? DXGI_FORMAT_UNKNOWN
		        : D3D12::GetFormatInfo(rendering.color_formats[i]).view;
	}
	stream.render_targets.value.NumRenderTargets = rendering.color_count;
	stream.sample_mask.value                     = UINT_MAX;

	auto& rasterizer = stream.rasterizer.value;
	rasterizer.FillMode =
	    params.polygon_mode == vk::PolygonMode::eLine ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
	if (params.polygon_mode == vk::PolygonMode::ePoint) {
		static std::atomic_bool warned = false;
		WarnOnce(warned, "point fill mode is unsupported; filling polygons");
	}
	// Culling both faces draws nothing; RenderExecutor skips such triangle draws.
	rasterizer.CullMode = params.cull_front == params.cull_back ? D3D12_CULL_MODE_NONE
	                      : params.cull_front                   ? D3D12_CULL_MODE_FRONT
	                                                            : D3D12_CULL_MODE_BACK;
	// Both APIs decide the winding in render target space with Y pointing down.
	rasterizer.FrontCounterClockwise = params.face ? FALSE : TRUE;
	rasterizer.DepthBias             = key.depth_bias;
	rasterizer.DepthBiasClamp        = key.depth_bias_clamp;
	rasterizer.SlopeScaledDepthBias  = key.slope_scaled;
	rasterizer.DepthClipEnable       = params.depth_clip_enable ? TRUE : FALSE;
	rasterizer.MultisampleEnable     = params.samples > 1 ? TRUE : FALSE;

	stream.depth_stencil.value = key.depth_stencil;
	stream.depth_format.value  = DepthViewFormat(rendering);
	const bool attachments     = rendering.color_count != 0 || stream.depth_format.value != DXGI_FORMAT_UNKNOWN;
	if (attachments) {
		stream.samples.value = {params.samples, 0};
	} else {
		// Without attachments the rasterizer sample count is forced.
		stream.samples.value          = {1, 0};
		rasterizer.ForcedSampleCount = params.samples > 1 ? params.samples : 0;
	}
}

PipelineCache::Pipeline& PipelineCache::GetGraphicsPipeline(CommandBuffer& command, const DrawRenderState& state,
                                                            std::span<const RenderColorInfo> colors, const RenderDepthInfo& depth,
                                                            uint32_t strip_cut, FacePass faces, bool depth_in_shader) {
	KYTY_PROFILER_BLOCK("PipelineCache::GetGraphicsPipeline");
	const auto  vertex_info   = state.VertexStages();
	const auto* ps_input_info = state.ps_active ? &state.ps_input_info : nullptr;
	const auto& vs_input_info = vertex_info.front();
	EXIT_IF(vs_input_info.stage.module == nullptr || (ps_input_info != nullptr && ps_input_info->stage.module == nullptr));

	GraphicsPrograms        programs;
	std::array<uint64_t, 3> vertex_ids {};
	for (uint32_t i = 0; i < vertex_info.size(); i++) {
		programs.vertex[i] = *vertex_info[i].stage.module;
		vertex_ids[i]      = programs.vertex[i].id;
	}
	if (ps_input_info != nullptr) {
		programs.pixel = *ps_input_info->stage.module;
	}
	GraphicsKey key;
	key.state = MakeGraphicsPipelineKey(m_graphics, colors, depth, vertex_info, command,
	                                    ps_input_info, state.topology, state.primitive_restart_enable, vertex_ids, programs.pixel.id);
	key.depth_stencil   = DepthStencilDesc(depth, key.state.rendering);
	key.strip_cut       = strip_cut;
	key.depth_in_shader = depth_in_shader;
	if (faces != FacePass::Guest) {
		key.state.static_params.cull_front = faces == FacePass::Back;
		key.state.static_params.cull_back  = faces == FacePass::Front;
	}

	const auto& ctx         = command.GetRegisters();
	const auto& mode        = ctx.GetModeControl();
	const auto& poly_offset = ctx.GetPolyOffset();
	const bool  use_front   = mode.poly_offset_front_enable && !mode.cull_front;
	const bool  use_back    = mode.poly_offset_back_enable && !mode.cull_back;
	if ((use_front || use_back) && key.state.rendering.depth_format != vk::Format::eUndefined) {
		// D3D12 has one bias for both faces. Prefer a visible front face when both are enabled.
		const float constant = PolygonOffsetConstantFactor(
		    use_front ? poly_offset.front_offset : poly_offset.back_offset, poly_offset,
		    depth.desc.view_info.format);
		key.depth_bias       = static_cast<int32_t>(std::lround(constant));
		key.depth_bias_clamp = poly_offset.clamp;
		key.slope_scaled = (use_front ? poly_offset.front_scale : poly_offset.back_scale) / 16.0f;
	}

	Common::LockGuard lock(m_mutex);
	if (auto found = m_graphics_pipelines.find(key); found != m_graphics_pipelines.end()) {
		return *found->second;
	}
	// A tessellated draw's own draw is its domain draw: the TES is its vertex stage (IR::TessEmulation).
	const bool tessellation = vertex_info.size() == 3;
	auto       stage_programs = programs;
	if (tessellation) {
		stage_programs.vertex[0] = programs.vertex[2];
	}
	auto pipeline = CreateGraphicsPipeline(key, tessellation ? vertex_info[2] : vs_input_info, ps_input_info, stage_programs,
	                                       tessellation ? TessRole::Domain : TessRole::None);
	auto [found, inserted] = m_graphics_pipelines.emplace(key, std::move(pipeline));
	EXIT_IF(!inserted);
	return *found->second;
}

PipelineCache::Pipeline& PipelineCache::GetTessCapturePipeline(CommandBuffer& command, const DrawRenderState& state) {
	KYTY_PROFILER_BLOCK("PipelineCache::GetTessCapturePipeline");
	const auto& local = state.vertex_info[0];
	EXIT_IF(local.stage.module == nullptr);
	GraphicsPrograms programs;
	programs.vertex[0] = *local.stage.module;
	const std::array<uint64_t, 3> vertex_ids {programs.vertex[0].id, 0, 0};
	// Points without targets: they rasterize nothing.
	const RenderDepthInfo no_depth {};
	GraphicsKey           key;
	key.state         = MakeGraphicsPipelineKey(m_graphics, {}, no_depth, std::span {&local, 1}, command, nullptr,
	                                            vk::PrimitiveTopology::ePointList, false, vertex_ids, 0);
	key.depth_stencil = DepthStencilDesc(no_depth, key.state.rendering);
	key.strip_cut     = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;

	Common::LockGuard lock(m_mutex);
	if (auto found = m_graphics_pipelines.find(key); found != m_graphics_pipelines.end()) {
		return *found->second;
	}
	auto pipeline = CreateGraphicsPipeline(key, local, nullptr, programs, TessRole::Capture);
	auto [found, inserted] = m_graphics_pipelines.emplace(key, std::move(pipeline));
	EXIT_IF(!inserted);
	return *found->second;
}

void PipelineCache::NameNewPipeline(Pipeline& pipeline, std::string description) {
	description = fmt::format("pipeline {}: {}", ++m_pipeline_count, description);
	pipeline.trace.name.assign(description.begin(), description.end());
}

PipelineCache::Statistics PipelineCache::GetStatistics() const {
	// The app's UI asks for these while a pipeline may be compiling for many seconds with the
	// lock held (the Xbox ends a game whose UI stops responding): it gets the last numbers then.
	std::lock_guard statistics_lock(m_statistics_mutex);
	if (m_mutex.TryLock()) {
		m_statistics = {m_shaders.size(), m_compute_pipelines.size(), m_graphics_pipelines.size(),
		                m_root_signatures.size(), m_loaded_pipelines, m_cached_pipelines,
		                m_saved_pipelines};
		m_statistics.new_shaders = m_new_shaders;
		const auto programs = m_programs.GetProgramCounts();
		for (size_t stage = 0; stage < programs.size(); stage++) {
			(stage == static_cast<size_t>(ShaderType::Compute) ? m_statistics.compute_shaders
			                                                   : m_statistics.drawing_shaders) +=
			    programs[stage];
		}
		m_mutex.Unlock();
	}
	return m_statistics;
}

void PipelineCache::CountNewPipeline(uint64_t loaded_before, bool translated_from_cache) {
	if (m_loaded_pipelines != loaded_before || translated_from_cache) {
		m_cached_pipelines++;
	}
}

} // namespace Libs::Graphics
