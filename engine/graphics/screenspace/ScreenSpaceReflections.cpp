#include "graphics/screenspace/ScreenSpaceReflections.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/passes/GBufferPass.h"
#include "scene/RenderSettings.h"

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;
        constexpr DXGI_FORMAT TraceFormat = DXGI_FORMAT_R16G16B16A16_UNORM;  // hit uv, confidence, pdf / (1 + pdf)
        constexpr DXGI_FORMAT HitDistanceFormat = DXGI_FORMAT_R16_FLOAT;

        // Mirrors SsrConstants in Passes/ScreenSpaceReflections.hlsl.
        struct SsrConstants
        {
            uint32_t depthIndex;
            uint32_t normalIndex;      // GBuffer B
            uint32_t materialIndex;    // GBuffer C
            uint32_t hiZIndex;
            uint32_t velocityIndex;
            uint32_t inputIndex;       // trace result (resolve) or resolve result (temporal)
            uint32_t hitDistanceIndex;
            uint32_t historyIndex;
            uint32_t previousColorIndex;
            uint32_t outputUav;
            uint32_t hitDistanceUav;
            uint32_t frameIndex;
            float maxRoughness;
            float thickness;
            uint32_t flags;            // SsrFlags
            uint32_t radianceIndex;    // ray-traced radiance (resolve with SsrFlags::RayTraced)
        };

        // Mirrors the SsrFlag values in Passes/ScreenSpaceReflections.hlsl.
        namespace SsrFlags
        {
            constexpr uint32_t ResetHistory = 1u << 0;
            constexpr uint32_t ColorValid = 1u << 1;
            constexpr uint32_t RayTraced = 1u << 2;
            constexpr uint32_t Diffuse = 1u << 3;
        }

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     std::wstring name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = std::move(name),
                .computeShader = compiler.Compile(L"Passes/ScreenSpaceReflections.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }

        uint32_t GroupCount(uint32_t size)
        {
            return (size + GroupSize - 1) / GroupSize;
        }
    }

    ScreenSpaceReflections::ScreenSpaceReflections(GraphicsDevice& device, const ShaderCompiler& compiler,
                                                   ScreenSpaceTraceMode mode)
        : device_(device),
          mode_(mode),
          name_(mode == ScreenSpaceTraceMode::GlobalIllumination ? L"SSGI" : L"SSR"),
          tracePipeline_(CreatePipeline(device, compiler, L"CSTrace", name_ + L" Trace")),
          resolvePipeline_(CreatePipeline(device, compiler, L"CSResolve", name_ + L" Resolve")),
          temporalPipeline_(CreatePipeline(device, compiler, L"CSTemporal", name_ + L" Temporal"))
    {
    }

    void ScreenSpaceReflections::EnsureTextures(uint32_t width, uint32_t height)
    {
        if (previousColor_.IsValid() && previousColor_.GetWidth() == width && previousColor_.GetHeight() == height)
            return;

        for (uint32_t i = 0; i < 2; ++i)
        {
            history_[i] = Texture(device_, {
                .width = width,
                .height = height,
                .format = Format,
                .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
                .debugName = name_ + (i == 0 ? L" History 0" : L" History 1"),
            });
        }

        previousColor_ = Texture(device_, {
            .width = width,
            .height = height,
            .format = GraphicsConfig::HdrColorFormat,
            .usage = TextureUsage::ShaderResource,
            .debugName = name_ + L" Previous Color",
        });

        historyValid_ = false;
        previousColorValid_ = false;
    }

    RGTexture ScreenSpaceReflections::AddToGraph(RenderGraph& graph, RGTexture depth, const DepthPyramidResult& hiZ,
                                                 const GBufferTargets& gbuffer, uint32_t width, uint32_t height,
                                                 const RenderSettings& settings, uint32_t frameNumber, bool reset)
    {
        EnsureTextures(width, height);

        const uint32_t halfWidth = (width + 1) / 2;
        const uint32_t halfHeight = (height + 1) / 2;
        const RGTexture trace = graph.CreateTexture(
            { .width = halfWidth, .height = halfHeight, .format = TraceFormat, .debugName = name_ + L" Rays" });

        const bool diffuse = mode_ == ScreenSpaceTraceMode::GlobalIllumination;
        const SsrConstants base{
            .frameIndex = frameNumber,
            .maxRoughness = settings.ssrMaxRoughness,
            .thickness = settings.ssrThickness,
            .flags = diffuse ? SsrFlags::Diffuse : 0u,
        };

        graph.AddPass(name_ + L" Trace",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.b);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(hiZ.texture);
                builder.ReadWriteTexture(trace);
            },
            [this, base, depth, gbuffer, hiZ, trace, halfWidth, halfHeight](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(gbuffer.b).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.hiZIndex = context.GetTexture(hiZ.texture).GetSrvIndex();
                constants.outputUav = context.GetTexture(trace).GetUavIndex();
                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch(GroupCount(halfWidth), GroupCount(halfHeight));
            });

        return AddFiltering(graph, depth, gbuffer, trace, {}, width, height,
                            { frameNumber, settings.ssrMaxRoughness, settings.ssrThickness, reset, false });
    }

    RGTexture ScreenSpaceReflections::AddRayTracedFiltering(RenderGraph& graph, RGTexture depth, const GBufferTargets& gbuffer,
                                                            RGTexture rays, RGTexture radiance, uint32_t width,
                                                            uint32_t height, float maxRoughness, uint32_t frameNumber,
                                                            bool reset)
    {
        EnsureTextures(width, height);
        return AddFiltering(graph, depth, gbuffer, rays, radiance, width, height,
                            { frameNumber, maxRoughness, 0.0f, reset, true });
    }

    RGTexture ScreenSpaceReflections::AddFiltering(RenderGraph& graph, RGTexture depth, const GBufferTargets& gbuffer,
                                                   RGTexture rays, RGTexture radiance, uint32_t width, uint32_t height,
                                                   const FilterParameters& parameters)
    {
        const bool colorValid = previousColorValid_;
        const DirectX::XMFLOAT4X4 colorViewProjection = colorViewProjection_;
        const bool rayTraced = parameters.rayTraced;

        const uint32_t previous = current_;
        current_ ^= 1;

        const RGTexture history = graph.ImportTexture(history_[previous], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const RGTexture output = graph.ImportTexture(history_[current_], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        const RGTexture previousColor =
            rayTraced ? RGTexture{} : graph.ImportTexture(previousColor_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        const RGTexture resolved = graph.CreateTexture(
            { .width = width, .height = height, .format = Format, .debugName = name_ + L" Resolved" });
        const RGTexture hitDistance = graph.CreateTexture(
            { .width = width, .height = height, .format = HitDistanceFormat, .debugName = name_ + L" Hit Distance" });

        const SsrConstants base{
            .frameIndex = parameters.frameNumber,
            .maxRoughness = parameters.maxRoughness,
            .thickness = parameters.thickness,
            .flags = (parameters.reset || !historyValid_ ? SsrFlags::ResetHistory : 0u) |
                     (colorValid ? SsrFlags::ColorValid : 0u) | (rayTraced ? SsrFlags::RayTraced : 0u) |
                     (mode_ == ScreenSpaceTraceMode::GlobalIllumination ? SsrFlags::Diffuse : 0u),
        };

        historyValid_ = true;

        graph.AddPass(rayTraced ? L"RT Reflections Resolve" : name_ + L" Resolve",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.b);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(rays);

                if (rayTraced)
                    builder.ReadTexture(radiance);
                else
                    builder.ReadTexture(previousColor);

                builder.ReadWriteTexture(resolved);
                builder.ReadWriteTexture(hitDistance);
            },
            [this, base, depth, gbuffer, rays, radiance, previousColor, resolved, hitDistance, width, height,
             colorViewProjection, rayTraced](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.normalIndex = context.GetTexture(gbuffer.b).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.inputIndex = context.GetTexture(rays).GetSrvIndex();

                if (rayTraced)
                    constants.radianceIndex = context.GetTexture(radiance).GetSrvIndex();
                else
                    constants.previousColorIndex = context.GetTexture(previousColor).GetSrvIndex();

                constants.outputUav = context.GetTexture(resolved).GetUavIndex();
                constants.hitDistanceUav = context.GetTexture(hitDistance).GetUavIndex();
                context.commands.SetPipeline(resolvePipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, colorViewProjection);
                context.commands.Dispatch(GroupCount(width), GroupCount(height));
            });

        // Diffuse light needs heavier filtering than SSR's clipped history; the caller denoises it.
        if (mode_ == ScreenSpaceTraceMode::GlobalIllumination)
            return resolved;

        graph.AddPass(rayTraced ? L"RT Reflections Temporal" : name_ + L" Temporal",
            [&](RGBuilder& builder) {
                builder.ReadTexture(depth);
                builder.ReadTexture(gbuffer.c);
                builder.ReadTexture(gbuffer.velocity);
                builder.ReadTexture(resolved);
                builder.ReadTexture(hitDistance);
                builder.ReadTexture(history);
                builder.ReadWriteTexture(output);
            },
            [this, base, depth, gbuffer, resolved, hitDistance, history, output, width, height](RGContext& context) {
                SsrConstants constants = base;
                constants.depthIndex = context.GetTexture(depth).GetSrvIndex();
                constants.materialIndex = context.GetTexture(gbuffer.c).GetSrvIndex();
                constants.velocityIndex = context.GetTexture(gbuffer.velocity).GetSrvIndex();
                constants.inputIndex = context.GetTexture(resolved).GetSrvIndex();
                constants.hitDistanceIndex = context.GetTexture(hitDistance).GetSrvIndex();
                constants.historyIndex = context.GetTexture(history).GetSrvIndex();
                constants.outputUav = context.GetTexture(output).GetUavIndex();
                context.commands.SetPipeline(temporalPipeline_);
                context.commands.SetRootConstants(constants);
                context.commands.Dispatch(GroupCount(width), GroupCount(height));
            });

        return output;
    }

    void ScreenSpaceReflections::AddColorCopy(RenderGraph& graph, RGTexture sceneColor,
                                              const DirectX::XMFLOAT4X4& viewProjection)
    {
        if (!previousColor_.IsValid())
            return;

        const RGTexture destination = graph.ImportTexture(previousColor_, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        graph.AddPass(name_ + L" Color Copy",
            [&](RGBuilder& builder) {
                builder.CopySource(sceneColor);
                builder.CopyDestination(destination);
            },
            [sceneColor, destination](RGContext& context) {
                context.commands.CopyTexture(context.GetTexture(destination), context.GetTexture(sceneColor));
            });

        previousColorValid_ = true;
        colorViewProjection_ = viewProjection;
    }
}
