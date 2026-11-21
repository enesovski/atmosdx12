#pragma once

#include <DirectXMath.h>

#include <cstddef>
#include <cstdint>

namespace atmos
{
    // Bits of ViewConstants::flags; mirrored in shaders/Common.hlsli.
    namespace ViewFlags
    {
        inline constexpr uint32_t SpecularAntiAliasing = 1u << 0;
    }

    // Mirrors ViewConstants in shaders/Common.hlsli; change both together.
    // Matrices are row-major and multiply row vectors: mul(position, viewProjection).
    // `projection`, `viewProjection` and its inverse include the TAA jitter, so they match the depth
    // buffer; motion vectors use the unjittered current and previous matrices.
    struct ViewConstants
    {
        DirectX::XMFLOAT4X4 view;
        DirectX::XMFLOAT4X4 projection;
        DirectX::XMFLOAT4X4 viewProjection;
        DirectX::XMFLOAT4X4 inverseViewProjection;
        DirectX::XMFLOAT4X4 unjitteredViewProjection;
        DirectX::XMFLOAT4X4 previousViewProjection;  // unjittered, previous frame
        DirectX::XMFLOAT3 cameraPosition;
        uint32_t frameNumber;
        DirectX::XMFLOAT2 viewportSize;              // internal (render) resolution
        DirectX::XMFLOAT2 inverseViewportSize;
        DirectX::XMFLOAT2 jitter;                    // sub-pixel offset of this frame, in render pixels
        float textureMipBias;                        // negative while TAA reconstructs more detail
        uint32_t flags;                              // ViewFlags
    };

    static_assert(sizeof(ViewConstants) == 432);
    static_assert(offsetof(ViewConstants, inverseViewProjection) == 192);
    static_assert(offsetof(ViewConstants, unjitteredViewProjection) == 256);
    static_assert(offsetof(ViewConstants, previousViewProjection) == 320);
    static_assert(offsetof(ViewConstants, cameraPosition) == 384);
    static_assert(offsetof(ViewConstants, viewportSize) == 400);
    static_assert(offsetof(ViewConstants, jitter) == 416);

    // Mirrors ViewData in shaders/Scene/ViewData.hlsli. One per rendered view: index 0 is the
    // (jittered) camera, then shadow cascades, then shadow-atlas tiles, then the unjittered camera.
    struct ViewData
    {
        DirectX::XMFLOAT4X4 viewProjection;
        DirectX::XMFLOAT4 atlasScaleOffset;  // shadow views: uv scale (xy) and offset (zw) in their map
        DirectX::XMFLOAT3 position;
        float texelWorldSize;                // shadow views: world size of one shadow-map texel
    };

    static_assert(sizeof(ViewData) == 96);
}
