#pragma once

#include "RenderGraphCommon.h"
#include <vector>
#include <string>
#include <unordered_map>
#include <memory>
#include <functional>
#include <deque>
#include <type_traits>

namespace Chimera
{
class VulkanContext;

struct PhysicalResource
{
    std::string name;
    std::string historyName;
    ImageDescription desc;
    GraphImage image;
    ResourceState currentState;
    uint32_t firstPass = 0xFFFFFFFF;
    uint32_t lastPass = 0;
    uint32_t firstLayer = 0xFFFFFFFF;
    uint32_t lastLayer = 0;
    bool firstLayerHasRead = false;
    // INVALID_RESOURCE means this image has a private allocation. A valid
    // handle identifies the first image owning a shared alias allocation.
    RGResourceHandle aliasOwner = INVALID_RESOURCE;
};

struct HistoryResource
{
    GraphImage image;
    ResourceState state;
    bool valid = false;
};

class RenderGraph
{
public:
    struct PassBuilder
    {
        RenderGraph& graph;
        struct RenderGraphPass& pass;
        PassBuilder(RenderGraph& g, struct RenderGraphPass& p)
            : graph(g), pass(p)
        {
        }

        RGResourceHandle ReadRaytrace(const std::string& name);

        RGResourceHandle ReadRaytrace(const std::string& name,
                                      const std::string& bindingName);

        RGResourceHandle Read(const std::string& name);
        RGResourceHandle Read(const std::string& name,
                              const std::string& bindingName);

        RGResourceHandle ReadCompute(const std::string& name);
        RGResourceHandle ReadCompute(const std::string& name, const std::string& bindingName);

        RGResourceHandle ReadHistory(const std::string& name);
        RGResourceHandle ReadHistory(const std::string& name,
                                     const std::string& bindingName);

        RGResourceHandle ReadHistorySafe(const std::string& name,
                                         const std::string& fallbackName);
        RGResourceHandle ReadHistorySafe(const std::string& name,
                                         const std::string& fallbackName,
                                         const std::string& bindingName);

        ResourceHandleProxy Write(const std::string& name,
                                  VkFormat format = VK_FORMAT_UNDEFINED);
        ResourceHandleProxy WriteStorage(const std::string& name,
                                         VkFormat format = VK_FORMAT_UNDEFINED);

        ResourceHandleProxy WriteTransfer(
            const std::string& name, VkFormat format = VK_FORMAT_UNDEFINED);
    };

    RenderGraph(VulkanContext& context, uint32_t w, uint32_t h,
                bool enableAliasing = true);
    RenderGraph(uint32_t w, uint32_t h, bool enableAliasing = true);
    ~RenderGraph();

        /**
     * @brief Raw Lambda-based AddPass. Returns the PassBuilder for further
     * chaining.
     */
    template <typename PassData>
    PassBuilder AddPassRaw(
        const std::string& name,
        std::function<void(PassData&, PassBuilder&)> setup,
        std::function<void(const PassData&, RenderGraphRegistry&,
                           VkCommandBuffer)>
            execute)
    {
        auto& pass = m_PassStack.emplace_back();
        pass.name = name;
        pass.width = m_Width;
        pass.height = m_Height;
        auto data = std::make_shared<PassData>();
        PassBuilder builder(*this, pass);
        setup(*data, builder);
        pass.executeFunc = [=](RenderGraphRegistry& reg, VkCommandBuffer cmd)
        { execute(*data, reg, cmd); };
        return builder;
    }

        /**
     * @brief Class-based AddPass. Returns the PassBuilder if a single pass was
     * added.
     */
    template <typename T, typename... Args>
    auto AddPass(Args&&... args)
    {
        if constexpr (HasPassData<T>::value)
        {
            auto passInstance =
                std::make_shared<T>(std::forward<Args>(args)...);
            using Data = typename T::PassData;

            if constexpr (HasExecuteGraphics<T, Data>::value)
            {
                return this->AddGraphicsPass<Data>(
                    T::Name, [passInstance](Data& data, PassBuilder& builder)
                    { passInstance->Setup(data, builder); },
                    [passInstance](const Data& data,
                                   class GraphicsExecutionContext& ctx)
                    { passInstance->Execute(data, ctx); });
            }
            else if constexpr (HasExecuteCompute<T, Data>::value)
            {
                return this->AddComputePass<Data>(
                    T::Name, [passInstance](Data& data, PassBuilder& builder)
                    { passInstance->Setup(data, builder); },
                    [passInstance](const Data& data,
                                   class ComputeExecutionContext& ctx)
                    { passInstance->Execute(data, ctx); });
            }
            else if constexpr (HasExecuteRaytracing<T, Data>::value)
            {
                return this->AddRaytracingPass<Data>(
                    T::Name, [passInstance](Data& data, PassBuilder& builder)
                    { passInstance->Setup(data, builder); },
                    [passInstance](const Data& data,
                                   class RaytracingExecutionContext& ctx)
                    { passInstance->Execute(data, ctx); });
            }
            else
            {
                    // Fallback to generic RenderPass
                return this->AddPassRaw<Data>(
                    T::Name, [passInstance](Data& data, PassBuilder& builder)
                    { passInstance->Setup(data, builder); },
                    [passInstance](const Data& data, RenderGraphRegistry& reg,
                                   VkCommandBuffer cmd)
                    { passInstance->Execute(data, reg, cmd); });
            }
        }
        else
        {
            T::Add(*this, std::forward<Args>(args)...);
            // Return a dummy/empty builder for compound passes (or we could
            // return the last one) For now, return a builder tied to a "dummy"
            // pass if needed, but void is safer for logic.
            return PassBuilder(*this, m_PassStack.back());
        }
    }

