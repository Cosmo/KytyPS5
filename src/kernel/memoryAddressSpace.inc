// Internal memory address-space helpers included by memory.cpp.
// Kept in the same translation unit because they depend on memory.cpp-local helpers.

static constexpr uint64_t HOST_SYSTEM_MANAGED_MIN  = 0x0000040000ull;
static constexpr uint64_t HOST_SYSTEM_MANAGED_MAX  = 0x07ffffbfffull;
#if defined(__APPLE__) && (defined(__x86_64__) || defined(_M_X64))
static constexpr uint64_t HOST_SYSTEM_RESERVED_MAX = 0x0fbfffffffull;
static constexpr uint64_t HOST_USER_MIN            = 0x7000000000ull;
#else
static constexpr uint64_t HOST_SYSTEM_RESERVED_MAX = 0x0fffffffffull;
static constexpr uint64_t HOST_USER_MIN            = 0x1000000000ull;
#endif
static constexpr uint64_t HOST_USER_MAX = 0xfbffffffffull;

static bool GuestFreeRangeContains(uint64_t base, uint64_t range_size, uint64_t candidate,
                                   uint64_t size) {
	const auto range_end = base + range_size;
	return candidate <= range_end && size <= range_end - candidate;
}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
static bool CoalescePlaceholders(uint64_t vaddr, uint64_t size) {
	return VirtualFree(reinterpret_cast<void*>(vaddr), size,
	                   MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS) != 0;
}
#endif

template <typename Regions, typename Region, typename Gap>
static void ForEachSparseRange(const Regions& regions, uint64_t vaddr, uint64_t size,
                               Region&& region, Gap&& gap) {
	const auto end     = vaddr + size;
	auto       mapping = regions.lower_bound(vaddr);
	if (mapping != regions.begin()) {
		auto previous = std::prev(mapping);
		if (previous->second.vaddr + previous->second.size > vaddr) {
			mapping = previous;
		}
	}

	auto cursor = vaddr;
	for (; mapping != regions.end() && mapping->second.vaddr < end; ++mapping) {
		const auto& entry = mapping->second;
		const auto  start = std::max(vaddr, entry.vaddr);
		const auto  bytes = std::min(end, entry.vaddr + entry.size) - start;
		if (cursor < start) {
			gap(cursor, start - cursor);
		}
		region(entry, start, bytes);
		cursor = start + bytes;
	}
	if (cursor < end) {
		gap(cursor, end - cursor);
	}
}

template <typename Regions, typename Source, typename Gap>
static void CopySparseRange(const Regions& regions, uint64_t vaddr, void* data, uint64_t size,
                            Source&& source, Gap&& gap) {
	auto* destination = static_cast<uint8_t*>(data);
	ForEachSparseRange(
	    regions, vaddr, size,
	    [&](const auto& entry, uint64_t start, uint64_t bytes) {
		    std::memcpy(destination + (start - vaddr), source(entry, start), bytes);
	    },
	    [&](uint64_t start, uint64_t bytes) { gap(start, destination + (start - vaddr), bytes); });
}

class GuestBackingStore {
public:
	enum class FailureReason {
		None,
		FixedMapViewFailed,
		PlaceholderMapFailed,
		ProtectFailed,
		AddressRangeUnavailable,
	};

	explicit GuestBackingStore(uint64_t size): m_size(size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		m_handle = VirtualMemory::Windows::CreateGuestSection(m_size);
		if (m_handle == nullptr) {
			EXIT("could not reserve %" PRIu64 " MB for guest direct memory: 0x%08" PRIx32
			     ". Windows commits\n"
			     "this up front, so the paging file is usually what needs to be larger.\n",
			     m_size / (1024U * 1024U), static_cast<uint32_t>(GetLastError()));
		}
		m_backing_base = static_cast<uint8_t*>(VirtualMemory::Windows::MapSectionAlias(m_handle, m_size));
		if (m_backing_base == nullptr) {
			EXIT("direct-memory backing: writable alias failed: 0x%08" PRIx32 "\n",
			     static_cast<uint32_t>(GetLastError()));
		}
#elif KYTY_PLATFORM == KYTY_PLATFORM_LINUX
#if defined(__APPLE__)
		{
			char shm_name[64];
			snprintf(shm_name, sizeof(shm_name), "/kyty-dm-%d-%llx", static_cast<int>(getpid()),
			         static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(this)));
			m_fd = shm_open(shm_name, O_RDWR | O_CREAT | O_EXCL, 0600);
			if (m_fd >= 0) {
				shm_unlink(shm_name);
			}
		}
#else
		m_fd = static_cast<int>(syscall(SYS_memfd_create, "KytyDirectMemory", 0));
#endif
		if (m_fd < 0) {
			EXIT("direct-memory backing: shared fd creation failed: %d\n", errno);
		}
		if (ftruncate(m_fd, static_cast<off_t>(m_size)) != 0) {
			EXIT("direct-memory backing: ftruncate to %" PRIu64 " MB failed: %d\n",
			     m_size / (1024U * 1024U), errno);
		}
		auto* backing = mmap(nullptr, m_size, PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
		if (backing == MAP_FAILED) {
			EXIT("direct-memory backing: writable alias failed: %d\n", errno);
		}
		m_backing_base = static_cast<uint8_t*>(backing);
#endif
	}

	~GuestBackingStore() {
			delete[] bucket.load(std::memory_order_relaxed);
		}
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		for (const auto& [_, entry]: m_maps) {
			UnmapViewPreservePlaceholder(reinterpret_cast<void*>(entry.vaddr), entry.size);
		}
		UnmapViewOfFile(m_backing_base);
		CloseHandle(m_handle);
#elif KYTY_PLATFORM == KYTY_PLATFORM_LINUX
		for (const auto& [_, entry]: m_maps) {
			EXIT_IF(
			    !UnmapViewPreservePlaceholder(reinterpret_cast<void*>(entry.vaddr), entry.size));
		}
		munmap(m_backing_base, m_size);
		close(m_fd);
#endif
	}

	KYTY_CLASS_NO_COPY(GuestBackingStore);

	static const char* GetFailureReasonName(FailureReason reason) {
		switch (reason) {
			case FailureReason::None: return "n/a";
			case FailureReason::FixedMapViewFailed: return "fixed-map-view-failed";
			case FailureReason::PlaceholderMapFailed: return "placeholder-map-failed";
			case FailureReason::ProtectFailed: return "protect-failed";
			case FailureReason::AddressRangeUnavailable: return "address-range-unavailable";
			default: return "unknown";
		}
	}

	[[nodiscard]] uint64_t GetBackingBase() const {
		return reinterpret_cast<uint64_t>(m_backing_base);
	}

	[[nodiscard]] uint64_t GetBackingSize() const { return m_size; }

	void ZeroRange(uint64_t backing_offset, uint64_t size) {
		std::lock_guard lock(m_mutex);
		std::memset(m_backing_base + backing_offset, 0, size);
#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
		g_test_backing_bytes_zeroed += size;
#endif
	}

	void WriteBacking(uint64_t vaddr, const void* data, uint64_t size) {
		// Skip unbacked gaps, mirroring sparse reads that zero-fill them.
		std::lock_guard lock(m_mutex);
		const auto*     source = static_cast<const uint8_t*>(data);
		ForEachSparseRange(
		    m_maps, vaddr, size,
		    [&](const auto& entry, uint64_t start, uint64_t bytes) {
			    std::memcpy(m_backing_base + (entry.backing_offset + start - entry.vaddr),
			                source + (start - vaddr), bytes);
		    },
		    [](uint64_t, uint64_t) {});
	}

	// Needs no lock: page entries are atomic and buckets live as long as the store.
	[[nodiscard]] bool IsBacked(uint64_t vaddr, uint64_t size) const {
		if (size == 0 || UINT64_MAX - vaddr < size) {
			return false;
		}
		for (auto page = vaddr >> PageBits; page <= (vaddr + size - 1u) >> PageBits; ++page) {
			if (LoadPage(page) == 0) {
				return false;
			}
		}
		return true;
	}

	// Needs no lock either, as the alias stays mapped. A read racing an unmap copies the backing's
	// current bytes, or zeros for a page unmapped between the check and the copy.
	bool TryReadBacking(uint64_t vaddr, void* data, uint64_t size) const {
		if (data == nullptr || !IsBacked(vaddr, size)) {
			return false;
		}
#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
		if (g_test_backing_read != nullptr) {
			g_test_backing_read(vaddr, size);
		}
#endif
		auto* destination = static_cast<uint8_t*>(data);
		ForEachRun(
		    vaddr, size,
		    [&](uint64_t offset, uint64_t start, uint64_t bytes) {
			    std::memcpy(destination + (start - vaddr), m_backing_base + offset, bytes);
		    },
		    [&](uint64_t start, uint64_t bytes) {
		    });
	}

	template <typename Gap>
	void ReadSparseBacking(uint64_t vaddr, void* data, uint64_t size, Gap&& gap) {
		std::shared_lock lock(m_mutex);
#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
		if (g_test_backing_read != nullptr) {
			g_test_backing_read(vaddr, size);
		}
#endif
		CopySparseRange(m_maps, vaddr, data, size,
		                [this](const auto& entry, uint64_t start) {
			                return m_backing_base + (entry.backing_offset + start - entry.vaddr);
		                },
		                gap);
	}

	bool MapFixed(uint64_t vaddr, uint64_t size, uint64_t backing_offset,
	              VirtualMemory::Mode mode, FailureReason* failure_reason = nullptr) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (!ReplacePlaceholderView(vaddr, size, backing_offset, mode, failure_reason)) {
			return false;
		}
		std::lock_guard lock(m_mutex);
