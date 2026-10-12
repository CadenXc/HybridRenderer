#pragma once

#include "volk.h"
#include <vk_mem_alloc.h>
#include <variant>
#include <vector>
#include <string>
#include <memory>
#include <functional>
#include <unordered_map>
#include <deque>

namespace Chimera
{
    // Forward declarations
class GraphicsExecutionContext;
class RaytracingExecutionContext;
class ComputeExecutionContext;
class RenderGraph;
class Scene;

    // --- 1. Basic Types & Handles ---
using RGResourceHandle = uint32_t;
using ResourceHandle = uint32_t;
static constexpr RGResourceHandle INVALID_RESOURCE = 0xFFFFFFFF;

enum class ResourceUsage
{
    None = 0,
    GraphicsSampled,
    ComputeSampled,
    RaytraceSampled,
    StorageRead,
    StorageWrite,
    StorageReadWrite,
    ColorAttachment,
    DepthStencilRead,
    DepthStencilWrite,
    TransferSrc,
    TransferDst
};

enum class RenderGraphPassKind
{
    Graphics,
    Compute,
    RayTracing
};

enum class RenderGraphBarrierKind
{
    Image,
    AliasingMemory
};

struct RenderGraphBarrierDebugInfo
{
    RenderGraphBarrierKind kind = RenderGraphBarrierKind::Image;
    uint32_t passIndex = 0;
    RGResourceHandle resource = INVALID_RESOURCE;
    RGResourceHandle previousAliasedResource = INVALID_RESOURCE;
    VkPipelineStageFlags2 sourceStage = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 sourceAccess = VK_ACCESS_2_NONE;
    VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags2 destinationStage = VK_PIPELINE_STAGE_2_NONE;
    VkAccessFlags2 destinationAccess = VK_ACCESS_2_NONE;
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct RenderGraphResourceUseDebugInfo
{
    RGResourceHandle handle = INVALID_RESOURCE;
    std::string name;
    std::string bindingName;
    ResourceUsage usage = ResourceUsage::None;
};

struct RenderGraphPassDebugInfo
{
    uint32_t index = 0;
    std::string name;
    RenderGraphPassKind kind = RenderGraphPassKind::Graphics;
    uint32_t layer = 0xFFFFFFFF;
    float gpuDurationMS = 0.0f;
    std::vector<uint32_t> dependencies;
    std::vector<RenderGraphResourceUseDebugInfo> inputs;
    std::vector<RenderGraphResourceUseDebugInfo> outputs;
};

struct RenderGraphResourceDebugInfo
{
    RGResourceHandle handle = INVALID_RESOURCE;
    std::string name;
    std::string historyName;
    uint32_t width = 0;
    uint32_t height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    uint32_t flags = 0;
    uint32_t firstPass = 0xFFFFFFFF;
    uint32_t lastPass = 0;
    uint32_t firstLayer = 0xFFFFFFFF;
    uint32_t lastLayer = 0;
    RGResourceHandle aliasOwner = INVALID_RESOURCE;
    std::vector<uint32_t> producerPasses;
    std::vector<uint32_t> consumerPasses;
};

struct RenderGraphDebugSnapshot
{
    uint32_t width = 0;
    uint32_t height = 0;
    bool aliasingEnabled = true;
    uint32_t aliasGroupCount = 0;
    uint32_t savedAllocationCount = 0;
    uint32_t physicalImageCount = 0;
    uint32_t physicalAllocationCount = 0;
    VkDeviceSize physicalAllocationBytes = 0;
    std::vector<std::vector<uint32_t>> layers;
    std::vector<RenderGraphPassDebugInfo> passes;
    std::vector<RenderGraphResourceDebugInfo> resources;
    std::vector<RenderGraphBarrierDebugInfo> barriers;
};

struct ResourceRequest
{
    RGResourceHandle handle;
    ResourceUsage usage;
    uint32_t binding = 0xFFFFFFFF;
    VkClearValue clearValue = {{0, 0, 0, 1}};
    bool clearRequested = false;
    std::string name;
    std::string bindingName;
};

struct ResourceState
{
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkAccessFlags2 access = VK_ACCESS_2_NONE;
    VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
};

struct GraphImage
{
    VkImage handle = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageView debug_view = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageUsageFlags usage = 0;
    bool is_external = false;
    // Aliased images own their VkImage/View, but the first image in the group
    // owns the VMA allocation shared by all members.
    bool owns_allocation = true;
};

bool RequiresImageMemoryBarrier( const ResourceState& current, const ResourceState& target);
bool SupportsImageUsage(VkImageUsageFlags actualUsage,
                        ResourceUsage requestedUsage);

enum class RGResourceFlagBits
{
    None = 0,
    Persistent = 1 << 0,  // Cross-frame persistence (History)
    External = 1 << 1   // Provided by external system (e.g. Swapchain)
};
using RGResourceFlags = uint32_t;

struct ImageDescription
{
    uint32_t width;
    uint32_t height;
    VkFormat format;
    VkImageUsageFlags usage;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    RGResourceFlags flags = (RGResourceFlags)RGResourceFlagBits::None;
};

struct GraphicsPipelineDescription
{
    std::string name;
    std::string vertex_shader;
    std::string fragment_shader;
    bool depth_test = true;
    bool depth_write = true;
    VkCompareOp depth_compare_op =
        (VkCompareOp)0; // Default 0 will use CH_DEPTH_COMPARE_OP
    VkCullModeFlags cull_mode = VK_CULL_MODE_BACK_BIT;
    std::vector<uint32_t> specializationConstants;
};

struct RaytracingPipelineDescription
{
    std::string raygen_shader;
    std::vector<std::string> miss_shaders;
    struct HitGroup
    {
        std::string closest_hit;
        std::string any_hit;
        std::string intersection;
    };
    std::vector<HitGroup> hit_shaders;
    std::vector<uint32_t> specializationConstants;
};

struct ComputePipelineDescription
{
    struct Kernel
    {
        std::string name;
        std::string shader;
        std::vector<uint32_t> specializationConstants;
    };
    std::vector<Kernel> kernels;
    struct
    {
        uint32_t size = 0;
        VkShaderStageFlags stages = 0;
    } push_constant_description;
};

struct RenderGraphRegistry
{
    RenderGraph& graph;
    struct RenderGraphPass& pass;
    VkImageView GetImageView(RGResourceHandle h);
    VkImage GetImage(RGResourceHandle h);
};

class ResourceHandleProxy
{
public:
    ResourceHandleProxy(RenderGraph& g, RenderGraphPass& p, RGResourceHandle h)
        : graph(g), pass(p), handle(h)
    {
    }