    template <typename PassData>
    PassBuilder AddGraphicsPass(
        const std::string& name,
        std::function<void(PassData&, PassBuilder&)> setup,
        std::function<void(const PassData&, class GraphicsExecutionContext&)>
            execute)
    {
        auto& pass = m_PassStack.emplace_back();
        pass.name = name;
        pass.width = m_Width;
        pass.height = m_Height;
        auto data = std::make_shared<PassData>();
        PassBuilder builder(*this, pass);
        setup(*data, builder);

        pass.executeFunc = [=](RenderGraphRegistry& reg, VkCommandBuffer cmd)
        {
            GraphicsExecutionContext ctx(reg.graph, reg.pass, cmd);
            execute(*data, ctx);
        };
        return builder;
    }

    template <typename PassData>
    PassBuilder AddComputePass(
        const std::string& name,
        std::function<void(PassData&, PassBuilder&)> setup,
        std::function<void(const PassData&, class ComputeExecutionContext&)>
            execute)
    {
        auto& pass = m_PassStack.emplace_back();
        pass.name = name;
        pass.isCompute = true;
        pass.width = m_Width;
        pass.height = m_Height;
        auto data = std::make_shared<PassData>();
        PassBuilder builder(*this, pass);
        setup(*data, builder);

        pass.executeFunc = [=](RenderGraphRegistry& reg, VkCommandBuffer cmd)
        {
            ComputeExecutionContext ctx(reg.graph, reg.pass, cmd);
            execute(*data, ctx);
        };
        return builder;
    }

    template <typename PassData>
    PassBuilder AddRaytracingPass(
        const std::string& name,
        std::function<void(PassData&, PassBuilder&)> setup,
        std::function<void(const PassData&, class RaytracingExecutionContext&)>
            execute)
    {
        auto& pass = m_PassStack.emplace_back();
        pass.name = name;
        pass.isRaytracing = true;
        pass.width = m_Width;
        pass.height = m_Height;
        auto data = std::make_shared<PassData>();
        PassBuilder builder(*this, pass);
        setup(*data, builder);

        pass.executeFunc = [=](RenderGraphRegistry& reg, VkCommandBuffer cmd)
        {
            RaytracingExecutionContext ctx(reg.graph, reg.pass, cmd);
            execute(*data, ctx);
        };
        return builder;
    }

    void Reset();
    void Compile();
    VkSemaphore Execute(VkCommandBuffer cmd);
    void DestroyResources(bool all = false);

    void SetExternalResource(const std::string& name, VkImage image,
                             VkImageView view, const ResourceState& initialState,
                             const ImageDescription& desc);

    RGResourceHandle GetResourceHandle(const std::string& name);
    uint32_t GetWidth() const
    {
        return m_Width;
    }
    uint32_t GetHeight() const
    {
        return m_Height;
    }

    bool ContainsImage(const std::string& name);
    bool HasHistory(const std::string& name) const;
    void InvalidateHistory();
    const GraphImage& GetImage(const std::string& name) const;

    std::vector<std::string> GetDebuggableResources() const;
    RenderGraphDebugSnapshot GetDebugSnapshot() const;
    std::string ExportDebugSnapshotToJson() const;
    std::string GetPassTopologyString() const;
    const std::vector<PassTiming>& GetLatestTimings() const
    {
        return m_LatestTimings;
    }

    std::string ExportToMermaid() const;

    static std::vector<std::vector<uint32_t>> BuildExecutionLayers(
        const std::vector<std::vector<uint32_t>>& dependencies);

    void BuildDependencyGraph();
    const std::vector<std::vector<uint32_t>>& GetParallelLayers() const
    {
        return m_ParallelLayers;
    }

    const std::vector<std::vector<uint32_t>>& GetPassDependencies() const
    {
        return m_PassDependencies;
    }

