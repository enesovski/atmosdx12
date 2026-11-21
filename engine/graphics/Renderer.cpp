#include "graphics/Renderer.h"
#include "graphics/OverlayRenderer.h"
#include "graphics/RenderScene.h"
#include "graphics/RenderView.h"
#include "graphics/ShaderInterop.h"
#include "assets/ImageWriter.h"
#include "core/Log.h"
#include "core/StringUtils.h"
#include "platform/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <unordered_map>

using namespace DirectX;

namespace atmos
{
    namespace
    {
        uint32_t ScaleSize(uint32_t size, float percentage)
        {
            return std::max(1u, static_cast<uint32_t>(std::lround(size * std::clamp(percentage, 25.0f, 100.0f) / 100.0f)));
        }
    }

    Renderer::Renderer(HWND window, uint32_t width, uint32_t height, const GraphicsDeviceOptions& options,
                       const std::filesystem::path& shaderDirectory)
        : device_(options),
          swapChain_(device_, window, width, height),
          frameScheduler_(device_),
          uploadAllocator_(device_.GetNativeDevice(), GraphicsConfig::UploadBytesPerFrame,
                           GraphicsConfig::FramesInFlight),
          commandContext_(device_, uploadAllocator_),
          shaderCompiler_(shaderDirectory.empty() ? GetExecutableDirectory() / "shaders" : shaderDirectory),
          transientPool_(device_),
          gpuProfiler_(device_),
          sceneRenderer_(std::make_unique<SceneRenderer>(device_, shaderCompiler_))
    {
        device_.LogDebugMessages();
    }

    Renderer::~Renderer()
    {
        try
        {
            frameScheduler_.Flush();
        }
        catch (const std::exception& e)
        {
            log::Error("Failed to wait for the GPU during shutdown: {}", e.what());
        }
    }

    void Renderer::Resize(uint32_t width, uint32_t height)
    {
        if (width == 0 || height == 0 || (width == swapChain_.GetWidth() && height == swapChain_.GetHeight()))
            return;

        // Transient targets follow on their own: the graph requests the new size next frame.
        frameScheduler_.Flush();
        swapChain_.Resize(width, height);
    }

    void Renderer::WaitIdle()
    {
        frameScheduler_.Flush();
    }

