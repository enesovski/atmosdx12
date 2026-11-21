#include "assets/ImageWriter.h"
#include "core/StringUtils.h"

#include <DirectXTex.h>
#include <windows.h>

#include <stdexcept>

namespace atmos
{
    void SavePng(const std::filesystem::path& path, uint32_t width, uint32_t height, uint32_t rowPitch,
                 const uint8_t* pixels)
    {
        // WIC needs COM on this thread; an existing apartment of either kind is fine.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);

        DirectX::Image image{};
        image.width = width;
        image.height = height;
        image.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        image.rowPitch = rowPitch;
        image.slicePitch = static_cast<size_t>(rowPitch) * height;
        image.pixels = const_cast<uint8_t*>(pixels);  // read-only for saving

        const HRESULT result = DirectX::SaveToWICFile(image, DirectX::WIC_FLAGS_FORCE_SRGB,
                                                      DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG), path.c_str());

        if (SUCCEEDED(com))
            CoUninitialize();

        if (FAILED(result))
            throw std::runtime_error("Failed to write " + ToUtf8(path.wstring()));
    }
}
