#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_PIPELINECACHE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_PIPELINECACHE_H_

#include "common/common.h"
#include "common/threads.h"
#include "graphics/host_gpu/d3d12/d3d12Common.h"
#include "graphics/host_gpu/d3d12/dxilCompiler.h"
#include "graphics/host_gpu/d3d12/gpuTrace.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCacheFile.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineState.h"
#include "graphics/shader/programCache.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <semaphore>
#include <span>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics {

class CommandBuffer;
struct DrawRenderState;
struct GraphicContext;
struct RenderColorInfo;
struct RenderDepthInfo;

// Resources a pipeline binds, in root signature order: root constants (push data), root
// constants (spirv_to_dxil runtime data), a CBV/SRV/UAV table and a sampler table.
struct RootLayout {
	enum class RangeType : uint8_t { Srv, Uav, Sampler };
	struct Range {
		uint32_t  space = 0; // ShaderRecompiler::IR::NativeBinding of the guest resource kind
		uint32_t  count = 0;
		RangeType type  = RangeType::Srv;

		bool operator==(const Range&) const = default;
	};

	// The buffers of a mesh program run as a compute shader (ShaderRecompiler::IR::MeshEmulation),
	// as root descriptors after the tables: Write is the compute shader's records and indices (two
	// UAVs), Read the vertex stage's records (one SRV).
	enum class MeshScratch : uint8_t { None, Write, Read };

	std::vector<Range> views;
	std::vector<Range> samplers;
	bool               push_constants = false;
	bool               runtime_data   = false;
	bool               graphics       = false;
	// The programs read guest memory by address through bindless descriptors (BdaPageTable): by
	// indexing the descriptor heap (shader model 6.6) ...
	bool               heap_indexing  = false;
	// ... or, where the device cannot, through a descriptor table over the heap's first
	// descriptors, the guest buffer table (HostShaderFeatures::guest_pointer_table), which follows
	// the other tables.
	bool               guest_table    = false;
	// The image binding kinds (bit ImageBindingIndex) whose resident image heap arrays the programs
	// declare (ShaderRecompiler::IR::ImageHeapSpace): one table after the guest buffer table, a
	// range per kind over the same descriptors.
	uint64_t           image_heap_kinds = 0;
	MeshScratch        mesh_scratch   = MeshScratch::None;
	// The buffers of a tessellated draw (ShaderRecompiler::IR::TessEmulation), root descriptors after the tables: the capture draw's
	// (parameters, the capture written), the hull pass's (parameters, the capture and the slots read, the records written) and the
	// domain draw's (parameters, the records and the domain points read).
	enum class TessScratch : uint8_t { None, Capture, Hull, Domain };
	TessScratch        tess_scratch   = TessScratch::None;

	bool operator==(const RootLayout&) const = default;

	// The root parameter of the runtime data, which follows the push constants.
	[[nodiscard]] uint32_t RuntimeDataParameter() const noexcept { return push_constants ? 1 : 0; }
	// The root parameter of the guest buffer table, which follows the view and sampler tables.
	[[nodiscard]] uint32_t GuestTableParameter() const noexcept {
		return (push_constants ? 1u : 0u) + (runtime_data ? 1u : 0u) + (views.empty() ? 0u : 1u) +
		       (samplers.empty() ? 0u : 1u);
	}
	// The root parameter of the image heap table, which follows the guest buffer table.
	[[nodiscard]] uint32_t ImageHeapParameter() const noexcept {
		return GuestTableParameter() + (guest_table ? 1u : 0u);
	}
	// The root parameter of the first mesh scratch buffer, which follows the tables: the records, the indices (compute only) and
	// the primitive IDs (IR::MeshEmulation).
	[[nodiscard]] uint32_t MeshScratchParameter() const noexcept {
		return ImageHeapParameter() + (image_heap_kinds != 0 ? 1u : 0u);
	}
	// The root parameter of the first tessellation buffer (a layout has mesh or tessellation buffers, not both).
	[[nodiscard]] uint32_t TessScratchParameter() const noexcept { return MeshScratchParameter(); }

	void Add(const ShaderRecompiler::IR::CompiledShaderInfo& program, bool program_runtime_data);
};

// Whether the root signature needs push constants for `program`: its push data, or the draw
// parameters of a mesh program, which come first.
[[nodiscard]] bool UsesPushConstants(const ShaderRecompiler::IR::CompiledShaderInfo& program);

