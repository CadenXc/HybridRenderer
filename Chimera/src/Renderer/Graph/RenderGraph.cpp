#include "pch.h"
#include "RenderGraph.h"
#include "Renderer/Backend/VulkanContext.h"
#include "GraphicsExecutionContext.h"
#include "ComputeExecutionContext.h"
#include "RaytracingExecutionContext.h"
#include "Renderer/Resources/ResourceManager.h"
#include "Core/Log.h"
#include "Utils/VulkanBarrier.h"
#include "Renderer/Graph/ResourceNames.h"
#include <sstream>
#include <algorithm>
#include <unordered_set>
#include <set>

namespace Chimera
{
// --- Internal Helpers for Robust State Mapping ---

static VkImageUsageFlags GetRequiredImageUsage(ResourceUsage usage)
{
    switch (usage)
    {
        case ResourceUsage::GraphicsSampled:
        case ResourceUsage::ComputeSampled:
        case ResourceUsage::RaytraceSampled:
            return VK_IMAGE_USAGE_SAMPLED_BIT;
        case ResourceUsage::StorageRead:
        case ResourceUsage::StorageWrite:
        case ResourceUsage::StorageReadWrite:
            return VK_IMAGE_USAGE_STORAGE_BIT;
        case ResourceUsage::ColorAttachment:
            return VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        case ResourceUsage::DepthStencilRead:
        case ResourceUsage::DepthStencilWrite:
            return VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        case ResourceUsage::TransferSrc:
            return VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        case ResourceUsage::TransferDst:
            return VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        case ResourceUsage::None:
        default:
            return 0;
    }
}

static bool IsDescriptorUsage(ResourceUsage usage)
{
    switch (usage)
    {
        case ResourceUsage::GraphicsSampled:
        case ResourceUsage::ComputeSampled:
        case ResourceUsage::RaytraceSampled:
        case ResourceUsage::StorageRead:
        case ResourceUsage::StorageWrite:
        case ResourceUsage::StorageReadWrite:
            return true;

        default:
            return false;
    }
}

static const char* PassKindName(RenderGraphPassKind kind)
{
    switch (kind)
    {
        case RenderGraphPassKind::Compute: return "compute";
        case RenderGraphPassKind::RayTracing: return "ray-tracing";
        case RenderGraphPassKind::Graphics:
        default: return "graphics";
    }
}

static const char* ResourceUsageName(ResourceUsage usage)
{
    switch (usage)
    {
        case ResourceUsage::GraphicsSampled: return "graphics-sampled";
        case ResourceUsage::ComputeSampled: return "compute-sampled";
        case ResourceUsage::RaytraceSampled: return "raytrace-sampled";
        case ResourceUsage::StorageRead: return "storage-read";
        case ResourceUsage::StorageWrite: return "storage-write";
        case ResourceUsage::StorageReadWrite: return "storage-read-write";
        case ResourceUsage::ColorAttachment: return "color-attachment";
        case ResourceUsage::DepthStencilRead: return "depth-stencil-read";
        case ResourceUsage::DepthStencilWrite: return "depth-stencil-write";
        case ResourceUsage::TransferSrc: return "transfer-source";
        case ResourceUsage::TransferDst: return "transfer-destination";
        case ResourceUsage::None:
        default: return "none";
    }
}

static std::string EscapeJsonString(const std::string& value)
{
    std::ostringstream escaped;
    for (const unsigned char character : value)
    {
        switch (character)
        {
            case '"': escaped << "\\\""; break;
            case '\\': escaped << "\\\\"; break;
            case '\b': escaped << "\\b"; break;
            case '\f': escaped << "\\f"; break;
            case '\n': escaped << "\\n"; break;
            case '\r': escaped << "\\r"; break;
            case '\t': escaped << "\\t"; break;
            default:
                if (character < 0x20)
                {
                    constexpr char digits[] = "0123456789abcdef";
                    escaped << "\\u00" << digits[(character >> 4) & 0x0f]
                            << digits[character & 0x0f];
                }
                else
                    escaped << character;
                break;
        }
    }
    return escaped.str();
}

static ResourceState GetStateFromUsage(ResourceUsage usage, bool isDepth)
{
    ResourceState state{};
    switch (usage)
    {
        case ResourceUsage::GraphicsSampled:
            state.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            state.access = VK_ACCESS_2_SHADER_READ_BIT;
            state.stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            break;
        case ResourceUsage::ComputeSampled:
        case ResourceUsage::RaytraceSampled:
            state.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            state.access = VK_ACCESS_2_SHADER_READ_BIT;
            state.stage = (usage == ResourceUsage::ComputeSampled)
                              ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
                              : VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
            break;
        case ResourceUsage::StorageWrite:
        case ResourceUsage::StorageReadWrite:
            state.layout = VK_IMAGE_LAYOUT_GENERAL;
            state.access =
                VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
            state.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
            break;
        case ResourceUsage::StorageRead:
            state.layout = VK_IMAGE_LAYOUT_GENERAL;
            state.access = VK_ACCESS_2_SHADER_READ_BIT;
            state.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                          VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
            break;
        case ResourceUsage::ColorAttachment:
            state.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            state.access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            state.stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            break;
        case ResourceUsage::DepthStencilWrite:
            state.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            state.access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            state.stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            break;
        case ResourceUsage::DepthStencilRead:
            state.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            state.access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            state.stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            break;
        case ResourceUsage::TransferSrc:
            state.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            state.access = VK_ACCESS_2_TRANSFER_READ_BIT;
            state.stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            break;
        case ResourceUsage::TransferDst:
            state.layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            state.access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            state.stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            break;
        default:
            state.layout = VK_IMAGE_LAYOUT_UNDEFINED;
            state.access = VK_ACCESS_2_NONE;
            state.stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
            break;
    }
    return state;
}

bool SupportsImageUsage(VkImageUsageFlags actualUsage, ResourceUsage requestUsage)
{
    if (requestUsage == ResourceUsage::None)
    {
        return true;
    }
    VkImageUsageFlags requiredUsage = GetRequiredImageUsage(requestUsage);
    return (actualUsage & requiredUsage) == requiredUsage;
}


static bool HasImageWriteAccess(VkAccessFlags2 access)
{
    constexpr VkAccessFlags2 writeMask =
        VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;

    return (access & writeMask) != 0;
}

bool RequiresImageMemoryBarrier(const ResourceState& current,
                                const ResourceState& target)
{
    const bool stateChanged = current.layout != target.layout ||
                              (current.access & target.access) != target.access;

    return stateChanged || HasImageWriteAccess(current.access) ||
           HasImageWriteAccess(target.access);
}

RenderGraph::RenderGraph(VulkanContext& context, uint32_t w, uint32_t h,
                         bool enableAliasing)
    : m_Context(&context), m_Width(w), m_Height(h),
      m_EnableAliasing(enableAliasing)
{
}

RenderGraph::RenderGraph(uint32_t w, uint32_t h, bool enableAliasing)
    : m_Width(w), m_Height(h), m_EnableAliasing(enableAliasing)
{
}

RenderGraph::~RenderGraph()
{
    if (m_Context && m_TimestampQueryPool != VK_NULL_HANDLE)
    {
        vkDestroyQueryPool(m_Context->GetDevice(), m_TimestampQueryPool,
                           nullptr);
    }
    DestroyResources(true);
}

void RenderGraph::Compile()
{
    for (const auto& pass : m_PassStack)
    {
        bool hasNamedDescriptor = false;
        bool hasUnnamedDescriptor = false;

        auto inspectDescriptorContract = [&](const ResourceRequest& request)
        {
            if (!IsDescriptorUsage(request.usage))
            {
                return;
            }

            if (request.bindingName.empty())
            {
                hasUnnamedDescriptor = true;
            }
            else
            {
                hasNamedDescriptor = true;
            }
        };

        for (const auto& input : pass.inputs)
        {
            if (input.handle == INVALID_RESOURCE ||
                input.handle >= m_Resources.size())
            {
                throw std::logic_error(
                    "RenderGraph compile error: pass '" + pass.name +
                    "' reads undeclared resource '" + input.name + "'");
            }

            inspectDescriptorContract(input);
        }

        for (const auto& output : pass.outputs)
        {
            inspectDescriptorContract(output);
        }

        if (hasNamedDescriptor && hasUnnamedDescriptor)
        {
            throw std::logic_error(
                "RenderGraph compile error: pass '" + pass.name +
                "' mixes named and unnamed descriptor resources");
        }
    }
    std::unordered_map<std::string, RGResourceHandle> historyProducers;

    for (const auto& pass : m_PassStack)
    {
        for (const auto& output : pass.outputs)
        {
            const auto& resource = m_Resources[output.handle];

            if (resource.historyName.empty())
            {
                continue;
            }

            auto [existing, inserted] =
                historyProducers.emplace(resource.historyName, output.handle);

            if (!inserted && existing->second != output.handle)
            {
                const auto& previousResource = m_Resources[existing->second];

                throw std::logic_error(
                    "RenderGraph compile error: history '" +
                    resource.historyName + "' has multiple producers: '" +
                    previousResource.name + "' and '" + resource.name + "'");
            }
        }
    }

    for (auto& res : m_Resources)
    {
        res.firstPass = 0xFFFFFFFF;
        res.lastPass = 0;
    }

    auto validateImageUsage = [&](const RenderGraphPass& pass,
                                  const ResourceRequest& request)
    {
        if (request.handle == INVALID_RESOURCE ||
            request.handle >= m_Resources.size())
        {
            return;
        }

        const PhysicalResource& resource = m_Resources[request.handle];

        // Context-free RenderGraph instances are used by unit tests and do not
        // own physical VkImages. Their logical dependency checks remain valid.
        if (resource.image.handle == VK_NULL_HANDLE)
        {
            return;
        }

        const VkImageUsageFlags requiredUsage =
            GetRequiredImageUsage(request.usage);
        const VkImageUsageFlags actualUsage = resource.image.usage;

        if (!SupportsImageUsage(actualUsage, request.usage))
        {
            std::ostringstream message;
            message << "RenderGraph compile error: pass '" << pass.name
                    << "' requests resource '" << resource.name
                    << "' with image usage 0x" << std::hex << requiredUsage
                    << ", but the physical image was created with usage 0x"
                    << actualUsage;
            throw std::logic_error(message.str());
        }
    };

    for (uint32_t i = 0; i < (uint32_t)m_PassStack.size(); ++i)
    {
        auto& pass = m_PassStack[i];
        pass.colorFormats.clear();
        pass.depthFormat = VK_FORMAT_UNDEFINED;

        for (auto& out : pass.outputs)
        {
            PhysicalResource& res = m_Resources[out.handle];
            if (res.firstPass == 0xFFFFFFFF) res.firstPass = i;
            res.lastPass = i;

            if (out.usage == ResourceUsage::ColorAttachment)
                pass.colorFormats.push_back(res.desc.format);
            else if (out.usage == ResourceUsage::DepthStencilWrite)
                pass.depthFormat = res.desc.format;
        }

        for (auto& in : pass.inputs)
        {
            if (in.handle != INVALID_RESOURCE)
                m_Resources[in.handle].lastPass = i;
        }
    }

    BuildDependencyGraph();
    UpdateResourceLayerLifetimes();

    if (m_AliasingInitialized)
        ValidateImageAliases();
    else if (!m_Context)
    {
        // Compile-only tests have no physical images, so each Compile can
        // recompute the plan from scratch.
        for (auto& res : m_Resources) res.aliasOwner = INVALID_RESOURCE;
    }
    // A scene may arrive after an initially empty frame. Plan newly declared
    // images even when the graph already owns older physical resources.
    PlanImageAliases();

    if (m_Context != nullptr)
    {
        auto createImage = [&](PhysicalResource& res, bool allowAliasing)
        {
            bool isDepth = VulkanUtils::IsDepthFormat(res.desc.format);
            VkImageUsageFlags finalUsage = res.desc.usage |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                           VK_IMAGE_USAGE_SAMPLED_BIT;
            if (isDepth)
            {
                finalUsage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                finalUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            }
            res.image = ResourceManager::Get().CreateGraphImage(
                res.desc.width, res.desc.height, res.desc.format, finalUsage,
                VK_IMAGE_LAYOUT_UNDEFINED, res.desc.samples, res.name,
                allowAliasing);
            res.currentState = {};
        };

        // Owners must exist before vmaCreateAliasingImage binds the children.
        for (RGResourceHandle h = 0; h < m_Resources.size(); ++h)
        {
            auto& res = m_Resources[h];
            if (res.image.handle == VK_NULL_HANDLE &&
                (res.aliasOwner == INVALID_RESOURCE || res.aliasOwner == h))
                createImage(res, res.aliasOwner == h);
        }
        for (RGResourceHandle h = 0; h < m_Resources.size(); ++h)
        {
            auto& res = m_Resources[h];
            if (res.image.handle == VK_NULL_HANDLE &&
                res.aliasOwner != INVALID_RESOURCE && res.aliasOwner != h)
            {
                const auto& owner = m_Resources[res.aliasOwner];
                res.image = ResourceManager::Get().CreateAliasingGraphImage(
                    owner.image, res.desc.samples, res.name);
                res.currentState = {};
            }
        }
        m_AliasingInitialized = true;
    }

    for (const auto& pass : m_PassStack)
    {
        for (const auto& input : pass.inputs)
            validateImageUsage(pass, input);
        for (const auto& output : pass.outputs)
            validateImageUsage(pass, output);
    }
}

void RenderGraph::UpdateResourceLayerLifetimes()
{
    for (auto& res : m_Resources)
    {
        res.firstLayer = 0xFFFFFFFF;
        res.lastLayer = 0;
        res.firstLayerHasRead = false;
    }

    for (uint32_t layer = 0; layer < m_ParallelLayers.size(); ++layer)
    {
        for (uint32_t passIndex : m_ParallelLayers[layer])
        {
            const auto& pass = m_PassStack[passIndex];
            for (const auto& input : pass.inputs)
            {
                if (input.handle == INVALID_RESOURCE) continue;
                auto& res = m_Resources[input.handle];
                if (res.firstLayer == 0xFFFFFFFF)
                    res.firstLayer = layer;
                if (res.firstLayer == layer)
                    res.firstLayerHasRead = true;
                res.lastLayer = layer;
            }
            for (const auto& output : pass.outputs)
            {
                auto& res = m_Resources[output.handle];
                if (res.firstLayer == 0xFFFFFFFF)
                    res.firstLayer = layer;
                res.lastLayer = layer;
            }
        }
    }
}

void RenderGraph::PlanImageAliases()
{
    if (!m_EnableAliasing)
    {
        for (auto& resource : m_Resources)
            resource.aliasOwner = INVALID_RESOURCE;
        return;
    }
    struct Group
    {
        RGResourceHandle owner;
        uint32_t lastLayer;
        std::vector<RGResourceHandle> members;
    };

    std::vector<RGResourceHandle> candidates;
    constexpr RGResourceFlags excludedFlags =
        (RGResourceFlags)RGResourceFlagBits::Persistent |
        (RGResourceFlags)RGResourceFlagBits::External;

    for (RGResourceHandle h = 0; h < m_Resources.size(); ++h)
    {
        const auto& res = m_Resources[h];
        if (res.image.handle == VK_NULL_HANDLE &&
            res.firstLayer != 0xFFFFFFFF && !res.firstLayerHasRead &&
            res.historyName.empty() && (res.desc.flags & excludedFlags) == 0 &&
            !VulkanUtils::IsDepthFormat(res.desc.format))
            candidates.push_back(h);
    }
    std::sort(candidates.begin(), candidates.end(), [&](auto left, auto right)
    {
        const auto& a = m_Resources[left];
        const auto& b = m_Resources[right];
        return a.firstLayer == b.firstLayer ? left < right
                                           : a.firstLayer < b.firstLayer;
    });

    std::vector<Group> groups;
    for (RGResourceHandle h : candidates)
    {
        auto& res = m_Resources[h];
        Group* selected = nullptr;
        for (auto& group : groups)
        {
            const auto& owner = m_Resources[group.owner];
            const auto& a = owner.desc;
            const auto& b = res.desc;
            if (group.lastLayer < res.firstLayer &&
                a.width == b.width && a.height == b.height &&
                a.format == b.format && a.samples == b.samples &&
                a.usage == b.usage)
            {
                selected = &group;
                break;
            }
        }
        if (selected)
        {
            selected->lastLayer = res.lastLayer;
            selected->members.push_back(h);
        }
        else
            groups.push_back({h, res.lastLayer, {h}});
    }

    uint32_t savedAllocations = 0;
    for (const auto& group : groups)
    {
        if (group.members.size() < 2) continue;
        for (RGResourceHandle h : group.members)
            m_Resources[h].aliasOwner = group.owner;
        savedAllocations +=
            static_cast<uint32_t>(group.members.size() - 1);
    }
    if (savedAllocations > 0 && m_Context)
        CH_CORE_INFO("RenderGraph: {} transient image allocations aliased",
                     savedAllocations);
}

void RenderGraph::ValidateImageAliases()
{
    std::unordered_map<RGResourceHandle, std::vector<RGResourceHandle>> groups;
    for (RGResourceHandle h = 0; h < m_Resources.size(); ++h)
    {
        if (m_Resources[h].aliasOwner != INVALID_RESOURCE)
            groups[m_Resources[h].aliasOwner].push_back(h);
    }

    bool waitedForIdle = false;
    for (auto& [ownerHandle, members] : groups)
    {
        const auto& ownerDesc = m_Resources[ownerHandle].desc;
        bool compatible = true;
        std::vector<RGResourceHandle> active;
        for (RGResourceHandle h : members)
        {
            const auto& res = m_Resources[h];
            const auto& desc = res.desc;
            VkImageUsageFlags physicalUsage =
                desc.usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (VulkanUtils::IsDepthFormat(desc.format))
            {
                physicalUsage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                physicalUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            }
            if (!res.historyName.empty() || res.firstLayerHasRead ||
                (desc.flags & ((RGResourceFlags)RGResourceFlagBits::External |
                               (RGResourceFlags)RGResourceFlagBits::Persistent)) != 0 ||
                desc.width != ownerDesc.width ||
                desc.height != ownerDesc.height ||
                desc.format != ownerDesc.format ||
                desc.samples != ownerDesc.samples ||
                desc.usage != ownerDesc.usage ||
                desc.width != res.image.width ||
                desc.height != res.image.height ||
                desc.format != res.image.format ||
                desc.samples != res.image.samples ||
                physicalUsage != res.image.usage)
                compatible = false;
            if (res.firstLayer != 0xFFFFFFFF) active.push_back(h);
        }
        std::sort(active.begin(), active.end(), [&](auto left, auto right)
        {
            return m_Resources[left].firstLayer <
                   m_Resources[right].firstLayer;
        });
        for (size_t i = 1; i < active.size(); ++i)
        {
            if (m_Resources[active[i - 1]].lastLayer >=
                m_Resources[active[i]].firstLayer)
                compatible = false;
        }

        if (compatible)
        {
            for (RGResourceHandle h : members)
                m_Resources[h].currentState = {};
            continue;
        }

        // A runtime graph change may lengthen a resource lifetime. Do not
        // keep overlapping images bound to the same memory in that case.
        if (m_Context && !waitedForIdle)
        {
            VK_CHECK(vkDeviceWaitIdle(m_Context->GetDevice()));
            waitedForIdle = true;
        }
        // Release all child images before the allocation-owning image. Then
        // rebuild this entire group with independent allocations so even a
        // changed owner description cannot leave an incompatible VkImage.
        for (RGResourceHandle h : members)
            if (h != ownerHandle && !m_Resources[h].image.is_external)
                ResourceManager::Get().DestroyGraphImage(m_Resources[h].image);
        if (!m_Resources[ownerHandle].image.is_external)
            ResourceManager::Get().DestroyGraphImage(
                m_Resources[ownerHandle].image);
        for (RGResourceHandle h : members)
        {
            auto& res = m_Resources[h];
            if (!res.image.is_external)
            {
                const bool isDepth = VulkanUtils::IsDepthFormat(res.desc.format);
                VkImageUsageFlags usage = res.desc.usage |
                                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                          VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                          VK_IMAGE_USAGE_SAMPLED_BIT;
                if (isDepth)
                {
                    usage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                    usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
                }
                res.image = ResourceManager::Get().CreateGraphImage(
                    res.desc.width, res.desc.height, res.desc.format, usage,
                    VK_IMAGE_LAYOUT_UNDEFINED, res.desc.samples, res.name);
            }
            res.aliasOwner = INVALID_RESOURCE;
            res.currentState = {};
        }
        m_AliasAccessStates.erase(ownerHandle);
        CH_CORE_WARN("RenderGraph: disabled an alias group after graph change");
    }
}

std::vector<std::vector<uint32_t>> RenderGraph::BuildExecutionLayers(
    const std::vector<std::vector<uint32_t>>& dependencies)
{
    const uint32_t passCount = static_cast<uint32_t>(dependencies.size());

    std::vector<std::vector<uint32_t>> successors(passCount);
    std::vector<uint32_t> indegrees(passCount, 0);

    // predecessor table 转换为 successor table 和 indegree。
    for (uint32_t dependent = 0; dependent < passCount; ++dependent)
    {
        for (uint32_t predecessor : dependencies[dependent])
        {
            if (predecessor >= passCount)
            {
                throw std::logic_error(
                    "RenderGraph dependency references an invalid pass");
            }

            auto& outgoing = successors[predecessor];

            // 防止重复 edge 被重复计入 indegree。
            if (std::find(outgoing.begin(), outgoing.end(), dependent) ==
                outgoing.end())
            {
                outgoing.push_back(dependent);
                ++indegrees[dependent];
            }
        }
    }

    std::vector<uint32_t> currentLayer;

    for (uint32_t pass = 0; pass < passCount; ++pass)
    {
        if (indegrees[pass] == 0) currentLayer.push_back(pass);
    }

    std::vector<std::vector<uint32_t>> layers;
    uint32_t processedPasses = 0;

    while (!currentLayer.empty())
    {
        // 稳定输出，便于测试和调试。
        std::sort(currentLayer.begin(), currentLayer.end());

        layers.push_back(currentLayer);

        std::vector<uint32_t> nextLayer;

        for (uint32_t predecessor : currentLayer)
        {
            ++processedPasses;

            for (uint32_t dependent : successors[predecessor])
            {
                --indegrees[dependent];

                if (indegrees[dependent] == 0) nextLayer.push_back(dependent);
            }
        }

        currentLayer = std::move(nextLayer);
    }

    if (processedPasses != passCount)
    {
        throw std::logic_error("RenderGraph dependency cycle detected");
    }

    return layers;
}

void RenderGraph::BuildDependencyGraph()
{
    m_ParallelLayers.clear();
    m_PassDependencies.clear();

    uint32_t numPasses = (uint32_t)m_PassStack.size();

    if (numPasses == 0) return;

    m_PassDependencies.resize(numPasses);

    std::unordered_map<RGResourceHandle, uint32_t> lastWriter;
    std::unordered_map<RGResourceHandle, std::vector<uint32_t>>
        readersSinceLastWrite;

    auto addDependency = [&](uint32_t predecessor, uint32_t dependent)
    {
        auto& dependencies = m_PassDependencies[dependent];

        if (std::find(dependencies.begin(), dependencies.end(), predecessor) ==
            dependencies.end())
        {
            dependencies.push_back(predecessor);
        }
    };

    for (uint32_t i = 0; i < numPasses; ++i)
    {
        auto& pass = m_PassStack[i];

    // RAW：当前 pass 读取此前 writer 的结果。
        for (const auto& input : pass.inputs)
        {
            auto writer = lastWriter.find(input.handle);

            if (writer != lastWriter.end())
            {
                addDependency(writer->second, i);
            }
        }

    // WAW：当前 pass 再次写入此前 writer 写过的资源。
        for (const auto& output : pass.outputs)
        {
            auto writer = lastWriter.find(output.handle);

            if (writer != lastWriter.end())
            {
                addDependency(writer->second, i);
            }

            auto readers = readersSinceLastWrite.find(output.handle);

            if (readers != readersSinceLastWrite.end())
            {
                for (uint32_t readerIdx : readers->second)
                {
                    addDependency(readerIdx, i);
                }
            }
        }

                // 必须先完成依赖计算，再登记当前 pass。
                // 否则 read-write pass 可能错误地依赖自己。
        for (const auto& input : pass.inputs)
        {
            if (input.handle != INVALID_RESOURCE)
            {
                readersSinceLastWrite[input.handle].push_back(i);
            }
        }

        for (const auto& output : pass.outputs)
        {
            lastWriter[output.handle] = i;

                        // 新写入覆盖旧版本。此前 reader 已经成为该 writer
                        // 的依赖，不应继续约束下一代资源版本。
            readersSinceLastWrite[output.handle].clear();
        }
    }

    m_ParallelLayers = BuildExecutionLayers(m_PassDependencies);
}

void RenderGraph::BuildBarriers(VkCommandBuffer cmd, RenderGraphPass& pass,
                                uint32_t passIdx)
{
    std::vector<VkImageMemoryBarrier2> barriers;
    auto process = [&](std::vector<ResourceRequest>& reqs)
    {
        for (auto& req : reqs)
        {
            if (req.handle == INVALID_RESOURCE) continue;
            PhysicalResource& res = m_Resources[req.handle];
            bool isDepth = VulkanUtils::IsDepthFormat(res.desc.format);
            ResourceState target = GetStateFromUsage(req.usage, isDepth);

            if (req.handle < m_AliasFirstUsePending.size() &&
                m_AliasFirstUsePending[req.handle])
            {
                // Different VkImages share one allocation. A layout transition
                // alone cannot order access to the shared allocation. Use the
                // stages/accesses accumulated by the previous alias.
                auto& aliasState = m_AliasAccessStates[res.aliasOwner];
                if (aliasState.valid)
                {
                    VkMemoryBarrier2 memoryBarrier{
                        VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                    memoryBarrier.srcStageMask = aliasState.stages;
                    memoryBarrier.srcAccessMask = aliasState.access;
                    memoryBarrier.dstStageMask = target.stage;
                    memoryBarrier.dstAccessMask = target.access;
                    VkDependencyInfo aliasDependency{
                        VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                    aliasDependency.memoryBarrierCount = 1;
                    aliasDependency.pMemoryBarriers = &memoryBarrier;
                    vkCmdPipelineBarrier2(cmd, &aliasDependency);
                    m_LastBarrierRecords.push_back(
                        {RenderGraphBarrierKind::AliasingMemory,
                         passIdx,
                         req.handle,
                         aliasState.activeResource,
                         aliasState.stages,
                         aliasState.access,
                         VK_IMAGE_LAYOUT_UNDEFINED,
                         target.stage,
                         target.access,
                         VK_IMAGE_LAYOUT_UNDEFINED});
                }

                aliasState.activeResource = req.handle;
                aliasState.stages = target.stage;
                aliasState.access = target.access;
                aliasState.valid = true;
                m_AliasFirstUsePending[req.handle] = false;
            }
            else if (res.aliasOwner != INVALID_RESOURCE)
            {
                auto& aliasState = m_AliasAccessStates[res.aliasOwner];
                if (aliasState.activeResource == req.handle)
                {
                    aliasState.stages |= target.stage;
                    aliasState.access |= target.access;
                }
            }

            if (RequiresImageMemoryBarrier(res.currentState, target))
            {
                const ResourceState previousState = res.currentState;
                VkImageMemoryBarrier2 b{
                    VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                b.srcStageMask = res.currentState.stage;
                b.srcAccessMask = res.currentState.access;
                b.dstStageMask = target.stage;
                b.dstAccessMask = target.access;
                b.oldLayout = res.currentState.layout;
                b.newLayout = target.layout;
                b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = res.image.handle;
                b.subresourceRange = {
                    (VkImageAspectFlags)(isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                 : VK_IMAGE_ASPECT_COLOR_BIT),
                    0, 1, 0, 1};
                barriers.push_back(b);
                m_LastBarrierRecords.push_back(
                    {RenderGraphBarrierKind::Image,
                     passIdx,
                     req.handle,
                     INVALID_RESOURCE,
                     previousState.stage,
                     previousState.access,
                     previousState.layout,
                     target.stage,
                     target.access,
                     target.layout});
                res.currentState = target;
            }
        }
    };
    process(pass.inputs);
    process(pass.outputs);

    if (!barriers.empty())
    {
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             nullptr,
                             0,
                             0,
                             nullptr,
                             0,
                             nullptr,
                             (uint32_t)barriers.size(),
                             barriers.data()};
        vkCmdPipelineBarrier2(cmd, &dep);
    }
}

void RenderGraph::InitQueryPool()
{
    uint32_t passCount = (uint32_t)m_PassStack.size();
    if (passCount == 0) return;

    if (m_TimestampQueryPool == VK_NULL_HANDLE ||
        m_PreviousPassCount < passCount)
    {
        VkQueryPoolCreateInfo poolInfo{
            VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        poolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        poolInfo.queryCount = std::max(64u, passCount * 2 + 2);

        VkQueryPool newQueryPool = VK_NULL_HANDLE;
        VK_CHECK(vkCreateQueryPool(m_Context->GetDevice(), &poolInfo, nullptr,
                                   &newQueryPool));

        // Reset the replacement before publishing it so a failed creation
        // cannot invalidate the query pool that is still in use.
        vkResetQueryPool(m_Context->GetDevice(), newQueryPool, 0,
                         poolInfo.queryCount);

        if (m_TimestampQueryPool != VK_NULL_HANDLE)
            vkDestroyQueryPool(m_Context->GetDevice(), m_TimestampQueryPool,
                               nullptr);
        m_TimestampQueryPool = newQueryPool;

        m_PreviousPassCount = passCount;
        m_StatsReady = false;
    }
}

void RenderGraph::WriteTimestamp(VkCommandBuffer cmd, uint32_t queryIdx,
                                 VkPipelineStageFlags2 stage)
{
    if (m_TimestampQueryPool != VK_NULL_HANDLE)
        vkCmdWriteTimestamp2(cmd, stage, m_TimestampQueryPool, queryIdx);
}

void RenderGraph::FetchQueryResults()
{
    if (m_TimestampQueryPool == VK_NULL_HANDLE || m_PassStack.empty() ||
        !m_StatsReady)
        return;

    uint32_t passQueryCount = (uint32_t)m_LastPassNames.size() * 2;
    uint32_t queryCount = passQueryCount + 2;
    if (queryCount == 0) return;

    std::vector<uint64_t> results(queryCount);

    // We don't use WAIT_BIT here to avoid any chance of blocking the main
    // thread. If results aren't ready (VK_NOT_READY), we simply skip this
    // frame's update.
    VkResult res = vkGetQueryPoolResults(
        m_Context->GetDevice(), m_TimestampQueryPool, 0, queryCount,
        results.size() * sizeof(uint64_t), results.data(), sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT);

    if (res == VK_SUCCESS)
    {
        m_LatestTimings.clear();
        float period = m_Context->GetDeviceProperties().limits.timestampPeriod;
        for (uint32_t i = 0; i < (uint32_t)m_LastPassNames.size(); ++i)
        {
            uint64_t start = results[i * 2];
            uint64_t end = results[i * 2 + 1];
            float durationMs = (end > start)
                                   ? (float)(end - start) * period / 1000000.0f
                                   : 0.0f;
            m_LatestTimings.push_back({m_LastPassNames[i], durationMs});
        }
        const uint64_t graphStart = results[passQueryCount];
        const uint64_t graphEnd = results[passQueryCount + 1];
        m_LatestGraphGPUTimeMS =
            graphEnd > graphStart
                ? static_cast<float>(graphEnd - graphStart) * period /
                      1000000.0f
                : 0.0f;
        ++m_TimingSampleId;
    }
}

VkSemaphore RenderGraph::Execute(VkCommandBuffer cmd)
{
    m_LastBarrierRecords.clear();
    if (m_PassStack.empty())
    {
        m_LastPassNames.clear();
        m_LatestTimings.clear();
        m_StatsReady = false;
        return VK_NULL_HANDLE;
    }

    if (!m_Context)
    {
        throw std::logic_error(
            "Compile-only RenderGraph cannot execute GPU passes");
    }

    FetchQueryResults();
    InitQueryPool();

    if (m_TimestampQueryPool != VK_NULL_HANDLE)
    {
        vkCmdResetQueryPool(cmd, m_TimestampQueryPool, 0,
                            static_cast<uint32_t>(m_PassStack.size()) * 2 + 2);
    }

    m_LastPassNames.clear();
    for (const auto& pass : m_PassStack) m_LastPassNames.push_back(pass.name);

    const uint32_t graphStartQuery =
        static_cast<uint32_t>(m_PassStack.size()) * 2;
    WriteTimestamp(cmd, graphStartQuery,
                   VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);

    m_AliasFirstUsePending.assign(m_Resources.size(), false);
    for (RGResourceHandle h = 0; h < m_Resources.size(); ++h)
    {
        m_AliasFirstUsePending[h] =
            m_Resources[h].aliasOwner != INVALID_RESOURCE;
        if (m_AliasFirstUsePending[h])
            m_Resources[h].currentState = {};
    }

    for (const auto& layer : m_ParallelLayers)
    {
        for (uint32_t passIdx : layer)
            BuildBarriers(cmd, m_PassStack[passIdx], passIdx);

        for (uint32_t passIdx : layer)
        {
            auto& pass = m_PassStack[passIdx];
            // Start Timestamp
            WriteTimestamp(cmd, passIdx * 2,
                           VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);

            BeginPassDebugLabel(cmd, pass);

            if (pass.isCompute)
            {
                RenderGraphRegistry reg{*this, pass};
                pass.executeFunc(reg, cmd);
            }
            else
            {
                VkViewport vp{0.0f, 0.0f, (float)pass.width, (float)pass.height,
                              0.0f, 1.0f};
                VkRect2D sc{{0, 0}, {pass.width, pass.height}};
                vkCmdSetViewport(cmd, 0, 1, &vp);
                vkCmdSetScissor(cmd, 0, 1, &sc);

                bool active = BeginDynamicRendering(cmd, pass);
                RenderGraphRegistry reg{*this, pass};
                pass.executeFunc(reg, cmd);
                if (active) vkCmdEndRendering(cmd);
            }

            EndPassDebugLabel(cmd);

            // End Timestamp
            WriteTimestamp(cmd, passIdx * 2 + 1,
                           VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
        }
    }

    UpdatePersistentResources(cmd);
    WriteTimestamp(cmd, graphStartQuery + 1,
                   VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

    // Crucially set this to true AFTER we've recorded all commands.
    // The next frame's Execute() will then try to fetch these results.
    m_StatsReady = true;

    return VK_NULL_HANDLE;
}

void RenderGraph::Reset()
{
    m_PassStack.clear();
}

void RenderGraph::DestroyResources(bool all)
{
    std::set<VkImage> destroyedImages;

    auto FreeGraphImageLocal = [&](GraphImage& img)
    {
        if (img.handle != VK_NULL_HANDLE && !img.is_external)
        {
            if (destroyedImages.find(img.handle) == destroyedImages.end())
            {
                destroyedImages.insert(img.handle);
                ResourceManager::Get().DestroyGraphImage(img);
            }

            img.handle = VK_NULL_HANDLE;
            img.view = VK_NULL_HANDLE;
            img.debug_view = VK_NULL_HANDLE;
            img.allocation = VK_NULL_HANDLE;
        }
    };

    // Destroy alias-child VkImages before freeing their owner's allocation.
    for (auto& res : m_Resources)
        if (!res.image.owns_allocation) FreeGraphImageLocal(res.image);
    for (auto& res : m_Resources)
        if (res.image.owns_allocation) FreeGraphImageLocal(res.image);

    if (all)
    {
        for (auto& [name, hist] : m_HistoryResources)
        {
            FreeGraphImageLocal(hist.image);
        }
        m_HistoryResources.clear();

        for (auto& pooled : m_ImagePool)
        {
            FreeGraphImageLocal(pooled.image);
        }
        m_ImagePool.clear();

        m_Resources.clear();
        m_ResourceMap.clear();
        m_AliasAccessStates.clear();
    }
}


RGResourceHandle RenderGraph::PassBuilder::ReadRaytrace(
    const std::string& name)
{
    return ReadRaytrace(name, {});
}

RGResourceHandle RenderGraph::PassBuilder::ReadRaytrace(
    const std::string& name, const std::string& bindingName)
{
    RGResourceHandle handle = graph.GetResourceHandle(name);

    ResourceRequest request{handle, ResourceUsage::RaytraceSampled};

    request.name = name;
    request.bindingName = bindingName;
    pass.inputs.push_back(std::move(request));

    return handle;
}

RGResourceHandle RenderGraph::PassBuilder::Read(const std::string& name)
{
    return Read(name, {});
}

RGResourceHandle RenderGraph::PassBuilder::Read(const std::string& name, const std::string& bindingName)
{
    RGResourceHandle handle = graph.GetResourceHandle(name);

    ResourceRequest request{handle, ResourceUsage::GraphicsSampled};

    request.name = name;
    request.bindingName = bindingName;

    pass.inputs.push_back(std::move(request));

    return handle;
}

RGResourceHandle RenderGraph::PassBuilder::ReadCompute(const std::string& name)
{
    return ReadCompute(name, {});
}

RGResourceHandle RenderGraph::PassBuilder::ReadCompute(const std::string& name, const std::string& bindingName)
{
    RGResourceHandle handle = graph.GetResourceHandle(name);

    ResourceRequest request{handle, ResourceUsage::ComputeSampled};

    request.name = name;
    request.bindingName = bindingName;
    pass.inputs.push_back(std::move(request));

    return handle;
}

RGResourceHandle RenderGraph::PassBuilder::ReadHistory(const std::string& name)
{
    return ReadHistory(name, {});
}

RGResourceHandle RenderGraph::PassBuilder::ReadHistory(const std::string& name, const std::string& bindingName)
{
    if (graph.HasHistory(name))
    {
        std::string historyName = "History_" + name;

        RGResourceHandle h = graph.GetResourceHandle(historyName);
        if (h == INVALID_RESOURCE)
        {
            h = (RGResourceHandle)graph.m_Resources.size();
            PhysicalResource res{historyName};

            auto& hist = graph.m_HistoryResources[name];
            res.image = hist.image;
            res.currentState = hist.state;
            res.desc = {hist.image.width, hist.image.height, hist.image.format,
                        0};

            res.historyName = name;

            graph.m_Resources.push_back(res);
            graph.m_ResourceMap[historyName] = h;
        }
        else
        {
            auto& hist = graph.m_HistoryResources[name];
            graph.m_Resources[h].image = hist.image;
            graph.m_Resources[h].currentState = hist.state;
        }

        ResourceRequest request{
            h, pass.isCompute ? ResourceUsage::ComputeSampled
                              : ResourceUsage::GraphicsSampled};
        request.name = historyName;
        request.bindingName = bindingName;
        pass.inputs.push_back(std::move(request));
        return h;
    }

    ResourceRequest request{INVALID_RESOURCE,
                            pass.isCompute ? ResourceUsage::ComputeSampled
                                           : ResourceUsage::GraphicsSampled};

    request.name = name;
    request.bindingName = bindingName;
    pass.inputs.push_back(std::move(request));

    CH_CORE_TRACE("RenderGraph: ReadHistory('{}') failed - history not found!",
                  name);

    return INVALID_RESOURCE;
}

RGResourceHandle RenderGraph::PassBuilder::ReadHistorySafe(
    const std::string& name, const std::string& fallbackName)
{
    return ReadHistorySafe(name, fallbackName, {});
}

RGResourceHandle RenderGraph::PassBuilder::ReadHistorySafe(
    const std::string& name, const std::string& fallbackName,
    const std::string& bindingName)
{
    if (graph.HasHistory(name))
    {
        return ReadHistory(name, bindingName);
    }

    return pass.isCompute ? ReadCompute(fallbackName, bindingName)
                          : Read(fallbackName, bindingName);
}

ResourceHandleProxy& ResourceHandleProxy::AllowUsage(VkImageUsageFlags additionalUsage)
{
    graph.m_Resources[handle].desc.usage |= additionalUsage;
    return *this;
}

ResourceHandleProxy& ResourceHandleProxy::BindTo(
    const std::string& bindingName)
{
    auto output = std::find_if(
        pass.outputs.rbegin(),
        pass.outputs.rend(),
        [this](const ResourceRequest& request)
        {
            return request.handle == handle;
        });

    if (output == pass.outputs.rend())
    {
        throw std::logic_error(
            "ResourceHandleProxy::BindTo() could not find its output");
    }

    output->bindingName = bindingName;
    return *this;
}

ResourceHandleProxy RenderGraph::PassBuilder::Write(const std::string& name,
                                                     VkFormat format)
{
    RGResourceHandle h = graph.GetResourceHandle(name);
    if (h == INVALID_RESOURCE)
    {
        h = (RGResourceHandle)graph.m_Resources.size();
        PhysicalResource res{name};
        bool isDepth = VulkanUtils::IsDepthFormat(format);
        res.desc = {
            graph.m_Width, graph.m_Height,
            format == VK_FORMAT_UNDEFINED ? VK_FORMAT_R8G8B8A8_UNORM : format,
            (VkImageUsageFlags)(isDepth
                                    ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                    : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)};
        graph.m_Resources.push_back(res);
        graph.m_ResourceMap[name] = h;
    }

    bool isDepth = VulkanUtils::IsDepthFormat(graph.m_Resources[h].desc.format);
    graph.m_Resources[h].desc.usage |=
        isDepth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    pass.outputs.push_back({h, isDepth ? ResourceUsage::DepthStencilWrite
                                       : ResourceUsage::ColorAttachment});
    return ResourceHandleProxy(graph, pass, h);
}

ResourceHandleProxy RenderGraph::PassBuilder::WriteStorage(
    const std::string& name, VkFormat format)
{
    RGResourceHandle h = graph.GetResourceHandle(name);
    if (h == INVALID_RESOURCE)
    {
        h = (RGResourceHandle)graph.m_Resources.size();
        PhysicalResource res{name};
        res.desc = {
            graph.m_Width, graph.m_Height,
            format == VK_FORMAT_UNDEFINED ? VK_FORMAT_R8G8B8A8_UNORM : format,
            VK_IMAGE_USAGE_STORAGE_BIT};
        graph.m_Resources.push_back(res);
        graph.m_ResourceMap[name] = h;
    }
    graph.m_Resources[h].desc.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    pass.outputs.push_back({h, ResourceUsage::StorageWrite});
    return ResourceHandleProxy(graph, pass, h);
}

ResourceHandleProxy RenderGraph::PassBuilder::WriteTransfer(
    const std::string& name, VkFormat format)
{
    RGResourceHandle h = graph.GetResourceHandle(name);

    if (h == INVALID_RESOURCE)
    {
        h = static_cast<RGResourceHandle>(graph.m_Resources.size());

        PhysicalResource res{name};
        res.desc = {
            graph.m_Width, graph.m_Height,
            format == VK_FORMAT_UNDEFINED ? VK_FORMAT_R8G8B8A8_UNORM : format,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT};

        graph.m_Resources.push_back(res);
        graph.m_ResourceMap[name] = h;
    }
    graph.m_Resources[h].desc.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    pass.outputs.push_back({h, ResourceUsage::TransferDst});

    return ResourceHandleProxy(graph, pass, h);
}

ResourceHandleProxy& ResourceHandleProxy::Format(VkFormat f)
{
    graph.m_Resources[handle].desc.format = f;
    if (graph.m_Resources[handle].image.handle == VK_NULL_HANDLE)
        graph.m_Resources[handle].image.format = f;

    bool isDepth = VulkanUtils::IsDepthFormat(f);
    for (auto& out : pass.outputs)
    {
        if (out.handle == handle)
        {
            if (isDepth && out.usage == ResourceUsage::ColorAttachment)
            {
                out.usage = ResourceUsage::DepthStencilWrite;
                out.clearValue.depthStencil = {0.0f, 0};
            }
            else if (!isDepth && out.usage == ResourceUsage::DepthStencilWrite)
            {
                out.usage = ResourceUsage::ColorAttachment;
                out.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            }
        }
    }
    return *this;
}

ResourceHandleProxy& ResourceHandleProxy::Clear(const VkClearColorValue& c)
{
    for (auto& out : pass.outputs)
    {
        if (out.handle == handle)
        {
            out.clearValue.color = c;
            out.clearRequested = true;
        }
    }
    return *this;
}

ResourceHandleProxy& ResourceHandleProxy::ClearDepthStencil(float d, uint32_t s)
{
    for (auto& out : pass.outputs)
    {
        if (out.handle == handle)
        {
            out.clearValue.depthStencil = {d, s};
            out.clearRequested = true;
        }
    }
    return *this;
}

ResourceHandleProxy& ResourceHandleProxy::Persistent()
{
    graph.m_Resources[handle].desc.flags |=
        (RGResourceFlags)RGResourceFlagBits::Persistent;
    return *this;
}

ResourceHandleProxy& ResourceHandleProxy::SaveAsHistory(const std::string& n)
{
    graph.m_Resources[handle].historyName = n;
    return *this;
}

void RenderGraph::SetExternalResource(const std::string& name, VkImage image,
                                      VkImageView view,
                                      const ResourceState& initialState,
                                      const ImageDescription& desc)
{
    RGResourceHandle handle = GetResourceHandle(name);
    if (handle == INVALID_RESOURCE)
    {
        handle = (uint32_t)m_Resources.size();
        m_Resources.emplace_back();
        m_ResourceMap[name] = handle;
    }

    auto& res = m_Resources[handle];
    if (res.aliasOwner != INVALID_RESOURCE)
        throw std::logic_error(
            "An aliased graph image cannot become an external resource");
    res.name = name;
    res.desc = desc;
    res.desc.flags |= (RGResourceFlags)RGResourceFlagBits::External;

    res.image.handle = image;
    res.image.view = view;
    res.image.is_external = true;
    res.image.width = desc.width;
    res.image.height = desc.height;
    res.image.format = desc.format;
    res.image.samples = desc.samples;
    res.image.usage = desc.usage;

    res.currentState = initialState;
}

RGResourceHandle RenderGraph::GetResourceHandle(const std::string& name)
{
    return m_ResourceMap.count(name) ? m_ResourceMap[name] : INVALID_RESOURCE;
}

RenderGraphDebugSnapshot RenderGraph::GetDebugSnapshot() const
{
    RenderGraphDebugSnapshot snapshot;
    snapshot.width = m_Width;
    snapshot.height = m_Height;
    snapshot.aliasingEnabled = m_EnableAliasing;
    snapshot.layers = m_ParallelLayers;
    snapshot.barriers = m_LastBarrierRecords;

    std::vector<uint32_t> passLayers(m_PassStack.size(), 0xFFFFFFFF);
    for (uint32_t layerIndex = 0; layerIndex < m_ParallelLayers.size();
         ++layerIndex)
    {
        for (uint32_t passIndex : m_ParallelLayers[layerIndex])
        {
            if (passIndex < passLayers.size())
                passLayers[passIndex] = layerIndex;
        }
    }

    snapshot.passes.reserve(m_PassStack.size());
    for (uint32_t passIndex = 0; passIndex < m_PassStack.size(); ++passIndex)
    {
        const auto& pass = m_PassStack[passIndex];
        RenderGraphPassDebugInfo debugPass;
        debugPass.index = passIndex;
        debugPass.name = pass.name;
        debugPass.kind = pass.isRaytracing
                             ? RenderGraphPassKind::RayTracing
                             : (pass.isCompute ? RenderGraphPassKind::Compute
                                               : RenderGraphPassKind::Graphics);
        debugPass.layer = passLayers[passIndex];
        if (passIndex < m_LatestTimings.size() &&
            m_LatestTimings[passIndex].name == pass.name)
            debugPass.gpuDurationMS =
                m_LatestTimings[passIndex].durationMS;
        if (passIndex < m_PassDependencies.size())
            debugPass.dependencies = m_PassDependencies[passIndex];

        auto appendRequests = [](const std::vector<ResourceRequest>& source,
                                 std::vector<RenderGraphResourceUseDebugInfo>&
                                     destination)
        {
            destination.reserve(source.size());
            for (const auto& request : source)
            {
                destination.push_back({request.handle, request.name,
                                       request.bindingName, request.usage});
            }
        };
        appendRequests(pass.inputs, debugPass.inputs);
        appendRequests(pass.outputs, debugPass.outputs);
        snapshot.passes.push_back(std::move(debugPass));
    }

    std::unordered_set<RGResourceHandle> aliasOwners;
    std::unordered_set<VmaAllocation> physicalAllocations;
    snapshot.resources.reserve(m_Resources.size());
    for (RGResourceHandle handle = 0; handle < m_Resources.size(); ++handle)
    {
        const auto& resource = m_Resources[handle];
        snapshot.resources.push_back(
            {handle,
             resource.name,
             resource.historyName,
             resource.desc.width,
             resource.desc.height,
             resource.desc.format,
             resource.desc.usage,
             resource.desc.flags,
             resource.firstPass,
             resource.lastPass,
             resource.firstLayer,
             resource.lastLayer,
             resource.aliasOwner});
        if (resource.aliasOwner != INVALID_RESOURCE)
        {
            aliasOwners.insert(resource.aliasOwner);
            if (resource.aliasOwner != handle)
                ++snapshot.savedAllocationCount;
        }
        if (resource.image.handle != VK_NULL_HANDLE &&
            !resource.image.is_external)
            ++snapshot.physicalImageCount;
        if (resource.image.allocation != nullptr &&
            resource.image.owns_allocation &&
            physicalAllocations.insert(resource.image.allocation).second)
        {
            ++snapshot.physicalAllocationCount;
            if (m_Context)
            {
                VmaAllocationInfo allocationInfo{};
                vmaGetAllocationInfo(m_Context->GetAllocator(),
                                     resource.image.allocation,
                                     &allocationInfo);
                snapshot.physicalAllocationBytes += allocationInfo.size;
            }
        }
    }
    snapshot.aliasGroupCount = static_cast<uint32_t>(aliasOwners.size());
    for (const auto& pass : snapshot.passes)
    {
        for (const auto& input : pass.inputs)
        {
            if (input.handle < snapshot.resources.size())
                snapshot.resources[input.handle].consumerPasses.push_back(
                    pass.index);
        }
        for (const auto& output : pass.outputs)
        {
            if (output.handle < snapshot.resources.size())
                snapshot.resources[output.handle].producerPasses.push_back(
                    pass.index);
        }
    }
    return snapshot;
}

std::string RenderGraph::ExportDebugSnapshotToJson() const
{
    const RenderGraphDebugSnapshot snapshot = GetDebugSnapshot();
    std::ostringstream json;
    auto writeOptionalIndex = [&](uint32_t value)
    {
        if (value == 0xFFFFFFFF)
            json << "null";
        else
            json << value;
    };
    auto writeUses = [&](const std::vector<RenderGraphResourceUseDebugInfo>& uses)
    {
        json << '[';
        for (size_t index = 0; index < uses.size(); ++index)
        {
            const auto& use = uses[index];
            if (index > 0) json << ',';
            json << "{\"handle\":";
            writeOptionalIndex(use.handle);
            json << ",\"name\":\"" << EscapeJsonString(use.name)
                 << "\",\"bindingName\":\""
                 << EscapeJsonString(use.bindingName) << "\",\"usage\":\""
                 << ResourceUsageName(use.usage) << "\"}";
        }
        json << ']';
    };

    json << "{\n  \"width\": " << snapshot.width
         << ",\n  \"height\": " << snapshot.height
         << ",\n  \"aliasingEnabled\": "
         << (snapshot.aliasingEnabled ? "true" : "false")
         << ",\n  \"aliasGroupCount\": " << snapshot.aliasGroupCount
         << ",\n  \"savedAllocationCount\": "
         << snapshot.savedAllocationCount
         << ",\n  \"physicalImageCount\": "
         << snapshot.physicalImageCount
         << ",\n  \"physicalAllocationCount\": "
         << snapshot.physicalAllocationCount
         << ",\n  \"physicalAllocationBytes\": "
         << snapshot.physicalAllocationBytes << ",\n  \"layers\": [";
    for (size_t layerIndex = 0; layerIndex < snapshot.layers.size();
         ++layerIndex)
    {
        if (layerIndex > 0) json << ',';
        json << '[';
        for (size_t passIndex = 0;
             passIndex < snapshot.layers[layerIndex].size(); ++passIndex)
        {
            if (passIndex > 0) json << ',';
            json << snapshot.layers[layerIndex][passIndex];
        }
        json << ']';
    }
    json << "],\n  \"passes\": [";
    for (size_t index = 0; index < snapshot.passes.size(); ++index)
    {
        const auto& pass = snapshot.passes[index];
        if (index > 0) json << ',';
        json << "\n    {\"index\":" << pass.index << ",\"name\":\""
             << EscapeJsonString(pass.name) << "\",\"kind\":\""
             << PassKindName(pass.kind) << "\",\"layer\":";
        writeOptionalIndex(pass.layer);
        json << ",\"gpuDurationMS\":" << pass.gpuDurationMS;
        json << ",\"dependencies\":[";
        for (size_t dependency = 0; dependency < pass.dependencies.size();
             ++dependency)
        {
            if (dependency > 0) json << ',';
            json << pass.dependencies[dependency];
        }
        json << "],\"inputs\":";
        writeUses(pass.inputs);
        json << ",\"outputs\":";
        writeUses(pass.outputs);
        json << '}';
    }
    json << "\n  ],\n  \"resources\": [";
    for (size_t index = 0; index < snapshot.resources.size(); ++index)
    {
        const auto& resource = snapshot.resources[index];
        if (index > 0) json << ',';
        json << "\n    {\"handle\":" << resource.handle << ",\"name\":\""
             << EscapeJsonString(resource.name) << "\",\"historyName\":\""
             << EscapeJsonString(resource.historyName) << "\",\"width\":"
             << resource.width << ",\"height\":" << resource.height
             << ",\"format\":" << static_cast<uint32_t>(resource.format)
             << ",\"usage\":" << resource.usage << ",\"flags\":"
             << resource.flags << ",\"firstPass\":";
        writeOptionalIndex(resource.firstPass);
        json << ",\"lastPass\":" << resource.lastPass
             << ",\"firstLayer\":";
        writeOptionalIndex(resource.firstLayer);
        json << ",\"lastLayer\":" << resource.lastLayer
             << ",\"aliasOwner\":";
        writeOptionalIndex(resource.aliasOwner);
        json << ",\"producerPasses\":[";
        for (size_t passIndex = 0;
             passIndex < resource.producerPasses.size(); ++passIndex)
        {
            if (passIndex > 0) json << ',';
            json << resource.producerPasses[passIndex];
        }
        json << "],\"consumerPasses\":[";
        for (size_t passIndex = 0;
             passIndex < resource.consumerPasses.size(); ++passIndex)
        {
            if (passIndex > 0) json << ',';
            json << resource.consumerPasses[passIndex];
        }
        json << ']';
        json << '}';
    }
    json << "\n  ],\n  \"barriers\": [";
    for (size_t index = 0; index < snapshot.barriers.size(); ++index)
    {
        const auto& barrier = snapshot.barriers[index];
        if (index > 0) json << ',';
        json << "\n    {\"kind\":\""
             << (barrier.kind == RenderGraphBarrierKind::Image
                     ? "image"
                     : "aliasing-memory")
             << "\",\"passIndex\":" << barrier.passIndex
             << ",\"resource\":";
        writeOptionalIndex(barrier.resource);
        json << ",\"previousAliasedResource\":";
        writeOptionalIndex(barrier.previousAliasedResource);
        json << ",\"sourceStage\":" << barrier.sourceStage
             << ",\"sourceAccess\":" << barrier.sourceAccess
             << ",\"oldLayout\":"
             << static_cast<uint32_t>(barrier.oldLayout)
             << ",\"destinationStage\":" << barrier.destinationStage
             << ",\"destinationAccess\":" << barrier.destinationAccess
             << ",\"newLayout\":"
             << static_cast<uint32_t>(barrier.newLayout) << '}';
    }
    json << "\n  ]\n}\n";
    return json.str();
}

std::string RenderGraph::GetPassTopologyString() const
{
    std::ostringstream topology;
    for (size_t index = 0; index < m_PassStack.size(); ++index)
    {
        if (index > 0) topology << '|';
        topology << m_PassStack[index].name;
    }
    return topology.str();
}

std::string RenderGraph::ExportToMermaid() const
{
    const RenderGraphDebugSnapshot snapshot = GetDebugSnapshot();
    std::stringstream ss;
    ss << "graph LR\n";
    ss << "    classDef graphics "
          "fill:#FFCC80,stroke:#EF6C00,stroke-width:1px,color:#333\n";
    ss << "    classDef compute "
          "fill:#FFCC80,stroke:#EF6C00,stroke-width:1px,color:#333\n";
    ss << "    classDef raytrace "
          "fill:#FFCC80,stroke:#EF6C00,stroke-width:1px,color:#333\n";
    ss << "    classDef resource "
          "fill:#90CAF9,stroke:#1565C0,stroke-width:1px,color:#333\n";

    std::vector<std::string> graphicsPasses;
    std::vector<std::string> computePasses;
    std::vector<std::string> raytracePasses;
    std::unordered_set<std::string> handledResources;

    int linkIndex = 0;
    std::vector<int> readLinks;
    std::vector<int> writeLinks;

    for (const auto& pass : snapshot.passes)
    {
        std::string shape = "[";
        std::string endShape = "]";
        std::string passNode = "Pass_" + pass.name;
        std::replace(passNode.begin(), passNode.end(), ' ', '_');

        if (pass.kind == RenderGraphPassKind::Compute)
        {
            shape = "{{";
            endShape = "}}";
            computePasses.push_back(passNode);
        }
        else if (pass.kind == RenderGraphPassKind::RayTracing)
        {
            shape = "((";
            endShape = "))";
            raytracePasses.push_back(passNode);
        }
        else
        {
            graphicsPasses.push_back(passNode);
        }

        ss << "    " << passNode << shape << "\"" << pass.name << "\""
           << endShape << "\n";

        for (const auto& in : pass.inputs)
        {
            if (in.handle == INVALID_RESOURCE ||
                in.handle >= snapshot.resources.size())
                continue;
            std::string resName = snapshot.resources[in.handle].name;
            std::string resID = "Res_" + resName;
            std::replace(resID.begin(), resID.end(), ' ', '_');
            if (handledResources.find(resID) == handledResources.end())
            {
                ss << "    " << resID << "(\"" << resName << "\")\n";
                ss << "    class " << resID << " resource\n";
                handledResources.insert(resID);
            }
            ss << "    " << resID << " --> " << passNode << "\n";
            readLinks.push_back(linkIndex++);
        }

        for (const auto& out : pass.outputs)
        {
            if (out.handle == INVALID_RESOURCE ||
                out.handle >= snapshot.resources.size())
                continue;
            std::string resName = snapshot.resources[out.handle].name;
            std::string resID = "Res_" + resName;
            std::replace(resID.begin(), resID.end(), ' ', '_');
            if (handledResources.find(resID) == handledResources.end())
            {
                ss << "    " << resID << "(\"" << resName << "\")\n";
                ss << "    class " << resID << " resource\n";
                handledResources.insert(resID);
            }
            ss << "    " << passNode << " --> " << resID << "\n";
            writeLinks.push_back(linkIndex++);
        }
    }

    auto addClass =
        [&](const std::vector<std::string>& nodes, const std::string& className)
    {
        if (!nodes.empty())
        {
            ss << "    class ";
            for (size_t i = 0; i < nodes.size(); ++i)
                ss << nodes[i] << (i < nodes.size() - 1 ? "," : "");
            ss << " " << className << "\n";
        }
    };

    addClass(graphicsPasses, "graphics");
    addClass(computePasses, "compute");
    addClass(raytracePasses, "raytrace");

    for (int idx : readLinks)
        ss << "    linkStyle " << idx << " stroke:#00FF00,stroke-width:2px\n";
    for (int idx : writeLinks)
        ss << "    linkStyle " << idx << " stroke:#FF0000,stroke-width:2px\n";

    return ss.str();
}

VkImage RenderGraphRegistry::GetImage(RGResourceHandle h)
{
    if (h == INVALID_RESOURCE || h >= graph.m_Resources.size())
    {
        return VK_NULL_HANDLE;
    }

    return graph.m_Resources[h].image.handle;
}

const GraphImage& RenderGraph::GetImage(const std::string& name) const
{
    if (m_ResourceMap.count(name))
        return m_Resources[m_ResourceMap.at(name)].image;
    static GraphImage nullImage{};
    return nullImage;
}

bool RenderGraph::ContainsImage(const std::string& name)
{
    return m_ResourceMap.count(name);
}

bool RenderGraph::HasHistory(const std::string& name) const
{
    const auto history = m_HistoryResources.find(name);
    return history != m_HistoryResources.end() && history->second.valid;
}

void RenderGraph::InvalidateHistory()
{
    for (auto& entry : m_HistoryResources)
    {
        entry.second.valid = false;
    }
}

std::vector<std::string> RenderGraph::GetDebuggableResources() const
{
    std::vector<std::string> names;
    for (const auto& res : m_Resources)
    {
        if (res.image.handle != VK_NULL_HANDLE) names.push_back(res.name);
    }
    return names;
}

void RenderGraph::BeginPassDebugLabel(VkCommandBuffer cmd,
                                      const RenderGraphPass& pass)
{
    VkDebugUtilsLabelEXT l{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
                           nullptr,
                           pass.name.c_str(),
                           {0.8f, 0.8f, 0.1f, 1.0f}};
    if (vkCmdBeginDebugUtilsLabelEXT) vkCmdBeginDebugUtilsLabelEXT(cmd, &l);
}

void RenderGraph::EndPassDebugLabel(VkCommandBuffer cmd)
{
    if (vkCmdEndDebugUtilsLabelEXT) vkCmdEndDebugUtilsLabelEXT(cmd);
}

bool RenderGraph::BeginDynamicRendering(VkCommandBuffer cmd,
                                        const RenderGraphPass& pass)
{
    if (pass.colorFormats.empty() && pass.depthFormat == VK_FORMAT_UNDEFINED)
        return false;

    uint32_t passIdx = 0xFFFFFFFF;
    for (uint32_t i = 0; i < (uint32_t)m_PassStack.size(); ++i)
    {
        if (&m_PassStack[i] == &pass)
        {
            passIdx = i;
            break;
        }
    }

    std::vector<VkRenderingAttachmentInfo> colorAtts;
    for (auto& req : pass.outputs)
    {
        if (req.usage == ResourceUsage::ColorAttachment)
        {
            PhysicalResource& res = m_Resources[req.handle];
            VkAttachmentLoadOp loadOp =
                (res.firstPass == passIdx || req.clearRequested)
                                            ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                            : VK_ATTACHMENT_LOAD_OP_LOAD;

            VkRenderingAttachmentInfo a{
                .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                .imageView = res.image.view,
                .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .loadOp = loadOp,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .clearValue = req.clearValue};
            colorAtts.push_back(a);
        }
    }

    VkRenderingAttachmentInfo depthAtt{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    bool hasDepth = false;
    if (pass.depthFormat != VK_FORMAT_UNDEFINED)
    {
        for (auto& req : pass.outputs)
        {
            if (req.usage == ResourceUsage::DepthStencilWrite)
            {
                PhysicalResource& res = m_Resources[req.handle];
                VkAttachmentLoadOp loadOp =
                    (res.firstPass == passIdx || req.clearRequested)
                                                ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                : VK_ATTACHMENT_LOAD_OP_LOAD;
                depthAtt = {
                    .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                    .imageView = res.image.view,
                    .imageLayout =
                        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                    .loadOp = loadOp,
                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                    .clearValue = req.clearValue};
                hasDepth = true;
                break;
            }
        }
    }
    VkRenderingInfo info{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                         .renderArea = {{0, 0}, {pass.width, pass.height}},
                         .layerCount = 1,
                         .colorAttachmentCount = (uint32_t)colorAtts.size(),
                         .pColorAttachments = colorAtts.data(),
                         .pDepthAttachment = hasDepth ? &depthAtt : nullptr};
    vkCmdBeginRendering(cmd, &info);
    return true;
}

void RenderGraph::UpdatePersistentResources(VkCommandBuffer cmd)
{
    std::vector<VkImageMemoryBarrier2> finalBarriers;
    for (auto& res : m_Resources)
    {
        if (res.image.handle == VK_NULL_HANDLE) continue;
        // Transient aliases have no content to preserve after this frame.
        // Touching one here could race another image in the same allocation.
        if (res.aliasOwner != INVALID_RESOURCE) continue;
        bool isDepth = VulkanUtils::IsDepthFormat(res.desc.format);
        VkImageAspectFlags aspectMask =
            isDepth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

        if (!res.historyName.empty())
        {
            if (m_HistoryResources.find(res.historyName) ==
                m_HistoryResources.end())
            {
                VkImageUsageFlags histUsage = res.desc.usage |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT;
                if (!isDepth)
                    histUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
                else
                {
                    histUsage &= ~VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                    histUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
                }

                GraphImage historyImg = ResourceManager::Get().CreateGraphImage(
                    res.desc.width, res.desc.height, res.desc.format, histUsage,
                    VK_IMAGE_LAYOUT_UNDEFINED, res.desc.samples,
                    "History_" + res.historyName);
                m_HistoryResources[res.historyName] = {
                    historyImg,
                    {VK_IMAGE_LAYOUT_UNDEFINED, VK_ACCESS_2_NONE,
                     VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT},
                    false};
            }

            auto& histRecord = m_HistoryResources[res.historyName];
            if (res.image.handle == histRecord.image.handle)
            {
                res.currentState = {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_ACCESS_2_SHADER_READ_BIT,
                                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
                histRecord.state = res.currentState;
                continue;
            }

            VkImageMemoryBarrier2 srcB{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = res.currentState.stage,
                .srcAccessMask = res.currentState.access,
                .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
                .oldLayout = res.currentState.layout,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = res.image.handle,
                .subresourceRange = {aspectMask, 0, 1, 0, 1}};
            VkImageMemoryBarrier2 dstB{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = histRecord.state.stage,
                .srcAccessMask = histRecord.state.access,
                .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                .oldLayout = histRecord.state.layout,
                .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = histRecord.image.handle,
                .subresourceRange = {aspectMask, 0, 1, 0, 1}};

            VkImageMemoryBarrier2 copyBs[] = {srcB, dstB};
            VkDependencyInfo copyDep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                     .imageMemoryBarrierCount = 2,
                                     .pImageMemoryBarriers = copyBs};
            vkCmdPipelineBarrier2(cmd, &copyDep);

            VkImageCopy region{{aspectMask, 0, 0, 1},
                               {0, 0, 0},
                               {aspectMask, 0, 0, 1},
                               {0, 0, 0},
                               {res.desc.width, res.desc.height, 1}};
            vkCmdCopyImage(cmd, res.image.handle,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           histRecord.image.handle,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            VkImageMemoryBarrier2 postSrcB = srcB;
            postSrcB.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            postSrcB.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
            postSrcB.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            postSrcB.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
            postSrcB.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            postSrcB.newLayout =
                isDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            VkImageMemoryBarrier2 postDstB = dstB;
            postDstB.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            postDstB.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            postDstB.dstStageMask =
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
            postDstB.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
            postDstB.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            postDstB.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            VkImageMemoryBarrier2 postBs[] = {postSrcB, postDstB};
            VkDependencyInfo postDep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                     .imageMemoryBarrierCount = 2,
                                     .pImageMemoryBarriers = postBs};
            vkCmdPipelineBarrier2(cmd, &postDep);

            res.currentState = {postSrcB.newLayout, VK_ACCESS_2_SHADER_READ_BIT,
                                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
            histRecord.state = {postDstB.newLayout, VK_ACCESS_2_SHADER_READ_BIT,
                                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
            histRecord.valid = true;
        }
        else if (!res.image.is_external && !isDepth &&
                 res.currentState.layout !=
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        {
            VkImageMemoryBarrier2 b{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = res.currentState.stage,
                .srcAccessMask = res.currentState.access,
                .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
                .oldLayout = res.currentState.layout,
                .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = res.image.handle,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            finalBarriers.push_back(b);
            res.currentState = {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_ACCESS_2_SHADER_READ_BIT,
                                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT};
        }
    }

    if (!finalBarriers.empty())
    {
        VkDependencyInfo dep{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = (uint32_t)finalBarriers.size(),
            .pImageMemoryBarriers = finalBarriers.data()};
        vkCmdPipelineBarrier2(cmd, &dep);
    }
}
} // namespace Chimera