    void Renderer::Render(const RenderScene& scene, const RenderView& view, IOverlayRenderer* overlay, Texture* target)
    {
        try
        {
            const uint32_t width = target ? target->GetWidth() : swapChain_.GetWidth();
            const uint32_t height = target ? target->GetHeight() : swapChain_.GetHeight();

            const uint32_t frameIndex = frameScheduler_.BeginFrame();
            uploadAllocator_.BeginFrame(frameIndex);
            commandContext_.Begin(frameScheduler_.GetCommandList());
            gpuProfiler_.BeginFrame(frameScheduler_.GetCommandList(), frameIndex);

            const uint32_t renderWidth = ScaleSize(width, scene.settings.screenPercentage);
            const uint32_t renderHeight = ScaleSize(height, scene.settings.screenPercentage);
            commandContext_.SetGlobalConstantBuffer(
                RootSlot::ViewConstants,
                sceneRenderer_->Prepare(frameIndex, scene, view, renderWidth, renderHeight, width, height));

            const std::optional<std::filesystem::path> screenshot = std::exchange(pendingScreenshot_, std::nullopt);
            Texture* copyDestination = std::exchange(pendingCopy_, nullptr);

            RenderGraph graph(transientPool_);
            const RGTexture backBuffer = graph.ImportTexture(swapChain_.GetCurrentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
            const RGTexture sceneTarget =
                target ? graph.ImportTexture(*target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) : RGTexture{};

            sceneRenderer_->AddPasses(graph, scene, target ? sceneTarget : backBuffer,
                                      MakeCaptureHook(copyDestination, screenshot.has_value(), width, height));
            AddOverlayPass(graph, backBuffer, sceneTarget, overlay);
            graph.Execute(commandContext_, &gpuProfiler_);
            UpdateFrameStats(graph, width, height);

            if (std::exchange(dumpNextFrame_, false))
                LogFrameDump(graph);

            commandContext_.End();
            gpuProfiler_.EndFrame(frameScheduler_.GetCommandList());
            frameScheduler_.Submit();
            swapChain_.Present();
            frameScheduler_.EndFrame();
            transientPool_.EndFrame();

            device_.LogDebugMessages();

            if (screenshot)
                SaveScreenshot(*screenshot, width, height);
        }
        catch (const DxException& e)
        {
            device_.LogDebugMessages();

            if (e.IsDeviceLost())
                device_.LogDeviceRemovedInfo();

            throw;
        }
    }

    bool Renderer::ReloadShaders()
    {
        frameScheduler_.Flush();

        try
        {
            auto reloaded = std::make_unique<SceneRenderer>(device_, shaderCompiler_);
            sceneRenderer_ = std::move(reloaded);
            log::Info("Shaders reloaded");
            return true;
        }
        catch (const std::exception& e)
        {
            log::Error("Shader reload failed; keeping the previous shaders. {}", e.what());
            return false;
        }
    }

    PostTonemapHook Renderer::MakeCaptureHook(Texture* copyDestination, bool screenshot, uint32_t width, uint32_t height)
    {
        if (!copyDestination && !screenshot)
            return {};

        return [this, copyDestination, screenshot, width, height](RenderGraph& graph, RGTexture output) {
            if (copyDestination && copyDestination->GetWidth() == width && copyDestination->GetHeight() == height)
            {
                const RGTexture destination =
                    graph.ImportTexture(*copyDestination, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

                graph.AddPass(L"Capture Copy",
                    [&](RGBuilder& builder) {
                        builder.CopySource(output);
                        builder.CopyDestination(destination);
                    },
                    [output, destination](RGContext& context) {
                        context.commands.CopyTexture(context.GetTexture(destination), context.GetTexture(output));
                    });
            }

            if (!screenshot)
                return;

            // Readback memory laid out as the copy requires (rows aligned to 256 bytes).
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width = width;
            desc.Height = height;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.Format = GraphicsConfig::BackBufferFormat;
            desc.SampleDesc.Count = 1;

            device_.GetNativeDevice()->GetCopyableFootprints(&desc, 0, 1, 0, &screenshotFootprint_, nullptr, nullptr,
                                                             &screenshotBytes_);

            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC bufferDesc{};
            bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            bufferDesc.Width = screenshotBytes_;
            bufferDesc.Height = 1;
            bufferDesc.DepthOrArraySize = 1;
            bufferDesc.MipLevels = 1;
            bufferDesc.SampleDesc.Count = 1;
            bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            ThrowIfFailed(device_.GetNativeDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                                             IID_PPV_ARGS(&screenshotReadback_)),
                          "Failed to create screenshot readback buffer");
            SetDebugName(screenshotReadback_.Get(), L"Screenshot Readback");

            graph.AddPass(L"Screenshot",
                [&](RGBuilder& builder) {
                    builder.CopySource(output);
                    builder.SetSideEffects();
                },
                [this, output](RGContext& context) {
                    context.commands.CopyTextureToReadback(screenshotReadback_.Get(), screenshotFootprint_,
                                                           context.GetTexture(output));
                });
        };
    }

    void Renderer::SaveScreenshot(const std::filesystem::path& path, uint32_t width, uint32_t height)
    {
        frameScheduler_.Flush();

        void* mapped = nullptr;
        const D3D12_RANGE range{ 0, static_cast<SIZE_T>(screenshotBytes_) };

        if (FAILED(screenshotReadback_->Map(0, &range, &mapped)))
        {
            log::Error("Screenshot readback failed");
            return;
        }

        // Rows are 256-byte aligned in the readback buffer; repack them tightly.
        const uint32_t rowBytes = width * 4;
        std::vector<uint8_t> pixels(static_cast<size_t>(rowBytes) * height);

        for (uint32_t row = 0; row < height; ++row)
        {
            std::memcpy(pixels.data() + static_cast<size_t>(row) * rowBytes,
                        static_cast<const uint8_t*>(mapped) + static_cast<size_t>(row) * screenshotFootprint_.Footprint.RowPitch,
                        rowBytes);
        }

        const D3D12_RANGE noWrite{ 0, 0 };
        screenshotReadback_->Unmap(0, &noWrite);
        screenshotReadback_.Reset();

        try
        {
            SavePng(path, width, height, rowBytes, pixels.data());
            log::Info("Saved screenshot {}", ToUtf8(path.wstring()));
        }
        catch (const std::exception& e)
        {
            log::Error("{}", e.what());
        }
    }

    void Renderer::UpdateFrameStats(const RenderGraph& graph, uint32_t width, uint32_t height)
    {
        std::unordered_map<std::wstring, float> passTimes;

        for (const GpuScopeTiming& scope : gpuProfiler_.GetLastScopes())
            passTimes[scope.name] = scope.milliseconds;

        frameStats_.passes = graph.GetPassInfos();

        for (RenderPassInfo& pass : frameStats_.passes)
        {
            const auto found = passTimes.find(pass.name);
            pass.gpuMilliseconds = pass.culled || found == passTimes.end() ? 0.0f : found->second;
        }

        frameStats_.resources = graph.GetResourceInfos();
        frameStats_.scene = sceneRenderer_->GetStats();
        frameStats_.pooledTextures = transientPool_.GetTextureCount();
        frameStats_.pooledBuffers = transientPool_.GetBufferCount();
        frameStats_.gpuMilliseconds = gpuProfiler_.GetLastFrameMilliseconds();
        frameStats_.renderWidth = width;
        frameStats_.renderHeight = height;
    }

    void Renderer::AddOverlayPass(RenderGraph& graph, RGTexture backBuffer, RGTexture sceneTarget,
                                  IOverlayRenderer* overlay) const
    {
        if (!overlay)
            return;

        graph.AddPass(L"Overlay",
            [&](RGBuilder& builder) {
                // An overlay that shows the scene texture covers the whole window, so it starts from clear.
                if (sceneTarget.IsValid())
                    builder.ReadTexture(sceneTarget);

                builder.WriteColor(backBuffer, sceneTarget.IsValid() ? LoadOp::Clear : LoadOp::Load);
            },
            [overlay](RGContext& context) {
                overlay->RecordOverlay(context.commands);
            });
    }

    void Renderer::LogFrameDump(const RenderGraph& graph) const
    {
        const SceneRenderStats& stats = frameStats_.scene;
        graph.LogSummary();
        log::Info("Scene: {} instances, {} draws ({} visible), {} materials", stats.scene.instances, stats.scene.draws,
                  stats.visibleDraws, stats.scene.materials);
        log::Info("Lights: {} ({} shadowed), {} shadow views with {} draws", stats.lights, stats.shadowedLights,
                  stats.shadowViews, stats.shadowDraws);
        log::Info("Pool: {} textures, {} buffers", frameStats_.pooledTextures, frameStats_.pooledBuffers);
    }
}
