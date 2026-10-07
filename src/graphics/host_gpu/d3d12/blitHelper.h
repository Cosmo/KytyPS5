#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_BLITHELPER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_BLITHELPER_H_

#include "common/assert.h"
#include "common/common.h"

namespace Libs::Graphics {

class CommandScheduler;
class Image;
struct GraphicContext;

class BlitHelper {
public:
	KYTY_CLASS_NO_COPY(BlitHelper);

};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_BLITHELPER_H_
