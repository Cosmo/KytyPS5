#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_D3D12COMMON_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_D3D12COMMON_H_


#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <wrl/client.h>

namespace Libs::Graphics::D3D12 {

using Microsoft::WRL::ComPtr;

void Check(HRESULT result, const char* operation);

} // namespace Libs::Graphics::D3D12

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_D3D12_D3D12COMMON_H_
