#include "graphics/raytracing/RayTracedShadows.h"
#include "graphics/GpuScene.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/raytracing/RayTracingScene.h"

#include <cmath>
#include <numbers>

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;

        // Mirrors RtShadowConstants in Passes/RayTracedShadows.hlsl.
        struct RtShadowConstants
        {
            RayTracingSceneIndices scene;
            uint32_t depthIndex;
            uint32_t normalIndex;
            uint32_t outputUav;
            uint32_t frameIndex;
            uint32_t lightIndices[4];
            float sunCosAngle;
        };
    }

    RayTracedShadows::RayTracedShadows(GraphicsDevice& device, const ShaderCompiler& compiler)
        : tracePipeline_(PipelineState::CreateCompute(device, {
              .debugName = L"RT Shadows",
              .computeShader = compiler.Compile(L"Passes/RayTracedShadows.hlsl", L"CSTrace", ShaderStage::Compute).Get(),
          })),
          denoiser_(device, compiler, L"RT Shadow Denoise")
    {
    }

    RGTexture RayTracedShadows::AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs,
                                           const std::array<uint32_t, RayTracedShadowLights>& lights,
                                           float sunAngularDiameterDegrees)
    {
        const RGTexture mask = graph.CreateTexture({ .width = inputs.width, .height = inputs.height,
                                                     .format = RayTracingDenoiser::Format, .debugName = L"RT Shadow Mask" });

        const float sunRadius = 0.5f * sunAngularDiameterDegrees * std::numbers::pi_v<float> / 180.0f;

        RtShadowConstants base{};
        base.frameIndex = inputs.frameNumber;
        base.sunCosAngle = std::cos(sunRadius);

        for (uint32_t i = 0; i < 4; ++i)
            base.lightIndices[i] = i < lights.size() ? lights[i] : NoShadowView;

        graph.AddPass(L"RT Shadows",
            [&](RGBuilder& builder) {
                DeclareRayTracingReads(builder, inputs);
                builder.ReadWriteTexture(mask);
            },
            [this, inputs, base, mask](RGContext& context) {
                RtShadowConstants constants = base;
                constants.scene = inputs.scene->GetIndices(context, inputs.tlas, *inputs.gpuScene);
                constants.depthIndex = context.GetTexture(inputs.depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(inputs.gbuffer.b).GetSrvIndex();
                constants.outputUav = context.GetTexture(mask).GetUavIndex();

                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants,
                                                   ResolveLightingConstants(context, inputs.lighting, inputs.lightingConstants));
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch((inputs.width + GroupSize - 1) / GroupSize, (inputs.height + GroupSize - 1) / GroupSize);
            });

        if (!inputs.denoise)
            return mask;

        return denoiser_.AddToGraph(graph, mask, inputs.depth, inputs.gbuffer.b, inputs.gbuffer.velocity, inputs.width,
                                    inputs.height, inputs.resetHistory);
    }
}
