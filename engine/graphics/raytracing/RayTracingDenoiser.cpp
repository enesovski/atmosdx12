#include "graphics/raytracing/RayTracingDenoiser.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"

#include <format>

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;
        constexpr uint32_t AtrousIterations = 3;  // 3x3 taps at steps 1, 2 and 4: a 15x15 footprint
        constexpr DXGI_FORMAT MetaFormat = DXGI_FORMAT_R32G32_FLOAT;

        // Mirrors DenoiserConstants in Passes/RayTracingDenoiser.hlsl.
        struct DenoiserConstants
        {
            uint32_t depthIndex;
            uint32_t normalIndex;
            uint32_t velocityIndex;
            uint32_t inputIndex;
            uint32_t historyIndex;
            uint32_t historyMetaIndex;
            uint32_t metaIndex;
            uint32_t outputUav;
            uint32_t metaUav;
            uint32_t stepSize;
            uint32_t flags;
            float outputPower;
        };

        // Mirrors the DenoiserFlag values in Passes/RayTracingDenoiser.hlsl.
        namespace DenoiserFlags
        {
            constexpr uint32_t ResetHistory = 1u << 0;
        }

        uint32_t GroupCount(uint32_t size)
        {
            return (size + GroupSize - 1) / GroupSize;
        }
    }

    RayTracingDenoiser::RayTracingDenoiser(GraphicsDevice& device, const ShaderCompiler& compiler, std::wstring name)
        : device_(device),
          name_(std::move(name)),
          temporalPipeline_(PipelineState::CreateCompute(device, {
              .debugName = name_ + L" Temporal",
              .computeShader = compiler.Compile(L"Passes/RayTracingDenoiser.hlsl", L"CSTemporal", ShaderStage::Compute).Get(),
          })),
          atrousPipeline_(PipelineState::CreateCompute(device, {
              .debugName = name_ + L" A-Trous",
              .computeShader = compiler.Compile(L"Passes/RayTracingDenoiser.hlsl", L"CSAtrous", ShaderStage::Compute).Get(),
          }))
    {
    }

    void RayTracingDenoiser::EnsureTextures(uint32_t width, uint32_t height)
    {
        if (history_[0].IsValid() && history_[0].GetWidth() == width && history_[0].GetHeight() == height)
            return;

        for (uint32_t i = 0; i < 2; ++i)
        {
            history_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = Format,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = std::format(L"{} History {}", name_, i),
            });
            meta_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = MetaFormat,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = std::format(L"{} History Length {}", name_, i),
            });
        }

        historyValid_ = false;
    }

    RGTexture RayTracingDenoiser::AddToGraph(RenderGraph& graph, RGTexture noisy, RGTexture depth, RGTexture normals,
                                             RGTexture velocity, uint32_t width, uint32_t height, bool reset,
                                             float outputPower)
    {
        EnsureTextures(width, height);

        const uint32_t previous = current_;
        current_ ^= 1;
        const uint32_t flags = reset || !historyValid_ ? DenoiserFlags::ResetHistory : 0u;
        historyValid_ = true;

        constexpr D3D12_RESOURCE_STATES finalState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const RGTexture history = graph.ImportTexture(history_[previous], finalState);
        const RGTexture historyMeta = graph.ImportTexture(meta_[previous], finalState);
        const RGTexture accumulated = graph.ImportTexture(history_[current_], finalState);
        const RGTexture meta = graph.ImportTexture(meta_[current_], finalState);

        graph.AddPass(name_ + L" Temporal",
            [&](RGBuilder& builder) {
                builder.ReadTexture(noisy);
                builder.ReadTexture(depth);
                builder.ReadTexture(velocity);
                builder.ReadTexture(history);
                builder.ReadTexture(historyMeta);
                builder.ReadWriteTexture(accumulated);
                builder.ReadWriteTexture(meta);
            },
            [this, noisy, depth, velocity, history, historyMeta, accumulated, meta, width, height, flags](RGContext& context) {
                context.commands.SetPipeline(temporalPipeline_);
                context.commands.SetRootConstants(DenoiserConstants{
                    .depthIndex = context.GetTexture(depth).GetSrvIndex(),
                    .velocityIndex = context.GetTexture(velocity).GetSrvIndex(),
                    .inputIndex = context.GetTexture(noisy).GetSrvIndex(),
                    .historyIndex = context.GetTexture(history).GetSrvIndex(),
                    .historyMetaIndex = context.GetTexture(historyMeta).GetSrvIndex(),
                    .outputUav = context.GetTexture(accumulated).GetUavIndex(),
                    .metaUav = context.GetTexture(meta).GetUavIndex(),
                    .flags = flags,
                    .outputPower = 1.0f,
                });
                context.commands.Dispatch(GroupCount(width), GroupCount(height));
            });

        RGTexture input = accumulated;

        for (uint32_t iteration = 0; iteration < AtrousIterations; ++iteration)
        {
            const RGTexture output = graph.CreateTexture(
                { .width = width, .height = height, .format = Format, .debugName = name_ + L" Filtered" });
            const uint32_t stepSize = 1u << iteration;
            const float power = iteration + 1 == AtrousIterations ? outputPower : 1.0f;

            graph.AddPass(std::format(L"{} A-Trous {}", name_, stepSize),
                [&](RGBuilder& builder) {
                    builder.ReadTexture(input);
                    builder.ReadTexture(meta);
                    builder.ReadTexture(normals);
                    builder.ReadWriteTexture(output);
                },
                [this, input, meta, normals, output, stepSize, power, width, height](RGContext& context) {
                    context.commands.SetPipeline(atrousPipeline_);
                    context.commands.SetRootConstants(DenoiserConstants{
                        .normalIndex = context.GetTexture(normals).GetSrvIndex(),
                        .inputIndex = context.GetTexture(input).GetSrvIndex(),
                        .metaIndex = context.GetTexture(meta).GetSrvIndex(),
                        .outputUav = context.GetTexture(output).GetUavIndex(),
                        .stepSize = stepSize,
                        .outputPower = power,
                    });
                    context.commands.Dispatch(GroupCount(width), GroupCount(height));
                });

            input = output;
        }

        return input;
    }
}
