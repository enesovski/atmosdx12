#include "graphics/lighting/ReflectionProbes.h"
#include "graphics/RenderScene.h"
#include "graphics/d3d12/CommandContext.h"
#include "graphics/d3d12/ShaderCompiler.h"
#include "core/Log.h"

#include <algorithm>
#include <bit>
#include <cfloat>
#include <format>
#include <vector>

using namespace DirectX;

namespace atmos
{
    namespace
    {
        constexpr uint32_t GroupSize = 8;
        constexpr DXGI_FORMAT CubeFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
        constexpr D3D12_RESOURCE_STATES ShaderReadState =
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        // Mirrors ProbeConstants in Passes/ReflectionProbe.hlsl.
        struct ProbeConstants
        {
            uint32_t sourceIndex;
            uint32_t outputUav;
            uint32_t outputSize;
            uint32_t sliceOffset;   // face (copy) or first slice of the probe's cube (prefilter)
            float roughness;
            uint32_t sourceSize;
            uint32_t sourceMipCount;
            uint32_t padding;
        };

        PipelineState CreatePipeline(const GraphicsDevice& device, const ShaderCompiler& compiler, const wchar_t* entry,
                                     const wchar_t* name)
        {
            return PipelineState::CreateCompute(device, {
                .debugName = name,
                .computeShader = compiler.Compile(L"Passes/ReflectionProbe.hlsl", entry, ShaderStage::Compute).Get(),
            });
        }

        uint32_t GroupCount(uint32_t size)
        {
            return (size + GroupSize - 1) / GroupSize;
        }

        uint64_t HashCombine(uint64_t seed, uint64_t value)
        {
            return seed ^ (value + 0x9E3779B97F4A7C15ull + (seed << 6) + (seed >> 2));
        }

        uint64_t HashPosition(uint64_t seed, const XMFLOAT3& position)
        {
            seed = HashCombine(seed, std::bit_cast<uint32_t>(position.x));
            seed = HashCombine(seed, std::bit_cast<uint32_t>(position.y));
            return HashCombine(seed, std::bit_cast<uint32_t>(position.z));
        }

        float DistanceSquared(const XMFLOAT3& a, const XMFLOAT3& b)
        {
            const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
            return x * x + y * y + z * z;
        }

        constexpr const wchar_t* FaceNames[6] = { L"+X", L"-X", L"+Y", L"-Y", L"+Z", L"-Z" };
    }

    ReflectionProbes::ReflectionProbes(GraphicsDevice& device, const ShaderCompiler& compiler)
        : device_(device),
          cubeArray_(device, {
              .width = Size,
              .height = Size,
              .mipLevels = MipCount,
              .arraySize = 6 * MaxProbes,
              .cube = true,
              .format = CubeFormat,
              .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
              .debugName = L"Reflection Probes",
          }),
          captureCube_(device, {
              .width = Size,
              .height = Size,
              .mipLevels = CaptureMipCount,
              .arraySize = 6,
              .cube = true,
              .format = CubeFormat,
              .usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess,
              .debugName = L"Reflection Probe Capture",
          }),
          probeBuffer_(device, MaxProbes, L"Reflection Probe Data"),
          copyFacePipeline_(CreatePipeline(device, compiler, L"CSCopyFace", L"Probe Face Copy")),
          downsamplePipeline_(CreatePipeline(device, compiler, L"CSDownsample", L"Probe Downsample")),
          prefilterPipeline_(CreatePipeline(device, compiler, L"CSPrefilter", L"Probe Prefilter"))
    {
    }

