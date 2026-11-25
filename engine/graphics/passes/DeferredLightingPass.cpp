#include "graphics/passes/DeferredLightingPass.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors DeferredLightingConstants in Passes/DeferredLighting.hlsl.
        struct DeferredLightingConstants
        {
            uint32_t depthIndex;
            uint32_t gbufferAIndex;
            uint32_t gbufferBIndex;
            uint32_t gbufferCIndex;
            uint32_t velocityIndex;
            uint32_t sceneColorUav;
        };
    }

    DeferredLightingPass::DeferredLightingPass(const GraphicsDevice& device, const ShaderCompiler& compiler)
        : pipeline_(PipelineState::CreateCompute(device, {
              .debugName = L"Deferred Lighting",
              .computeShader = compiler.Compile(L"Passes/DeferredLighting.hlsl", L"CSMain", ShaderStage::Compute).Get(),
          }))
    {
    }

    void DeferredLightingPass::AddToGraph(RenderGraph& graph, const LightingConstants& constants,
                                          const LightingResources& lighting, RGTexture depth,
                                          const GBufferTargets& gbuffer, RGTexture sceneColor, uint32_t width,
                                          uint32_t height, const ScreenSpaceLighting& screenSpace,
                                          const wchar_t* name) const
    {
        graph.AddPass(name,
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.a);
                builder.ReadTexture(gbuffer.b);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(gbuffer.velocity);
                builder.ReadWriteTexture(sceneColor);
                DeclareLightingReads(builder, lighting);

                if (screenSpace.ambientOcclusion.IsValid())
                    builder.ReadTexture(screenSpace.ambientOcclusion);

                if (screenSpace.reflections.IsValid())
                    builder.ReadTexture(screenSpace.reflections);

                if (screenSpace.shadowMask.IsValid())
                    builder.ReadTexture(screenSpace.shadowMask);

                if (screenSpace.globalIllumination.IsValid())
                    builder.ReadTexture(screenSpace.globalIllumination);
            },
            [this, constants, lighting, screenSpace, depth, gbuffer, sceneColor, width, height](RGContext& context) {
                LightingConstants resolved = ResolveLightingConstants(context, lighting, constants);

                if (screenSpace.ambientOcclusion.IsValid())
                    resolved.ambientOcclusionIndex = context.GetTexture(screenSpace.ambientOcclusion).GetSrvIndex();

                if (screenSpace.reflections.IsValid())
                    resolved.reflectionIndex = context.GetTexture(screenSpace.reflections).GetSrvIndex();

                if (screenSpace.shadowMask.IsValid())
                    resolved.rtShadowMaskIndex = context.GetTexture(screenSpace.shadowMask).GetSrvIndex();

                if (screenSpace.globalIllumination.IsValid())
                    resolved.ssgiIndex = context.GetTexture(screenSpace.globalIllumination).GetSrvIndex();

                CommandContext& commands = context.commands;
                commands.SetPipeline(pipeline_);
                commands.SetConstantBuffer(RootSlot::PassConstants, resolved);
                commands.SetRootConstants(DeferredLightingConstants{
                    context.GetTexture(depth).GetSrvIndex(),
                    context.GetTexture(gbuffer.a).GetSrvIndex(),
                    context.GetTexture(gbuffer.b).GetSrvIndex(),
                    context.GetTexture(gbuffer.c).GetSrvIndex(),
                    context.GetTexture(gbuffer.velocity).GetSrvIndex(),
                    context.GetTexture(sceneColor).GetUavIndex(),
                });
                commands.Dispatch((width + GroupSize - 1) / GroupSize, (height + GroupSize - 1) / GroupSize);
            });
    }
}