    RGResourceHandle GetAliasOwner(RGResourceHandle handle) const
    {
        return handle < m_Resources.size() ? m_Resources[handle].aliasOwner
                                           : INVALID_RESOURCE;
    }

    uint64_t GetTimingSampleId() const
    {
        return m_TimingSampleId;
    }

    float GetLatestGraphGPUTimeMS() const
    {
        return m_LatestGraphGPUTimeMS;
    }

private:
    void InitQueryPool();
    void FetchQueryResults();

    // Parallel execution layers: each inner vector contains indices of passes
    // that can run concurrently
    std::vector<std::vector<uint32_t>> m_ParallelLayers;

    // m_PassDependencies[i] contains the pass indices
    // that pass i must wait for.
    std::vector<std::vector<uint32_t>> m_PassDependencies;

    template <typename T, typename = void>
    struct HasPassData : std::false_type
    {
    };
    template <typename T>
    struct HasPassData<T, std::void_t<typename T::PassData>> : std::true_type
    {
    };

    template <typename T, typename Data, typename = void>
    struct HasExecuteGraphics : std::false_type
    {
    };
    template <typename T, typename Data>
    struct HasExecuteGraphics<
        T, Data,
        std::void_t<decltype(std::declval<T>().Execute(
            std::declval<const Data&>(),
            std::declval<class GraphicsExecutionContext&>()))>> : std::true_type
    {
    };

    template <typename T, typename Data, typename = void>
    struct HasExecuteCompute : std::false_type
    {
    };
    template <typename T, typename Data>
    struct HasExecuteCompute<
        T, Data,
        std::void_t<decltype(std::declval<T>().Execute(
            std::declval<const Data&>(),
            std::declval<class ComputeExecutionContext&>()))>> : std::true_type
    {
    };

    template <typename T, typename Data, typename = void>
    struct HasExecuteRaytracing : std::false_type
    {
    };
    template <typename T, typename Data>
    struct HasExecuteRaytracing<
        T, Data,
        std::void_t<decltype(std::declval<T>().Execute(
            std::declval<const Data&>(),
            std::declval<class RaytracingExecutionContext&>()))>>
        : std::true_type
    {
    };

    void BuildBarriers(VkCommandBuffer cmd, struct RenderGraphPass& pass,
                       uint32_t passIdx);
    void BeginPassDebugLabel(VkCommandBuffer cmd,
                             const struct RenderGraphPass& pass);
    void EndPassDebugLabel(VkCommandBuffer cmd);
    void WriteTimestamp(VkCommandBuffer cmd, uint32_t queryIdx,
                        VkPipelineStageFlags2 stage);
    bool BeginDynamicRendering(VkCommandBuffer cmd,
                               const struct RenderGraphPass& pass);
    void UpdatePersistentResources(VkCommandBuffer cmd);
    void UpdateResourceLayerLifetimes();
    void PlanImageAliases();
    void ValidateImageAliases();

private:
    struct AliasAccessState
    {
        RGResourceHandle activeResource = INVALID_RESOURCE;
        VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2 access = VK_ACCESS_2_NONE;
        bool valid = false;
    };

    VulkanContext* m_Context = nullptr;
    uint32_t m_Width, m_Height;
    bool m_EnableAliasing = true;
    std::vector<struct RenderGraphPass> m_PassStack;
    std::vector<PhysicalResource> m_Resources;
    std::unordered_map<std::string, RGResourceHandle> m_ResourceMap;
    std::unordered_map<std::string, HistoryResource> m_HistoryResources;
    std::unordered_map<VkImage, ResourceState> m_PhysicalImageStates;
    bool m_AliasingInitialized = false;
    std::vector<bool> m_AliasFirstUsePending;
    std::unordered_map<RGResourceHandle, AliasAccessState>
        m_AliasAccessStates;

    VkCommandPool m_ComputeCommandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_ComputeCommandBuffer = VK_NULL_HANDLE;
    VkSemaphore m_ComputeFinishedSemaphore = VK_NULL_HANDLE;
    VkSemaphore m_GraphicsWaitSemaphore = VK_NULL_HANDLE;

    VkQueryPool m_TimestampQueryPool = VK_NULL_HANDLE;
    std::vector<PassTiming> m_LatestTimings;
    std::vector<RenderGraphBarrierDebugInfo> m_LastBarrierRecords;
    std::vector<std::string> m_LastPassNames;
    uint64_t m_TimingSampleId = 0;
    float m_LatestGraphGPUTimeMS = 0.0f;
    uint32_t m_PreviousPassCount = 0;
    bool m_StatsReady = false;

    std::vector<PooledImage> m_ImagePool;

    friend class GraphicsExecutionContext;
    friend class ComputeExecutionContext;
    friend class RaytracingExecutionContext;
    friend struct RenderGraphRegistry;
    friend class ResourceHandleProxy;
};
} // namespace Chimera
