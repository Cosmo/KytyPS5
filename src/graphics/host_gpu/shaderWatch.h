#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_SHADERWATCH_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_SHADERWATCH_H_

#include <array>
#include <atomic>
#include <cstdint>

// The UWP app's macros (uwp/src/macros.cpp): `wait until shader 0x...` waits for a draw that uses a game shader, by the hash the frame dump's
// draw log prints (vs=0x..., ps=0x...). A few can be watched at once (nested waits); while none is, a draw reads one word.
namespace Libs::Graphics::ShaderWatch {

constexpr int SLOTS = 4;

inline std::array<std::atomic<uint64_t>, SLOTS> g_watched {};
inline std::array<std::atomic<bool>, SLOTS>     g_seen {};
inline std::atomic<int>                         g_active {0};

// Watches the draws for a shader in a slot (0: stops watching) and forgets what the slot saw before. One thread sets the slots.
inline void Watch(int slot, uint64_t hash) {
	const uint64_t before = g_watched[slot].load(std::memory_order_relaxed);
	g_seen[slot].store(false, std::memory_order_relaxed);
	g_watched[slot].store(hash, std::memory_order_relaxed);
	if (before == 0 && hash != 0) {
		g_active.fetch_add(1, std::memory_order_relaxed);
	} else if (before != 0 && hash == 0) {
		g_active.fetch_sub(1, std::memory_order_relaxed);
	}
}

[[nodiscard]] inline bool Active() {
	return g_active.load(std::memory_order_relaxed) != 0;
}

// Whether a draw used the slot's shader since Watch.
[[nodiscard]] inline bool Seen(int slot) {
	return g_seen[slot].load(std::memory_order_relaxed);
}

// The renderer, for a draw while Active: its vertex and pixel shader's hashes (0 for none).
inline void NoteDraw(uint64_t vs, uint64_t ps) {
	for (int slot = 0; slot < SLOTS; slot++) {
		const uint64_t watched = g_watched[slot].load(std::memory_order_relaxed);
		if (watched != 0 && (vs == watched || ps == watched)) {
			g_seen[slot].store(true, std::memory_order_relaxed);
		}
	}
}

} // namespace Libs::Graphics::ShaderWatch

#endif /* EMULATOR_SRC_GRAPHICS_HOST_GPU_SHADERWATCH_H_ */