// Whether `program` samples with depth comparison through its binding of `kind`; the layout
// then has a second sampler range for them (D3D12::ComparisonSamplerSpaceOffset).
[[nodiscard]] bool HasComparisonSamplers(const ShaderRecompiler::IR::CompiledShaderInfo& program,
                                         ShaderRecompiler::IR::DescriptorBindingKind     kind);

class PipelineCache {
public:
	// image_heap: the resident image heap the programs map GPU-indexed image tables to.
	PipelineCache(GraphicContext& graphics, ShaderRecompiler::IR::ImageHeapSource* image_heap);
	~PipelineCache();
	// Whether the device has blend factors for the constant's alpha on color channels (not the Xbox: the pipelines use the
	// constant color in their place, and SetDynamicState makes that exact where it can).
	[[nodiscard]] bool AlphaBlendFactor() const noexcept { return m_alpha_blend_factor; }
	KYTY_CLASS_NO_COPY(PipelineCache);

	// Writes translated shaders and compiled pipelines to the title's cache file, which the next
	// run starts from (the D3D12 counterpart of the Vulkan pipeline cache), when there are new ones.
	void Save();
	// Called every frame: saves, in the background, once no new pipeline was compiled for a few
	// seconds (or a minute after the last save while they keep coming), so the file is current even
	// when the app isn't closed properly (on the Xbox, it may be ended any time).
	void SaveWhenIdle();

	// A guest compute program translated to DXIL.
	struct Shader {
		uint64_t          id    = 0;
		ShaderType        stage = ShaderType::Unknown;
		D3D12::DxilShader dxil;
		bool              from_cache = false; // translated by an earlier run

		explicit operator bool() const { return id != 0; }
	};

	// Guest graphics programs as SPIR-V. They become DXIL together, per pipeline, so the
	// interfaces between their stages match.
	using GraphicsPrograms = ShaderProgramCache::GraphicsPrograms;

	struct Pipeline {
		RootLayout           layout;
		ID3D12RootSignature* root_signature = nullptr;
		ID3D12PipelineState* pipeline       = nullptr;
		// Its geometry shader applies the depth range (GetGraphicsPipeline's `depth_in_shader`): the viewports keep 0 to 1.
		bool depth_in_shader = false;
		// For the GPU trace: a device removal report names the pipeline the GPU stopped in and
		// saves its shaders.
		D3D12::TracedPipeline trace;
	};

	// Reads the shaders and registers bound in `command` into the state's shader stages.
	void          GetGraphicsPrograms(const CommandBuffer& command, DrawRenderState& state);
	// An empty shader skips the dispatch.
	const Shader& GetComputeProgram(const HW::ComputeShaderInfo& regs, ShaderComputeInputInfo& input_info);
	Pipeline&     GetComputePipeline(const ShaderComputeInputInfo& input_info);
	// The compute pipeline of a mesh program that runs as a compute shader (the vertex program's
	// ShaderVertexInputInfo::mesh.compute_emulation); its draw uses GetGraphicsPipeline with the
	// vertex stage that reads what it wrote.
	Pipeline&     GetMeshComputePipeline(const ShaderVertexInputInfo& vertex_info,
	                                     const CompiledProgram&       program);
	// The faces a pipeline draws: as the guest culls them, or only the front or back faces (a draw whose faces have different
	// stencil references or masks is drawn once per face).
	enum class FacePass : uint8_t { Guest, Front, Back };
	// The draw state's pipeline with the depth state `depth` (the state's own, or its back faces' values); `strip_cut` is the
	// index that restarts strips (a D3D12_INDEX_BUFFER_STRIP_CUT_VALUE).
	// `depth_in_shader`: the draw's viewport depth range leaves 0 to 1 (renderCommands.cpp, DepthRangeInShader): where a geometry
	// shader can take the draw's stages, the pipeline applies the range in it and clamps depth instead of clipping it
	// (Pipeline::depth_in_shader).
	Pipeline& GetGraphicsPipeline(CommandBuffer& command, const DrawRenderState& state,
	                             std::span<const RenderColorInfo> colors, const RenderDepthInfo& depth,
	                              uint32_t strip_cut, FacePass faces = FacePass::Guest, bool depth_in_shader = false);
	// A tessellated draw (ShaderRecompiler::IR::TessEmulation): the capture draw's pipeline (the LS as its vertex stage, points, no
	// targets) and the hull pass's (the HS as a compute shader). Its domain draw's is GetGraphicsPipeline's, the TES its vertex stage.
	Pipeline& GetTessCapturePipeline(CommandBuffer& command, const DrawRenderState& state);
	Pipeline& GetTessHullPipeline(const ShaderVertexInputInfo& hull_info);