#else
		std::lock_guard lock(m_mutex);
		if (!MapView(vaddr, size, backing_offset, mode, failure_reason)) {
			return false;
		}
		RemoveMappingsUnlocked(vaddr, size);
#endif
		m_maps.emplace(vaddr, MapEntry {vaddr, size, backing_offset, mode});
		StorePages(vaddr, size, backing_offset);
		return true;
	}

	bool Unmap(uint64_t vaddr, uint64_t size) {
		const auto            end = vaddr + size;
		std::vector<MapEntry> targets;
		{
			std::lock_guard lock(m_mutex);
			auto            current = vaddr;
			while (current < end) {
				const auto* entry = FindContainingUnlocked(current);
				if (entry == nullptr) {
					return false;
				}
				const auto part_size = std::min(end, entry->vaddr + entry->size) - current;
				targets.push_back({current, part_size});
				current += part_size;
			}
		}

		// Collecting the views validated the span; failing after it is an emulator fault.
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		for (const auto& entry: targets) {
			UnmapOne(entry.vaddr, entry.size);
		}
		// Each unmapped file view becomes a separate Windows placeholder. The address-space owner
		// records this contiguous guest span as one free range, so normalize fragmented backing
		// views into one placeholder before publishing it there.
		EXIT_IF(targets.size() > 1 && !CoalescePlaceholders(vaddr, size));
#else
		// Replace only the requested range so concurrent accesses and GPU watch
		// protections on the surviving mappings remain intact.
		EXIT_IF(!UnmapViewPreservePlaceholder(reinterpret_cast<void*>(vaddr), size));

		std::lock_guard lock(m_mutex);
		RemoveMappingsUnlocked(vaddr, size);
		ClearPages(vaddr, size);
#endif
		return true;
	}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	void UnmapOne(uint64_t vaddr, uint64_t size) {
		MapEntry old {};
		{
			std::lock_guard lock(m_mutex);
			old = m_maps.extract(std::prev(m_maps.upper_bound(vaddr))).mapped();
		}
		const uint64_t left_size  = vaddr - old.vaddr;
		const uint64_t right_addr = vaddr + size;
		const uint64_t right_size = old.vaddr + old.size - right_addr;
		// Re-mapping resets the survivors to the view's mode, so the protections guest mprotect and
		// write tracking set on them are re-applied afterwards.
		std::vector<MEMORY_BASIC_INFORMATION> protections;
		QueryProtections(old.vaddr, left_size, old.mode, &protections);
		QueryProtections(right_addr, right_size, old.mode, &protections);

		EXIT_IF(!UnmapViewPreservePlaceholder(reinterpret_cast<void*>(old.vaddr), old.size));
		EXIT_IF(left_size != 0 && !SplitPlaceholder(old.vaddr, left_size));
		EXIT_IF(right_size != 0 && !SplitPlaceholder(vaddr, size));
		EXIT_IF(left_size != 0 && !MapFixed(old.vaddr, left_size, old.backing_offset, old.mode));
		EXIT_IF(right_size != 0 &&
		        !MapFixed(right_addr, right_size, old.backing_offset + (right_addr - old.vaddr),
		                  old.mode));
		for (const auto& info: protections) {
			EXIT_IF(!ApplyProtection(info.BaseAddress, info.RegionSize, info.Protect));
		}
	}
#endif

private:
	static constexpr uint64_t PageBits    = 14;
	static constexpr uint64_t PageMask    = (uint64_t {1} << PageBits) - 1u;
	static constexpr uint64_t BucketPages = uint64_t {1} << 16u;
	static constexpr uint64_t BucketCount =
	    ((kExtendedMemoryBase + kExtendedMemorySize) >> PageBits) / BucketPages;

	// Zero for an unbacked page, otherwise the backing page index plus one.
	[[nodiscard]] uint32_t LoadPage(uint64_t page) const {
		if (page / BucketPages >= BucketCount) {
			return 0;
		}
		const auto* entries = m_pages[page / BucketPages].load(std::memory_order_acquire);
		return entries != nullptr ? entries[page % BucketPages].load(std::memory_order_relaxed) : 0;
	}

	// Walks the span in runs of contiguous backing, as (backing offset, start, bytes), and runs of
	// unbacked pages, as (start, bytes).
	template <typename Region, typename Gap>
	void ForEachRun(uint64_t vaddr, uint64_t size, Region&& region, Gap&& gap) const {
		const auto end = vaddr + size;
		for (auto start = vaddr; start < end;) {
			const auto     entry    = LoadPage(start >> PageBits);
			const uint32_t step     = entry != 0 ? 1 : 0;
			auto           expected = entry + step;
			auto           stop     = (start | PageMask) + 1u;
			while (stop < end && LoadPage(stop >> PageBits) == expected) {
				stop += PageMask + 1u;
				expected += step;
			}
			stop = std::min(stop, end);
			if (entry != 0) {
				region((uint64_t {entry - 1u} << PageBits) + (start & PageMask), start,
				       stop - start);
			} else {
				gap(start, stop - start);
			}
			start = stop;
		}
	}

	void StorePages(uint64_t vaddr, uint64_t size, uint64_t backing_offset) {
		const auto end = vaddr + size;
		EXIT_IF(((vaddr | size | backing_offset) & PageMask) != 0 ||
		        (end >> PageBits) > BucketCount * BucketPages || backing_offset + size > m_size);
		auto entry = static_cast<uint32_t>(backing_offset >> PageBits) + 1u;
		for (auto page = vaddr >> PageBits; page < end >> PageBits; ++page, ++entry) {
			auto& bucket  = m_pages[page / BucketPages];
			auto* entries = bucket.load(std::memory_order_relaxed);
			if (entries == nullptr) {
				entries = new std::atomic<uint32_t>[BucketPages] {};
				bucket.store(entries, std::memory_order_release);
			}
			entries[page % BucketPages].store(entry, std::memory_order_relaxed);
		}
	}

	void ClearPages(uint64_t vaddr, uint64_t size) {
		for (auto page = vaddr >> PageBits; page < (vaddr + size) >> PageBits; ++page) {
			m_pages[page / BucketPages].load(std::memory_order_relaxed)[page % BucketPages].store(
			    0, std::memory_order_relaxed);
		}
	}

	struct MapEntry {
		uint64_t            vaddr          = 0;
		uint64_t            size           = 0;
		uint64_t            backing_offset = 0;
		VirtualMemory::Mode mode           = VirtualMemory::Mode::NoAccess;
	};

#if KYTY_PLATFORM == KYTY_PLATFORM_LINUX
	void RemoveMappingsUnlocked(uint64_t vaddr, uint64_t size) {
		const auto end = vaddr + size;
		auto       it = m_maps.upper_bound(vaddr);
		if (it != m_maps.begin()) {
			--it;
		}
		while (it != m_maps.end() && it->first < end) {
			const auto old     = it->second;
			const auto old_end = old.vaddr + old.size;
			if (old_end <= vaddr) {
				++it;
				continue;
			}
			it = m_maps.erase(it);
			if (old.vaddr < vaddr) {
				m_maps.emplace(old.vaddr,
				               MapEntry {old.vaddr, vaddr - old.vaddr, old.backing_offset, old.mode});
			}
			if (end < old_end) {
				m_maps.emplace(end, MapEntry {end, old_end - end,
				                             old.backing_offset + end - old.vaddr, old.mode});
			}
		}
	}