    RenderView ReflectionProbes::GetFaceView(const XMFLOAT3& position, uint32_t face)
    {
        // Forward and up per face, so the rendered image lands in the cube face as D3D lays it out.
        static const XMFLOAT3 forwards[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
        static const XMFLOAT3 ups[6] = { { 0, 1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 }, { 0, 1, 0 }, { 0, 1, 0 } };

        RenderView view;
        view.position = position;
        view.width = Size;
        view.height = Size;
        XMStoreFloat4x4(&view.viewMatrix,
                        XMMatrixLookToLH(XMLoadFloat3(&position), XMLoadFloat3(&forwards[face]), XMLoadFloat3(&ups[face])));

        // 90 degrees, square, reverse-Z with an infinite far plane (as Camera::GetProjectionMatrix).
        XMStoreFloat4x4(&view.projectionMatrix, XMMATRIX(1.0f, 0.0f, 0.0f, 0.0f,
                                                         0.0f, 1.0f, 0.0f, 0.0f,
                                                         0.0f, 0.0f, 0.0f, 1.0f,
                                                         0.0f, 0.0f, NearPlane, 0.0f));
        return view;
    }

    std::optional<XMFLOAT3> ReflectionProbes::Prepare(uint32_t frameIndex, const RenderScene& scene,
                                                      const XMFLOAT3& cameraPosition, uint64_t sceneKey)
    {
        captureSlot_.reset();
        probeCount_ = 0;
        pendingCount_ = 0;
        probeBufferIndex_ = probeBuffer_.GetSrvIndex(frameIndex);

        if (recaptureRequested_)
        {
            for (Slot& slot : slots_)
                slot.captured = false;

            recaptureRequested_ = false;
        }

        if (!scene.settings.reflectionProbes)
            return std::nullopt;

        if (scene.reflectionProbes.size() > MaxProbes && !overflowReported_)
        {
            log::Warning("{} reflection probes in the scene; only the first {} are used", scene.reflectionProbes.size(),
                         MaxProbes);
            overflowReported_ = true;
        }

        // Keep each probe in the slot it had, so its capture survives; free slots of removed probes.
        const size_t probeCount = std::min<size_t>(scene.reflectionProbes.size(), MaxProbes);
        std::array<uint32_t, MaxProbes> probeSlots{};

        for (Slot& slot : slots_)
            slot.used = false;

        for (size_t i = 0; i < probeCount; ++i)
        {
            const uint32_t entity = scene.reflectionProbes[i].entity;
            auto found = std::ranges::find_if(slots_, [&](const Slot& slot) { return !slot.used && slot.entity == entity; });

            if (found != slots_.end())
                found->used = true;

            probeSlots[i] = found != slots_.end() ? static_cast<uint32_t>(found - slots_.begin()) : UINT32_MAX;
        }

        for (size_t i = 0; i < probeCount; ++i)
        {
            if (probeSlots[i] != UINT32_MAX)
                continue;

            auto free = std::ranges::find_if(slots_, [](const Slot& slot) { return !slot.used; });
            *free = Slot{ .entity = scene.reflectionProbes[i].entity, .used = true };
            probeSlots[i] = static_cast<uint32_t>(free - slots_.begin());
        }

        for (Slot& slot : slots_)
        {
            if (!slot.used)
                slot = Slot{};
        }

        // The nearest dirty probe captures this frame, once streaming has settled.
        float nearest = FLT_MAX;
        std::optional<XMFLOAT3> capturePosition;

        for (size_t i = 0; i < probeCount; ++i)
        {
            const RenderReflectionProbe& probe = scene.reflectionProbes[i];
            const Slot& slot = slots_[probeSlots[i]];
            const uint64_t key = HashPosition(sceneKey, probe.position);

            if (slot.captured && slot.capturedKey == key)
                continue;

            ++pendingCount_;
            const float distance = DistanceSquared(probe.position, cameraPosition);

            if (!scene.assetsLoading && distance < nearest)
            {
                nearest = distance;
                captureSlot_ = probeSlots[i];
                capturePosition = probe.position;
            }
        }

        if (captureSlot_)
        {
            Slot& slot = slots_[*captureSlot_];
            slot.captured = true;
            slot.capturedKey = HashPosition(sceneKey, *capturePosition);
            --pendingCount_;
        }

        // Captured probes, smallest first, so nested probes win over the ones around them.
        std::vector<ReflectionProbeGpuData> probes;
        std::vector<float> volumes;

        for (size_t i = 0; i < probeCount; ++i)
        {
            const RenderReflectionProbe& probe = scene.reflectionProbes[i];

            if (!slots_[probeSlots[i]].captured)
                continue;

            const XMFLOAT3 extents{ std::max(probe.extents.x, 0.01f), std::max(probe.extents.y, 0.01f),
                                    std::max(probe.extents.z, 0.01f) };

            const XMFLOAT3& center = probe.boxCenter;
            probes.push_back({
                .position = probe.position,
                .intensity = probe.intensity,
                .boxMin = { center.x - extents.x, center.y - extents.y, center.z - extents.z },
                .blendDistance = std::max(probe.blendDistance, 0.01f),
                .boxMax = { center.x + extents.x, center.y + extents.y, center.z + extents.z },
                .cubeIndex = probeSlots[i],
            });
        }

        std::ranges::sort(probes, {}, [](const ReflectionProbeGpuData& probe) {
            return (probe.boxMax.x - probe.boxMin.x) * (probe.boxMax.y - probe.boxMin.y) * (probe.boxMax.z - probe.boxMin.z);
        });

        probeCount_ = probeBuffer_.Write(frameIndex, probes);
        return capturePosition;
    }

    ReflectionProbeResources ReflectionProbes::AddToGraph(RenderGraph& graph)
    {
        return {
            .cubeArray = graph.ImportTexture(cubeArray_, ShaderReadState),
            .probeBufferIndex = probeBufferIndex_,
            .probeCount = probeCount_,
        };
    }

    void ReflectionProbes::AddFaceCopy(RenderGraph& graph, RGTexture faceColor, uint32_t face)
    {
        if (face == 0)
            captureCubeHandle_ = graph.ImportTexture(captureCube_, ShaderReadState);

        const RGTexture capture = captureCubeHandle_;

        graph.AddPass(std::format(L"Probe Face Copy {}", FaceNames[face]),
            [&](RGBuilder& builder) {
                builder.ReadTexture(faceColor);
                builder.ReadWriteTexture(capture, 0);
            },
            [this, faceColor, capture, face](RGContext& context) {
                context.commands.SetPipeline(copyFacePipeline_);
                context.commands.SetRootConstants(ProbeConstants{
                    .sourceIndex = context.GetTexture(faceColor).GetSrvIndex(),
                    .outputUav = context.GetTexture(capture).GetUavIndex(0),
                    .outputSize = Size,
                    .sliceOffset = face,
                });
                context.commands.Dispatch(GroupCount(Size), GroupCount(Size));
            });
    }

    void ReflectionProbes::AddFiltering(RenderGraph& graph, RGTexture cubeArray)
    {
        if (!captureSlot_)
            return;

        const RGTexture capture = captureCubeHandle_;

        // Mip chain of the raw capture, for filtered importance sampling.
        for (uint32_t mip = 1; mip < CaptureMipCount; ++mip)
        {
            graph.AddPass(std::format(L"Probe Mip {}", mip),
                [&](RGBuilder& builder) { builder.ReadWriteTexture(capture); },
                [this, capture, mip](RGContext& context) {
                    const Texture& texture = context.GetTexture(capture);
                    const uint32_t size = Size >> mip;
                    context.commands.SetPipeline(downsamplePipeline_);
                    context.commands.SetRootConstants(ProbeConstants{
                        .sourceIndex = texture.GetUavIndex(mip - 1),
                        .outputUav = texture.GetUavIndex(mip),
                        .outputSize = size,
                    });
                    context.commands.Dispatch(GroupCount(size), GroupCount(size), 6);
                });
        }

        const uint32_t sliceOffset = *captureSlot_ * 6;

        for (uint32_t mip = 0; mip < MipCount; ++mip)
        {
            const float roughness = static_cast<float>(mip) / (MipCount - 1);

            graph.AddPass(std::format(L"Probe Prefilter Mip {}", mip),
                [&](RGBuilder& builder) {
                    builder.ReadTexture(capture);
                    builder.ReadWriteTexture(cubeArray, mip);
                },
                [this, capture, cubeArray, mip, roughness, sliceOffset](RGContext& context) {
                    const uint32_t size = Size >> mip;
                    context.commands.SetPipeline(prefilterPipeline_);
                    context.commands.SetRootConstants(ProbeConstants{
                        .sourceIndex = context.GetTexture(capture).GetSrvIndex(),
                        .outputUav = context.GetTexture(cubeArray).GetUavIndex(mip),
                        .outputSize = size,
                        .sliceOffset = sliceOffset,
                        .roughness = roughness,
                        .sourceSize = Size,
                        .sourceMipCount = CaptureMipCount,
                    });
                    context.commands.Dispatch(GroupCount(size), GroupCount(size), 6);
                });
        }
    }
}