	struct Statistics {
		uint64_t shaders            = 0;
		uint64_t compute_pipelines  = 0;
		uint64_t graphics_pipelines = 0;
		uint64_t root_signatures    = 0;
		uint64_t loaded_pipelines   = 0; // taken from the saved pipeline library
		// Made from the saved cache: taken from the pipeline library, or (where there is none,
		// the Xbox) with shaders translated before.
		uint64_t cached_pipelines   = 0;
		// In the cache file: the pipelines it had at the start, plus those made since without it,
		// once saved.
		uint64_t saved_pipelines    = 0;
		// The game's programs compiled so far (ShaderProgramCache::GetProgramCounts): compute, and
		// the drawing stages (vertex, pixel and the others).
		uint64_t compute_shaders    = 0;
		uint64_t drawing_shaders    = 0;
		// The DXIL shaders translated since the start that were not in the saved cache.
		uint64_t new_shaders        = 0;
	};
	[[nodiscard]] Statistics GetStatistics() const;

	[[nodiscard]] const D3D12::DxilCompiler& GetCompiler() const noexcept { return m_compiler; }

private:
	struct RootLayoutHash {
		std::size_t operator()(const RootLayout& layout) const;
	};

	// The shared pipeline state plus the state D3D12 fixes in pipelines rather than in commands.
	struct GraphicsKey {
		GraphicsPipelineKey      state;
		D3D12_DEPTH_STENCIL_DESC1 depth_stencil {};
		int32_t                  depth_bias       = 0;
		float                    depth_bias_clamp = 0.0f;
		float                    slope_scaled     = 0.0f;
		uint32_t                 strip_cut        = 0;
		bool                     depth_in_shader  = false;

		bool operator==(const GraphicsKey& other) const;
	};
	struct GraphicsKeyHash {
		std::size_t operator()(const GraphicsKey& key) const;
	};

	// The DXIL of a vertex (or mesh)/pixel program pair, linked; stages without bytecode are
	// absent.
	struct LinkedPrograms {
		D3D12::DxilShader vertex;
		D3D12::DxilShader geometry;
		D3D12::DxilShader pixel;
		bool              from_cache = false; // translated by an earlier run
		bool              overridden = false; // a stage was replaced by a file of the shader_override folder
		bool              watched    = false; // the GPU watchdog counts its finished draws
	};
	// The geometry shader a pipeline adds (rectListShader.h): none, rect lists' quads, triangles' or strips' last vertex first
	// (the guest's last provoking vertex), points as squares (the guest's point sizes), or triangles as they are (for the depth
	// range alone).
	enum class GeometryStage : uint8_t { None, RectList, LastVertexFirst, LastVertexFirstStrip, PointSquares, PassThrough };
	// Vertex and pixel program ids, geometry stage, sample-rate shading, OpenGL clip-space depth, the depth range in the geometry
	// shader.
	using LinkKey = std::tuple<uint64_t, uint64_t, GeometryStage, bool, bool, bool>;

	const Shader*         Translate(const CompiledProgram& program, ShaderType stage);
	const LinkedPrograms& Link(const GraphicsPrograms& programs, GeometryStage geometry_stage, bool depth_in_shader,
	                           bool sample_rate_shading, bool clip_halfz,
	                           const ShaderVertexInputInfo& vertex_info,
	                           const ShaderPixelInputInfo*  ps_input_info);
	ID3D12RootSignature*  GetRootSignature(const RootLayout& layout);
	// The part of a tessellated draw a graphics pipeline draws: none (an ordinary draw), its capture draw or its domain draw.
	enum class TessRole : uint8_t { None, Capture, Domain };
	std::unique_ptr<Pipeline> CreateGraphicsPipeline(const GraphicsKey& key,
	                                                 const ShaderVertexInputInfo& vs_input_info,
	                                                 const ShaderPixelInputInfo* ps_input_info,
	                                                 const GraphicsPrograms&     programs,
	                                                 TessRole                    role = TessRole::None);
	// Sets the state of a graphics pipeline stream after its shaders: blending, rasterization,
	// depth-stencil and the attachment formats.
	template <typename Stream>
	void SetOutputState(Stream& stream, const GraphicsKey& key) const;
	// Loads the pipeline `name` names from the pipeline library, or creates and stores it.
	ID3D12PipelineState* LoadOrCreate(const std::wstring&                    name,
	                                  const D3D12_PIPELINE_STATE_STREAM_DESC& desc,
	                                  std::initializer_list<const D3D12::DxilShader*> shaders);
	void                 InitializeDiskCache();
	[[nodiscard]] std::string CacheSignature() const;