        // Implicit conversion to handle
    operator RGResourceHandle() const
    {
        return handle;
    }

    ResourceHandleProxy& Format(VkFormat format);
    ResourceHandleProxy& Clear(const VkClearColorValue& color);
    ResourceHandleProxy& ClearDepthStencil(float depth, uint32_t stencil = 0);
    ResourceHandleProxy& Persistent();
    ResourceHandleProxy& SaveAsHistory(const std::string& name);
    ResourceHandleProxy& AllowUsage(VkImageUsageFlags additionalUsage);
    ResourceHandleProxy& BindTo(const std::string& bindingName);

private:
    RenderGraph& graph;
    RenderGraphPass& pass;
    RGResourceHandle handle;
};

struct RenderGraphPass
{
    std::string name;
    bool isCompute = false;
    bool isRaytracing = false;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<std::string>
        shaderNames; // [NEW] Track shaders for documentation/Mermaid
    std::vector<ResourceRequest> inputs;
    std::vector<ResourceRequest> outputs;
    std::function<void(RenderGraphRegistry&, VkCommandBuffer)> executeFunc;
    VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    std::vector<VkFormat> colorFormats;
    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
};

struct PassTiming
{
    std::string name;
    float durationMS;
};

struct PooledImage
{
    GraphImage image;
    ResourceState state; // [FIX] Track physical state
    int32_t lastUsedPass;
};
} // namespace Chimera
