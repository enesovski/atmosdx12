#include "graphics/postprocess/TonemapPass.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "scene/RenderSettings.h"

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace atmos
{
    namespace
    {
        using Matrix3 = std::array<std::array<float, 3>, 3>;  // [row][column], column-vector convention

        // Mirrors TonemapConstants in Passes/Tonemap.hlsl.
        struct TonemapConstants
        {
            DirectX::XMFLOAT4 whiteBalance[3];
            uint32_t hdrIndex;
            uint32_t bloomIndex;
            uint32_t exposureIndex;
            uint32_t tonemapper;
            float bloomIntensity;
            float saturation;
            float contrast;
            uint32_t mode;
            uint32_t bloomEnabled;
            uint32_t frameNumber;
            float padding[2];
        };

        Matrix3 Multiply(const Matrix3& a, const Matrix3& b)
        {
            Matrix3 result{};

            for (int row = 0; row < 3; ++row)
            {
                for (int column = 0; column < 3; ++column)
                {
                    for (int k = 0; k < 3; ++k)
                        result[row][column] += a[row][k] * b[k][column];
                }
            }

            return result;
        }

        // Chromaticity of a light of this temperature: the CIE daylight locus above 4000 K, Kang et
        // al.'s Planckian fit below (incandescent light).
        DirectX::XMFLOAT2 GetWhitePoint(float kelvin)
        {
            const double t = std::clamp(static_cast<double>(kelvin), 1667.0, 25000.0);
            double x;

            if (t >= 4000.0)
            {
                x = t <= 7000.0 ? -4.6070e9 / (t * t * t) + 2.9678e6 / (t * t) + 0.09911e3 / t + 0.244063
                                : -2.0064e9 / (t * t * t) + 1.9018e6 / (t * t) + 0.24748e3 / t + 0.237040;
                return { static_cast<float>(x), static_cast<float>(-3.0 * x * x + 2.87 * x - 0.275) };
            }

            x = -0.2661239e9 / (t * t * t) - 0.2343589e6 / (t * t) + 0.8776956e3 / t + 0.179910;
            const double y = -1.1063814 * x * x * x - 1.34811020 * x * x + 2.18555832 * x - 0.20219683;
            return { static_cast<float>(x), static_cast<float>(y) };
        }

        // Von Kries adaptation in Bradford cone space that maps light of `kelvin` (shifted by `tint`)
        // to the neutral white of 6500 K, as a linear-sRGB matrix. Identity at the defaults.
        Matrix3 ComputeWhiteBalance(float kelvin, float tint)
        {
            constexpr Matrix3 RgbToXyz{ { { 0.4124f, 0.3576f, 0.1805f }, { 0.2126f, 0.7152f, 0.0722f }, { 0.0193f, 0.1192f, 0.9505f } } };
            constexpr Matrix3 XyzToRgb{ { { 3.2406f, -1.5372f, -0.4986f }, { -0.9689f, 1.8758f, 0.0415f }, { 0.0557f, -0.2040f, 1.0570f } } };
            constexpr Matrix3 XyzToLms{ { { 0.8951f, 0.2664f, -0.1614f }, { -0.7502f, 1.7135f, 0.0367f }, { 0.0389f, -0.0685f, 1.0296f } } };
            constexpr Matrix3 LmsToXyz{ { { 0.9870f, -0.1471f, 0.1600f }, { 0.4323f, 0.5184f, 0.0493f }, { -0.0085f, 0.0400f, 0.9685f } } };

            auto toLms = [&](DirectX::XMFLOAT2 xy) {
                const float xyz[3] = { xy.x / xy.y, 1.0f, (1.0f - xy.x - xy.y) / xy.y };
                std::array<float, 3> lms{};

                for (int row = 0; row < 3; ++row)
                    lms[row] = XyzToLms[row][0] * xyz[0] + XyzToLms[row][1] * xyz[1] + XyzToLms[row][2] * xyz[2];

                return lms;
            };

            DirectX::XMFLOAT2 source = GetWhitePoint(kelvin);
            source.y += tint * 0.02f;  // more green in the light -> the image turns magenta, and vice versa

            const std::array<float, 3> from = toLms(source);
            const std::array<float, 3> to = toLms(GetWhitePoint(6500.0f));
            const Matrix3 scale{ { { to[0] / from[0], 0, 0 }, { 0, to[1] / from[1], 0 }, { 0, 0, to[2] / from[2] } } };

            return Multiply(XyzToRgb, Multiply(LmsToXyz, Multiply(scale, Multiply(XyzToLms, RgbToXyz))));
        }
    }

    TonemapPass::TonemapPass(const GraphicsDevice& device, const ShaderCompiler& compiler, DXGI_FORMAT outputFormat)
    {
        const auto vertexShader = compiler.Compile(L"Passes/Tonemap.hlsl", L"VSMain", ShaderStage::Vertex);
        const auto pixelShader = compiler.Compile(L"Passes/Tonemap.hlsl", L"PSMain", ShaderStage::Pixel);

        pipeline_ = PipelineState::CreateGraphics(device, {
            .debugName = L"Tonemap",
            .vertexShader = vertexShader.Get(),
            .pixelShader = pixelShader.Get(),
            .renderTargetFormats = { outputFormat },
        });
    }

    void TonemapPass::AddToGraph(RenderGraph& graph, const TonemapInputs& inputs, const RenderSettings& settings,
                                 uint32_t frameNumber, RGTexture output) const
    {
        TonemapConstants constants{};
        const Matrix3 whiteBalance = ComputeWhiteBalance(settings.whiteBalanceKelvin, settings.whiteBalanceTint);

        for (int row = 0; row < 3; ++row)
            constants.whiteBalance[row] = { whiteBalance[row][0], whiteBalance[row][1], whiteBalance[row][2], 0.0f };

        constants.tonemapper = static_cast<uint32_t>(settings.tonemapper);
        constants.bloomIntensity = settings.bloomIntensity / static_cast<float>(std::max(inputs.bloomLevels, 1u));
        constants.saturation = settings.saturation;
        constants.contrast = settings.contrast;
        constants.mode = static_cast<uint32_t>(inputs.mode);
        constants.bloomEnabled = inputs.bloom.IsValid();
        constants.frameNumber = frameNumber;

        graph.AddPass(L"Tonemap",
            [&](RGBuilder& builder) {
                builder.ReadTexture(inputs.hdr);

                if (inputs.bloom.IsValid())
                    builder.ReadTexture(inputs.bloom);

                if (inputs.exposure.IsValid())
                    builder.ReadBuffer(inputs.exposure);

                builder.WriteColor(output, LoadOp::DontCare);
            },
            [this, inputs, constants](RGContext& context) mutable {
                constants.hdrIndex = context.GetTexture(inputs.hdr).GetSrvIndex();
                constants.bloomIndex = inputs.bloom.IsValid() ? context.GetTexture(inputs.bloom).GetSrvIndex() : 0;
                constants.exposureIndex = inputs.exposure.IsValid() ? context.GetBuffer(inputs.exposure).GetSrvIndex() : 0;

                context.commands.SetPipeline(pipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, constants);
                context.commands.DrawFullscreenTriangle();
            });
    }
}