	// Where the driver keeps no compiled pipelines (no pipeline library), the cache file describes each pipeline instead (its
	// stream, root signature and shaders), so that a later run can build them in the background before the game asks for them: the game menu's
	// "Compile pipelines" (Common::PipelinePrewarm).
	struct PipelineRecord {
		std::wstring                          name;
		std::vector<uint8_t>                  stream;      // the stream as it was built; its pointers are set again on loading
		uint64_t                              root_blob = 0; // the root signature's serialized blob, by hash
		std::array<uint64_t, 3>               shaders {};  // the stream's bytecode by hash, in stream order (0: none)
		std::vector<D3D12_INPUT_ELEMENT_DESC> elements;    // all named TEXCOORD
	};
	enum class PrewarmState : uint8_t { Queued, Building, Done, Taken };
	struct Prewarm {
		PrewarmState         state    = PrewarmState::Queued;
		ID3D12PipelineState* pipeline = nullptr;
	};
	// Keeps the record of a pipeline made or taken in this session (once).
	void                 RecordPipeline(const std::wstring& name, const D3D12_PIPELINE_STATE_STREAM_DESC& desc);
	// The root signature made from `blob` (one per blob, shared by the renderer and the prewarm threads).
	ID3D12RootSignature* RootSignatureFromBlob(uint64_t hash, std::span<const uint8_t> blob);
	// What a pipeline's name holds of its root signature: the layout and the serialized blob, so that a build that lays out or
	// serializes it differently looks up other pipelines in a cache kept across builds.
	[[nodiscard]] uint64_t RootNameHash(const RootLayout& layout, ID3D12RootSignature* root);
	// Builds a pipeline from its record; nullptr when the record doesn't fit this build.
	ID3D12PipelineState* BuildFromRecord(const PipelineRecord& record);
	uint64_t             AppendRecords(std::vector<uint8_t>& payload); // returns how many it wrote
	bool                 ParseRecords(std::span<const uint8_t> data);
	// Called every frame: takes the request of the game menu or the library.
	void                 PrewarmTick();
	// `largest_first`: the records with the most shader code first (BuildBeforeStart, where the game waits for all of them).
	void                 StartPrewarm(uint32_t workers = PREWARM_WORKERS, bool largest_first = false);
	void                 PrewarmWorker();
	// Common::PipelinePrewarm::BuildBeforeStart: all described pipelines, `workers` at a time, before the game runs; returns when they are built.
	void                 BuildBeforeStart(uint32_t workers);
	// What the pager leaves the game: the app's limit without what the others take and the pager's headroom (UINT64_MAX without a limit).
	[[nodiscard]] uint64_t PrewarmGameRoom() const;
	// The prewarmed pipeline `name`, waiting while a thread builds it; nullptr when there is none (or it is still queued, which leaves it
	// to the caller).
	ID3D12PipelineState* TakePrewarmed(const std::wstring& name);

