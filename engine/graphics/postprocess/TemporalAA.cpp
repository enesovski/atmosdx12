#include "graphics/postprocess/TemporalAA.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/d3d12/ShaderCompiler.h"

#include <DirectXMath.h>

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors TemporalAAConstants in Passes/TemporalAA.hlsl.
        struct TemporalAAConstants
        {
            uint32_t sceneColorIndex;
            uint32_t depthIndex;
            uint32_t velocityIndex;
            uint32_t historyIndex;
            uint32_t outputUav;
            uint32_t reset;
            DirectX::XMFLOAT2 outputSize;
        };
    }

    TemporalAA::TemporalAA(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          pipeline_(PipelineState::CreateCompute(device, {
              .debugName = L"Temporal AA",
              .computeShader = compiler.Compile(L"Passes/TemporalAA.hlsl", L"CSMain", ShaderStage::Compute).Get(),
          }))
    {
    }

    void TemporalAA::EnsureHistory(uint32_t width, uint32_t height)
    {
        if (history_[0].IsValid() && history_[0].GetWidth() == width && history_[0].GetHeight() == height)
            return;

        // Old textures go through the deferred-release queue.
        for (uint32_t i = 0; i < 2; ++i)
        {
            history_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = GraphicsConfig::HdrColorFormat,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = i == 0 ? L"TAA History 0" : L"TAA History 1",
            });
        }

        historyValid_ = false;
    }

    RGTexture TemporalAA::AddToGraph(RenderGraph& graph, RGTexture sceneColor, RGTexture depth, RGTexture velocity,
                                     uint32_t outputWidth, uint32_t outputHeight, bool reset)
    {
        EnsureHistory(outputWidth, outputHeight);

        const uint32_t previous = current_;
        current_ ^= 1;

        const RGTexture history = graph.ImportTexture(history_[previous], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const RGTexture output = graph.ImportTexture(history_[current_], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const uint32_t resetHistory = reset || !historyValid_;
        historyValid_ = true;

        graph.AddPass(L"Temporal AA",
            [&](RGBuilder& builder) {
                builder.ReadTexture(sceneColor);
                builder.ReadTexture(depth);
                builder.ReadTexture(velocity);
                builder.ReadTexture(history);
                builder.ReadWriteTexture(output);
            },
            [this, sceneColor, depth, velocity, history, output, outputWidth, outputHeight, resetHistory](RGContext& context) {
                CommandContext& commands = context.commands;
                commands.SetPipeline(pipeline_);
                commands.SetRootConstants(TemporalAAConstants{
                    context.GetTexture(sceneColor).GetSrvIndex(),
                    context.GetTexture(depth).GetSrvIndex(),
                    context.GetTexture(velocity).GetSrvIndex(),
                    context.GetTexture(history).GetSrvIndex(),
                    context.GetTexture(output).GetUavIndex(),
                    resetHistory,
                    { static_cast<float>(outputWidth), static_cast<float>(outputHeight) },
                });
                commands.Dispatch((outputWidth + GroupSize - 1) / GroupSize, (outputHeight + GroupSize - 1) / GroupSize);
            });

        return output;
    }
}
