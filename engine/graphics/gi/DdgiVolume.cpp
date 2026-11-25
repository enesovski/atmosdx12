#include "graphics/gi/DdgiVolume.h"
#include "graphics/GpuScene.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/GraphicsConfig.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "graphics/raytracing/RayTracingScene.h"
#include "scene/RenderSettings.h"
#include "core/Log.h"

#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace atmos
{
    namespace
    {
        constexpr float NormalBias = 0.1f;          // lookup offsets, in units of the smallest spacing
        constexpr float ViewBias = 0.2f;
        constexpr uint32_t ConvergedFrames = 120;   // after this, reflection probes recapture once
        constexpr DXGI_FORMAT RayDataFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;

        // Mirrors DdgiConstants in Passes/DDGI.hlsl.
        struct DdgiConstants
        {
            RayTracingSceneIndices scene;
            uint32_t rayDataIndex;
            uint32_t irradianceUav;
            uint32_t distanceUav;
            uint32_t probeDataUav;
            XMFLOAT4 rotation;
            uint32_t raysPerProbe;
            float hysteresis;
            uint32_t flags;
            float probeRadius;
        };

        static_assert(sizeof(DdgiConstants) == 64);

        // Mirrors the DdgiFlag values in Passes/DDGI.hlsl.
        namespace DdgiFlags
        {
            constexpr uint32_t Reset = 1u << 0;
            constexpr uint32_t Relocation = 1u << 1;
            constexpr uint32_t OddFrame = 1u << 2;
        }

        PipelineState CreateCompute(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                    const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/DDGI.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }

        // A uniformly random rotation (Shoemake 1992).
        XMFLOAT4 RandomRotation(std::mt19937& random)
        {
            std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
            const float u1 = uniform(random);
            const float u2 = uniform(random) * XM_2PI;
            const float u3 = uniform(random) * XM_2PI;
            const float a = std::sqrt(1.0f - u1);
            const float b = std::sqrt(u1);
            return { a * std::sin(u2), a * std::cos(u2), b * std::sin(u3), b * std::cos(u3) };
        }
    }

    DdgiVolume::DdgiVolume(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          tracePipeline_(CreateCompute(device, compiler, L"CSTrace", L"DDGI Trace")),
          blendIrradiancePipeline_(CreateCompute(device, compiler, L"CSBlendIrradiance", L"DDGI Blend Irradiance")),
          blendDistancePipeline_(CreateCompute(device, compiler, L"CSBlendDistance", L"DDGI Blend Distance")),
          updateProbesPipeline_(CreateCompute(device, compiler, L"CSUpdateProbes", L"DDGI Update Probes")),
          probeViewPipeline_(PipelineState::CreateGraphics(device, {
              .debugName = L"DDGI Probe View",
              .vertexShader = compiler.Compile(L"Passes/DDGI.hlsl", L"VSProbes", ShaderStage::Vertex).Get(),
              .pixelShader = compiler.Compile(L"Passes/DDGI.hlsl", L"PSProbes", ShaderStage::Pixel).Get(),
              .renderTargetFormats = { GraphicsConfig::HdrColorFormat },
              .depthFormat = GraphicsConfig::DepthFormat,
              .depthMode = DepthMode::ReadOnly,
          }))
    {
    }

    bool DdgiVolume::Prepare(const GpuScene& gpuScene, const RenderSettings& settings)
    {
        const BoundingBox& bounds = gpuScene.GetSceneBounds();

        if (bounds.Extents.x <= 0.0f && bounds.Extents.y <= 0.0f && bounds.Extents.z <= 0.0f)
            return false;

        // Probes on a grid that spans the bounds exactly; the spacing grows if the probe budget runs out.
        const XMFLOAT3 size{ 2.0f * bounds.Extents.x, 2.0f * bounds.Extents.y, 2.0f * bounds.Extents.z };
        float target = std::clamp(settings.giProbeSpacing, 0.25f, 10.0f);
        XMUINT3 counts;

        for (;;)
        {
            auto count = [&](float extent) { return std::clamp(static_cast<uint32_t>(std::ceil(extent / target)) + 1, 2u, 256u); };
            counts = { count(size.x), count(size.y), count(size.z) };

            if (counts.x * counts.y * counts.z <= MaxProbes)
                break;

            target *= 1.1f;
        }

        auto axisSpacing = [&](float extent, uint32_t count) { return extent > 0.0f ? extent / (count - 1) : target; };
        const XMFLOAT3 spacing{ axisSpacing(size.x, counts.x), axisSpacing(size.y, counts.y), axisSpacing(size.z, counts.z) };
        const XMFLOAT3 origin{ bounds.Center.x - bounds.Extents.x, bounds.Center.y - bounds.Extents.y,
                               bounds.Center.z - bounds.Extents.z };

        auto differs = [](const XMFLOAT3& a, const XMFLOAT3& b) {
            return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) > 1e-3f;
        };

        if (counts.x != counts_.x || counts.y != counts_.y || counts.z != counts_.z || differs(origin, origin_) ||
            differs(spacing, spacing_) || !irradiance_.IsValid())
        {
            counts_ = counts;
            origin_ = origin;
            spacing_ = spacing;
            Recreate();
        }

        // 64-256 in steps of 32: MaxRaysPerProbe and 2 x FixedRayCount in DDGI.hlsl.
        raysPerProbe_ = std::clamp(settings.giRaysPerProbe, 64u, 256u) / 32 * 32;
        hysteresis_ = std::clamp(settings.giHysteresis, 0.0f, 0.995f);
        relocation_ = settings.giProbeRelocation;
        rotation_ = RandomRotation(random_);

        if (++framesSinceReset_ == ConvergedFrames)
            ++revision_;

        return true;
    }

    void DdgiVolume::WriteConstants(LightingConstants& constants) const
    {
        constants.ddgiOrigin = origin_;
        constants.ddgiEnabled = 1;
        constants.ddgiSpacing = spacing_;
        constants.ddgiCounts[0] = counts_.x;
        constants.ddgiCounts[1] = counts_.y;
        constants.ddgiCounts[2] = counts_.z;
        constants.ddgiNormalBias = NormalBias;
        constants.ddgiViewBias = ViewBias;
        constants.ddgiMaxDistance = 1.5f * std::max(spacing_.x, std::max(spacing_.y, spacing_.z));
    }

    void DdgiVolume::Recreate()
    {
        constexpr TextureUsage usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;

        irradiance_ = Texture(device_, {
            .width = counts_.x * (IrradianceTexels + 2),
            .height = counts_.y * (IrradianceTexels + 2),
            .arraySize = counts_.z,
            .format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .usage = usage,
            .debugName = L"DDGI Irradiance",
        });

        distance_ = Texture(device_, {
            .width = counts_.x * (DistanceTexels + 2),
            .height = counts_.y * (DistanceTexels + 2),
            .arraySize = counts_.z,
            .format = DXGI_FORMAT_R16G16_FLOAT,
            .usage = usage,
            .debugName = L"DDGI Distance",
        });

        probeData_ = Buffer(device_, {
            .size = static_cast<uint64_t>(GetProbeCount()) * sizeof(XMFLOAT4),
            .stride = sizeof(XMFLOAT4),
            .usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess,
            .debugName = L"DDGI Probe Data",
        });

        reset_ = true;
        framesSinceReset_ = 0;
        ++revision_;
        log::Info("DDGI: {} x {} x {} probes ({:.2f} x {:.2f} x {:.2f} m apart)", counts_.x, counts_.y, counts_.z,
                  spacing_.x, spacing_.y, spacing_.z);
    }

    DdgiResources DdgiVolume::AddToGraph(RenderGraph& graph, const RayTracingScene& scene, const GpuScene& gpuScene,
                                         RGBuffer tlas, const LightingConstants& constants, const LightingResources& lighting)
    {
        constexpr D3D12_RESOURCE_STATES finalState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        const DdgiResources volume{
            .irradiance = graph.ImportTexture(irradiance_, finalState),
            .distance = graph.ImportTexture(distance_, finalState),
            .probeData = graph.ImportBuffer(probeData_),
        };

        const uint32_t probeCount = GetProbeCount();
        const RGTexture rayData = graph.CreateTexture(
            { .width = raysPerProbe_, .height = probeCount, .format = RayDataFormat, .debugName = L"DDGI Rays" });

        const DdgiConstants base{
            .rotation = rotation_,
            .raysPerProbe = raysPerProbe_,
            .hysteresis = hysteresis_,
            .flags = (reset_ ? DdgiFlags::Reset : 0u) | (relocation_ ? DdgiFlags::Relocation : 0u) |
                     ((framesSinceReset_ & 1) ? DdgiFlags::OddFrame : 0u),
        };

        reset_ = false;

        // The trace lights hits with the previous frame's probes.
        LightingResources traceLighting = lighting;
        traceLighting.ddgi = volume;

        graph.AddPass(L"DDGI Trace",
            [&](RGBuilder& builder) {
                builder.ReadAccelerationStructure(tlas);
                DeclareLightingReads(builder, traceLighting);
                builder.ReadWriteTexture(rayData);
            },
            [this, base, &scene, &gpuScene, tlas, constants, traceLighting, rayData, probeCount](RGContext& context) {
                DdgiConstants rootConstants = base;
                rootConstants.scene = scene.GetIndices(context, tlas, gpuScene);
                rootConstants.rayDataIndex = context.GetTexture(rayData).GetUavIndex();

                context.commands.SetPipeline(tracePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants,
                                                   ResolveLightingConstants(context, traceLighting, constants));
                context.commands.SetRootConstants(rootConstants);
                context.commands.Dispatch((raysPerProbe_ + 31) / 32, probeCount);
            });

        // The blends read the probe states and write one atlas each; the volume's parameters come from
        // `constants`, the probe data's index is set here.
        auto blendConstants = [constants](const RGContext& context, RGBuffer probeData) {
            LightingConstants blend = constants;
            blend.ddgiProbeDataIndex = context.GetBuffer(probeData).GetSrvIndex();
            return blend;
        };

        graph.AddPass(L"DDGI Blend Irradiance",
            [&](RGBuilder& builder) {
                builder.ReadTexture(rayData);
                builder.ReadBuffer(volume.probeData);
                builder.ReadWriteTexture(volume.irradiance);
            },
            [this, base, rayData, volume, blendConstants, probeCount](RGContext& context) {
                DdgiConstants rootConstants = base;
                rootConstants.rayDataIndex = context.GetTexture(rayData).GetSrvIndex();
                rootConstants.irradianceUav = context.GetTexture(volume.irradiance).GetUavIndex();

                context.commands.SetPipeline(blendIrradiancePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, blendConstants(context, volume.probeData));
                context.commands.SetRootConstants(rootConstants);
                context.commands.Dispatch(probeCount);
            });

        graph.AddPass(L"DDGI Blend Distance",
            [&](RGBuilder& builder) {
                builder.ReadTexture(rayData);
                builder.ReadBuffer(volume.probeData);
                builder.ReadWriteTexture(volume.distance);
            },
            [this, base, rayData, volume, blendConstants, probeCount](RGContext& context) {
                DdgiConstants rootConstants = base;
                rootConstants.rayDataIndex = context.GetTexture(rayData).GetSrvIndex();
                rootConstants.distanceUav = context.GetTexture(volume.distance).GetUavIndex();

                context.commands.SetPipeline(blendDistancePipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, blendConstants(context, volume.probeData));
                context.commands.SetRootConstants(rootConstants);
                context.commands.Dispatch(probeCount);
            });

        graph.AddPass(L"DDGI Update Probes",
            [&](RGBuilder& builder) {
                builder.ReadTexture(rayData);
                builder.ReadWriteBuffer(volume.probeData);
            },
            [this, base, rayData, volume, constants, probeCount](RGContext& context) {
                DdgiConstants rootConstants = base;
                rootConstants.rayDataIndex = context.GetTexture(rayData).GetSrvIndex();
                rootConstants.probeDataUav = context.GetBuffer(volume.probeData).GetUavIndex();

                context.commands.SetPipeline(updateProbesPipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants, constants);
                context.commands.SetRootConstants(rootConstants);
                context.commands.Dispatch((probeCount + 63) / 64);
            });

        return volume;
    }

    void DdgiVolume::AddProbeView(RenderGraph& graph, const LightingConstants& constants, const LightingResources& lighting,
                                  RGTexture depth, RGTexture sceneColor) const
    {
        const float radius = 0.12f * std::min(spacing_.x, std::min(spacing_.y, spacing_.z));
        const uint32_t probeCount = GetProbeCount();

        graph.AddPass(L"DDGI Probe View",
            [&](RGBuilder& builder) {
                DeclareLightingReads(builder, lighting);
                builder.ReadDepth(depth);
                builder.WriteColor(sceneColor, LoadOp::Load);
            },
            [this, constants, lighting, radius, probeCount](RGContext& context) {
                context.commands.SetPipeline(probeViewPipeline_);
                context.commands.SetConstantBuffer(RootSlot::PassConstants,
                                                   ResolveLightingConstants(context, lighting, constants));
                context.commands.SetRootConstants(DdgiConstants{ .probeRadius = radius });
                context.commands.Draw(6, probeCount);
            });
    }
}
