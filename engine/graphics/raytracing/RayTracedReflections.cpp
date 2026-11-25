#include "graphics/raytracing/RayTracedReflections.h"
#include "graphics/GpuScene.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/raytracing/RayTracingScene.h"
#include "graphics/screenspace/ScreenSpaceReflections.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors RtReflectionConstants in Passes/RayTracedReflections.hlsl.
        struct RtReflectionConstants
        {
            RayTracingSceneIndices scene;
            uint32_t depthIndex;
            uint32_t normalIndex;
            uint32_t materialIndex;
            uint32_t raysUav;
            uint32_t radianceUav;
            uint32_t frameIndex;
            float maxRoughness;
            float pixelSpread;
        };
    }

    RayTracedReflections::RayTracedReflections(GraphicsDevice& device, const ShaderCompiler& compiler)
        : tracePipeline_(PipelineState::CreateCompute(device, {
              .debugName = L"RT Reflections",
              .computeShader = compiler.Compile(L"Passes/RayTracedReflections.hlsl", L"CSTrace", ShaderStage::Compute).Get(),
          }))
    {
    }

    RGTexture RayTracedReflections::AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs,
                                               ScreenSpaceReflections& filters, float maxRoughness)
    {
        const uint32_t halfWidth = (inputs.width + 1) / 2;
        const uint32_t halfHeight = (inputs.height + 1) / 2;
        const RGTexture rays = graph.CreateTexture({ .width = halfWidth, .height = halfHeight,
                                                     .format = DXGI_FORMAT_R32G32B32A32_FLOAT, .debugName = L"RT Reflection Rays" });
        const RGTexture radiance = graph.CreateTexture({ .width = halfWidth, .height = halfHeight,
                                                         .format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                         .debugName = L"RT Reflection Radiance" });

        graph.AddPass(L"RT Reflections Trace",
            [&](RGBuilder& builder) {
                DeclareRayTracingReads(builder, inputs);
                builder.ReadWriteTexture(rays);
                builder.ReadWriteTexture(radiance);
            },
            [this, inputs, rays, radiance, maxRoughness, halfWidth, halfHeight](RGContext& context) {
                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants,
                                                   ResolveLightingConstants(context, inputs.lighting, inputs.lightingConstants));
                context.commands.SetRootConstants(RtReflectionConstants{
                    .scene = inputs.scene->GetIndices(context, inputs.tlas, *inputs.gpuScene),
                    .depthIndex = context.GetTexture(inputs.depth).GetSrvIndex(),
                    .normalIndex = context.GetTexture(inputs.gbuffer.b).GetSrvIndex(),
                    .materialIndex = context.GetTexture(inputs.gbuffer.c).GetSrvIndex(),
                    .raysUav = context.GetTexture(rays).GetUavIndex(),
                    .radianceUav = context.GetTexture(radiance).GetUavIndex(),
                    .frameIndex = inputs.frameNumber,
                    .maxRoughness = maxRoughness,
                    .pixelSpread = inputs.pixelSpread,
                });
                context.commands.Dispatch((halfWidth + GroupSize - 1) / GroupSize, (halfHeight + GroupSize - 1) / GroupSize);
            });

        return filters.AddRayTracedFiltering(graph, inputs.depth, inputs.gbuffer, rays, radiance, inputs.width, inputs.height,
                                             maxRoughness, inputs.frameNumber, inputs.resetHistory);
    }
}
