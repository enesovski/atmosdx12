#include "graphics/raytracing/PathTracer.h"
#include "graphics/GpuScene.h"
#include "graphics/RenderScene.h"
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

        // Mirrors PathTracerConstants in Passes/PathTracer.hlsl.
        struct PathTracerConstants
        {
            RayTracingSceneIndices scene;
            uint32_t accumulationUav;
            uint32_t outputUav;
            uint32_t sampleIndex;
            uint32_t maxBounces;
            float sunCosAngle;
            float sunDiskIntensity;
            float pixelSpread;
            uint32_t accumulate;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/PathTracer.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }
    }

    PathTracer::PathTracer(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          pathTracePipeline_(CreatePipeline(device, compiler, L"CSPathTrace", L"Path Tracer")),
          instancesPipeline_(CreatePipeline(device, compiler, L"CSInstances", L"Ray Tracing Instances"))
    {
    }

    void PathTracer::EnsureAccumulation(uint32_t width, uint32_t height)
    {
        if (accumulation_.IsValid() && accumulation_.GetWidth() == width && accumulation_.GetHeight() == height)
            return;

        accumulation_ = Texture(device_, {
            .width = width,
            .height = height,
            .format = DXGI_FORMAT_R32G32B32A32_FLOAT,
            .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
            .debugName = L"Path Tracer Accumulation",
        });

        sampleCount_ = 0;
    }

    void PathTracer::AddToGraph(RenderGraph& graph, const RayTracingInputs& inputs, const RenderSettings& settings,
                                const SkyEnvironment& sky, uint64_t sceneKey, RGTexture sceneColor)
    {
        EnsureAccumulation(inputs.width, inputs.height);

        if (sceneKey != sceneKey_)
        {
            sceneKey_ = sceneKey;
            sampleCount_ = 0;
        }

        const float sunRadius = 0.5f * sky.sunAngularDiameterDegrees * std::numbers::pi_v<float> / 180.0f;
        const bool accumulate = sampleCount_ < std::max(settings.pathTracerMaxSamples, 1u);

        const PathTracerConstants base{
            .sampleIndex = sampleCount_,
            .maxBounces = settings.pathTracerMaxBounces,
            .sunCosAngle = std::cos(sunRadius),
            .sunDiskIntensity = sky.sunIntensity / std::numbers::pi_v<float>,  // as the sky pass draws it
            .pixelSpread = inputs.pixelSpread,
            .accumulate = accumulate ? 1u : 0u,
        };

        if (accumulate)
            ++sampleCount_;

        const RGTexture accumulation = graph.ImportTexture(accumulation_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        graph.AddPass(L"Path Tracer",
            [&](RGBuilder& builder) {
                builder.ReadAccelerationStructure(inputs.tlas);
                DeclareLightingReads(builder, inputs.lighting);
                builder.ReadWriteTexture(accumulation);
                builder.ReadWriteTexture(sceneColor);
            },
            [this, inputs, base, accumulation, sceneColor](RGContext& context) {
                PathTracerConstants constants = base;
                constants.scene = inputs.scene->GetIndices(context, inputs.tlas, *inputs.gpuScene);
                constants.accumulationUav = context.GetTexture(accumulation).GetUavIndex();
                constants.outputUav = context.GetTexture(sceneColor).GetUavIndex();

                context.commands.SetPipeline(pathTracePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants,
                                                   ResolveLightingConstants(context, inputs.lighting, inputs.lightingConstants));
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch((inputs.width + GroupSize - 1) / GroupSize, (inputs.height + GroupSize - 1) / GroupSize);
            });
    }

    void PathTracer::AddInstancesView(RenderGraph& graph, const RayTracingInputs& inputs, RGTexture sceneColor) const
    {
        graph.AddPass(L"Ray Tracing Instances",
            [&](RGBuilder& builder) {
                builder.ReadAccelerationStructure(inputs.tlas);
                builder.ReadWriteTexture(sceneColor);
            },
            [this, inputs, sceneColor](RGContext& context) {
                PathTracerConstants constants{};
                constants.scene = inputs.scene->GetIndices(context, inputs.tlas, *inputs.gpuScene);
                constants.outputUav = context.GetTexture(sceneColor).GetUavIndex();
                constants.pixelSpread = inputs.pixelSpread;

                context.commands.SetPipeline(instancesPipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch((inputs.width + GroupSize - 1) / GroupSize, (inputs.height + GroupSize - 1) / GroupSize);
            });
    }
}
