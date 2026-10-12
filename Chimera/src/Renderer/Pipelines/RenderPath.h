#pragma once

#include "pch.h"
#include "Renderer/ChimeraCommon.h"
#include <memory>
#include <vector>
#include <functional>

#include "Renderer/Resources/ResourceManager.h"
#include "Scene/Scene.h"
#include "Renderer/Graph/RenderGraph.h"
#include "Renderer/Benchmark/BenchmarkRecorder.h"

namespace Chimera
{
class RenderPath
{
public:
    RenderPath(std::shared_ptr<VulkanContext> context);
    virtual ~RenderPath();

    virtual void Init();

    virtual VkSemaphore Render(const RenderFrameInfo& frameInfo) final;

    void SetViewportSize(uint32_t width, uint32_t height)
    {
        m_Width = width;
        m_Height = height;
        m_NeedsResize = true;
    }
    virtual RenderPathType GetType() const = 0;

    virtual void OnImGui() {}
    virtual void OnSceneUpdated()
    {
        RequestGraphRebuild();
    }

    Scene* GetScene() const
    {
        return ResourceManager::Get().GetActiveScene();
    }
    std::shared_ptr<Scene> GetSceneShared() const
    {
        return ResourceManager::Get().GetActiveSceneShared();
    }

    RenderGraph& GetRenderGraph() const
    {
        return *m_RenderGraph;
    }

    bool HasRenderGraph() const
    {
        return m_RenderGraph != nullptr;
    }

    bool IsReadyForCapture() const
    {
        return MatchesSwapchainExtent() && !m_NeedsRebuild && !m_NeedsResize;
    }

    void InvalidateHistory()
    {
        if (m_RenderGraph)
        {
            m_RenderGraph->InvalidateHistory();
        }
    }

    void RequestGraphRebuild()
    {
        m_NeedsRebuild = true;
    }

    void SetImageAliasingEnabled(bool enabled)
    {
        if (m_EnableImageAliasing == enabled) return;
        m_EnableImageAliasing = enabled;
        RequestGraphRebuild();
    }

    bool IsImageAliasingEnabled() const
    {
        return m_EnableImageAliasing;
    }

    bool HasUsableHistory(const std::string& name) const
    {
        return MatchesSwapchainExtent() && !m_NeedsRebuild && !m_NeedsResize &&
               m_RenderGraph->HasHistory(name);
    }

    void StartBenchmark(uint32_t warmupFrames, uint32_t captureFrames);

    void ResetBenchmark();

    const BenchmarkRecorder& GetBenchmarkRecorder() const
    {
        return m_BenchmarkRecorder;
    }

protected:
        // Pure virtual hook for specific render path logic
    virtual void BuildGraph(RenderGraph& graph,
                            std::shared_ptr<Scene> scene) = 0;

    std::shared_ptr<VulkanContext> m_Context;

    mutable std::unique_ptr<RenderGraph> m_RenderGraph;
    uint32_t m_Width = 0;
    uint32_t m_Height = 0;
    bool m_NeedsRebuild = true;
    bool m_NeedsResize = false;
    bool m_EnableImageAliasing = true;

private:
    bool MatchesSwapchainExtent() const;

    BenchmarkRecorder m_BenchmarkRecorder;
    uint64_t m_LastConsumedTimingSampleId = 0;
};

} // namespace Chimera