	std::mutex                                         m_record_mutex;
	std::unordered_map<uint64_t, std::vector<uint8_t>> m_blobs;
	std::unordered_map<ID3D12RootSignature*, uint64_t> m_root_blob_of;
	std::unordered_map<uint64_t, ID3D12RootSignature*> m_root_by_blob;
	std::vector<PipelineRecord>                        m_records;      // this session's, in the order they were first needed
	std::unordered_map<std::wstring, size_t>           m_record_index; // into m_records
	std::vector<PipelineRecord>                        m_file_records; // the file's
	std::mutex                                         m_prewarm_mutex;
	std::condition_variable                            m_prewarm_done;
	std::unordered_map<std::wstring, Prewarm>          m_prewarm;
	size_t                                             m_prewarm_next = 0;           // into m_prewarm_order
	std::vector<size_t>                                m_prewarm_order;              // indices of m_file_records in build order
	size_t                                             m_prewarm_largest = SIZE_MAX; // the record largest-first starts with
	std::vector<std::thread>                           m_prewarm_threads;
	std::atomic_bool                                   m_prewarm_stop {false};
	std::atomic_bool                                   m_prewarm_running {false};
	std::atomic<uint32_t>                              m_prewarm_active {0}; // workers still building
	static constexpr uint32_t                          PREWARM_WORKERS = 2;
	uint64_t                                           m_prewarm_start_ms = 0;
	uint64_t                                           m_prewarm_built    = 0;
	uint64_t                                           m_prewarm_build_us = 0;
	uint64_t                                           m_prewarm_peak_us  = 0;
	uint64_t                                           m_taken_prewarmed  = 0;
	uint64_t                                           m_waited_us        = 0;
	// Two CreatePipelineState at a time, of the prewarm workers and the GPU thread. (One at a time before: the Xbox's driver compiler once made a null call on a
	// driver thread with two at once. Runs of a game's start with two and four at once did not, and two build its known pipelines in about 60% of the time.)
	struct CreateSlots {
		static constexpr ptrdiff_t Most = 4; // while the game waits for its pipelines (BuildBeforeStart)
		std::counting_semaphore<Most> slots {2};
		void                          lock() { slots.acquire(); }
		void                          unlock() { slots.release(); }
		void                          Widen(ptrdiff_t more) { slots.release(more); }
		void                          Narrow(ptrdiff_t less) {
			for (ptrdiff_t i = 0; i < less; i++) {
				slots.acquire();
			}
		}
	};
	CreateSlots                                        m_create_mutex;

	GraphicContext&                                                     m_graphics;
	D3D12::ComPtr<ID3D12Device2>                                        m_device;
	bool                                                                m_alpha_blend_factor = false;
	uint32_t                                                            m_rejected_pipelines = 0;
	D3D12::DxilCompiler                                                 m_compiler;
	ShaderProgramCache                                                  m_programs;
	std::unordered_map<uint64_t, std::unique_ptr<Shader>>               m_shaders;
	void NameNewPipeline(Pipeline& pipeline, std::string description);
	// After a new pipeline was made: counts it when it came from the saved cache (Statistics).
	void CountNewPipeline(uint64_t loaded_before, bool translated_from_cache);

	std::map<LinkKey, LinkedPrograms>                                   m_linked;
	uint32_t                                                            m_pipeline_count = 0;
	std::unordered_map<RootLayout, ID3D12RootSignature*, RootLayoutHash> m_root_signatures;
	std::unordered_map<uint64_t, std::unique_ptr<Pipeline>>             m_compute_pipelines;
	std::unordered_map<GraphicsKey, std::unique_ptr<Pipeline>, GraphicsKeyHash>
	                      m_graphics_pipelines;
	PipelineCacheFile     m_cache_file;
	// Compiled pipelines by name; they are read from m_library_data, which must outlive it.
	std::vector<uint8_t>                  m_library_data;
	D3D12::ComPtr<ID3D12PipelineLibrary1> m_library;
	uint64_t                              m_loaded_pipelines = 0;
	// Pipelines compiled since the start, when the last one was, and how many the file has.
	std::atomic_uint64_t                  m_changes {0};
	std::atomic_uint64_t                  m_last_change_ms {0};
	std::atomic_uint64_t                  m_saved_changes {0};
	// The save ScheduleSave started, in the background, and when it started.
	static constexpr uint64_t             SAVE_IDLE_MS  = 5000;
	static constexpr uint64_t             SAVE_EVERY_MS = 60000;
	void                                  ScheduleSave(uint64_t idle_ms, uint64_t every_ms);
	std::thread                           m_save_thread;
	std::atomic_bool                      m_saving {false};
	std::mutex                            m_save_schedule_mutex;
	uint64_t                              m_last_save_ms = 0; // under m_save_schedule_mutex
	mutable Common::Mutex                 m_mutex;
	// GetStatistics' last numbers, for while m_mutex is held.
	mutable std::mutex                    m_statistics_mutex;
	mutable Statistics                    m_statistics;
	// Pipelines made since the start that came from the saved cache, and shaders translated since the start that did not (Statistics).
	uint64_t                              m_cached_pipelines = 0;
	uint64_t                              m_new_shaders      = 0;
	// The cache file's pipelines, at the start and after the last save (Statistics).
	uint64_t                              m_file_pipelines  = 0;
	uint64_t                              m_saved_pipelines = 0;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_PIPELINECACHE_H_
