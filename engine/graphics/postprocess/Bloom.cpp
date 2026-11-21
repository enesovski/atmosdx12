#include "graphics/postprocess/Bloom.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/d3d12/ShaderCompiler.h"

#include <DirectXMath.h>

#include <algorithm>
#include <format>
#include <vector>

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors BloomConstants in Passes/Bloom.hlsl.
        struct BloomConstants
        {
            uint32_t sourceIndex;
            uint32_t addIndex;
            uint32_t outputUav;
            uint32_t karisAverage;
            DirectX::XMFLOAT2 outputSize;
            DirectX::XMFLOAT2 sourceTexelSize;
        };

        struct Level
        {
            RGTexture texture;
            uint32_t width;
            uint32_t height;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/Bloom.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }
    }

    Bloom::Bloom(const GraphicsDevice& device, const ShaderCompiler& compiler)
        : downsamplePipeline_(CreatePipeline(device, compiler, L"CSDownsample", L"Bloom Downsample")),
          upsamplePipeline_(CreatePipeline(device, compiler, L"CSUpsample", L"Bloom Upsample"))
    {
    }

    BloomResult Bloom::AddToGraph(RenderGraph& graph, RGTexture input, uint32_t width, uint32_t height) const
    {
        auto createLevel = [&](const std::wstring& name, uint32_t levelWidth, uint32_t levelHeight) {
            return Level{ graph.CreateTexture({ .width = levelWidth, .height = levelHeight,
                                                .format = GraphicsConfig::HdrColorFormat, .debugName = name }),
                          levelWidth, levelHeight };
        };

        // Down: input -> 1/2 -> 1/4 ... while both sides stay at least MinLevelSize.
        std::vector<Level> down;
        uint32_t levelWidth = width;
        uint32_t levelHeight = height;

        while (down.size() < MaxLevels && std::min(levelWidth, levelHeight) / 2 >= MinLevelSize)
        {
            levelWidth = std::max(levelWidth / 2, 1u);
            levelHeight = std::max(levelHeight / 2, 1u);
            down.push_back(createLevel(std::format(L"Bloom Down {}", down.size()), levelWidth, levelHeight));
        }

        if (down.empty())
            return {};

        auto addPass = [&](const std::wstring& name, const PipelineState& pipeline, RGTexture source, uint32_t sourceWidth,
                           uint32_t sourceHeight, RGTexture add, const Level& output, bool karis) {
            graph.AddPass(name,
                [&](RGBuilder& builder) {
                    builder.ReadTexture(source);

                    if (add.IsValid())
                        builder.ReadTexture(add);

                    builder.ReadWriteTexture(output.texture);
                },
                [&pipeline, source, sourceWidth, sourceHeight, add, output, karis](RGContext& context) {
                    context.commands.SetPipeline(pipeline);
                    context.commands.SetRootConstants(BloomConstants{
                        context.GetTexture(source).GetSrvIndex(),
                        add.IsValid() ? context.GetTexture(add).GetSrvIndex() : 0,
                        context.GetTexture(output.texture).GetUavIndex(),
                        karis,
                        { static_cast<float>(output.width), static_cast<float>(output.height) },
                        { 1.0f / sourceWidth, 1.0f / sourceHeight },
                    });
                    context.commands.Dispatch((output.width + GroupSize - 1) / GroupSize,
                                              (output.height + GroupSize - 1) / GroupSize);
                });
        };

        Level source{ input, width, height };

        for (size_t i = 0; i < down.size(); ++i)
        {
            addPass(std::format(L"Bloom Downsample {}", i), downsamplePipeline_, source.texture, source.width,
                    source.height, {}, down[i], i == 0);
            source = down[i];
        }

        // Up: the smallest level is the start; each upsample adds the next larger down level.
        for (size_t i = down.size() - 1; i-- > 0;)
        {
            const Level up = createLevel(std::format(L"Bloom Up {}", i), down[i].width, down[i].height);
            addPass(std::format(L"Bloom Upsample {}", i), upsamplePipeline_, source.texture, source.width,
                    source.height, down[i].texture, up, false);
            source = up;
        }

        return { source.texture, static_cast<uint32_t>(down.size()) };
    }
}
