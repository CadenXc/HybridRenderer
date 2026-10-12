#include "pch.h"
#include "HybridRenderPath.h"
#include "HybridFallback.h"
#include "Renderer/Backend/VulkanContext.h"
#include "Renderer/Graph/GraphicsExecutionContext.h"
#include "Renderer/Graph/RenderGraph.h"
#include "Renderer/Graph/ResourceNames.h"
#include "Renderer/Passes/GBufferPass.h"
#include "Renderer/Passes/RTShadowPass.h"
#include "Renderer/Passes/RTReflectionPass.h"
#include "Renderer/Passes/RTDiffuseGIPass.h"
#include "Renderer/Passes/SVGFPass.h"
#include "Renderer/Passes/CompositionPass.h"
#include "Renderer/Passes/TAAPass.h"
#include "Renderer/Passes/PostProcessPass.h"
#include "Core/Application.h"

namespace Chimera
{
HybridRenderPath::HybridRenderPath(VulkanContext& context)
    : RenderPath(context.GetShared())
{
}

void HybridRenderPath::BuildGraph(RenderGraph& graph,
                                  std::shared_ptr<Scene> scene)
{
    graph.AddPass<GBufferPass>(scene);

    bool rtSupported = m_Context->IsRayTracingSupported();
    RenderFlags renderFlags = Application::Get().GetFrameContext().RenderFlags;

    bool useSVGFMaster = renderFlags & RenderFlags_SVGFBit;
    bool doTemporal = renderFlags & RenderFlags_SVGFTemporalBit;
    bool doSpatial = renderFlags & RenderFlags_SVGFSpatialBit;

    // 2. Ray Tracing Passes (Shadows, AO, Reflections, GI)
    bool hasTLAS = scene && scene->GetTLAS() != VK_NULL_HANDLE;

    bool useRayTracing = rtSupported && hasTLAS;

    const bool wantsShadowAO =
        (renderFlags & (RenderFlags_ShadowBit | RenderFlags_AOBit)) != 0;
    const bool wantsReflection =
        (renderFlags & RenderFlags_ReflectionBit) != 0;
    const bool wantsGI = (renderFlags & RenderFlags_GIBit) != 0;
    const bool svgfEnabled =
        useRayTracing && useSVGFMaster && (doTemporal || doSpatial);
    const bool filterShadowAO = svgfEnabled && wantsShadowAO;
    const bool filterReflection = svgfEnabled && wantsReflection;
    const bool filterGI = svgfEnabled && wantsGI;

    if (useRayTracing && wantsShadowAO)
        graph.AddPass<RTShadowPass>(scene);
    else
        AddHybridShadowAOFallback(graph);

    if (useRayTracing && wantsReflection)
        graph.AddPass<RTReflectionPass>(scene);
    else
        AddHybridReflectionFallback(graph);

    if (useRayTracing && wantsGI)
        graph.AddPass<RTDiffuseGIPass>(scene);
    else
        AddHybridGIFallback(graph);

    // 3. SVGF Denoising Passes (Conditional)
    if (svgfEnabled)
    {
        SVGFPass::Config baseConfig;
        baseConfig.temporalEnabled = doTemporal;
        baseConfig.spatialEnabled = doSpatial;

        if (filterShadowAO)
        {
            // Shadow and AO share one packed visibility signal.
            SVGFPass::Config shadowAOConfig = baseConfig;
            shadowAOConfig.inputName = RS::ShadowAO;
            shadowAOConfig.prefix = "ShadowAO";
            shadowAOConfig.historyBaseName = "ShadowAOAccum";
            shadowAOConfig.useAlbedoDemod = false;
            graph.AddPass<SVGFPass>(scene, shadowAOConfig);
        }

        if (filterReflection)
        {
            SVGFPass::Config reflConfig = baseConfig;
            reflConfig.inputName = "ReflectionRaw";
            reflConfig.prefix = "Refl";
            reflConfig.historyBaseName = "ReflAccum";
            // ReflectionRaw is incoming radiance, not receiver-albedo-
            // modulated illumination.
            reflConfig.useAlbedoDemod = false;
            graph.AddPass<SVGFPass>(scene, reflConfig);
        }

        if (filterGI)
        {
            SVGFPass::Config giConfig = baseConfig;
            giConfig.inputName = "GIRaw";
            giConfig.prefix = "GI";
            giConfig.historyBaseName = "GIAccum";
            // GIRaw is incoming radiance. Composition applies receiver
            // albedo once after denoising.
            giConfig.useAlbedoDemod = false;
            graph.AddPass<SVGFPass>(scene, giConfig);
        }
    }

    // 4. Composition Pass
    CompositionPass::Config compConfig;
    compConfig.shadowName =
        filterShadowAO ? "ShadowAO_Filtered_Final" : RS::ShadowAO;
    compConfig.aoName = filterShadowAO
                            ? "ShadowAO_Filtered_Final"
                            : RS::ShadowAO; // Uses G channel inside shader
    compConfig.reflectionName =
        filterReflection ? "Refl_Filtered_Final" : "ReflectionRaw";
    compConfig.giName = filterGI ? "GI_Filtered_Final" : "GIRaw";

    graph.AddPass<CompositionPass>(compConfig);

    bool taaEnabled = renderFlags & RenderFlags_TAABit;

    // 5. Temporal anti-aliasing and post processing
    if (taaEnabled)
    {
        graph.AddPass<TAAPass>();
        graph.AddPass<PostProcessPass>("TAAOutput");
    }
    else
    {
        graph.AddPass<PostProcessPass>(RS::FinalColor);
    }
}

void HybridRenderPath::OnImGui() {}
} // namespace Chimera