#endif

	const MapEntry* FindContainingUnlocked(uint64_t vaddr) const {
		auto next = m_maps.upper_bound(vaddr);
		if (next == m_maps.begin()) {
			return nullptr;
		}
		const auto& entry = std::prev(next)->second;
		return vaddr < entry.vaddr + entry.size ? &entry : nullptr;
	}

	static void SetFailure(FailureReason* out, FailureReason reason) {
		if (out != nullptr) {
			*out = reason;
		}
	}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	static DWORD GetProtect(VirtualMemory::Mode mode) {
		switch (mode) {
			case VirtualMemory::Mode::Read: return PAGE_READONLY;
			case VirtualMemory::Mode::Write:
			case VirtualMemory::Mode::ReadWrite: return PAGE_READWRITE;
			case VirtualMemory::Mode::Execute: return PAGE_EXECUTE;
			case VirtualMemory::Mode::ExecuteRead: return PAGE_EXECUTE_READ;
			case VirtualMemory::Mode::ExecuteWrite:
			case VirtualMemory::Mode::ExecuteReadWrite: return PAGE_EXECUTE_READWRITE;
			case VirtualMemory::Mode::NoAccess:
			default: return PAGE_NOACCESS;
		}
	}

	// Collects the page runs of the span whose protection differs from the view's mode.
	static void QueryProtections(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode,
	                             std::vector<MEMORY_BASIC_INFORMATION>* out) {
		const auto end = vaddr + size;
		for (auto addr = vaddr; addr < end;) {
			MEMORY_BASIC_INFORMATION info {};
			EXIT_IF(VirtualQuery(reinterpret_cast<void*>(addr), &info, sizeof(info)) == 0);
			info.RegionSize = std::min<SIZE_T>(info.RegionSize, end - addr);
			if (info.Protect != GetProtect(mode)) {
				out->push_back(info);
			}
			addr += info.RegionSize;
		}
	}

	static bool ApplyProtection(void* ptr, uint64_t size, DWORD protect) {
		return VirtualMemory::Windows::ProtectFlags(reinterpret_cast<uint64_t>(ptr), size, protect);
	}

	static bool SplitPlaceholder(uint64_t vaddr, uint64_t size) {
		return VirtualFree(reinterpret_cast<void*>(vaddr), size,
		                   MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != 0;
	}

	bool ReplacePlaceholderView(uint64_t vaddr, uint64_t size, uint64_t backing_offset,
	                            VirtualMemory::Mode mode, FailureReason* failure_reason) {
		void* ptr = VirtualMemory::Windows::MapPlaceholderView(m_handle, vaddr, backing_offset, size, mode);
		if (ptr == nullptr || reinterpret_cast<uint64_t>(ptr) != vaddr) {
			if (ptr != nullptr) {
				UnmapViewOfFile2(GetCurrentProcess(), ptr, MEM_PRESERVE_PLACEHOLDER);
			}
			SetFailure(failure_reason, FailureReason::PlaceholderMapFailed);
			return false;
		}

		if (mode == VirtualMemory::Mode::NoAccess && !ApplyProtection(ptr, size, PAGE_NOACCESS)) {
			UnmapViewOfFile2(GetCurrentProcess(), ptr, MEM_PRESERVE_PLACEHOLDER);
			SetFailure(failure_reason, FailureReason::ProtectFailed);
			return false;
		}
		return true;
	}

	static bool UnmapViewPreservePlaceholder(void* vaddr, uint64_t /*size*/) {
		return UnmapViewOfFile2(GetCurrentProcess(), vaddr, MEM_PRESERVE_PLACEHOLDER) != 0;
	}

	HANDLE m_handle = nullptr;
#elif KYTY_PLATFORM == KYTY_PLATFORM_LINUX
	static int GetProtect(VirtualMemory::Mode mode) {
		switch (mode) {
			case VirtualMemory::Mode::Read: return PROT_READ;
			case VirtualMemory::Mode::Write:
			case VirtualMemory::Mode::ReadWrite: return PROT_READ | PROT_WRITE;
			case VirtualMemory::Mode::Execute: return PROT_EXEC;
			case VirtualMemory::Mode::ExecuteRead: return PROT_EXEC | PROT_READ;
			case VirtualMemory::Mode::ExecuteWrite:
			case VirtualMemory::Mode::ExecuteReadWrite: return PROT_EXEC | PROT_READ | PROT_WRITE;
			case VirtualMemory::Mode::NoAccess:
			default: return PROT_NONE;
		}
	}

	bool MapView(uint64_t vaddr, uint64_t size, uint64_t backing_offset, VirtualMemory::Mode mode,
	             FailureReason* failure_reason) {
#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
		if (const auto callback = g_test_before_backing_map) {
			g_test_before_backing_map = nullptr;
			callback(vaddr, size);
		}
#endif
		if (mmap(reinterpret_cast<void*>(vaddr), size, GetProtect(mode), MAP_SHARED | MAP_FIXED,
		         m_fd, static_cast<off_t>(backing_offset)) == MAP_FAILED) {
			SetFailure(failure_reason, FailureReason::FixedMapViewFailed);
			return false;
		}
		return true;
	}

	// Replace the file view atomically instead of exposing an unmapped hole in the
	// process-lifetime guest reservation.
	static bool UnmapViewPreservePlaceholder(void* vaddr, uint64_t size) {
		return mmap(vaddr, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) !=
		       MAP_FAILED;
	}

	int m_fd = -1;
#endif

	uint8_t*                     m_backing_base = nullptr;
	uint64_t                     m_size         = 0;
	std::shared_mutex            m_mutex;
	std::map<uint64_t, MapEntry> m_maps;
	std::array<std::atomic<std::atomic<uint32_t>*>, BucketCount> m_pages {};
};

class GuestAddressSpace {
public:
	explicit GuestAddressSpace(uint64_t backing_size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		SYSTEM_INFO info {};
		GetSystemInfo(&info);
		m_granularity = info.dwAllocationGranularity;
#endif
		ReserveGuestRegions();
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		// Xbox fork (T3): lazily committed regions instead of the committed section and its host alias
		m_lazy_enabled = Xbox::Tunables::LazyMemory();
		if (m_lazy_enabled) {
			LOGF_COLOR(Log::Color::Green, "\t lazy guest memory: direct and flexible memory are committed on first touch, no backing section\n");
			return;
		}
#endif
		m_backing = new GuestBackingStore(backing_size);
	}

	~GuestAddressSpace() {
		delete m_backing;
		m_backing = nullptr;
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		for (const auto& [start, size]: m_owned) {
			const auto end     = start + size;
			auto       current = start;
			while (current < end) {
				MEMORY_BASIC_INFORMATION info {};
				EXIT_IF(VirtualQuery(reinterpret_cast<const void*>(current), &info, sizeof(info)) ==
				        0);
				const auto region_start = reinterpret_cast<uint64_t>(info.BaseAddress);
				const auto region_end   = region_start + static_cast<uint64_t>(info.RegionSize);
				if (info.State == MEM_COMMIT) {
					EXIT_IF(VirtualFree(reinterpret_cast<void*>(region_start), info.RegionSize,
					                    MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) == 0);
					continue;
				}
				if (info.State == MEM_RESERVE) {
					EXIT_IF(VirtualFree(info.AllocationBase, 0, MEM_RELEASE) == 0);
				}
				current = region_end;
			}
		}
#else
		for (const auto& [start, size]: m_owned) {
			munmap(reinterpret_cast<void*>(start), size);
		}
#endif
	}

	KYTY_CLASS_NO_COPY(GuestAddressSpace);

	[[nodiscard]] uint64_t GetGranularity() const { return m_granularity; }
	[[nodiscard]] uint64_t GetBackingBase() const { return m_backing != nullptr ? m_backing->GetBackingBase() : 0; }
	[[nodiscard]] uint64_t GetBackingSize() const { return m_backing != nullptr ? m_backing->GetBackingSize() : 0; }
	[[nodiscard]] bool     LazyEnabled() const { return m_lazy_enabled; }

