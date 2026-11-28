#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_IMAGE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_IMAGE_H_

#include "common/alignment.h"
#include "common/assert.h"
#include "common/slotVector.h"
#include "graphics/host_gpu/renderer/cache/streamBuffer.h"
#include "graphics/host_gpu/renderer/image/imageInfo.h"

#if defined(KYTY_GPU_BACKEND_D3D12)
#include "graphics/host_gpu/d3d12/imageBacking.h"
#else
#include "graphics/host_gpu/graphicContext.h"
#endif

#include <atomic>
#include <compare>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics {

class CommandBuffer;
class CommandScheduler;
class TileManager;
struct ImageTestAccess;

#if !defined(KYTY_GPU_BACKEND_D3D12)
using ImageBacking    = VulkanImage;
using ImageViewHandle = vk::ImageView;
#endif

using ImageId = Common::SlotId;

struct CachedImageView {
	ImageViewInfo   info;
	ImageViewHandle view {};
};

struct ImageUsage {
	bool storage       = false; // bound for storage (the GPU memory report)
	bool render_target = false;
	bool video_out     = false;
};

struct ImageBinding {
#if !defined(KYTY_GPU_BACKEND_D3D12)
	vk::ImageLayout  attachment_layout = vk::ImageLayout::eUndefined;
	vk::AccessFlags2 attachment_access;
#endif
	bool             is_bound      = false;
	bool             is_target     = false;
	bool             needs_rebind  = false;
	bool             force_general = false;
	bool             shader_write  = false;
};

// A host image holding the contents of a guest image. The cache state and view bookkeeping are
// shared; the host resource (`backing`) and the GPU operations are implemented per backend.
class Image final {
public:
	Image(GraphicContext& graphics, CommandScheduler& scheduler, const ImageInfo& info);
	~Image();
	KYTY_CLASS_NO_COPY(Image);

