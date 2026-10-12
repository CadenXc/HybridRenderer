#pragma once

#include "Renderer/Graph/RenderGraph.h"
#include "Renderer/Graph/ResourceNames.h"
#include "Renderer/Passes/StandardPasses.h"

namespace Chimera
{
inline void AddHybridShadowAOFallback(RenderGraph& graph)
{
    const VkClearColorValue fullyVisible = {{1.0f, 1.0f, 0.0f, 0.0f}};
    StandardPasses::AddClearPass(graph, RS::ShadowAO, fullyVisible);
}

inline void AddHybridReflectionFallback(RenderGraph& graph)
{
    const VkClearColorValue black = {{0.0f, 0.0f, 0.0f, 0.0f}};
    StandardPasses::AddClearPass(graph, "ReflectionRaw", black);
}

inline void AddHybridGIFallback(RenderGraph& graph)
{
    const VkClearColorValue black = {{0.0f, 0.0f, 0.0f, 0.0f}};
    StandardPasses::AddClearPass(graph, "GIRaw", black);
}

inline void AddHybridRayTracingFallbacks(RenderGraph& graph)
{
    AddHybridShadowAOFallback(graph);
    AddHybridReflectionFallback(graph);
    AddHybridGIFallback(graph);
}
} // namespace Chimera