	void ZeroBacking(uint64_t backing_offset, uint64_t size) {
		if (m_lazy_enabled) {
			return; // a lazily committed page starts as zero, and unmapping decommits it
		}
		m_backing->ZeroRange(backing_offset, size);
	}

	[[nodiscard]] bool Owns(uint64_t vaddr, uint64_t size) {
		if (size == 0 || UINT64_MAX - vaddr < size) {
			return false;
		}
		std::shared_lock lock(m_mutex);
		return std::any_of(m_owned.begin(), m_owned.end(), [vaddr, size](const auto& range) {
			return vaddr >= range.first && vaddr + size <= range.first + range.second;
		});
	}

	[[nodiscard]] bool OverlapsOwned(uint64_t vaddr, uint64_t size) {
		std::shared_lock lock(m_mutex);
		return std::any_of(m_owned.begin(), m_owned.end(), [vaddr, size](const auto& range) {
			return VirtualRangesOverlap(vaddr, size, range.first, range.second);
		});
	}

	// Writes the backed bytes of a range that holds no private mappings.
	bool TryWriteBacking(uint64_t vaddr, const void* data, uint64_t size) {
		if (!Owns(vaddr, size)) {
			return false;
		}
		if (m_lazy_enabled) {
			// Lazy memory has no backing section: the regions' parts of the range are written with LazyCopyIn, which skips the gaps.
			{
				std::shared_lock lock(m_mutex);
				if (OverlapsPrivateUnlocked(vaddr, size)) {
					return false;
				}
			}
			return LazyCopyIn(vaddr, data, size);
		}
		std::shared_lock lock(m_mutex);
		if (OverlapsPrivateUnlocked(vaddr, size)) {
			return false;
		}
		m_backing->WriteBacking(vaddr, data, size);
		return true;
	}

		if (m_lazy_enabled) {
			return LazyCopyOut(vaddr, data, size, false);
		}
		return m_backing->TryReadBacking(vaddr, data, size);
	}

	template <bool copy_private>
	bool CopySparseMemory(uint64_t vaddr, void* data, uint64_t size) {
		if (m_lazy_enabled) {
			// Lazy memory has no backing section: its regions are read with LazyCopyOut (gaps as zeros), private mappings from the guest address.
			std::vector<std::pair<uint64_t, uint64_t>> privates;
			{
				std::lock_guard lock(m_mutex);
				auto            mapping = m_mapped.upper_bound(vaddr);
				if (mapping != m_mapped.begin()) {
					--mapping;
				}
				for (; mapping != m_mapped.end() && mapping->second.vaddr < vaddr + size; ++mapping) {
					const auto& region = mapping->second;
					if (region.type == MappingType::Private && region.vaddr + region.size > vaddr) {
						if constexpr (!copy_private) {
							return false;
						}
						const auto start = std::max(vaddr, region.vaddr);
						privates.emplace_back(start, std::min(vaddr + size, region.vaddr + region.size) - start);
					}
				}
			}
			if (!LazyCopyOut(vaddr, data, size, true)) {
				return false;
			}
			for (const auto& [start, bytes]: privates) {
				std::memcpy(static_cast<uint8_t*>(data) + (start - vaddr), reinterpret_cast<const void*>(start), bytes);
			}
			return true;
		}
		std::shared_lock lock(m_mutex);
		if constexpr (!copy_private) {
			if (OverlapsPrivateUnlocked(vaddr, size)) {
				return false;
			}
		}
		m_backing->ReadSparseBacking(
		    vaddr, data, size, [&](uint64_t start, uint8_t* destination, uint64_t bytes) {
			    const auto zero = [](uint64_t, uint8_t* output, uint64_t length) {
				    std::memset(output, 0, length);
			    };
			    if constexpr (copy_private) {
				    // Backing gaps can contain private mappings or reservations only.
				    CopySparseRange(
				        m_mapped, start, destination, bytes,
				        [](const auto&, uint64_t address) {
					        return reinterpret_cast<const void*>(address);
				        },
				        zero);
			    } else {
				    zero(start, destination, bytes);
			    }
		    });
		return true;
	}

	// ---- Xbox fork (T3): lazily committed guest memory. The bookkeeping is Xbox::Lazy::Regions (tested on the CPU); this is the Windows side.
	// Locks, in this order: m_copy_lock (shared for host copies, exclusive for unmap), m_mutex (the address space), m_lazy_mutex. The commit fault
	// handler takes only m_lazy_mutex and nothing under m_lazy_mutex touches guest memory, so a fault can never wait for a lock its own
	// thread holds. m_copy_lock keeps host copies and unmapping apart (a copy never runs on decommitted pages).

	// Access violation at an address: commit its window when it is a page of a lazy region that is not committed yet.
	// Returns false when the fault is not ours (a page watcher, a bad pointer), so the next handler sees it.
	bool HandleCommitFault(uint64_t address, bool is_write) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (!m_lazy_enabled) {
			return false;
		}
		if (OpenForHostCopy(address, is_write)) {
			return true;
		}
		// Fast path without any lock: a fault on a page that is committed cannot be a commit fault. It is a page watcher or a bad access, and
		// those are frequent; they must not queue up behind the lock below. (Unless another thread committed this window an instant ago.)
			MEMORY_BASIC_INFORMATION info {};
			if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) != 0) {
				if (info.State == MEM_COMMIT) {
					const DWORD protect = info.Protect & 0xFF;
					return protect == PAGE_READWRITE || (protect == PAGE_READONLY && !is_write);
				}
				if (info.State != MEM_RESERVE) {
					return false;
				}
			}
		}
		std::lock_guard lock(m_lazy_mutex);
		LazyHost        host;
		switch (m_lazy.CommitAt(address, host)) {
			case Xbox::Lazy::Regions::CommitResult::Committed: return true;
			case Xbox::Lazy::Regions::CommitResult::NotLazy: return false;
			case Xbox::Lazy::Regions::CommitResult::AlreadyCommitted: {
				// committed by another thread an instant ago: retry when the page allows the access now, else it is a watcher fault
				MEMORY_BASIC_INFORMATION info {};
				if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
					return false;
				}
				const DWORD protect = info.Protect & 0xFF;
				return protect == PAGE_READWRITE || (protect == PAGE_READONLY && !is_write);
			}
			case Xbox::Lazy::Regions::CommitResult::Failed:
		}
#else
		(void)address;
		(void)is_write;
#endif
		return false;
	}

	// Commits the windows of a range before a host call (file read, network receive) writes into it. Parts that are not lazy are ignored.
	bool EnsureCommitted(uint64_t address, uint64_t size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (!m_lazy_enabled || size == 0) {
			return true;
		}
		std::lock_guard lock(m_lazy_mutex);
		LazyHost        host;
		auto            cursor = address;
		const auto      end    = address + size;
		while (cursor < end) {
			const auto length = m_lazy.ContainedLength(cursor, end - cursor);
			if (length == 0) {
				cursor = std::min(end, m_lazy.NextStart(cursor));
				continue;
			}
			if (!m_lazy.EnsureCommitted(cursor, length, host)) {
				return false;
			}
			cursor += length;
		}
#else
		(void)address;
		(void)size;
#endif
		return true;
	}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	struct LazyHost final: Xbox::Lazy::HostOps {
		static VirtualMemory::Mode Native(Xbox::Lazy::Mode mode) {
			switch (mode) {
				case Xbox::Lazy::Mode::NoAccess: return VirtualMemory::Mode::NoAccess;
				case Xbox::Lazy::Mode::Read: return VirtualMemory::Mode::Read;
				case Xbox::Lazy::Mode::ReadWrite: break;
			}
			return VirtualMemory::Mode::ReadWrite;
		}
		bool Commit(uint64_t address, uint64_t size) override {
			if (!VirtualMemory::Windows::CommitLazy(address, size)) {
				           static_cast<uint32_t>(GetLastError()));
				return false;
			}
			Xbox::Lazy::AddCommitted(size);
			return true;
		}
			Xbox::Lazy::SubCommitted(size);
		}
		bool Protect(uint64_t address, uint64_t size, Xbox::Lazy::Mode mode) override {
			return VirtualMemory::Windows::ProtectLazy(address, size, Native(mode));
		}
		}
