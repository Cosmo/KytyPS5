#include "graphics/host_gpu/frameResolution.h"
	// The scene's size for the overlay: draws with color targets and a depth target, within the targets.
	if (targets.color_count > 0 && targets.has_depth) {
		FrameResolution::NoteRender(static_cast<uint32_t>(std::clamp(runtime.viewport_width, 0.0f, static_cast<float>(targets.width))),
		                            static_cast<uint32_t>(std::clamp(runtime.viewport_height, 0.0f, static_cast<float>(targets.height))));
	}
