#pragma once

#include "pch.h"
#include "Renderer/ChimeraCommon.h"
#include "Renderer/Resources/Buffer.h"
#include "Renderer/Resources/Image.h"
#include "Renderer/Resources/Material.h"
#include "Renderer/Resources/ResourceHandle.h"
#include "Renderer/Graph/RenderGraphCommon.h"
#include "Scene/SceneCommon.h"
#include "LightManager.h"
#include <future>

namespace Chimera
{
inline std::string MakeTextureCacheKey(const std::string& path, bool srgb)
{
    return path + (srgb ? "#srgb" : "#linear");
}

inline std::string MakeEmbeddedTextureIdentity(
    const std::string& modelPath, const std::string& textureReference)
{
    return modelPath + "#embedded:" + textureReference;
}

class ResourceManager
{
public:
    ResourceManager();
    ~ResourceManager();

    void Clear();
    void ClearRuntimeAssets();
    void InitGlobalResources();
    void UpdateGlobalResources(uint32_t currentFrame,
                               const UniformBufferObject& ubo);

    void UpdateSceneDescriptorSet(class Scene* scene, uint32_t frameIndex);

    void UpdateSceneDescriptorSet(class Scene* scene)
    {
        UpdateSceneDescriptorSet(scene, 0xFFFFFFFF);
    }

    VkDescriptorSet GetSceneDescriptorSet(uint32_t frameIndex) const
    {
        return m_SceneDescriptorSets[frameIndex];
    }

    VkDescriptorSet GetSceneDescriptorSet() const
    {
        return m_SceneDescriptorSets[0];
    }

    VkDescriptorSetLayout GetSceneDescriptorSetLayout() const
    {
        return m_SceneDescriptorSetLayout;
    }

    VkDescriptorPool GetDescriptorPool() const
    {
        return m_DescriptorPool;
    }

    VkDescriptorPool GetTransientDescriptorPool() const
    {
        return m_TransientDescriptorPools[m_CurrentFrameIndex];
    }

    void ResetTransientDescriptorPool();

    VkSampler GetDefaultSampler() const
    {
        return m_TextureSampler;
    }

    VkSampler GetNearestSampler() const
    {
        return m_NearestSampler;
    }

    Image* GetDefaultTexture() const
    {
        return m_Textures.empty() ? nullptr : m_Textures[0].get();
    }

    Image& GetBlackTexture() const
    {
        return *m_Textures[0];
    }

    GraphImage CreateGraphImage(uint32_t width, uint32_t height,
                                VkFormat format, VkImageUsageFlags usage,
                                VkImageLayout initialLayout,
                                VkSampleCountFlagBits samples,
                                const std::string& name = "",
                                bool allowAliasing = false);
    GraphImage CreateAliasingGraphImage(const GraphImage& owner,
                                       VkSampleCountFlagBits samples,
                                       const std::string& name);
    void DestroyGraphImage(GraphImage& image);

    static ResourceManager& Get()
    {
        if (!s_Instance)
        {
            std::unique_ptr<ResourceManager> instance(new ResourceManager());
            instance->InitGlobalResources();
            s_Instance = instance.release();
        }
        return *s_Instance;
    }

    template <typename T>
    T* Get(Handle<T> handle);

    Image* GetTexture(TextureHandle handle);
    Material* GetMaterial(MaterialHandle handle);
    Buffer* GetBuffer(BufferHandle handle);

    TextureHandle LoadTexture(const std::string& path, bool srgb = true);
    TextureHandle LoadTextureFromMemory(const std::string& identity,
                                        const unsigned char* encodedData,
                                        size_t encodedSize,
                                        bool srgb = true);
    TextureHandle LoadTextureFromPixels(const std::string& identity,
                                        const unsigned char* rgbaPixels,
                                        uint32_t width, uint32_t height,
                                        bool srgb = true);
    TextureHandle LoadHDRTexture(const std::string& path);
    void LoadHDR(const std::string& path);

    // High-level scene management
    void LoadScene(const std::string& path);
    void ClearScene();

    TextureHandle AddTexture(std::unique_ptr<Image> texture,
                             const std::string& name = "");
    TextureHandle GetTextureIndex(const std::string& name);
    TextureHandle GetTextureIndex(const std::string& path, bool srgb);

    MaterialHandle CreateMaterial(const std::string& name = "");
    MaterialHandle AddMaterial(std::unique_ptr<Material> material,
                               const std::string& name = "");

    VkBuffer GetMaterialBuffer() const
    {
        return (VkBuffer)m_MaterialBuffer->GetBuffer();
    }