	[[nodiscard]] ImageViewHandle FindView(const ImageViewInfo& view_info);
	void Upload(std::span<const vk::BufferImageCopy> copies, BufferHandle buffer, uint64_t offset,
	            uint64_t size);
	void Download(std::span<const vk::BufferImageCopy> copies, BufferHandle buffer,
	              uint64_t offset, uint64_t size);
	void CopyImage(Image& source);
	void Resolve(Image& source, const ImageSubresourceRange& source_range,
	             const ImageSubresourceRange& destination_range);
	void CopyImageWithBuffer(Image& source, Buffer& buffer, TileManager& tiler);
	void CopyMip(Image& source, uint32_t mip, uint32_t layer);
	// Copies `regions` of `source`, which lie within `range` of both images.
	void CopySubresources(Image& source, const ImageSubresourceRange& range,
	                      std::span<const vk::ImageCopy> regions);
	// Clears `range`; a `format` other than the image format clears through an aliasing view.
	void Clear(CommandBuffer& command, vk::Format format, const vk::ImageSubresourceRange& range,
	           const vk::ClearValue& clear, bool full_image);
#if !defined(KYTY_GPU_BACKEND_D3D12)
	// The caller ends rendering. Begins rendering `layers` layers of one color mip through a
	// `format` view, clearing them or, when `clear` is null, loading them; returns the render area.
	vk::Rect2D BeginColorRendering(vk::Format format, uint32_t level, uint32_t layer, uint32_t layers,
	                               const vk::ClearValue* clear, vk::CommandBuffer command);
#endif

#if defined(KYTY_GPU_BACKEND_D3D12)
	// The state resident image heaps sample their images' views in (any stage); leaving it, or a
	// write, queues a heap change.
	static constexpr uint32_t HeapReadState =
	    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	// Records the transition of `range` (all subresources when empty) to `state`, a
	// D3D12_RESOURCE_STATES value, on the resource `view` reads (the current contents when empty).
	// A resource of another format family is first brought up to date; a write state makes the
	// used resource the only current one.
	void Use(CommandBuffer& command, uint32_t state, std::optional<ImageSubresourceRange> range = {},
	         std::optional<ImageViewHandle> view = {});
	// A shader read of `view` from the view's copy, taken now when the image changed since: D3D12 has no feedback loops, so a draw that
	// samples subresources it renders to reads them as they were before it (ShaderResourceView(view, true) is the copy's view).
	void UseSnapshot(CommandBuffer& command, ImageViewHandle view, uint32_t state);
	[[nodiscard]] ID3D12Resource*             Resource(ImageViewHandle view) const;
	[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE ShaderResourceView(ImageViewHandle view, bool snapshot = false);
	[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE UnorderedAccessView(ImageViewHandle view);
	[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView(ImageViewHandle view);
	// A read-only view lets the image be sampled while it is the depth target.
	[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView(ImageViewHandle view,
	                                                           bool            read_only = false);
	// Frame dump (debugging): the first mip of the first layer of a 2D color image as tight rows of `row_bytes` bytes (the GPU is flushed and waited for). False when it cannot be read.
	[[nodiscard]] bool ReadbackColor(std::vector<uint8_t>& data, uint32_t& width, uint32_t& height, uint32_t& row_bytes);
	// The depth values of `depth` (D32, at `depth_range`'s first level and layer) into this R32 float image (at `range`'s first level
	// and layer), within `rect`: the copy of a draw with copy_depth_to_color.
	void CopyDepthToColor(CommandBuffer& command, Image& depth, const ImageSubresourceRange& depth_range,
	                      const ImageSubresourceRange& range, const D3D12_RECT& rect);
	// Whether layer `layer` of mip `level` of this color image can be rendered to through a `format` view (ClearSelected).
	[[nodiscard]] bool RendersThrough(vk::Format format, uint32_t level, uint32_t layer);
	// Clears each of `layers` layers from `layer` of mip `level`, through a `format` view, with clears[key].clearValue for
	// each key whose bit `keys` sets, where the 64-bit predicate (slice * clears.size() + key) of `predicates` (in the
	// predication state) is not zero (D3D12 predication).
	void ClearSelected(CommandBuffer& command, vk::Format format, uint32_t level, uint32_t layer, uint32_t layers,
	                   uint32_t keys, std::span<const vk::ClearAttachment> clears, const Buffer& predicates);
#else
	using Barriers = std::vector<vk::ImageMemoryBarrier2>;
	[[nodiscard]] Barriers GetBarriers(vk::ImageLayout                      destination_layout,
	                                   vk::AccessFlags2                     destination_access,
	                                   vk::PipelineStageFlags2              destination_stage,
	                                   std::optional<ImageSubresourceRange> range);
	void Transit(vk::ImageLayout destination_layout, vk::AccessFlags2 destination_access,
	             std::optional<ImageSubresourceRange> range, vk::CommandBuffer command_buffer);
#endif

	void MarkCpuDirty() {
		m_cpu_dirty       = true;
		m_maybe_cpu_dirty = false;
		HeapChanged();
	}

	[[nodiscard]] bool IsCpuDirty() const { return m_cpu_dirty || m_maybe_cpu_dirty; }
	[[nodiscard]] bool IsDefinitelyCpuDirty() const { return m_cpu_dirty; }
	[[nodiscard]] bool IsMaybeCpuDirty() const { return m_maybe_cpu_dirty; }
	void               MarkMaybeCpuDirty() {
		if (!IsCpuDirty()) {
			m_maybe_cpu_hash  = HashGuestEdges();
			m_maybe_cpu_dirty = true;
			HeapChanged();
		}
	}
	void ResolveMaybeCpuHash(uint64_t hash) {
		m_maybe_cpu_dirty = false;
		m_cpu_dirty       = hash != m_maybe_cpu_hash;
	}

	void RefreshComplete() {
		m_cpu_dirty       = false;
		m_maybe_cpu_dirty = false;
	}

	[[nodiscard]] bool IsGpuModified() const noexcept { return m_gpu_modified; }
	void               MarkGpuModified() noexcept { m_gpu_modified = true; }
	void               ClearGpuModified() noexcept { m_gpu_modified = false; }

	[[nodiscard]] bool IsBufferModified() const noexcept { return m_buffer_modified; }
	void               MarkBufferModified() noexcept {
		m_buffer_modified = true;
		HeapChanged();
	}
	void               ClearBufferModified() noexcept { m_buffer_modified = false; }

	[[nodiscard]] bool Overlaps(uint64_t address, uint64_t size) const noexcept {
		return info.data.address < address + size && address < info.data.End();
	}
	[[nodiscard]] bool SafeToDownload() const noexcept {
		return IsGpuModified() && !IsBufferModified() && !IsCpuDirty();
	}
	[[nodiscard]] bool IsTracked() const noexcept { return track_addr != 0 && track_addr_end != 0; }
	[[nodiscard]] uint64_t AccountedSize() const noexcept {
		return backing.image == nullptr ? 0 : Common::AlignUp(info.data.size, 1024);
	}
	[[nodiscard]] uint64_t HashGuestEdges() const;
#if defined(KYTY_GPU_BACKEND_D3D12)
	// The GPU memory of the image's D3D12 allocations.
	[[nodiscard]] uint64_t GpuBytes() const;
#endif
	[[nodiscard]] vk::ImageLayout ReadLayout() const noexcept {
		return info.IsDepth() ? vk::ImageLayout::eDepthStencilReadOnlyOptimal
		                      : vk::ImageLayout::eShaderReadOnlyOptimal;
	}
	struct HeapChange {
		GuestRange data;
		uint64_t   serial = 0;
	};

	// Resident image heaps sample an image without rediscovering it until it changes its
	// contents, tracking, identity or layout, which queues a heap change.
	void HeapChanged() const {
		if (heap_refs.load(std::memory_order_relaxed) != 0u) {
			std::scoped_lock lock {heap_mutex};
			heap_changes.push_back({info.data, serial});
		}
	}

	static inline std::mutex              heap_mutex; // After TextureCache::m_lock.
	static inline std::vector<HeapChange> heap_changes;
	static inline std::atomic<uint64_t>   serials {0};

	// Unique per image, unlike ImageId: freed slots are reused.
	const uint64_t   serial = serials.fetch_add(1u, std::memory_order_relaxed) + 1u;
	ImageInfo        info;
	ImageBacking     backing;
	std::vector<CachedImageView> views;
	ImageUsage       usage;
	ImageBinding     binding;
	bool             registered     = false;
	uint64_t         track_addr     = 0;
	uint64_t         track_addr_end = 0;
	// XXH3 of the image's bytes on its untracked head and tail pages; 0 while tracked.
	uint64_t         head_hash      = 0;
	uint64_t         tail_hash      = 0;
	ImageId          depth_id {};
	// Stencil associations that refer to this depth image.
	std::vector<ImageId> stencil_ids;
	// The current stencil plane's mapping into the depth image, also retained by its association.
	ImageSubresourceRange stencil_subresources;
	uint64_t         tick_accessed_last = 0;
	size_t           lru_id             = 0;
	// CommandScheduler tick and guest DCC metadata bytes MaterializeDccClear last read back from
	// the GPU for this image. UINT64_MAX means never. Lets repeated FindImage lookups of the same
	// metadata within the same still-unsubmitted recording (i.e. many draws to the same bound
	// render target) skip the synchronous GPU readback after the first one; the guest bytes are
	// still inspected, so CPU writes and other slices are always seen.
	uint64_t         dcc_readback_tick    = UINT64_MAX;
	uint64_t         dcc_readback_address = 0;
	uint64_t         dcc_readback_size    = 0;
	// Resident image heap elements that select this image.
	std::atomic<uint32_t> heap_refs {0};

private:
	friend struct ImageTestAccess;

	// Creates the host view for a validated, normalized description.
	[[nodiscard]] ImageViewHandle CreateView(const ImageViewInfo& view_info);

#if defined(KYTY_GPU_BACKEND_D3D12)
	struct BufferRegion;
	[[nodiscard]] uint32_t ResourceIndex(vk::Format view_format);
	void                   Transition(CommandBuffer& command, uint32_t resource, uint32_t state,
	                                  std::optional<ImageSubresourceRange> range);
	void                   Synchronize(CommandBuffer& command, uint32_t resource);
	void                   UseCopy(CommandBuffer& command, ImageViewDescriptors& view, uint32_t state);
	void CopyRegions(CommandBuffer& command, std::span<const vk::BufferImageCopy> copies,
	                 BufferHandle buffer, bool upload);
	void UploadWithCpu(CommandBuffer& command, std::span<const vk::BufferImageCopy> copies,
	                   BufferHandle buffer, uint64_t offset, uint64_t size);
	void CopyContents(CommandBuffer& command, Image& source, uint32_t source_resource,
	                  uint32_t destination_resource, std::span<const vk::ImageCopy> copies);
#endif

	[[nodiscard]] static uint32_t             CopyRows(uint64_t row_size, uint32_t rows,
	                                                   uint64_t capacity) noexcept;
	[[nodiscard]] static std::pair<uint32_t, uint32_t>
	SanitizeCopyLayers(const Image& source, const Image& destination, uint32_t depth);

	GraphicContext&   m_graphics;
	CommandScheduler& m_scheduler;
	uint64_t          m_maybe_cpu_hash  = 0;
	bool              m_cpu_dirty       = false;
	bool              m_maybe_cpu_dirty = false;
	bool              m_gpu_modified    = false;
	bool              m_buffer_modified = false;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_IMAGE_H_