#endif
	}

	KYTY_CLASS_NO_COPY(GuestAddressSpace);
	};


	void ZeroBacking(uint64_t backing_offset, uint64_t size) {
		m_backing->ZeroRange(backing_offset, size);
	}

		}
		return std::any_of(m_owned.begin(), m_owned.end(), [vaddr, size](const auto& range) {
			return vaddr >= range.first && vaddr + size <= range.first + range.second;
		});
	}

	// A guest protection for lazy memory: reads and writes are all the host distinguishes (the guest never gets execute rights here).
	bool LazyProtect(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode) {
		Xbox::Lazy::Mode lazy_mode = Xbox::Lazy::Mode::ReadWrite;
		switch (mode) {
			case VirtualMemory::Mode::NoAccess:
			case VirtualMemory::Mode::Execute: lazy_mode = Xbox::Lazy::Mode::NoAccess; break;
			case VirtualMemory::Mode::Read:
			case VirtualMemory::Mode::ExecuteRead: lazy_mode = Xbox::Lazy::Mode::Read; break;
			default: break;
		}
		std::lock_guard lock(m_lazy_mutex);
		LazyHost        host;
		return m_lazy.Protect(vaddr, size, lazy_mode, host);
	}

	// This thread's host copy (LazyCopyIn, LazyCopyOut) and the pages OpenForHostCopy opened for it.
	struct HostCopy {
		uint64_t begin        = 0;
		uint64_t end          = 0;
		uint64_t opened_begin = UINT64_MAX;
		uint64_t opened_end   = 0;
	};
	static inline thread_local HostCopy* t_host_copy = nullptr;

	// Marks a host copy of [vaddr, vaddr + size) on this thread; at its end, the pages opened for it get their protections back.
	class HostCopyScope {
	public:
		HostCopyScope(uint64_t vaddr, uint64_t size): m_copy {vaddr, vaddr + size}, m_previous(t_host_copy) { t_host_copy = &m_copy; }
		~HostCopyScope() {
			t_host_copy = m_previous;
			if (m_copy.opened_end > m_copy.opened_begin) {
				RestoreHostProtection(m_copy.opened_begin, m_copy.opened_end - m_copy.opened_begin, VirtualMemory::Mode::ReadWrite);
			}
		}
		HostCopyScope(const HostCopyScope&)            = delete;
		HostCopyScope& operator=(const HostCopyScope&) = delete;

	private:
		HostCopy  m_copy;
		HostCopy* m_previous;
	};

	// A fault of this thread's host copy on a page that another thread protected after the copy looked at it: a page watcher, or another
	// host copy closing what it had opened (the GPU thread reading a buffer while the priority thread writes an image back over its pages).
	// The copy is the host's own access (the desktop build's goes through the backing view and never faults), so the page opens for it.
	// The GPU's fault handler would take it for the game's access and wait for the write-backs over the page: on the priority thread,
	// for the one it is running.
	bool OpenForHostCopy(uint64_t address, bool is_write) {
		auto* copy = t_host_copy;
		if (copy == nullptr || address < copy->begin || address >= copy->end) {
			return false;
		}
		// (The pager's windows: their faults bring them back.)
		constexpr uint8_t kPaged = Xbox::Lazy::kSwept | Xbox::Lazy::kEvicting | Xbox::Lazy::kEvicted;
		const uint8_t     flags  = m_lazy.FlagsOf(address);
		if ((flags & kPaged) != 0) {
			return false;
		}
		// A fully committed window needs no system call to tell (VirtualQuery measures the run behind the page, slow over a large range).
		if ((flags & Xbox::Lazy::kFull) == 0) {
			MEMORY_BASIC_INFORMATION info {};
			if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0 || info.State != MEM_COMMIT) {
				return false;
			}
		}
		constexpr uint64_t kPage = 0x1000;
		const uint64_t     page  = address & ~(kPage - 1u);
		const auto         mode  = is_write ? VirtualMemory::Mode::ReadWrite : VirtualMemory::Mode::Read;
		uint64_t           end   = 0;
		// A write opens the copy's pages from here on at once, up to the first window that is not fully committed or that the pager holds: the copy
		// writes them all, as HostCopyToGuest opens a whole run. One page per fault cost an image write-back a fault for every page of the image.
		// (A read opens one page: opening a run for reading would take write access from the pages that have it.)
		if (is_write && (flags & Xbox::Lazy::kFull) != 0) {
			constexpr uint64_t kWindow  = uint64_t {1} << Xbox::Lazy::Regions::kWindowBits;
			const uint64_t     copy_end = (copy->end + kPage - 1u) & ~(kPage - 1u);
			uint64_t           next     = (page & ~(kWindow - 1u)) + kWindow;
			while (next < copy_end && (m_lazy.FlagsOf(next) & (Xbox::Lazy::kFull | kPaged)) == Xbox::Lazy::kFull) {
				next += kWindow;
			}
			const uint64_t run_end = std::min(next, copy_end);
			if (VirtualMemory::Windows::ProtectLazy(page, run_end - page, mode)) {
				end = run_end;
			}
		}
		if (end == 0) {
			if (!VirtualMemory::Windows::ProtectLazy(page, kPage, mode)) {
				return false;
			}
			end = page + kPage;
		}
		copy->opened_begin = std::min(copy->opened_begin, page);
		copy->opened_end   = std::max(copy->opened_end, end);
		return true;
	}

	// Host copy of committed guest pages that may be read-only or no-access (page watchers): make them readable for the copy and restore.
	// A guest thread that touches such a page during the copy does not fault; see the T3 design note, "the known race".
		auto       cursor = address;
		const auto end    = address + size;
		while (cursor < end) {
			MEMORY_BASIC_INFORMATION info {};
			if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0) {
				std::memset(destination + (cursor - address), 0, end - cursor);
				return;
			}
			const auto run_end = std::min<uint64_t>(end, reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize);
			const auto bytes   = run_end - cursor;
			const DWORD protect = info.Protect & 0xFF;
			if (info.State != MEM_COMMIT) {
			} else if (protect == PAGE_NOACCESS) {
				EXIT_IF(!VirtualMemory::Windows::ProtectLazy(cursor, bytes, VirtualMemory::Mode::Read));
				std::memcpy(destination + (cursor - address), reinterpret_cast<const void*>(cursor), bytes);
				// not "back to what it was": the page manager may have changed these pages meanwhile
				RestoreHostProtection(cursor, bytes, VirtualMemory::Mode::NoAccess);
			} else {
				std::memcpy(destination + (cursor - address), reinterpret_cast<const void*>(cursor), bytes);
			}
			cursor = run_end;
		}
	}

	static void HostCopyToGuest(uint64_t address, const uint8_t* source, uint64_t size) {
		auto       cursor = address;
		const auto end    = address + size;
		while (cursor < end) {
			MEMORY_BASIC_INFORMATION info {};
			EXIT_IF(VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0 || info.State != MEM_COMMIT);
			const auto  run_end = std::min<uint64_t>(end, reinterpret_cast<uint64_t>(info.BaseAddress) + info.RegionSize);
			const auto  bytes   = run_end - cursor;
			const DWORD protect = info.Protect & 0xFF;
			if (protect == PAGE_READWRITE) {
				std::memcpy(reinterpret_cast<void*>(cursor), source + (cursor - address), bytes);
			} else {
				EXIT_IF(!VirtualMemory::Windows::ProtectLazy(cursor, bytes, VirtualMemory::Mode::ReadWrite));
				std::memcpy(reinterpret_cast<void*>(cursor), source + (cursor - address), bytes);
				// not "back to what it was": the page manager may have changed these pages meanwhile
				RestoreHostProtection(cursor, bytes, protect == PAGE_READONLY ? VirtualMemory::Mode::Read : VirtualMemory::Mode::NoAccess);
			}
			cursor = run_end;
		}
	}
