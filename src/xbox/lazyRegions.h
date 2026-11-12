#ifndef KYTY_XBOX_LAZY_REGIONS_H_
#define KYTY_XBOX_LAZY_REGIONS_H_

// Local fork, T3: bookkeeping for guest memory that is reserved when it is mapped and committed in windows on the first touch.
// A region is a mapped range of guest memory. Its address range is cut into windows of 64 KiB (aligned in the address space, clipped to the
// region). A window is committed as a whole, read-write, the first time it is touched; the protection the guest (or a page watcher) asked for
// This class decides what to do; HostOps does it (VirtualAlloc and friends in the emulator, a mock in the test). No locking here.

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace Xbox::Lazy {

enum class Mode : uint8_t { NoAccess = 0, Read = 1, ReadWrite = 2 };

class HostOps {
public:
	virtual ~HostOps()                                         = default;
};

class Regions {
public:
	static constexpr uint64_t kWindowBits = 16;
	static constexpr uint64_t kWindow     = uint64_t {1} << kWindowBits;
	static constexpr uint64_t kPage       = 0x1000;
	static constexpr uint64_t kPagesPerWindow = kWindow / kPage;

	enum class CommitResult { Committed, AlreadyCommitted, NotLazy, Failed };

	// Adds a region. The range must be page aligned and must not overlap a region.
	bool Map(uint64_t address, uint64_t size) {
		if (size == 0 || (address & (kPage - 1)) != 0 || (size & (kPage - 1)) != 0 || Overlaps(address, size)) {
			return false;
		}
		Region r;
		r.start     = address;
		r.end       = address + size;
		r.committed.assign(WindowCount(address, address + size), 0);
		m_regions.emplace(address, std::move(r));
		return true;
	}

	// True when the whole range lies inside lazy regions (possibly several, touching each other).
	[[nodiscard]] bool Contains(uint64_t address, uint64_t size) const {
		uint64_t cursor = address;
		const uint64_t end = address + size;
		while (cursor < end) {
			const Region* r = Find(cursor);
			if (r == nullptr) {
				return false;
			}
			cursor = std::min(end, r->end);
		}
		return size != 0;
	}

	// Takes the range out of the regions: committed windows are decommitted (only the part inside the range), regions are split or removed.
	bool Unmap(uint64_t address, uint64_t size, HostOps& host) {
		if (!Contains(address, size)) {
			return false;
		}
		const uint64_t end = address + size;
			auto it = FindIt(cursor);
			Region old = std::move(it->second);
			m_regions.erase(it);
			const uint64_t a = std::max(old.start, cursor), b = std::min(old.end, end);
			uint64_t run_start = 0, run_end = 0;
			for (uint64_t w = a >> kWindowBits; w <= (b - 1) >> kWindowBits; ++w) {
				const uint64_t lo = std::max(a, w << kWindowBits), hi = std::min(b, (w + 1) << kWindowBits);
					if (run_end == lo && run_end != run_start) {
						run_end = hi;
					} else {
						if (run_end > run_start) {
						}
						run_start = lo;
						run_end   = hi;
					}
					run_start = run_end = 0;
				}
			}
			if (run_end > run_start) {
			}
			if (old.start < a) {
				AddPiece(old, old.start, a);
			}
			if (b < old.end) {
				AddPiece(old, b, old.end);
			}
			cursor = b;
		}
		return true;
	}

	// The protection the guest or a page watcher wants for the range. Committed pages get it now, the others remember it.
	bool Protect(uint64_t address, uint64_t size, Mode mode, HostOps& host) {
		if (!Contains(address, size) || (address & (kPage - 1)) != 0 || (size & (kPage - 1)) != 0) {
			return false;
		}
		const uint64_t end = address + size;
		uint64_t cursor    = address;
		while (cursor < end) {
			Region& r = *FindMut(cursor);
			const uint64_t a = cursor, b = std::min(end, r.end);
			// One host call per run of neighbouring committed windows: a page watcher protects whole buffers, and a call per 64 KiB would turn
			// one system call into thousands (it made every watcher fault cost milliseconds).
			uint64_t run_start = 0, run_end = 0;
			const auto flush = [&]() {
				const bool ok = run_end <= run_start || host.Protect(run_start, run_end - run_start, mode);
				run_start = run_end = 0;
				return ok;
			};
			for (uint64_t w = a >> kWindowBits; w <= (b - 1) >> kWindowBits; ++w) {
				const uint64_t lo = std::max(a, w << kWindowBits), hi = std::min(b, (w + 1) << kWindowBits);
				if (r.committed[w - (r.start >> kWindowBits)] != 0) {
						run_end = hi;
					} else {
						if (!flush()) {
							return false;
						}
						run_start = lo;
						run_end   = hi;
					}
				} else {
					if (!flush()) {
						return false;
					}
				}
			}
			if (!flush()) {
				return false;
			}
			cursor = b;
		}
		return true;
	}

	// Commits the window that contains the address, if it is not committed yet.
	CommitResult CommitAt(uint64_t address, HostOps& host) {
		Region* r = FindMut(address);
		if (r == nullptr) {
			return CommitResult::NotLazy;
		}
		const uint64_t w = address >> kWindowBits;
		auto&          flag = r->committed[w - (r->start >> kWindowBits)];
		if (flag != 0) {
			return CommitResult::AlreadyCommitted;
		}
		const uint64_t lo = std::max(r->start, w << kWindowBits), hi = std::min(r->end, (w + 1) << kWindowBits);
			return CommitResult::Failed;
		}
		return CommitResult::Committed;
	}

	// Commits every window the range touches.
	bool EnsureCommitted(uint64_t address, uint64_t size, HostOps& host) {
		if (!Contains(address, size)) {
			return false;
		}
		const uint64_t end = address + size;
		uint64_t       cursor = address;
		while (cursor < end) {
			const Region* r = Find(cursor);
			const uint64_t piece_end = std::min(end, r->end);
			// every window of this region inside [cursor, piece_end); a window shared with the next region is committed there by the next round
			for (uint64_t w = cursor >> kWindowBits; w <= (piece_end - 1) >> kWindowBits; ++w) {
					return false;
				}
			}
			cursor = piece_end;
		}
		return true;
	}

	// Calls visit(address, size, committed) for the parts of the range, split at window borders where the committed state changes.
	template <class Visit>
	bool ForEachSegment(uint64_t address, uint64_t size, Visit&& visit) const {
		if (!Contains(address, size)) {
			return false;
		}
		const uint64_t end = address + size;
		uint64_t seg_start = address;
		bool     seg_state = IsCommitted(address);
		for (uint64_t w = (address >> kWindowBits) + 1; (w << kWindowBits) < end; ++w) {
			const bool state = IsCommitted(w << kWindowBits);
			if (state != seg_state) {
				visit(seg_start, (w << kWindowBits) - seg_start, seg_state);
				seg_start = w << kWindowBits;
				seg_state = state;
			}
		}
		visit(seg_start, end - seg_start, seg_state);
		return true;
	}

	[[nodiscard]] bool IsCommitted(uint64_t address) const {
		const Region* r = Find(address);
		return r != nullptr && r->committed[(address >> kWindowBits) - (r->start >> kWindowBits)] != 0;
	}

	// Number of bytes from the address (at most max) that lie inside regions without a gap.
	[[nodiscard]] uint64_t ContainedLength(uint64_t address, uint64_t max) const {
		uint64_t       cursor = address;
		const uint64_t end    = address + max;
		while (cursor < end) {
			const Region* r = Find(cursor);
			if (r == nullptr) {
				break;
			}
			cursor = std::min(end, r->end);
		}
		return cursor - address;
	}

	// Start of the first region that begins after the address, UINT64_MAX when there is none.
	[[nodiscard]] uint64_t NextStart(uint64_t address) const {
		auto it = m_regions.upper_bound(address);
		return it == m_regions.end() ? UINT64_MAX : it->first;
	}

	[[nodiscard]] size_t RegionCount() const { return m_regions.size(); }