    void SyncMaterialsToGPU();
    void SyncInstancesToGPU(class Scene* scene);

    TextureHandle GenerateBlueNoise(uint32_t width, uint32_t height);

    LightManager& GetLightManager()
    {
        return m_LightManager;
    }

    std::shared_ptr<class Model> LoadModelAsync(
        const std::string& path,
        std::shared_ptr<class Scene> targetScene = nullptr);
    void UpdateLoadingTasks();

    bool HasPendingModelLoads() const
    {
        return !m_LoadingModels.empty();
    }

    void UpdateMaterial(uint32_t materialIndex, const GpuMaterial& material);

    void AddTransientBuffer(std::shared_ptr<Buffer> buffer)
    {
        m_TransientBuffers[m_CurrentFrameIndex].push_back(buffer);
    }

    void AddRef(TextureHandle handle);
    void Release(TextureHandle handle);
    uint32_t GetRefCount(TextureHandle handle);

    void AddRef(BufferHandle handle);
    void Release(BufferHandle handle);
    uint32_t GetRefCount(BufferHandle handle);

    void AddRef(MaterialHandle handle);
    void Release(MaterialHandle handle);

    static void SubmitResourceFree(std::function<void()>&& func);
    void ClearResourceFreeQueue(uint32_t frameIndex);

    void UpdateFrameIndex(uint32_t frameIndex)
    {
        m_CurrentFrameIndex = frameIndex;
    }

    const std::vector<std::unique_ptr<Image>>& GetTextures() const
    {
        return m_Textures;
    }

    const std::vector<std::unique_ptr<Material>>& GetMaterials() const
    {
        return m_Materials;
    }

    void SetActiveScene(std::shared_ptr<class Scene> scene)
    {
        m_ActiveScene = scene;
    }

    class Scene* GetActiveScene() const
    {
        return m_ActiveScene.get();
    }

    std::shared_ptr<class Scene> GetActiveSceneShared() const
    {
        return m_ActiveScene;
    }

    bool HasActiveScene() const
    {
        return m_ActiveScene != nullptr;
    }

private:
    void CreateDescriptorPool();
    void CreateTransientDescriptorPools();
    void CreateTextureSampler();
    void CreateSceneDescriptorSetLayout();
    void AllocatePersistentSets();
    void CreateDefaultResources();

private:
    static ResourceManager* s_Instance;
    std::shared_ptr<VulkanContext> m_Context;

    VkDescriptorPool m_DescriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> m_TransientDescriptorPools;

    VkDescriptorSetLayout m_SceneDescriptorSetLayout = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_SceneDescriptorSets;

    std::vector<std::unique_ptr<Buffer>> m_UniformBuffers;
    std::vector<std::unique_ptr<Image>> m_Textures;
    VkSampler m_TextureSampler = VK_NULL_HANDLE;
    VkSampler m_NearestSampler = VK_NULL_HANDLE;
    std::unordered_map<std::string, TextureHandle> m_TextureMap;
    std::vector<uint32_t> m_TextureRefCount;

    std::vector<std::unique_ptr<Material>> m_Materials;
    std::unordered_map<std::string, MaterialHandle> m_MaterialMap;
    std::vector<uint32_t> m_MaterialRefCount;
    std::unique_ptr<Buffer> m_MaterialBuffer;
    std::unique_ptr<Buffer> m_InstanceBuffer;

    LightManager m_LightManager;

    std::vector<std::shared_ptr<Buffer>> m_Buffers;
    std::vector<uint32_t> m_BufferRefCount;
    std::vector<std::shared_ptr<Buffer>>
        m_TransientBuffers[MAX_FRAMES_IN_FLIGHT];

    std::vector<std::vector<std::function<void()>>> m_ResourceFreeQueue;

    struct LoadingTask
    {
        std::shared_ptr<class Model> model;
        std::future<std::shared_ptr<ImportedScene>> future;
        std::shared_ptr<class Scene> targetScene;
        std::string path;
    };
    std::unordered_map<std::string, LoadingTask> m_LoadingModels;

    std::shared_ptr<class Scene> m_ActiveScene;
    uint32_t m_CurrentFrameIndex = 0;
    bool m_IsCleared = false;

    mutable std::mutex m_AssetMutex;
};

template <>
inline Image* ResourceManager::Get(TextureHandle handle)
{
    return GetTexture(handle);
}

template <>
inline Material* ResourceManager::Get(MaterialHandle handle)
{
    return GetMaterial(handle);
}

template <>
inline Buffer* ResourceManager::Get(BufferHandle handle)
{
    return GetBuffer(handle);
}
} // namespace Chimera