#endif

	// Copy guest memory to the host: uncommitted pages read as zero without being committed. With `sparse`, gaps between regions read as zero too.
	bool LazyCopyOut(uint64_t vaddr, void* data, uint64_t size, bool sparse) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (data == nullptr || size == 0 || UINT64_MAX - vaddr < size) {
			return false;
		}
		std::shared_lock copy_lock(m_copy_lock);
		HostCopyScope    host_copy(vaddr, size);
		struct Segment {
			uint64_t address, bytes;
			int      kind; // 0 gap, 1 not committed, 2 committed
		};
			return true;
		}
		if (data == nullptr || !Owns(vaddr, size)) {
			return false;
		{
			std::shared_lock lock(m_lazy_mutex);
			auto            cursor = vaddr;
			const auto      end    = vaddr + size;
			while (cursor < end) {
				const auto length = m_lazy.ContainedLength(cursor, end - cursor);
				if (length == 0) {
					if (!sparse) {
						return false;
					}
					const auto next = std::min(end, m_lazy.NextStart(cursor));
					segments.push_back({cursor, next - cursor, 0});
					cursor = next;
					continue;
				}
				m_lazy.ForEachSegment(cursor, length, [&](uint64_t address, uint64_t bytes, bool committed) {
				});
				cursor += length;
			}
		}
		auto* destination = static_cast<uint8_t*>(data);
		for (const auto& segment: segments) {
			if (segment.kind != 2) {
				std::memset(destination + (segment.address - vaddr), 0, segment.bytes);
			} else {
				HostCopyFromGuest(segment.address, destination + (segment.address - vaddr), segment.bytes);
			}
		}
		return true;
#else
		(void)vaddr;
		(void)data;
		(void)size;
		(void)sparse;
		return false;
#endif
	}

	// Copy host data into guest memory: the windows of the range are committed first (the data has to live somewhere). Gaps between regions are
	// skipped, as sparse reads zero them (upstream's backed pages of a GPU publish).
	bool LazyCopyIn(uint64_t vaddr, const void* data, uint64_t size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (data == nullptr || size == 0 || UINT64_MAX - vaddr < size) {
			return false;
		}
		std::shared_lock                           copy_lock(m_copy_lock);
		std::vector<std::pair<uint64_t, uint64_t>> pieces;
		{
			std::lock_guard lock(m_lazy_mutex);
			LazyHost        host;
			const auto      end = vaddr + size;
			for (auto cursor = vaddr; cursor < end;) {
				const auto length = m_lazy.ContainedLength(cursor, end - cursor);
				if (length == 0) {
					cursor = std::min(end, m_lazy.NextStart(cursor));
					continue;
				}
				if (!m_lazy.EnsureCommitted(cursor, length, host)) {
					return false;
				}
				pieces.emplace_back(cursor, length);
				cursor += length;
			}
		}
		{
			HostCopyScope host_copy(vaddr, size);
			for (const auto& [address, bytes]: pieces) {
				const auto* source = static_cast<const uint8_t*>(data) + (address - vaddr);
				if (m_lazy.AllWritable(address, bytes)) {
					// every window is committed as a whole and read-write: a plain copy faults only where another thread protects a page meanwhile
					std::memcpy(reinterpret_cast<void*>(address), source, bytes);
				} else {
					HostCopyToGuest(address, source, bytes);
				}
		}
		return true;
#else
		(void)vaddr;
		(void)data;
		(void)size;
		return false;
#endif
	}

	bool Protect(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode) {
		std::lock_guard lock(m_mutex);
		return ProtectMappedUnlocked(vaddr, size, mode);
	}

	// Tracker protections only read m_mapped; the page tracker orders them per page.
	bool ProtectTransient(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode) {
		std::shared_lock lock(m_mutex);
		return ProtectMappedUnlocked(vaddr, size, mode);
	}

	bool MapBacking(uint64_t vaddr, uint64_t size, uint64_t backing_offset,
	                VirtualMemory::Mode               mode,
	                GuestBackingStore::FailureReason* failure_reason = nullptr) {
		std::lock_guard lock(m_mutex);
#if KYTY_PLATFORM == KYTY_PLATFORM_LINUX
		const bool replacing = ContainsMappedUnlocked(vaddr, size, MappingType::Backing);
#else
		constexpr bool replacing = false;
#endif
		if (!replacing && !ConsumeUnlocked(vaddr, size)) {
			if (failure_reason != nullptr) {
				*failure_reason = GuestBackingStore::FailureReason::AddressRangeUnavailable;
			}
			return false;
		}
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (m_lazy_enabled) {
			// Xbox fork (T3): reserve the range as private memory without committing it; windows are committed on first touch
			if (VirtualMemory::IsExecute(mode)) {
				LOGF_COLOR(Log::Color::Red, "\t lazy guest memory: an executable mapping is not supported (vaddr=0x%016" PRIx64 ")\n", vaddr);
				AddFreeUnlocked(vaddr, size);
				return false;
			}
			if (!VirtualMemory::Windows::ReserveLazy(vaddr, size)) {
				if (failure_reason != nullptr) {
					*failure_reason = GuestBackingStore::FailureReason::PlaceholderMapFailed;
				}
				AddFreeUnlocked(vaddr, size);
				return false;
			}
			{
				std::lock_guard lazy_lock(m_lazy_mutex);
				EXIT_IF(!m_lazy.Map(vaddr, size));
			}
			AddMappedUnlocked(vaddr, size, MappingType::Backing);
			return true;
		}
#endif
		const auto host_mode = VirtualMemory::IsExecute(mode)
		                           ? VirtualMemory::Mode::ExecuteReadWrite
		                           : VirtualMemory::Mode::ReadWrite;
		if (m_backing->MapFixed(vaddr, size, backing_offset, host_mode, failure_reason)) {
			if (!replacing) {
				AddMappedUnlocked(vaddr, size, MappingType::Backing);
			}
			return true;
		}
		if (!replacing) {
			AddFreeUnlocked(vaddr, size);
		}
		return false;
	}

	bool UnmapBacking(uint64_t vaddr, uint64_t size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		// lock order: m_copy_lock before m_mutex (a host copy may be waiting for the page manager, which waits for m_mutex)
		std::unique_lock<std::shared_mutex> copy_lock;
		if (m_lazy_enabled) {
			copy_lock = std::unique_lock<std::shared_mutex>(m_copy_lock);
		}
#endif
		std::lock_guard lock(m_mutex);
		if (!ContainsMappedUnlocked(vaddr, size, MappingType::Backing)) {
			return false;
		}
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (m_lazy_enabled) {
			{
				std::lock_guard  lazy_lock(m_lazy_mutex);
				LazyHost         host;
				if (!m_lazy.Unmap(vaddr, size, host)) {
					return false;
				}
			}
			// give the range back as placeholders, one mapped region at a time (as ReleaseCommitted does)
			std::vector<std::pair<uint64_t, uint64_t>> pieces;
			const auto                                 end     = vaddr + size;
			auto                                       current = vaddr;
			while (current < end) {
				const auto it       = FindMappedContainingUnlocked(current);
				const auto part_end = std::min(end, it->second.vaddr + it->second.size);
				pieces.emplace_back(current, part_end - current);
				current = part_end;
			}
			for (const auto& [piece_vaddr, piece_size]: pieces) {
			}
			RemoveMappedUnlocked(vaddr, size);
			AddFreeUnlocked(vaddr, size);
			return true;
		}
#endif
		if (!m_backing->Unmap(vaddr, size)) {
			return false;
		}
		RemoveMappedUnlocked(vaddr, size);
		AddFreeUnlocked(vaddr, size);
		return true;
	}

	uint64_t FindFreeAligned(uint64_t search_start, uint64_t search_end, uint64_t size,
	                         uint64_t alignment) {
		alignment = std::max<uint64_t>(alignment, PageSize());
		std::shared_lock lock(m_mutex);
		return FindFreeAlignedUnlocked(search_start, search_end, size, alignment);
	}

	bool ContainsFree(uint64_t vaddr, uint64_t size) {
		std::shared_lock lock(m_mutex);
		return FindContaining(vaddr, size) != m_free.end();
	}

	bool Commit(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode) {
		std::lock_guard lock(m_mutex);
		if (!ConsumeUnlocked(vaddr, size)) {
			return false;
		}
		const auto host_mode = VirtualMemory::IsExecute(mode)
		                           ? VirtualMemory::Mode::ExecuteReadWrite
		                           : VirtualMemory::Mode::ReadWrite;

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		if (!VirtualMemory::Windows::CommitPlaceholder(vaddr, size, host_mode)) {
			AddFreeUnlocked(vaddr, size);
			return false;
		}
		AddMappedUnlocked(vaddr, size, MappingType::Private);
		return true;
#else
		if (VirtualMemory::Protect(vaddr, size, host_mode)) {
			AddMappedUnlocked(vaddr, size, MappingType::Private);
			return true;
		}
		AddFreeUnlocked(vaddr, size);
		return false;
#endif
	}

	bool ReleaseCommitted(uint64_t vaddr, uint64_t size) {
		if (!IsPageAligned(vaddr) || !IsPageAligned(size)) {
			return false;
		}
		std::lock_guard lock(m_mutex);
		if (!ContainsMappedUnlocked(vaddr, size, MappingType::Private)) {
			return false;
		}
		const auto end     = vaddr + size;
		auto       current = vaddr;
		std::vector<std::pair<uint64_t, uint64_t>> regions;
		while (current < end) {
			const auto it       = FindMappedContainingUnlocked(current);
			const auto part_end = std::min(end, it->second.vaddr + it->second.size);
			regions.emplace_back(current, part_end - current);
			current = part_end;
		}
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		for (const auto& [region_vaddr, region_size]: regions) {
			EXIT_IF(VirtualFree(reinterpret_cast<void*>(region_vaddr), region_size,
			                    MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) == 0);
		}
		// ReleaseCommitted also publishes the aggregate span as one logical free range.
		EXIT_IF(regions.size() > 1 && !CoalescePlaceholders(vaddr, size));
#else
		for (const auto& [region_vaddr, region_size]: regions) {
			RestorePlaceholder(region_vaddr, region_size);
		}
#endif
		RemoveMappedUnlocked(vaddr, size);
		AddFreeUnlocked(vaddr, size);
		return true;
	}

	bool SelfTest() {
		auto addr = FindFreeAligned(HOST_SYSTEM_MANAGED_MIN, HOST_SYSTEM_MANAGED_MAX + 1u,
		                            PageSize(), PageSize());
		if (addr == 0) {
			addr = FindFreeAligned(HOST_USER_MIN, HOST_USER_MAX + 1u, PageSize(), PageSize());
		}
		if (addr == 0) {
			LOGF_COLOR(Log::Color::Red,
			           "\t guest address-space self-test: 16 KiB range unavailable\n");
			return false;
		}
		if (!Commit(addr, PageSize(), VirtualMemory::Mode::ReadWrite)) {
			LOGF_COLOR(Log::Color::Red, "\t guest address-space self-test: commit failed\n");
			return false;
		}

		auto* ptr = reinterpret_cast<uint64_t*>(addr);
		*ptr      = 0x4b59545950484f4cull; // "KYTYPHOL"

		if (!ReleaseCommitted(addr, PageSize())) {
			LOGF_COLOR(Log::Color::Red,
			           "\t guest address-space self-test: release-committed failed\n");
			return false;
		}

		LOGF_COLOR(Log::Color::Green, "\t guest address-space self-test: ok\n");
		return true;
	}

private:
	enum class MappingType { Backing, Private };

	struct MappedRegion {
		uint64_t    vaddr = 0;
		uint64_t    size  = 0;
		MappingType type  = MappingType::Private;
	};

	static constexpr uint64_t PageSize() { return 0x4000; }

	static uint64_t AlignUp(uint64_t value, uint64_t alignment) {
		const auto remainder = value % alignment;
		return remainder != 0 ? value + (alignment - remainder) : value;
	}

	static uint64_t AlignDown(uint64_t value, uint64_t alignment) {
		return value & ~(alignment - 1u);
	}

	[[nodiscard]] static bool IsPageAligned(uint64_t value) {
		return (value & (PageSize() - 1u)) == 0;
	}

	bool ProtectMappedUnlocked(uint64_t vaddr, uint64_t size, VirtualMemory::Mode mode) {
		const auto end = vaddr + size;
		auto       it  = m_mapped.upper_bound(vaddr);
		if (it != m_mapped.begin()) {
			--it;
		}
		for (; it != m_mapped.end() && it->second.vaddr < end; ++it) {
			const auto& region      = it->second;
			const auto  range_start = std::max(vaddr, region.vaddr);
			const auto  range_end   = std::min(end, region.vaddr + region.size);
			if (range_start >= range_end) {
				continue;
			}
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
			// Lazy backing protects its own pages.
			if (m_lazy_enabled && region.type == MappingType::Backing) {
				if (!LazyProtect(range_start, range_end - range_start, mode)) {
					return false;
				}
				continue;
			}
#endif
			if (!VirtualMemory::Protect(range_start, range_end - range_start, mode)) {
				return false;
			}
		}
		return true;
	}

	bool ConsumeUnlocked(uint64_t vaddr, uint64_t size) {
		const auto it = FindContaining(vaddr, size);
		if (it == m_free.end() || !SplitUnlocked(it, vaddr, size)) {
			return false;
		}
		m_free.erase(vaddr);
		return true;
	}

	std::map<uint64_t, MappedRegion>::iterator FindMappedContainingUnlocked(uint64_t vaddr) {
		auto next = m_mapped.upper_bound(vaddr);
		if (next == m_mapped.begin()) {
			return m_mapped.end();
		}
		auto it = std::prev(next);
		return vaddr < it->second.vaddr + it->second.size ? it : m_mapped.end();
	}

	bool ContainsMappedUnlocked(uint64_t vaddr, uint64_t size, MappingType type) {
		const auto end     = vaddr + size;
		auto       current = vaddr;
		while (current < end) {
			const auto it = FindMappedContainingUnlocked(current);
			if (it == m_mapped.end() || it->second.type != type) {
				return false;
			}
			current = std::min(end, it->second.vaddr + it->second.size);
		}
		return true;
	}

	[[nodiscard]] bool OverlapsPrivateUnlocked(uint64_t vaddr, uint64_t size) const {
		auto mapping = m_mapped.upper_bound(vaddr);
		if (mapping != m_mapped.begin()) {
			--mapping;
		}
		for (; mapping != m_mapped.end() && mapping->second.vaddr < vaddr + size; ++mapping) {
			const auto& region = mapping->second;
			if (region.type == MappingType::Private && region.vaddr + region.size > vaddr) {
				return true;
			}
		}
		return false;
	}

	void AddMappedUnlocked(uint64_t vaddr, uint64_t size, MappingType type) {
		m_mapped.emplace(vaddr, MappedRegion {vaddr, size, type});
	}

	void RemoveMappedUnlocked(uint64_t vaddr, uint64_t size) {
		const auto end     = vaddr + size;
		auto       current = vaddr;
		while (current < end) {
			const auto it           = FindMappedContainingUnlocked(current);
			const auto original     = it->second;
			const auto original_end = original.vaddr + original.size;
			const auto part_end     = std::min(end, original_end);
			m_mapped.erase(it);
			if (original.vaddr < current) {
				AddMappedUnlocked(original.vaddr, current - original.vaddr, original.type);
			}
			if (part_end < original_end) {
				AddMappedUnlocked(part_end, original_end - part_end, original.type);
			}
			current = part_end;
		}
	}

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		}
		const std::array<std::pair<uint64_t, uint64_t>, 3> regions {{
		    {HOST_SYSTEM_MANAGED_MIN, HOST_SYSTEM_RESERVED_MAX + 1u},
		    {HOST_USER_MIN, HOST_USER_MAX + 1u},
		    {kExtendedMemoryBase, kExtendedMemoryBase + kExtendedMemorySize},
		}};

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		constexpr uint64_t MinimumRegionSize = 0x1000000;
		for (const auto& [guest_start, guest_end]: regions) {
			auto next_addr = guest_start;
			while (next_addr < guest_end) {
				MEMORY_BASIC_INFORMATION info {};
				if (VirtualQuery(reinterpret_cast<const void*>(next_addr), &info, sizeof(info)) == 0) {
					EXIT("failed to inspect guest address space at 0x%016" PRIx64 "\n", next_addr);
				}

				const auto region_base = reinterpret_cast<uint64_t>(info.BaseAddress);
				const auto region_end = std::min<uint64_t>(
				    guest_end, region_base + static_cast<uint64_t>(info.RegionSize));
				const auto reserve_start =
				    AlignUp(std::max(region_base, guest_start), m_granularity);
				const auto reserve_end = AlignDown(region_end, m_granularity);

				if (info.State == MEM_FREE && reserve_end > reserve_start &&
				    reserve_end - reserve_start > MinimumRegionSize) {
						EXIT("failed to reserve guest address space at 0x%016" PRIx64
						     ", size 0x%016" PRIx64 "\n",
						     reserve_start, reserve_end - reserve_start);
					}
					AddFreeUnlocked(reserve_start, reserve_end - reserve_start);
					m_owned.emplace_back(reserve_start, reserve_end - reserve_start);
				}

				next_addr = region_end;
			}
		}