private:

	struct Region {
		uint64_t                                                 start = 0, end = 0;
		std::vector<uint8_t>                                     committed; // per window
		std::unordered_map<uint64_t, std::array<uint8_t, kPagesPerWindow>> modes; // window (absolute index) -> mode per 4 KiB page, only if not all read-write
	};

	static uint64_t WindowCount(uint64_t start, uint64_t end) { return ((end - 1) >> kWindowBits) - (start >> kWindowBits) + 1; }

	static Mode ModeOf(const std::array<uint8_t, kPagesPerWindow>& modes, uint64_t window, uint64_t page_address) {
		return static_cast<Mode>(modes[(page_address - (window << kWindowBits)) / kPage]);
	}

	void AddPiece(const Region& old, uint64_t start, uint64_t end) {
		Region r;
		r.start = start;
		r.end   = end;
		r.committed.assign(WindowCount(start, end), 0);
		for (uint64_t w = start >> kWindowBits; w <= (end - 1) >> kWindowBits; ++w) {
			r.committed[w - (start >> kWindowBits)] = old.committed[w - (old.start >> kWindowBits)];
			if (auto it = old.modes.find(w); it != old.modes.end()) {
				r.modes[w] = it->second;
			}
		}
		m_regions.emplace(start, std::move(r));
	}

	bool Overlaps(uint64_t address, uint64_t size) const {
		auto it = m_regions.upper_bound(address);
		if (it != m_regions.begin()) {
			auto prev = std::prev(it);
			if (prev->second.end > address) {
				return true;
			}
		}
		return it != m_regions.end() && it->first < address + size;
	}

	std::map<uint64_t, Region>::iterator FindIt(uint64_t address) {
		auto it = m_regions.upper_bound(address);
		if (it == m_regions.begin()) {
			return m_regions.end();
		}
		--it;
		return address < it->second.end ? it : m_regions.end();
	}
	const Region* Find(uint64_t address) const {
		auto it = m_regions.upper_bound(address);
		if (it == m_regions.begin()) {
			return nullptr;
		}
		--it;
		return address < it->second.end ? &it->second : nullptr;
	}
	Region* FindMut(uint64_t address) {
		auto it = FindIt(address);
		return it == m_regions.end() ? nullptr : &it->second;
	}

};

} // namespace Xbox::Lazy

#endif