#else
#if KYTY_PLATFORM == KYTY_PLATFORM_LINUX && !defined(__APPLE__)
		std::vector<std::pair<uint64_t, uint64_t>> occupied;
		FILE*                                      maps = fopen("/proc/self/maps", "r");
		EXIT_IF(maps == nullptr);

		char line[512];
		while (fgets(line, sizeof(line), maps) != nullptr) {
			unsigned long long mapping_start = 0;
			unsigned long long mapping_end   = 0;
			if (sscanf(line, "%llx-%llx", &mapping_start, &mapping_end) == 2) {
				occupied.emplace_back(static_cast<uint64_t>(mapping_start),
				                      static_cast<uint64_t>(mapping_end));
			}
		}
		fclose(maps);

		auto reserve_range = [this](uint64_t start, uint64_t end) {
			start = AlignUp(start, PageSize());
			end   = AlignDown(end, PageSize());
			if (end <= start) {
				return;
			}

			const auto size = end - start;
			int        flags = MAP_PRIVATE | MAP_ANON | MAP_NORESERVE;
#if defined(KYTY_LINKED_GUEST_ADDRESS_SPACE)
			flags |= MAP_FIXED;
#elif defined(MAP_FIXED_NOREPLACE)
			flags |= MAP_FIXED_NOREPLACE;
#endif

			void* ptr = mmap(reinterpret_cast<void*>(start), size, PROT_NONE, flags, -1, 0);
			if (ptr == MAP_FAILED || reinterpret_cast<uint64_t>(ptr) != start) {
				if (ptr != MAP_FAILED) {
					munmap(ptr, size);
				}
				return;
			}

			AddFreeUnlocked(start, size);
			// Free ranges merge across region boundaries, so owned ranges do as well.
			if (!m_owned.empty() && m_owned.back().first + m_owned.back().second == start) {
				m_owned.back().second += size;
			} else {
				m_owned.emplace_back(start, size);
			}
		};

		for (const auto& [region_start, region_end]: regions) {
			auto current = region_start;

			for (const auto& [mapping_start, mapping_end]: occupied) {
				if (mapping_end <= current) {
					continue;
				}
				if (mapping_start >= region_end) {
					break;
				}

				if (mapping_start > current) {
					reserve_range(current, std::min(mapping_start, region_end));
				}

				current = std::max(current, mapping_end);
				if (current >= region_end) {
					break;
				}
			}

			if (current < region_end) {
				reserve_range(current, region_end);
			}
		}
#else
		for (const auto& [start, end]: regions) {
			int flags = MAP_PRIVATE | MAP_ANON | MAP_NORESERVE;
#if defined(KYTY_LINKED_GUEST_ADDRESS_SPACE)
			flags |= MAP_FIXED;
#elif defined(MAP_FIXED_NOREPLACE)
			flags |= MAP_FIXED_NOREPLACE;
#endif
			void* ptr = mmap(reinterpret_cast<void*>(start), end - start, PROT_NONE, flags, -1, 0);
			if (ptr == MAP_FAILED || reinterpret_cast<uint64_t>(ptr) != start) {
				if (ptr != MAP_FAILED) {
					munmap(ptr, end - start);
				}
				EXIT("failed to reserve guest address space at 0x%016" PRIx64
				     ", size 0x%016" PRIx64 "\n",
				     start, end - start);
			}
			AddFreeUnlocked(start, end - start);
			m_owned.emplace_back(start, end - start);
		}
#endif
#endif
	}

	uint64_t FindFreeAlignedUnlocked(uint64_t search_start, uint64_t search_end, uint64_t size,
	                                 uint64_t alignment) const {
		// Include the predecessor because search_start can lie inside a free range.
		auto it = m_free.upper_bound(search_start);
		if (it != m_free.begin()) {
			--it;
		}
		for (; it != m_free.end() && it->first < search_end; ++it) {
#if defined(KYTY_VIRTUAL_MEMORY_ALLOCATION_TESTS)
			g_test_free_range_visits.fetch_add(1, std::memory_order_relaxed);
#endif
			const auto& [base, range_size] = *it;
			const auto candidate           = AlignUp(std::max(base, search_start), alignment);
			if (candidate < search_end && size <= search_end - candidate &&
			    GuestFreeRangeContains(base, range_size, candidate, size)) {
				return candidate;
			}
		}
		return 0;
	}

	std::map<uint64_t, uint64_t>::iterator FindContaining(uint64_t vaddr, uint64_t size) {
		auto next = m_free.upper_bound(vaddr);
		if (next == m_free.begin()) {
			return m_free.end();
		}
		auto it = std::prev(next);
		return GuestFreeRangeContains(it->first, it->second, vaddr, size) ? it : m_free.end();
	}

	bool SplitUnlocked(std::map<uint64_t, uint64_t>::iterator it, uint64_t vaddr, uint64_t size) {
		const auto base = it->first;
		const auto end  = it->first + it->second;
		if (base != vaddr) {
			const auto left_size = vaddr - base;
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
			if (VirtualFree(reinterpret_cast<void*>(base), left_size,
			                MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) == 0) {
				LOGF_COLOR(Log::Color::Red,
				           "\t guest placeholder split failed: base=0x%016" PRIx64
				           " size=0x%016" PRIx64 " requested=0x%016" PRIx64
				           " request_size=0x%016" PRIx64 " error=0x%08" PRIx32 "\n",
				           base, end - base, vaddr, size, static_cast<uint32_t>(GetLastError()));
				return false;
			}
#endif
			it->second = left_size;
			it         = m_free.emplace(vaddr, end - vaddr).first;
		}

		if (it->second != size) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
			if (VirtualFree(reinterpret_cast<void*>(it->first), size,
			                MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) == 0) {
				LOGF_COLOR(Log::Color::Red,
				           "\t guest placeholder split failed: base=0x%016" PRIx64
				           " size=0x%016" PRIx64 " requested=0x%016" PRIx64
				           " request_size=0x%016" PRIx64 " error=0x%08" PRIx32 "\n",
				           it->first, it->second, vaddr, size,
				           static_cast<uint32_t>(GetLastError()));
				return false;
			}
#endif
			const auto right_start = it->first + size;
			const auto right_size  = it->second - size;
			it->second             = size;
			m_free.emplace(right_start, right_size);
		}

		return true;
	}

	void AddFreeUnlocked(uint64_t vaddr, uint64_t size) {
		auto [it, inserted] = m_free.emplace(vaddr, size);
		if (!inserted) {
			it->second = size;
		}

		auto base = it->first;
		auto end  = it->first + it->second;

		auto first = it;
		while (first != m_free.begin()) {
			auto prev = std::prev(first);
			if (prev->first + prev->second != base) {
				break;
			}
			base  = prev->first;
			first = prev;
		}

		auto last = std::next(it);
		while (last != m_free.end() && end == last->first) {
			end  = last->first + last->second;
			last = std::next(last);
		}

		if (base != it->first || end != it->first + it->second) {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
			if (CoalescePlaceholders(base, end - base)) {
				m_free.erase(first, last);
				m_free.emplace(base, end - base);
			}
#else
			m_free.erase(first, last);
			m_free.emplace(base, end - base);
#endif
		}
	}

	void RestorePlaceholder(uint64_t vaddr, uint64_t size) {
#if KYTY_PLATFORM != KYTY_PLATFORM_WINDOWS
		// The address remains owned for the process lifetime; MAP_FIXED only replaces one of our
		// mappings and never acquires a new guest address.
		void* ptr = mmap(reinterpret_cast<void*>(vaddr), size, PROT_NONE,
		                 MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		EXIT_IF(ptr == MAP_FAILED);
#else
		(void)vaddr;
		(void)size;
#endif
	}

	std::shared_mutex                          m_mutex;
	std::map<uint64_t, uint64_t>               m_free;
	std::map<uint64_t, MappedRegion>            m_mapped;
	std::vector<std::pair<uint64_t, uint64_t>> m_owned;
	uint64_t                                   m_granularity = 0x10000;
	GuestBackingStore*                         m_backing     = nullptr;
	bool                                       m_lazy_enabled = false;
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	Xbox::Lazy::Regions                        m_lazy;
	std::shared_mutex                          m_lazy_mutex; // shared: lookups for host copies; exclusive: every change and the commit itself
	std::shared_mutex                          m_copy_lock;
#endif
};
