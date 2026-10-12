#include "pch.h"
#include "EditorAutomationController.h"

#include "Core/Application.h"
#include "Renderer/Backend/Renderer.h"
#include "Renderer/Benchmark/BenchmarkCsvWriter.h"
#include "Renderer/Pipelines/RenderPath.h"
#include "Renderer/Pipelines/RenderSettingsChange.h"
#include "Renderer/Resources/ResourceManager.h"
#include "Renderer/Resources/Material.h"
#include "Scene/EditorCamera.h"
#include "Scene/Model.h"
#include "Scene/Scene.h"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <GLFW/glfw3.h>
#include <stb_image.h>

namespace Chimera
{
namespace
{
std::filesystem::path MakeSmokeOutputDirectory(const char* rootDirectory)
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t timestamp = std::chrono::system_clock::to_time_t(now);
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()) %
        1000;
    std::tm localTime{};
    localtime_s(&localTime, &timestamp);

    std::ostringstream directoryName;
    directoryName << "run-" << std::put_time(&localTime, "%Y%m%d-%H%M%S")
                  << '-' << std::setfill('0') << std::setw(3)
                  << milliseconds.count();
    return std::filesystem::current_path() / rootDirectory /
           directoryName.str();
}

bool IsReadyForCapture(Scene* scene, RenderPath* activePath,
                       bool sceneReady, bool requireEntity)
{
    return sceneReady && activePath && activePath->IsReadyForCapture() &&
           !ResourceManager::Get().HasPendingModelLoads() && scene &&
           (!requireEntity || !scene->GetEntities().empty()) &&
           !scene->HasPendingGpuUpdates();
}

bool HasVisibleScenePixels(const std::filesystem::path& capturePath)
{
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(capturePath.string().c_str(), &width,
                                      &height, &channels, 4);
    if (!pixels || width <= 0 || height <= 0)
    {
        stbi_image_free(pixels);
        return false;
    }

    const int background[3] = {pixels[0], pixels[1], pixels[2]};
    size_t visiblePixelCount = 0;
    const size_t pixelCount = static_cast<size_t>(width) * height;
    for (size_t pixelIndex = 0; pixelIndex < pixelCount; ++pixelIndex)
    {
        const unsigned char* pixel = pixels + pixelIndex * 4;
        if (std::abs(static_cast<int>(pixel[0]) - background[0]) >= 8 ||
            std::abs(static_cast<int>(pixel[1]) - background[1]) >= 8 ||
            std::abs(static_cast<int>(pixel[2]) - background[2]) >= 8)
        {
            if (++visiblePixelCount >= 64) break;
        }
    }
    stbi_image_free(pixels);
    return visiblePixelCount >= 64;
}

const char* SvgfSmokeModeName(SvgfSmokeMode mode)
{
    switch (mode)
    {
        case SvgfSmokeMode::SpatialOnly: return "spatial-only";
        case SvgfSmokeMode::TemporalOnly: return "temporal-only";
        case SvgfSmokeMode::TemporalAndSpatial: return "temporal-and-spatial";
        case SvgfSmokeMode::None: return "none";
    }
    return "unknown";
}

uint32_t SvgfSmokeWarmupFrames(SvgfSmokeMode mode)
{
    // Temporal history length is capped at 32 in temporal.comp. Capture only
    // after it has had enough submitted frames to reach that limit.
    return mode == SvgfSmokeMode::SpatialOnly ? 8u : 32u;
}

constexpr ImageRegion BoxRedFaceRegion{635, 710, 150, 140};
constexpr ImageRegion FramedBoxRedFaceRegion{650, 300, 300, 300};
constexpr ImageRegion ResizedFramedBoxRedFaceRegion{520, 240, 240, 240};
constexpr std::array<const char*, 6> SvgfHistoryNames = {
    "ShadowAOAccum", "ShadowAOMoments", "ReflAccum", "ReflMoments",
    "GIAccum", "GIMoments"};

ImageHighFrequencyResult AnalyzeBoxRedFace(
    const std::filesystem::path& capturePath, ImageRegion region)
{
    ImageHighFrequencyResult metric = AnalyzeHighFrequencyPng(
        capturePath.string(), region);
    if (metric.success &&
        (metric.meanRgb[0] <= metric.meanRgb[1] + 40.0 ||
         metric.meanRgb[0] <= metric.meanRgb[2] + 40.0))
    {
        metric.success = false;
        metric.error = "Box front-face region is not red-dominant";
    }
    return metric;
}

bool HasTextureFixtureQuadrantColors(
    const std::filesystem::path& capturePath, std::string& error)
{
    // These small interior regions avoid the labels and checkerboard edges of
    // the fixed 1600x900, front-facing TextureCoordinateTest capture.
    constexpr std::array<ImageRegion, 4> regions = {
        ImageRegion{660, 320, 40, 40}, ImageRegion{940, 320, 40, 40},
        ImageRegion{660, 620, 40, 40}, ImageRegion{940, 620, 40, 40}};
    std::array<std::array<double, 3>, 4> colors{};
    for (size_t index = 0; index < regions.size(); ++index)
    {
        const auto sample = AnalyzeHighFrequencyPng(
            capturePath.string(), regions[index]);
        if (!sample.success)
        {
            error = sample.error;
            return false;
        }
        colors[index] = sample.meanRgb;
    }

    const auto& topLeft = colors[0];
    const auto& topRight = colors[1];
    const auto& bottomLeft = colors[2];
    const auto& bottomRight = colors[3];
    if (topLeft[0] < 80.0 || topLeft[1] < 80.0 ||
        topLeft[0] < topLeft[2] + 40.0 ||
        topRight[0] < topRight[1] + 40.0 ||
        topRight[1] < topRight[2] + 20.0 ||
        bottomLeft[2] < bottomLeft[0] + 40.0 ||
        bottomLeft[2] < bottomLeft[1] + 30.0 ||
        bottomRight[1] < bottomRight[0] + 40.0 ||
        bottomRight[1] < bottomRight[2] + 30.0)
    {
        error = "textured scene is missing its yellow, orange, blue, or green quadrant";
        return false;
    }
    return true;
}

RenderFlags WithSvgfSmokeMode(RenderFlags renderFlags, SvgfSmokeMode mode)
{
    if (mode == SvgfSmokeMode::None)
        return renderFlags;

    renderFlags |= RenderFlags_SVGFBit | RenderFlags_GIBit |
                   RenderFlags_ReflectionBit;
    renderFlags &= ~(RenderFlags_SVGFTemporalBit |
                     RenderFlags_SVGFSpatialBit);
    if (mode == SvgfSmokeMode::TemporalOnly ||
        mode == SvgfSmokeMode::TemporalAndSpatial)
        renderFlags |= RenderFlags_SVGFTemporalBit;
    if (mode == SvgfSmokeMode::SpatialOnly ||
        mode == SvgfSmokeMode::TemporalAndSpatial)
        renderFlags |= RenderFlags_SVGFSpatialBit;
    return renderFlags;
}

bool GraphMatchesSvgfSmokeMode(RenderGraph& graph, SvgfSmokeMode mode)
{
    if (mode == SvgfSmokeMode::None)
        return true;

    const auto matchesPresence = [&](const char* suffix, bool expected)
    {
        bool all = true;
        bool any = false;
        for (const char* prefix : {"ShadowAO", "Refl", "GI"})
        {
            const bool present =
                graph.ContainsImage(std::string(prefix) + suffix);
            all &= present;
            any |= present;
        }
        return expected ? all : !any;
    };
    const bool expectTemporal =
        mode == SvgfSmokeMode::TemporalOnly ||
        mode == SvgfSmokeMode::TemporalAndSpatial;
    const bool expectSpatial =
        mode == SvgfSmokeMode::SpatialOnly ||
        mode == SvgfSmokeMode::TemporalAndSpatial;
    return matchesPresence("_Filtered_Final", true) &&
           matchesPresence("_TemporalColor", expectTemporal) &&
           matchesPresence("_Filtered_0", expectSpatial);
}

bool HasCompleteSvgfHistory(const RenderPath& path)
{
    for (const char* historyName : SvgfHistoryNames)
    {
        if (!path.HasUsableHistory(historyName))
            return false;
    }
    return true;
}

bool HasAnySvgfHistory(const RenderPath& path)
{
    for (const char* historyName : SvgfHistoryNames)
    {
        if (path.HasUsableHistory(historyName))
            return true;
    }
    return false;
}

const char* HybridSmokeDisplayModeName(DisplayMode mode)
{
    switch (mode)
    {
        case DisplayMode::Final: return "final";
        case DisplayMode::Shadow: return "shadow";
        case DisplayMode::AO: return "ao";
        case DisplayMode::Reflection: return "reflection";
        case DisplayMode::GI: return "gi";
        default: return "unknown";
    }
}

bool RejectsPriorHistory(const TemporalHistoryDebugStatistics& stats,
                         uint32_t width, uint32_t height)
{
    const uint64_t totalPixels =
        static_cast<uint64_t>(stats.width) * stats.height;
    return stats.success && stats.width == width && stats.height == height &&
           totalPixels > 0 &&
           stats.rejectedPixelCount >= totalPixels * 99 / 100 &&
           stats.acceptedPixelCount == 0;
}

bool HasRecoveredHistory(const TemporalHistoryDebugStatistics& stats,
                         uint32_t width, uint32_t height)
{
    const uint64_t classified = stats.GetClassifiedPixelCount();
    const uint64_t totalPixels =
        static_cast<uint64_t>(stats.width) * stats.height;
    return stats.success && stats.width == width && stats.height == height &&
           totalPixels > 0 && classified >= totalPixels * 99 / 100 &&
           static_cast<double>(stats.acceptedPixelCount) /
                   static_cast<double>(classified) >= 0.98;
}
} // namespace

EditorAutomationController::EditorAutomationController(
    EditorAutomationOptions options)
    : m_Options(options)
{
}

bool EditorAutomationController::IsActive() const
{
    return m_Options.taaDisocclusionSmokeTest ||
           m_Options.objectMotionSmokeTest ||
           m_Options.renderPathSmokeTest ||
           m_Options.hybridMultiObjectSmokeTest ||
           m_Options.hybridBenchmarkSmokeTest ||
           m_Options.hybridQualitySmokeTest;
}

void EditorAutomationController::ConfigureRenderSettings(
    RenderFlags& renderFlags, DisplayMode& displayMode,
    bool& showControlPanel) const
{
    if (m_Options.taaDisocclusionSmokeTest)
    {
        renderFlags |= RenderFlags_TAABit;
        displayMode = DisplayMode::TAAHistory;
        showControlPanel = false;
    }
    else if (m_Options.objectMotionSmokeTest)
    {
        renderFlags = RenderFlags_LightBit;
        displayMode = DisplayMode::Motion;
        showControlPanel = false;
    }
    else if (m_Options.renderPathSmokeTest)
    {
        if (m_Options.svgfSmokeMode != SvgfSmokeMode::None)
            renderFlags = WithSvgfSmokeMode(renderFlags,
                                            m_Options.svgfSmokeMode);
        displayMode = DisplayMode::Final;
        showControlPanel = false;
    }
    else if (m_Options.hybridMultiObjectSmokeTest ||
             m_Options.hybridQualitySmokeTest)
    {
        renderFlags = WithSvgfSmokeMode(
            renderFlags, SvgfSmokeMode::TemporalAndSpatial);
        renderFlags |= RenderFlags_AOBit;
        displayMode = DisplayMode::Final;
        showControlPanel = false;
    }
    else if (m_Options.hybridBenchmarkSmokeTest)
    {
        renderFlags = RenderFlags_LightBit | RenderFlags_ShadowBit |
                      RenderFlags_AOBit | RenderFlags_ReflectionBit |
                      RenderFlags_GIBit | RenderFlags_SVGFBit |
                      RenderFlags_SVGFTemporalBit |
                      RenderFlags_SVGFSpatialBit;
        displayMode = DisplayMode::Final;
        showControlPanel = false;
    }
}

void EditorAutomationController::Initialize()
{
    if (m_Options.taaDisocclusionSmokeTest)
    {
        InitializeTaaDisocclusionSmokeTest();
    }
    else if (m_Options.objectMotionSmokeTest)
    {
        InitializeObjectMotionSmokeTest();
    }
    else if (m_Options.renderPathSmokeTest)
    {
        InitializeRenderPathSmokeTest();
    }
    else if (m_Options.hybridMultiObjectSmokeTest ||
             m_Options.hybridQualitySmokeTest)
    {
        InitializeHybridMultiObjectSmokeTest();
    }
    else if (m_Options.hybridBenchmarkSmokeTest)
    {
        InitializeHybridBenchmarkSmokeTest();
    }
}

void EditorAutomationController::UpdateBeforeScene(
    Scene* scene, RenderPath* activePath, bool sceneReady, bool sceneFailed)
{
    UpdateObjectMotionSmokeTest(scene, activePath, sceneReady, sceneFailed);
    if (m_HybridMultiObjectMoving && scene &&
        m_HybridMultiObjectBoxIndex < scene->GetEntities().size())
    {
        const Entity& box = scene->GetEntities()[m_HybridMultiObjectBoxIndex];
        const uint32_t phase = ++m_HybridMultiObjectMotionFrames % 40;
        const float travel = static_cast<float>(
            phase <= 20 ? phase : 40 - phase);
        const float x = -0.4f + 0.06f * travel;
        scene->UpdateEntityTRS(
            static_cast<uint32_t>(m_HybridMultiObjectBoxIndex),
            {x, -0.15f, 0.0f},
            box.transform.rotation, box.transform.scale);
    }
}

void EditorAutomationController::UpdateAfterScene(
    EditorCamera& camera, Scene* scene, RenderPath* activePath,
    bool sceneReady, bool sceneFailed, RenderFlags& renderFlags,
    DisplayMode& displayMode)
{
    UpdateTaaDisocclusionSmokeTest(camera, scene, activePath, sceneReady,
                                   sceneFailed);
    UpdateRenderPathSmokeTest(camera, scene, activePath, sceneReady,
                              sceneFailed, renderFlags);
    UpdateHybridMultiObjectSmokeTest(camera, scene, activePath, sceneReady,
                                     sceneFailed, renderFlags, displayMode);
    UpdateHybridBenchmarkSmokeTest(camera, scene, activePath, sceneReady,
                                   sceneFailed, renderFlags);
}

void EditorAutomationController::InitializeTaaDisocclusionSmokeTest()
{
    m_TaaSmokeOutputDirectory =
        MakeSmokeOutputDirectory("taa-smoke-results");
    m_TaaSmokeStableCapturePath =
        m_TaaSmokeOutputDirectory / "stable-history.png";
    m_TaaSmokeMovedCapturePath =
        m_TaaSmokeOutputDirectory / "moved-history.png";
    m_TaaSmokeResizedCapturePath =
        m_TaaSmokeOutputDirectory / "resized-first-frame.png";
    m_TaaSmokeRecoveredCapturePath =
        m_TaaSmokeOutputDirectory / "resized-recovered.png";
    m_TaaSmokePathFirstCapturePath =
        m_TaaSmokeOutputDirectory / "forward-first-frame.png";
    m_TaaSmokePathRecoveredCapturePath =
        m_TaaSmokeOutputDirectory / "forward-recovered.png";
    m_TaaSmokeSceneFirstCapturePath =
        m_TaaSmokeOutputDirectory / "scene-first-frame.png";
    m_TaaSmokeSceneRecoveredCapturePath =
        m_TaaSmokeOutputDirectory / "scene-recovered.png";
    m_TaaSmokeCameraCutCapturePath =
        m_TaaSmokeOutputDirectory / "camera-cut-first-frame.png";
    m_TaaSmokeCameraRecoveredCapturePath =
        m_TaaSmokeOutputDirectory / "camera-cut-recovered.png";

    std::error_code directoryError;
    std::filesystem::create_directories(m_TaaSmokeOutputDirectory,
                                        directoryError);
    if (directoryError)
    {
        CH_CORE_ERROR("TAA disocclusion smoke test could not create {}: {}",
                      m_TaaSmokeOutputDirectory.string(),
                      directoryError.message());
        m_TaaSmokeState = TaaDisocclusionSmokeState::Finished;
        Application::Get().Close(1);
        return;
    }

    m_TaaSmokeState = TaaDisocclusionSmokeState::WaitingForScene;
    m_TaaSmokeStateFrameCount = 0;
    CH_CORE_INFO("TAA disocclusion smoke test started; output: {}",
                 m_TaaSmokeOutputDirectory.string());
}

void EditorAutomationController::InitializeObjectMotionSmokeTest()
{
    m_ObjectMotionSmokeOutputDirectory =
        MakeSmokeOutputDirectory("object-motion-smoke-results");
    m_ObjectMotionBaselineCapturePath =
        m_ObjectMotionSmokeOutputDirectory / "baseline-motion.png";
    m_ObjectMotionMovedCapturePath =
        m_ObjectMotionSmokeOutputDirectory / "moved-motion.png";
    m_ObjectMotionStoppedCapturePath =
        m_ObjectMotionSmokeOutputDirectory / "stopped-motion.png";

    std::error_code directoryError;
    std::filesystem::create_directories(
        m_ObjectMotionSmokeOutputDirectory, directoryError);
    if (directoryError)
    {
        CH_CORE_ERROR("Object motion smoke test could not create {}: {}",
                      m_ObjectMotionSmokeOutputDirectory.string(),
                      directoryError.message());
        m_ObjectMotionSmokeState = ObjectMotionSmokeState::Finished;
        Application::Get().Close(1);
        return;
    }

    m_ObjectMotionSmokeState = ObjectMotionSmokeState::WaitingForScene;
    m_ObjectMotionSmokeStateFrameCount = 0;
    CH_CORE_INFO("Object motion smoke test started; output: {}",
                 m_ObjectMotionSmokeOutputDirectory.string());
}

void EditorAutomationController::FinishObjectMotionSmokeTest(
    bool passed, const std::string& reason)
{
    const std::filesystem::path resultPath =
        m_ObjectMotionSmokeOutputDirectory / "result.txt";
    std::ofstream resultFile(resultPath);
    if (resultFile)
    {
        resultFile << (passed ? "PASS" : "FAIL") << '\n'
                   << "reason=" << reason << '\n'
                   << "baselineCapture="
                   << m_ObjectMotionBaselineCapturePath.string() << '\n'
                   << "movedCapture="
                   << m_ObjectMotionMovedCapturePath.string() << '\n'
                   << "movedDifferentPixels="
                   << m_ObjectMotionMovedComparison.differentPixelCount
                   << '\n'
                   << "movedMaxChannelDifference="
                   << static_cast<uint32_t>(
                          m_ObjectMotionMovedComparison.maxChannelDifference)
                   << '\n'
                   << "movedRmse=" << std::fixed << std::setprecision(6)
                   << m_ObjectMotionMovedComparison.rmse << '\n'
                   << "movedMotionPixels="
                   << m_ObjectMotionMovedStatistics.GetMotionPixelCount()
                   << '\n'
                   << "stoppedCapture="
                   << m_ObjectMotionStoppedCapturePath.string() << '\n'
                   << "stoppedDifferentPixels="
                   << m_ObjectMotionStoppedComparison.differentPixelCount
                   << '\n'
                   << "stoppedMaxChannelDifference="
                   << static_cast<uint32_t>(
                          m_ObjectMotionStoppedComparison.maxChannelDifference)
                   << '\n'
                   << "stoppedRmse="
                   << m_ObjectMotionStoppedComparison.rmse << '\n'
                   << "stoppedMotionPixels="
                   << m_ObjectMotionStoppedStatistics.GetMotionPixelCount()
                   << '\n';
    }

    if (passed)
    {
        CH_CORE_INFO("Object motion smoke test PASSED: {}", reason);
    }
    else
    {
        CH_CORE_ERROR("Object motion smoke test FAILED: {}", reason);
    }
    CH_CORE_INFO("Object motion smoke test result: {}", resultPath.string());

    m_ObjectMotionSmokeState = ObjectMotionSmokeState::Finished;
    Application::Get().Close(passed ? 0 : 1);
}

void EditorAutomationController::UpdateObjectMotionSmokeTest(
    Scene* scene, RenderPath* activePath, bool sceneReady, bool sceneFailed)
{
    if (m_ObjectMotionSmokeState == ObjectMotionSmokeState::Disabled ||
        m_ObjectMotionSmokeState == ObjectMotionSmokeState::Finished)
    {
        return;
    }

    ++m_ObjectMotionSmokeStateFrameCount;
    if (m_ObjectMotionSmokeStateFrameCount > 900)
    {
        FinishObjectMotionSmokeTest(
            false, "timed out while waiting for the current test phase");
        return;
    }

    const bool ready =
        IsReadyForCapture(scene, activePath, sceneReady, true);

    switch (m_ObjectMotionSmokeState)
    {
        case ObjectMotionSmokeState::WaitingForScene:
        {
            if (sceneFailed)
            {
                FinishObjectMotionSmokeTest(
                    false, "benchmark scene failed to load");
                return;
            }
            if (!ready)
            {
                return;
            }

            m_ObjectMotionSmokeState = ObjectMotionSmokeState::WarmingUp;
            m_ObjectMotionSmokeWarmupFrameCount = 0;
            m_ObjectMotionSmokeStateFrameCount = 0;
            CH_CORE_INFO("Object motion smoke: scene ready; warming up");
            return;
        }
        case ObjectMotionSmokeState::WarmingUp:
        {
            if (!ready)
            {
                return;
            }

            constexpr uint32_t WarmupFrameCount = 8;
            ++m_ObjectMotionSmokeWarmupFrameCount;
            if (m_ObjectMotionSmokeWarmupFrameCount < WarmupFrameCount)
            {
                return;
            }

            if (!Renderer::Get().RequestFrameCapture(
                    m_ObjectMotionBaselineCapturePath))
            {
                FinishObjectMotionSmokeTest(
                    false, "baseline motion capture request was rejected");
                return;
            }

            m_ObjectMotionSmokeState =
                ObjectMotionSmokeState::WaitingForBaselineCapture;
            m_ObjectMotionSmokeStateFrameCount = 0;
            CH_CORE_INFO("Object motion smoke: baseline capture requested");
            return;
        }
        case ObjectMotionSmokeState::WaitingForBaselineCapture:
        {
            if (!std::filesystem::exists(
                    m_ObjectMotionBaselineCapturePath))
            {
                return;
            }

            const Entity& entity = scene->GetEntities().front();
            scene->UpdateEntityTRS(
                0, entity.transform.position + glm::vec3(0.75f, 0.0f, 0.0f),
                entity.transform.rotation, entity.transform.scale);
            if (!Renderer::Get().RequestFrameCapture(
                    m_ObjectMotionMovedCapturePath))
            {
                FinishObjectMotionSmokeTest(
                    false, "moved motion capture request was rejected");
                return;
            }

            m_ObjectMotionSmokeState =
                ObjectMotionSmokeState::WaitingForMovedCapture;
            m_ObjectMotionSmokeStateFrameCount = 0;
            CH_CORE_INFO("Object motion smoke: object moved; capture requested");
            return;
        }
        case ObjectMotionSmokeState::WaitingForMovedCapture:
        {
            if (!std::filesystem::exists(m_ObjectMotionMovedCapturePath))
            {
                return;
            }

            m_ObjectMotionMovedComparison = ComparePngFiles(
                m_ObjectMotionBaselineCapturePath.string(),
                m_ObjectMotionMovedCapturePath.string(), 2);
            if (!m_ObjectMotionMovedComparison.success)
            {
                FinishObjectMotionSmokeTest(
                    false, m_ObjectMotionMovedComparison.error);
                return;
            }

            m_ObjectMotionMovedStatistics = AnalyzeMotionDebugPng(
                m_ObjectMotionMovedCapturePath.string());
            if (!m_ObjectMotionMovedStatistics.success)
            {
                FinishObjectMotionSmokeTest(
                    false, m_ObjectMotionMovedStatistics.error);
                return;
            }

            if (!Renderer::Get().RequestFrameCapture(
                    m_ObjectMotionStoppedCapturePath))
            {
                FinishObjectMotionSmokeTest(
                    false, "stopped motion capture request was rejected");
                return;
            }

            m_ObjectMotionSmokeState =
                ObjectMotionSmokeState::WaitingForStoppedCapture;
            m_ObjectMotionSmokeStateFrameCount = 0;
            CH_CORE_INFO("Object motion smoke: stopped-frame capture requested");
            return;
        }
        case ObjectMotionSmokeState::WaitingForStoppedCapture:
        {
            if (!std::filesystem::exists(m_ObjectMotionStoppedCapturePath))
            {
                return;
            }

            m_ObjectMotionStoppedComparison = ComparePngFiles(
                m_ObjectMotionBaselineCapturePath.string(),
                m_ObjectMotionStoppedCapturePath.string(), 2);
            if (!m_ObjectMotionStoppedComparison.success)
            {
                FinishObjectMotionSmokeTest(
                    false, m_ObjectMotionStoppedComparison.error);
                return;
            }

            m_ObjectMotionStoppedStatistics = AnalyzeMotionDebugPng(
                m_ObjectMotionStoppedCapturePath.string());
            if (!m_ObjectMotionStoppedStatistics.success)
            {
                FinishObjectMotionSmokeTest(
                    false, m_ObjectMotionStoppedStatistics.error);
                return;
            }

            const bool motionAppeared =
                m_ObjectMotionMovedStatistics.GetMotionPixelCount() >= 64;
            const bool motionStopped =
                m_ObjectMotionStoppedStatistics.GetMotionPixelCount() == 0;
            if (!motionAppeared || !motionStopped)
            {
                FinishObjectMotionSmokeTest(
                    false,
                    "motion must appear on the moved frame and return to zero on the next frame");
                return;
            }

            FinishObjectMotionSmokeTest(
                true,
                "object motion appeared for one frame and returned to zero");
            return;
        }
        case ObjectMotionSmokeState::Disabled:
        case ObjectMotionSmokeState::Finished:
            return;
    }
}

void EditorAutomationController::FinishTaaDisocclusionSmokeTest(
    bool passed, const std::string& reason)
{
    const uint64_t stableClassified =
        m_TaaSmokeStableStatistics.GetClassifiedPixelCount();
    const uint64_t movedClassified =
        m_TaaSmokeMovedStatistics.GetClassifiedPixelCount();

    const double stableAcceptedRatio =
        stableClassified > 0
            ? static_cast<double>(
                  m_TaaSmokeStableStatistics.acceptedPixelCount) /
                  static_cast<double>(stableClassified)
            : 0.0;
    const double movedRejectedRatio =
        movedClassified > 0
            ? static_cast<double>(
                  m_TaaSmokeMovedStatistics.rejectedPixelCount) /
                  static_cast<double>(movedClassified)
            : 0.0;

    const std::filesystem::path resultPath =
        m_TaaSmokeOutputDirectory / "result.txt";
    std::ofstream resultFile(resultPath);
    if (resultFile)
    {
        resultFile << (passed ? "PASS" : "FAIL") << '\n'
                   << "reason=" << reason << '\n'
                   << "stableCapture="
                   << m_TaaSmokeStableCapturePath.string() << '\n'
                   << "stableAccepted="
                   << m_TaaSmokeStableStatistics.acceptedPixelCount << '\n'
                   << "stableRejected="
                   << m_TaaSmokeStableStatistics.rejectedPixelCount << '\n'
                   << "stableUnclassified="
                   << m_TaaSmokeStableStatistics.unclassifiedPixelCount
                   << '\n'
                   << "stableAcceptedRatio=" << std::fixed
                   << std::setprecision(6) << stableAcceptedRatio << '\n'
                   << "movedCapture="
                   << m_TaaSmokeMovedCapturePath.string() << '\n'
                   << "movedAccepted="
                   << m_TaaSmokeMovedStatistics.acceptedPixelCount << '\n'
                   << "movedRejected="
                   << m_TaaSmokeMovedStatistics.rejectedPixelCount << '\n'
                   << "movedUnclassified="
                   << m_TaaSmokeMovedStatistics.unclassifiedPixelCount << '\n'
                   << "movedRejectedRatio=" << movedRejectedRatio << '\n';
        if (m_TaaSmokeResizedStatistics.success)
        {
            resultFile << "resizedCapture="
                       << m_TaaSmokeResizedCapturePath.string() << '\n'
                       << "resizedWidth=" << m_TaaSmokeResizedStatistics.width
                       << '\n'
                       << "resizedHeight=" << m_TaaSmokeResizedStatistics.height
                       << '\n'
                       << "resizedAccepted="
                       << m_TaaSmokeResizedStatistics.acceptedPixelCount
                       << '\n'
                       << "resizedRejected="
                       << m_TaaSmokeResizedStatistics.rejectedPixelCount << '\n';
        }
        if (m_TaaSmokeRecoveredStatistics.success)
        {
            resultFile << "recoveredCapture="
                       << m_TaaSmokeRecoveredCapturePath.string() << '\n'
                       << "recoveredAccepted="
                       << m_TaaSmokeRecoveredStatistics.acceptedPixelCount
                       << '\n'
                       << "recoveredRejected="
                       << m_TaaSmokeRecoveredStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokePathFirstStatistics.success)
        {
            resultFile << "pathFirstCapture="
                       << m_TaaSmokePathFirstCapturePath.string() << '\n'
                       << "pathFirstAccepted="
                       << m_TaaSmokePathFirstStatistics.acceptedPixelCount
                       << '\n'
                       << "pathFirstRejected="
                       << m_TaaSmokePathFirstStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokePathRecoveredStatistics.success)
        {
            resultFile << "pathRecoveredCapture="
                       << m_TaaSmokePathRecoveredCapturePath.string() << '\n'
                       << "pathRecoveredAccepted="
                       << m_TaaSmokePathRecoveredStatistics.acceptedPixelCount
                       << '\n'
                       << "pathRecoveredRejected="
                       << m_TaaSmokePathRecoveredStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokeSceneFirstStatistics.success)
        {
            resultFile << "sceneFirstCapture="
                       << m_TaaSmokeSceneFirstCapturePath.string() << '\n'
                       << "sceneFirstAccepted="
                       << m_TaaSmokeSceneFirstStatistics.acceptedPixelCount
                       << '\n'
                       << "sceneFirstRejected="
                       << m_TaaSmokeSceneFirstStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokeSceneRecoveredStatistics.success)
        {
            resultFile << "sceneRecoveredCapture="
                       << m_TaaSmokeSceneRecoveredCapturePath.string() << '\n'
                       << "sceneRecoveredAccepted="
                       << m_TaaSmokeSceneRecoveredStatistics.acceptedPixelCount
                       << '\n'
                       << "sceneRecoveredRejected="
                       << m_TaaSmokeSceneRecoveredStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokeCameraCutStatistics.success)
        {
            resultFile << "cameraCutCapture="
                       << m_TaaSmokeCameraCutCapturePath.string() << '\n'
                       << "cameraCutDistance="
                       << m_TaaSmokeCameraCutDistance << '\n'
                       << "cameraCutAccepted="
                       << m_TaaSmokeCameraCutStatistics.acceptedPixelCount
                       << '\n'
                       << "cameraCutRejected="
                       << m_TaaSmokeCameraCutStatistics.rejectedPixelCount
                       << '\n';
        }
        if (m_TaaSmokeCameraRecoveredStatistics.success)
        {
            resultFile << "cameraRecoveredCapture="
                       << m_TaaSmokeCameraRecoveredCapturePath.string() << '\n'
                       << "cameraRecoveredAccepted="
                       << m_TaaSmokeCameraRecoveredStatistics.acceptedPixelCount
                       << '\n'
                       << "cameraRecoveredRejected="
                       << m_TaaSmokeCameraRecoveredStatistics.rejectedPixelCount
                       << '\n';
        }
    }

    if (passed)
    {
        CH_CORE_INFO("TAA disocclusion smoke test PASSED: {}", reason);
    }
    else
    {
        CH_CORE_ERROR("TAA disocclusion smoke test FAILED: {}", reason);
    }
    CH_CORE_INFO("TAA disocclusion smoke test result: {}",
                 resultPath.string());

    m_TaaSmokeState = TaaDisocclusionSmokeState::Finished;
    Application::Get().Close(passed ? 0 : 1);
}

void EditorAutomationController::UpdateTaaDisocclusionSmokeTest(
    EditorCamera& camera, Scene* scene, RenderPath* activePath,
    bool sceneReady, bool sceneFailed)
{
    if (m_TaaSmokeState == TaaDisocclusionSmokeState::Disabled ||
        m_TaaSmokeState == TaaDisocclusionSmokeState::Finished)
    {
        return;
    }

    ++m_TaaSmokeStateFrameCount;
    if (m_TaaSmokeStateFrameCount > 900)
    {
        FinishTaaDisocclusionSmokeTest(
            false, "timed out while waiting for the current test phase");
        return;
    }

    const bool ready =
        IsReadyForCapture(scene, activePath, sceneReady, false);

    switch (m_TaaSmokeState)
    {
        case TaaDisocclusionSmokeState::WaitingForScene:
        {
            if (sceneFailed)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "benchmark scene failed to load");
                return;
            }
            if (!ready)
            {
                return;
            }

            m_TaaSmokeState = TaaDisocclusionSmokeState::WarmingUp;
            m_TaaSmokeWarmupFrameCount = 0;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: scene ready; warming temporal history");
            return;
        }
        case TaaDisocclusionSmokeState::WarmingUp:
        {
            if (!ready)
            {
                return;
            }

            constexpr uint32_t WarmupFrameCount = 32;
            ++m_TaaSmokeWarmupFrameCount;
            if (m_TaaSmokeWarmupFrameCount < WarmupFrameCount)
            {
                return;
            }

            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeStableCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "stable-frame capture request was rejected");
                return;
            }

            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForStableCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: stable-frame capture requested");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForStableCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeStableCapturePath))
            {
                return;
            }

            m_TaaSmokeStableStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeStableCapturePath.string());
            if (!m_TaaSmokeStableStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeStableStatistics.error);
                return;
            }

            const uint64_t classified =
                m_TaaSmokeStableStatistics.GetClassifiedPixelCount();
            const double acceptedRatio =
                classified > 0
                    ? static_cast<double>(
                          m_TaaSmokeStableStatistics.acceptedPixelCount) /
                          static_cast<double>(classified)
                    : 0.0;
            if (classified == 0 || acceptedRatio < 0.98)
            {
                FinishTaaDisocclusionSmokeTest(
                    false,
                    "stable frame did not accept at least 98% of classified history pixels");
                return;
            }

            // EditorCamera::OnUpdate has already preserved the old view as
            // PrevView. Changing yaw here creates one controlled camera cut.
            camera.SetYaw(camera.GetYaw() + 0.035f);
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeMovedCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "moved-frame capture request was rejected");
                return;
            }

            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForMovedCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: camera moved; disocclusion capture requested");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForMovedCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeMovedCapturePath))
            {
                return;
            }

            m_TaaSmokeMovedStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeMovedCapturePath.string());
            if (!m_TaaSmokeMovedStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeMovedStatistics.error);
                return;
            }

            const uint64_t classified =
                m_TaaSmokeMovedStatistics.GetClassifiedPixelCount();
            const double rejectedRatio =
                classified > 0
                    ? static_cast<double>(
                          m_TaaSmokeMovedStatistics.rejectedPixelCount) /
                          static_cast<double>(classified)
                    : 0.0;
            const uint64_t stableClassified =
                m_TaaSmokeStableStatistics.GetClassifiedPixelCount();
            const double stableRejectedRatio =
                stableClassified > 0
                    ? static_cast<double>(
                          m_TaaSmokeStableStatistics.rejectedPixelCount) /
                          static_cast<double>(stableClassified)
                    : 0.0;
            const bool hasVisibleRejection =
                m_TaaSmokeMovedStatistics.rejectedPixelCount >= 64 &&
                rejectedRatio >= 0.0001;
            const bool exposesAdditionalDisocclusion =
                rejectedRatio >= stableRejectedRatio + 0.001;
            const bool preservesValidHistory =
                m_TaaSmokeMovedStatistics.acceptedPixelCount >
                m_TaaSmokeMovedStatistics.rejectedPixelCount;
            if (!hasVisibleRejection || !exposesAdditionalDisocclusion ||
                !preservesValidHistory)
            {
                FinishTaaDisocclusionSmokeTest(
                    false,
                    "camera motion did not increase rejected history while preserving valid history");
                return;
            }

            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            m_TaaSmokeOriginalWidth = extent.width;
            m_TaaSmokeOriginalHeight = extent.height;
            glfwSetWindowSize(
                Application::Get().GetWindow().GetNativeWindow(), 1280, 720);
            m_TaaSmokeState = TaaDisocclusionSmokeState::WaitingForResize;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: requested window resize");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForResize:
        {
            int framebufferWidth = 0;
            int framebufferHeight = 0;
            glfwGetFramebufferSize(
                Application::Get().GetWindow().GetNativeWindow(),
                &framebufferWidth, &framebufferHeight);
            if (framebufferWidth <= 0 || framebufferHeight <= 0)
                return;

            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (extent.width == m_TaaSmokeOriginalWidth &&
                extent.height == m_TaaSmokeOriginalHeight)
                return;
            if (extent.width != static_cast<uint32_t>(framebufferWidth) ||
                extent.height != static_cast<uint32_t>(framebufferHeight))
                return;
            if (!activePath)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "render path disappeared during resize");
                return;
            }
            if (activePath->HasUsableHistory("TAAOutput"))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "old TAA history remained usable after resize");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeResizedCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "resized first-frame capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForResizedCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: capturing first {}x{} frame after resize",
                         extent.width, extent.height);
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForResizedCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeResizedCapturePath))
                return;

            m_TaaSmokeResizedStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeResizedCapturePath.string());
            if (!m_TaaSmokeResizedStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeResizedStatistics.error);
                return;
            }
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!RejectsPriorHistory(m_TaaSmokeResizedStatistics,
                                     extent.width, extent.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false,
                    "first resized frame did not reject nearly all history pixels");
                return;
            }

            m_TaaSmokeWarmupFrameCount = 0;
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WarmingUpAfterResize;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: resized frame rejected history; warming up");
            return;
        }
        case TaaDisocclusionSmokeState::WarmingUpAfterResize:
        {
            if (!ready)
                return;

            if (++m_TaaSmokeWarmupFrameCount < 32)
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeRecoveredCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "recovered-frame capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForRecoveredCapture;
            m_TaaSmokeStateFrameCount = 0;
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForRecoveredCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeRecoveredCapturePath))
                return;

            m_TaaSmokeRecoveredStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeRecoveredCapturePath.string());
            if (!m_TaaSmokeRecoveredStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeRecoveredStatistics.error);
                return;
            }
            if (!HasRecoveredHistory(m_TaaSmokeRecoveredStatistics,
                                     m_TaaSmokeResizedStatistics.width,
                                     m_TaaSmokeResizedStatistics.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false,
                    "TAA history did not recover after resize warm-up");
                return;
            }
            Application::Get().SwitchRenderPath(RenderPathType::Forward);
            m_TaaSmokeState = TaaDisocclusionSmokeState::WaitingForPathSwitch;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: requested Hybrid-to-Forward path switch");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForPathSwitch:
        {
            if (!activePath || activePath->GetType() != RenderPathType::Forward)
                return;
            if (activePath->HasRenderGraph())
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "missed the new render path's first frame");
                return;
            }
            if (activePath->HasUsableHistory("TAAOutput"))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "new render path inherited TAA history");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokePathFirstCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "first Forward frame capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForPathCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: capturing first Forward frame");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForPathCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokePathFirstCapturePath))
                return;

            m_TaaSmokePathFirstStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokePathFirstCapturePath.string());
            if (!m_TaaSmokePathFirstStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokePathFirstStatistics.error);
                return;
            }
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!RejectsPriorHistory(m_TaaSmokePathFirstStatistics,
                                     extent.width, extent.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "first Forward frame did not reject prior history");
                return;
            }

            m_TaaSmokeWarmupFrameCount = 0;
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WarmingUpAfterPathSwitch;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: Forward rejected old history; warming up");
            return;
        }
        case TaaDisocclusionSmokeState::WarmingUpAfterPathSwitch:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Forward)
                return;

            if (++m_TaaSmokeWarmupFrameCount < 32)
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokePathRecoveredCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "Forward recovery capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForPathRecoveredCapture;
            m_TaaSmokeStateFrameCount = 0;
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForPathRecoveredCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokePathRecoveredCapturePath))
                return;

            m_TaaSmokePathRecoveredStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokePathRecoveredCapturePath.string());
            if (!m_TaaSmokePathRecoveredStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokePathRecoveredStatistics.error);
                return;
            }
            if (!HasRecoveredHistory(m_TaaSmokePathRecoveredStatistics,
                                     m_TaaSmokePathFirstStatistics.width,
                                     m_TaaSmokePathFirstStatistics.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "Forward TAA history did not recover after path switch");
                return;
            }
            ResourceManager::Get().ClearScene();
            ResourceManager::Get().LoadScene(
                Application::Get().GetSpecification().AssetDir +
                "models/smoke_test/Box.gltf");
            m_TaaSmokeState = TaaDisocclusionSmokeState::WaitingForSceneReset;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: requested scene replacement and Box reload");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForSceneReset:
        {
            if (!scene || !activePath ||
                activePath->GetType() != RenderPathType::Forward)
                return;
            if (activePath->HasUsableHistory("TAAOutput"))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "old TAA history remained usable after scene replacement");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeSceneFirstCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "first replacement-scene capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForSceneCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: capturing first frame after scene replacement");
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForSceneCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeSceneFirstCapturePath))
                return;

            m_TaaSmokeSceneFirstStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeSceneFirstCapturePath.string());
            if (!m_TaaSmokeSceneFirstStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeSceneFirstStatistics.error);
                return;
            }
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!RejectsPriorHistory(m_TaaSmokeSceneFirstStatistics,
                                     extent.width, extent.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "first replacement-scene frame did not reject prior history");
                return;
            }

            m_TaaSmokeWarmupFrameCount = 0;
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WarmingUpAfterSceneReset;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: scene replacement rejected history; waiting for Box");
            return;
        }
        case TaaDisocclusionSmokeState::WarmingUpAfterSceneReset:
        {
            if (!IsReadyForCapture(scene, activePath, sceneReady, true) ||
                activePath->GetType() != RenderPathType::Forward)
                return;

            if (++m_TaaSmokeWarmupFrameCount < 32)
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeSceneRecoveredCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "scene-recovery capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForSceneRecoveredCapture;
            m_TaaSmokeStateFrameCount = 0;
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForSceneRecoveredCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeSceneRecoveredCapturePath))
                return;

            m_TaaSmokeSceneRecoveredStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeSceneRecoveredCapturePath.string());
            if (!m_TaaSmokeSceneRecoveredStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeSceneRecoveredStatistics.error);
                return;
            }
            if (!HasRecoveredHistory(m_TaaSmokeSceneRecoveredStatistics,
                                     m_TaaSmokeSceneFirstStatistics.width,
                                     m_TaaSmokeSceneFirstStatistics.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "TAA history did not recover after scene replacement");
                return;
            }
            ChimeraAABB sceneBounds;
            if (!scene || !activePath ||
                activePath->GetType() != RenderPathType::Forward ||
                !scene->TryGetWorldBounds(sceneBounds))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "scene bounds unavailable for camera cut");
                return;
            }

            const glm::vec3 oldCameraPosition = camera.GetPosition();
            camera.FrameBounds(sceneBounds);
            m_TaaSmokeCameraCutDistance =
                glm::distance(oldCameraPosition, camera.GetPosition());
            if (m_TaaSmokeCameraCutDistance < 1.0f)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "Frame Scene did not move the camera enough to test a cut");
                return;
            }
            activePath->InvalidateHistory();
            if (activePath->HasUsableHistory("TAAOutput"))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "TAA history remained usable after camera cut");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeCameraCutCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "camera-cut capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForCameraCutCapture;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: Frame Scene camera cut moved {:.2f} units",
                         m_TaaSmokeCameraCutDistance);
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForCameraCutCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeCameraCutCapturePath))
                return;

            m_TaaSmokeCameraCutStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeCameraCutCapturePath.string());
            if (!m_TaaSmokeCameraCutStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeCameraCutStatistics.error);
                return;
            }
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!RejectsPriorHistory(m_TaaSmokeCameraCutStatistics,
                                     extent.width, extent.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "first camera-cut frame did not reject prior history");
                return;
            }
            m_TaaSmokeWarmupFrameCount = 0;
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WarmingUpAfterCameraCut;
            m_TaaSmokeStateFrameCount = 0;
            CH_CORE_INFO("TAA smoke: camera cut rejected history; warming up");
            return;
        }
        case TaaDisocclusionSmokeState::WarmingUpAfterCameraCut:
        {
            if (!IsReadyForCapture(scene, activePath, sceneReady, true) ||
                activePath->GetType() != RenderPathType::Forward)
                return;

            if (++m_TaaSmokeWarmupFrameCount < 32)
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_TaaSmokeCameraRecoveredCapturePath))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "camera-recovery capture request was rejected");
                return;
            }
            m_TaaSmokeState =
                TaaDisocclusionSmokeState::WaitingForCameraRecoveredCapture;
            m_TaaSmokeStateFrameCount = 0;
            return;
        }
        case TaaDisocclusionSmokeState::WaitingForCameraRecoveredCapture:
        {
            if (!std::filesystem::exists(m_TaaSmokeCameraRecoveredCapturePath))
                return;

            m_TaaSmokeCameraRecoveredStatistics = AnalyzeTemporalHistoryPng(
                m_TaaSmokeCameraRecoveredCapturePath.string());
            if (!m_TaaSmokeCameraRecoveredStatistics.success)
            {
                FinishTaaDisocclusionSmokeTest(
                    false, m_TaaSmokeCameraRecoveredStatistics.error);
                return;
            }
            if (!HasRecoveredHistory(m_TaaSmokeCameraRecoveredStatistics,
                                     m_TaaSmokeCameraCutStatistics.width,
                                     m_TaaSmokeCameraCutStatistics.height))
            {
                FinishTaaDisocclusionSmokeTest(
                    false, "TAA history did not recover after camera cut");
                return;
            }
            FinishTaaDisocclusionSmokeTest(
                true,
                "stable history, disocclusion, resize, path switch, scene replacement, and camera cut verified");
            return;
        }
        case TaaDisocclusionSmokeState::Disabled:
        case TaaDisocclusionSmokeState::Finished:
            return;
    }
}

void EditorAutomationController::InitializeRenderPathSmokeTest()
{
    m_RenderPathSmokeOutputDirectory =
        MakeSmokeOutputDirectory("render-path-smoke-results");
    m_RenderPathSmokeCapturePaths = {
        m_RenderPathSmokeOutputDirectory / "forward.png",
        m_RenderPathSmokeOutputDirectory / "hybrid.png",
        m_RenderPathSmokeOutputDirectory / "ray-tracing.png"};
    m_RenderPathSmokeResizedCapturePath =
        m_RenderPathSmokeOutputDirectory / "ray-tracing-resized.png";
    m_SvgfSwitchCapturePaths = {
        m_RenderPathSmokeOutputDirectory / "hybrid-spatial-only.png",
        m_RenderPathSmokeOutputDirectory / "hybrid-temporal-only.png",
        m_RenderPathSmokeOutputDirectory / "hybrid-temporal-spatial.png"};
    m_SvgfResetCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-history-reset.png";
    m_SvgfRecoveredCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-history-recovered.png";
    m_SvgfCameraCutCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-camera-cut-first.png";
    m_SvgfCameraRecoveredCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-camera-cut-recovered.png";
    m_SvgfResizedCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-resized-first.png";
    m_SvgfResizedRecoveredCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-resized-recovered.png";
    m_SvgfSceneFirstCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-scene-first.png";
    m_SvgfSceneRecoveredCapturePath =
        m_RenderPathSmokeOutputDirectory / "hybrid-scene-recovered.png";

    std::error_code directoryError;
    std::filesystem::create_directories(
        m_RenderPathSmokeOutputDirectory, directoryError);
    if (directoryError)
    {
        CH_CORE_ERROR("Render path smoke test could not create {}: {}",
                      m_RenderPathSmokeOutputDirectory.string(),
                      directoryError.message());
        m_RenderPathSmokeState = RenderPathSmokeState::Finished;
        Application::Get().Close(1);
        return;
    }

    m_RenderPathSmokePathIndex = 0;
    m_RenderPathSmokeState = RenderPathSmokeState::WaitingForScene;
    m_RenderPathSmokeStateFrameCount = 0;
    CH_CORE_INFO("Render path smoke test started; output: {}",
                 m_RenderPathSmokeOutputDirectory.string());
}

void EditorAutomationController::RequestCurrentRenderPath()
{
    const RenderPathType targetPath =
        m_RenderPathSmokePaths[m_RenderPathSmokePathIndex];
    Application::Get().SwitchRenderPath(targetPath);
    m_RenderPathSmokeState = RenderPathSmokeState::WaitingForPath;
    m_RenderPathSmokeStateFrameCount = 0;
    CH_CORE_INFO("Render path smoke: requested {} path",
                 RenderPathTypeToString(targetPath));
}

void EditorAutomationController::RequestSvgfSmokeSwitch(
    RenderPath* activePath, RenderFlags& renderFlags)
{
    const SvgfSmokeMode mode = m_SvgfSwitchModes[m_SvgfSwitchIndex];
    const RenderFlags previousFlags = renderFlags;
    renderFlags = WithSvgfSmokeMode(renderFlags, mode);
    if (ClassifyRenderFlagChanges(previousFlags ^ renderFlags) !=
        RenderSettingsChangeImpact::GraphRebuild)
    {
        FinishRenderPathSmokeTest(false,
                                  "SVGF mode switch did not require graph rebuild");
        return;
    }

    activePath->RequestGraphRebuild();
    m_RenderPathSmokeState = RenderPathSmokeState::WarmingUpSvgfSwitch;
    m_RenderPathSmokeWarmupFrameCount = 0;
    m_RenderPathSmokeStateFrameCount = 0;
    CH_CORE_INFO("Render path smoke: switched Hybrid SVGF to {}",
                 SvgfSmokeModeName(mode));
}

void EditorAutomationController::FinishRenderPathSmokeTest(
    bool passed, const std::string& reason)
{
    const std::filesystem::path resultPath =
        m_RenderPathSmokeOutputDirectory / "result.txt";
    std::ofstream resultFile(resultPath);
    if (resultFile)
    {
        resultFile << (passed ? "PASS" : "FAIL") << '\n'
                   << "reason=" << reason << '\n'
                   << "scene="
                   << (m_Options.texturedSceneSmokeTest
                           ? "TextureCoordinateTest.glb"
                           : "Box.gltf")
                   << '\n'
                   << "svgfSmokeMode="
                   << SvgfSmokeModeName(m_Options.svgfSmokeMode) << '\n'
                   << "svgfToggleSmoke="
                   << (m_Options.svgfToggleSmokeTest ? "true" : "false")
                   << '\n';

        for (size_t index = 0; index < m_RenderPathSmokePaths.size(); ++index)
        {
            const char* pathName =
                RenderPathTypeToString(m_RenderPathSmokePaths[index]);
            resultFile << pathName << "Capture="
                       << m_RenderPathSmokeCapturePaths[index].string()
                       << '\n'
                       << pathName << "Bytes="
                       << m_RenderPathSmokeCaptureSizes[index] << '\n';

            if (index > 0 &&
                m_RenderPathSmokeComparisons[index].success)
            {
                resultFile << pathName << "VsForwardDifferentPixels="
                           << m_RenderPathSmokeComparisons[index]
                                  .differentPixelCount
                           << '\n'
                           << pathName << "VsForwardMaxChannelDifference="
                           << static_cast<uint32_t>(
                                  m_RenderPathSmokeComparisons[index]
                                      .maxChannelDifference)
                           << '\n'
                           << pathName << "VsForwardRmse=" << std::fixed
                           << std::setprecision(6)
                           << m_RenderPathSmokeComparisons[index].rmse
                           << '\n';
            }
        }
        if (m_Options.svgfToggleSmokeTest)
        {
            resultFile << "SvgfTemporalWarmupFrames=32\n"
                       << "NoiseRegion=635,710,150,140\n"
                       << "NoiseMetric=mean absolute red-channel residual from four adjacent pixels; Box front face only\n";
            for (size_t index = 0; index < m_SvgfSwitchModes.size(); ++index)
            {
                resultFile << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                           << "Capture="
                           << m_SvgfSwitchCapturePaths[index].string() << '\n'
                           << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                           << "Bytes=" << m_SvgfSwitchCaptureSizes[index]
                           << '\n';
                const auto& metric = m_SvgfSwitchNoiseMetrics[index];
                if (metric.success)
                {
                    resultFile << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                               << "HighFrequencyResidual=" << std::fixed
                               << std::setprecision(6)
                               << metric.meanAbsoluteResidual << '\n'
                               << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                               << "MeanRed=" << metric.meanRgb[0] << '\n'
                               << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                               << "SampleCount=" << metric.sampleCount << '\n';
                }
                else if (m_SvgfSwitchCaptureSizes[index] != 0)
                {
                    resultFile << SvgfSmokeModeName(m_SvgfSwitchModes[index])
                               << "NoiseMetricError=" << metric.error << '\n';
                }
            }
            resultFile << "HistoryResetCapture="
                       << m_SvgfResetCapturePath.string() << '\n'
                       << "HistoryRecoveredCapture="
                       << m_SvgfRecoveredCapturePath.string() << '\n';
            if (m_SvgfResetNoiseMetric.success)
                resultFile << "HistoryResetHighFrequencyResidual="
                           << m_SvgfResetNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfResetNoiseMetric.error.empty())
                resultFile << "HistoryResetNoiseMetricError="
                           << m_SvgfResetNoiseMetric.error << '\n';
            if (m_SvgfRecoveredNoiseMetric.success)
                resultFile << "HistoryRecoveredHighFrequencyResidual="
                           << m_SvgfRecoveredNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfRecoveredNoiseMetric.error.empty())
                resultFile << "HistoryRecoveredNoiseMetricError="
                           << m_SvgfRecoveredNoiseMetric.error << '\n';
            resultFile << "CameraCutDistance=" << m_SvgfCameraCutDistance
                       << '\n'
                       << "CameraNoiseRegion=650,300,300,300\n"
                       << "CameraCutCapture="
                       << m_SvgfCameraCutCapturePath.string() << '\n'
                       << "CameraRecoveredCapture="
                       << m_SvgfCameraRecoveredCapturePath.string() << '\n';
            if (m_SvgfCameraCutNoiseMetric.success)
                resultFile << "CameraCutHighFrequencyResidual="
                           << m_SvgfCameraCutNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfCameraCutNoiseMetric.error.empty())
                resultFile << "CameraCutNoiseMetricError="
                           << m_SvgfCameraCutNoiseMetric.error << '\n';
            if (m_SvgfCameraRecoveredNoiseMetric.success)
                resultFile << "CameraRecoveredHighFrequencyResidual="
                           << m_SvgfCameraRecoveredNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfCameraRecoveredNoiseMetric.error.empty())
                resultFile << "CameraRecoveredNoiseMetricError="
                           << m_SvgfCameraRecoveredNoiseMetric.error << '\n';
            if (m_SvgfCameraRecoveryComparison.success)
                resultFile << "CameraRecoveryDifferentPixels="
                           << m_SvgfCameraRecoveryComparison.differentPixelCount
                           << '\n'
                           << "CameraRecoveryRmse="
                           << m_SvgfCameraRecoveryComparison.rmse << '\n';
            if (m_SvgfResizedWidth != 0)
            {
                resultFile << "SvgfResizedFirstCapture="
                           << m_SvgfResizedCapturePath.string() << '\n'
                           << "SvgfResizedRecoveredCapture="
                           << m_SvgfResizedRecoveredCapturePath.string() << '\n'
                           << "SvgfResizedWidth=" << m_SvgfResizedWidth << '\n'
                           << "SvgfResizedHeight=" << m_SvgfResizedHeight << '\n'
                           << "SvgfResizedNoiseRegion=520,240,240,240\n";
                if (m_SvgfResizedNoiseMetric.success)
                    resultFile << "SvgfResizedFirstHighFrequencyResidual="
                               << m_SvgfResizedNoiseMetric.meanAbsoluteResidual
                               << '\n';
                else if (!m_SvgfResizedNoiseMetric.error.empty())
                    resultFile << "SvgfResizedFirstNoiseMetricError="
                               << m_SvgfResizedNoiseMetric.error << '\n';
                if (m_SvgfResizedRecoveredNoiseMetric.success)
                    resultFile << "SvgfResizedRecoveredHighFrequencyResidual="
                               << m_SvgfResizedRecoveredNoiseMetric.meanAbsoluteResidual
                               << '\n';
                else if (!m_SvgfResizedRecoveredNoiseMetric.error.empty())
                    resultFile << "SvgfResizedRecoveredNoiseMetricError="
                               << m_SvgfResizedRecoveredNoiseMetric.error << '\n';
                if (m_SvgfResizeRecoveryComparison.success)
                    resultFile << "SvgfResizeRecoveryDifferentPixels="
                               << m_SvgfResizeRecoveryComparison.differentPixelCount
                               << '\n'
                               << "SvgfResizeRecoveryRmse="
                               << m_SvgfResizeRecoveryComparison.rmse << '\n';
            }
            resultFile << "SvgfSceneFirstCapture="
                       << m_SvgfSceneFirstCapturePath.string() << '\n'
                       << "SvgfSceneRecoveredCapture="
                       << m_SvgfSceneRecoveredCapturePath.string() << '\n';
            if (m_SvgfSceneFirstNoiseMetric.success)
                resultFile << "SvgfSceneFirstHighFrequencyResidual="
                           << m_SvgfSceneFirstNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfSceneFirstNoiseMetric.error.empty())
                resultFile << "SvgfSceneFirstNoiseMetricError="
                           << m_SvgfSceneFirstNoiseMetric.error << '\n';
            if (m_SvgfSceneRecoveredNoiseMetric.success)
                resultFile << "SvgfSceneRecoveredHighFrequencyResidual="
                           << m_SvgfSceneRecoveredNoiseMetric.meanAbsoluteResidual
                           << '\n';
            else if (!m_SvgfSceneRecoveredNoiseMetric.error.empty())
                resultFile << "SvgfSceneRecoveredNoiseMetricError="
                           << m_SvgfSceneRecoveredNoiseMetric.error << '\n';
            if (m_SvgfSceneRecoveryComparison.success)
                resultFile << "SvgfSceneRecoveryDifferentPixels="
                           << m_SvgfSceneRecoveryComparison.differentPixelCount
                           << '\n'
                           << "SvgfSceneRecoveryRmse="
                           << m_SvgfSceneRecoveryComparison.rmse << '\n';
        }
        if (m_RenderPathSmokeResizedWidth != 0)
        {
            resultFile << "ResizedCapture="
                       << m_RenderPathSmokeResizedCapturePath.string() << '\n'
                       << "ResizedWidth=" << m_RenderPathSmokeResizedWidth
                       << '\n'
                       << "ResizedHeight=" << m_RenderPathSmokeResizedHeight
                       << '\n';
        }
    }

    if (passed)
    {
        CH_CORE_INFO("Render path smoke test PASSED: {}", reason);
    }
    else
    {
        CH_CORE_ERROR("Render path smoke test FAILED: {}", reason);
    }
    CH_CORE_INFO("Render path smoke test result: {}", resultPath.string());

    m_RenderPathSmokeState = RenderPathSmokeState::Finished;
    Application::Get().Close(passed ? 0 : 1);
}

void EditorAutomationController::UpdateRenderPathSmokeTest(
    EditorCamera& camera, Scene* scene, RenderPath* activePath,
    bool sceneReady, bool sceneFailed, RenderFlags& renderFlags)
{
    if (m_RenderPathSmokeState == RenderPathSmokeState::Disabled ||
        m_RenderPathSmokeState == RenderPathSmokeState::Finished)
    {
        return;
    }

    ++m_RenderPathSmokeStateFrameCount;
    if (m_RenderPathSmokeStateFrameCount > 900)
    {
        FinishRenderPathSmokeTest(
            false, "timed out while waiting for the current test phase");
        return;
    }

    if (sceneFailed)
    {
        FinishRenderPathSmokeTest(false, "benchmark scene failed to load");
        return;
    }

    const bool ready =
        IsReadyForCapture(scene, activePath, sceneReady, true);
    const RenderPathType targetPath =
        m_RenderPathSmokePaths[m_RenderPathSmokePathIndex];

    switch (m_RenderPathSmokeState)
    {
        case RenderPathSmokeState::WaitingForScene:
        {
            if (!ready)
            {
                return;
            }

            RequestCurrentRenderPath();
            return;
        }
        case RenderPathSmokeState::WaitingForPath:
        {
            if (!activePath || activePath->GetType() != targetPath || !ready)
            {
                return;
            }

            m_RenderPathSmokeState = RenderPathSmokeState::WarmingUp;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: {} ready; warming up",
                         RenderPathTypeToString(targetPath));
            return;
        }
        case RenderPathSmokeState::WarmingUp:
        {
            if (!activePath || activePath->GetType() != targetPath)
            {
                FinishRenderPathSmokeTest(
                    false, "active render path changed during warm-up");
                return;
            }
            if (!ready)
            {
                return;
            }

            const uint32_t WarmupFrameCount =
                m_Options.svgfSmokeMode != SvgfSmokeMode::None &&
                        targetPath == RenderPathType::Hybrid
                    ? SvgfSmokeWarmupFrames(m_Options.svgfSmokeMode)
                    : 8u;
            ++m_RenderPathSmokeWarmupFrameCount;
            if (m_RenderPathSmokeWarmupFrameCount < WarmupFrameCount)
            {
                return;
            }

            if (m_Options.svgfSmokeMode != SvgfSmokeMode::None &&
                targetPath == RenderPathType::Hybrid)
            {
                if (!GraphMatchesSvgfSmokeMode(activePath->GetRenderGraph(),
                                               m_Options.svgfSmokeMode))
                {
                    FinishRenderPathSmokeTest(
                        false,
                        "Hybrid SVGF graph has unexpected resources");
                    return;
                }
                if (m_Options.svgfSmokeMode != SvgfSmokeMode::SpatialOnly &&
                    !HasCompleteSvgfHistory(*activePath))
                {
                    FinishRenderPathSmokeTest(
                        false, "Hybrid SVGF history did not warm up");
                    return;
                }
            }

            if (!Renderer::Get().RequestFrameCapture(
                    m_RenderPathSmokeCapturePaths[
                        m_RenderPathSmokePathIndex]))
            {
                FinishRenderPathSmokeTest(
                    false, "render path capture request was rejected");
                return;
            }

            m_RenderPathSmokeState = RenderPathSmokeState::WaitingForCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: {} capture requested",
                         RenderPathTypeToString(targetPath));
            return;
        }
        case RenderPathSmokeState::WaitingForCapture:
        {
            if (!activePath || activePath->GetType() != targetPath)
            {
                FinishRenderPathSmokeTest(
                    false, "active render path changed before capture completed");
                return;
            }

            const std::filesystem::path& capturePath =
                m_RenderPathSmokeCapturePaths[m_RenderPathSmokePathIndex];
            if (!std::filesystem::exists(capturePath))
            {
                return;
            }

            std::error_code fileError;
            const uintmax_t captureSize =
                std::filesystem::file_size(capturePath, fileError);
            if (fileError || captureSize == 0)
            {
                FinishRenderPathSmokeTest(
                    false, "render path capture file is empty or unreadable");
                return;
            }
            m_RenderPathSmokeCaptureSizes[m_RenderPathSmokePathIndex] =
                captureSize;

            ImageComparisonResult comparison;
            if (m_RenderPathSmokePathIndex == 0)
            {
                comparison = ComparePngFiles(
                    capturePath.string(), capturePath.string());
            }
            else
            {
                comparison = ComparePngFiles(
                    m_RenderPathSmokeCapturePaths[0].string(),
                    capturePath.string());
            }
            if (!comparison.success)
            {
                FinishRenderPathSmokeTest(false, comparison.error);
                return;
            }
            if (!HasVisibleScenePixels(capturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "render path capture contains no visible scene");
                return;
            }
            if (m_Options.texturedSceneSmokeTest)
            {
                std::string colorError;
                if (!HasTextureFixtureQuadrantColors(capturePath, colorError))
                {
                    FinishRenderPathSmokeTest(false, colorError);
                    return;
                }
            }
            m_RenderPathSmokeComparisons[m_RenderPathSmokePathIndex] =
                comparison;

            CH_CORE_INFO(
                "Render path smoke: {} captured ({} bytes)",
                RenderPathTypeToString(targetPath), captureSize);

            if (m_Options.svgfToggleSmokeTest &&
                targetPath == RenderPathType::Hybrid)
            {
                m_SvgfSwitchIndex = 0;
                RequestSvgfSmokeSwitch(activePath, renderFlags);
                return;
            }

            if (m_RenderPathSmokePathIndex + 1 ==
                m_RenderPathSmokePaths.size())
            {
                const VkExtent2D extent =
                    Application::Get().GetContext()->GetSwapChainExtent();
                m_RenderPathSmokeOriginalWidth = extent.width;
                m_RenderPathSmokeOriginalHeight = extent.height;
                glfwSetWindowSize(
                    Application::Get().GetWindow().GetNativeWindow(),
                    1280, 720);
                m_RenderPathSmokeState = RenderPathSmokeState::WaitingForResize;
                m_RenderPathSmokeStateFrameCount = 0;
                CH_CORE_INFO("Render path smoke: requested window resize");
                return;
            }

            ++m_RenderPathSmokePathIndex;
            RequestCurrentRenderPath();
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfSwitch:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;

            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(
                    m_SvgfSwitchModes[m_SvgfSwitchIndex]))
                return;

            const SvgfSmokeMode mode = m_SvgfSwitchModes[m_SvgfSwitchIndex];
            if (!GraphMatchesSvgfSmokeMode(activePath->GetRenderGraph(), mode))
            {
                FinishRenderPathSmokeTest(
                    false, "Hybrid SVGF graph did not match switched mode");
                return;
            }
            if (mode != SvgfSmokeMode::SpatialOnly &&
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "switched SVGF history did not warm up");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfSwitchCapturePaths[m_SvgfSwitchIndex]))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF switch capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfSwitchCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfSwitchCapture:
        {
            const std::filesystem::path& capturePath =
                m_SvgfSwitchCapturePaths[m_SvgfSwitchIndex];
            if (!std::filesystem::exists(capturePath))
                return;

            std::error_code fileError;
            const uintmax_t captureSize =
                std::filesystem::file_size(capturePath, fileError);
            if (fileError || captureSize == 0 ||
                !HasVisibleScenePixels(capturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "switched SVGF capture has no visible scene");
                return;
            }
            m_SvgfSwitchCaptureSizes[m_SvgfSwitchIndex] = captureSize;
            ImageHighFrequencyResult metric =
                AnalyzeBoxRedFace(capturePath, BoxRedFaceRegion);
            m_SvgfSwitchNoiseMetrics[m_SvgfSwitchIndex] = metric;
            if (!metric.success)
                CH_CORE_WARN("Render path smoke: {} noise metric unavailable: {}",
                             SvgfSmokeModeName(
                                 m_SvgfSwitchModes[m_SvgfSwitchIndex]),
                             metric.error);
            CH_CORE_INFO("Render path smoke: {} captured ({} bytes)",
                         SvgfSmokeModeName(
                             m_SvgfSwitchModes[m_SvgfSwitchIndex]),
                         captureSize);

            if (++m_SvgfSwitchIndex < m_SvgfSwitchModes.size())
            {
                RequestSvgfSmokeSwitch(activePath, renderFlags);
                return;
            }
            activePath->InvalidateHistory();
            if (HasAnySvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF history remained usable after invalidation");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(m_SvgfResetCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF reset capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfResetCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfResetCapture:
        {
            if (!std::filesystem::exists(m_SvgfResetCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid)
            {
                FinishRenderPathSmokeTest(
                    false, "Hybrid path changed during SVGF reset capture");
                return;
            }
            if (!HasVisibleScenePixels(m_SvgfResetCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF reset capture has no visible scene");
                return;
            }
            m_SvgfResetNoiseMetric =
                AnalyzeBoxRedFace(m_SvgfResetCapturePath, BoxRedFaceRegion);
            if (!HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF history did not restart after reset frame");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WarmingUpSvgfRecovery;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfRecovery:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;
            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(SvgfSmokeMode::TemporalAndSpatial))
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfRecoveredCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF recovery capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfRecoveredCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfRecoveredCapture:
        {
            if (!std::filesystem::exists(m_SvgfRecoveredCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfRecoveredCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF recovered frame or history is invalid");
                return;
            }
            m_SvgfRecoveredNoiseMetric =
                AnalyzeBoxRedFace(m_SvgfRecoveredCapturePath,
                                  BoxRedFaceRegion);
            ChimeraAABB bounds;
            if (!scene || !scene->TryGetWorldBounds(bounds))
            {
                FinishRenderPathSmokeTest(
                    false, "scene bounds unavailable for SVGF camera cut");
                return;
            }
            const glm::vec3 previousPosition = camera.GetPosition();
            camera.FrameBounds(bounds);
            m_SvgfCameraCutDistance =
                glm::distance(previousPosition, camera.GetPosition());
            if (m_SvgfCameraCutDistance < 1.0f)
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF camera cut did not move far enough");
                return;
            }
            activePath->InvalidateHistory();
            if (HasAnySvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF history remained usable after camera cut");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfCameraCutCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF camera-cut capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfCameraCutCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: SVGF camera cut moved {:.2f} units",
                         m_SvgfCameraCutDistance);
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfCameraCutCapture:
        {
            if (!std::filesystem::exists(m_SvgfCameraCutCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfCameraCutCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF camera-cut first frame or history is invalid");
                return;
            }
            m_SvgfCameraCutNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfCameraCutCapturePath, FramedBoxRedFaceRegion);
            m_RenderPathSmokeState =
                RenderPathSmokeState::WarmingUpSvgfCameraRecovery;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfCameraRecovery:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;
            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(SvgfSmokeMode::TemporalAndSpatial))
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfCameraRecoveredCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF camera-recovery capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfCameraRecoveredCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfCameraRecoveredCapture:
        {
            if (!std::filesystem::exists(m_SvgfCameraRecoveredCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfCameraRecoveredCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF camera-recovered frame or history is invalid");
                return;
            }
            m_SvgfCameraRecoveredNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfCameraRecoveredCapturePath, FramedBoxRedFaceRegion);
            m_SvgfCameraRecoveryComparison = ComparePngFiles(
                m_SvgfCameraCutCapturePath.string(),
                m_SvgfCameraRecoveredCapturePath.string());
            if (!m_SvgfCameraRecoveryComparison.success)
            {
                FinishRenderPathSmokeTest(
                    false, m_SvgfCameraRecoveryComparison.error);
                return;
            }
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            m_SvgfOriginalWidth = extent.width;
            m_SvgfOriginalHeight = extent.height;
            glfwSetWindowSize(
                Application::Get().GetWindow().GetNativeWindow(), 1280, 720);
            m_RenderPathSmokeState = RenderPathSmokeState::WaitingForSvgfResize;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: requested Hybrid SVGF resize");
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfResize:
        {
            int framebufferWidth = 0;
            int framebufferHeight = 0;
            glfwGetFramebufferSize(
                Application::Get().GetWindow().GetNativeWindow(),
                &framebufferWidth, &framebufferHeight);
            if (framebufferWidth <= 0 || framebufferHeight <= 0)
                return;
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (extent.width == m_SvgfOriginalWidth &&
                extent.height == m_SvgfOriginalHeight)
                return;
            if (extent.width != static_cast<uint32_t>(framebufferWidth) ||
                extent.height != static_cast<uint32_t>(framebufferHeight))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                HasAnySvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "old SVGF history remained usable after resize");
                return;
            }
            m_SvgfResizedWidth = extent.width;
            m_SvgfResizedHeight = extent.height;
            if (!Renderer::Get().RequestFrameCapture(m_SvgfResizedCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF resized first-frame capture was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfResizedCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: capturing first Hybrid SVGF {}x{} frame",
                         extent.width, extent.height);
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfResizedCapture:
        {
            if (!std::filesystem::exists(m_SvgfResizedCapturePath))
                return;
            int pngWidth = 0;
            int pngHeight = 0;
            int channels = 0;
            if (!stbi_info(m_SvgfResizedCapturePath.string().c_str(),
                           &pngWidth, &pngHeight, &channels) ||
                pngWidth != static_cast<int>(m_SvgfResizedWidth) ||
                pngHeight != static_cast<int>(m_SvgfResizedHeight) ||
                !activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfResizedCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF resized first frame or new history is invalid");
                return;
            }
            m_SvgfResizedNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfResizedCapturePath, ResizedFramedBoxRedFaceRegion);
            m_RenderPathSmokeState =
                RenderPathSmokeState::WarmingUpSvgfResizeRecovery;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfResizeRecovery:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;
            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(SvgfSmokeMode::TemporalAndSpatial))
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfResizedRecoveredCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF resized recovery capture was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfResizedRecoveredCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfResizedRecoveredCapture:
        {
            if (!std::filesystem::exists(m_SvgfResizedRecoveredCapturePath))
                return;
            int pngWidth = 0;
            int pngHeight = 0;
            int channels = 0;
            if (!stbi_info(m_SvgfResizedRecoveredCapturePath.string().c_str(),
                           &pngWidth, &pngHeight, &channels) ||
                pngWidth != static_cast<int>(m_SvgfResizedWidth) ||
                pngHeight != static_cast<int>(m_SvgfResizedHeight) ||
                !activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfResizedRecoveredCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF resized recovered frame or history is invalid");
                return;
            }
            m_SvgfResizedRecoveredNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfResizedRecoveredCapturePath,
                ResizedFramedBoxRedFaceRegion);
            m_SvgfResizeRecoveryComparison = ComparePngFiles(
                m_SvgfResizedCapturePath.string(),
                m_SvgfResizedRecoveredCapturePath.string());
            if (!m_SvgfResizeRecoveryComparison.success)
            {
                FinishRenderPathSmokeTest(
                    false, m_SvgfResizeRecoveryComparison.error);
                return;
            }
            glfwSetWindowSize(
                Application::Get().GetWindow().GetNativeWindow(),
                static_cast<int>(m_SvgfOriginalWidth),
                static_cast<int>(m_SvgfOriginalHeight));
            m_RenderPathSmokeState = RenderPathSmokeState::WaitingForSvgfRestore;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: restoring original window extent");
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfRestore:
        {
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (extent.width != m_SvgfOriginalWidth ||
                extent.height != m_SvgfOriginalHeight || !ready)
                return;
            m_RenderPathSmokeState =
                RenderPathSmokeState::WarmingUpSvgfBeforeSceneReplacement;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfBeforeSceneReplacement:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;
            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(SvgfSmokeMode::TemporalAndSpatial))
                return;
            if (!HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF history did not recover before scene replacement");
                return;
            }
            ResourceManager::Get().ClearScene();
            ResourceManager::Get().LoadScene(
                Application::Get().GetSpecification().AssetDir +
                "models/smoke_test/Box.gltf");
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfReplacementScene;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: requested Hybrid scene replacement and Box reload");
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfReplacementScene:
        {
            // Model integration calls OnSceneUpdated before this update, so
            // capture the first non-empty frame while the graph is still dirty.
            if (!scene || scene->GetEntities().empty() ||
                ResourceManager::Get().HasPendingModelLoads())
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                activePath->IsReadyForCapture() ||
                HasAnySvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "replacement scene did not request a fresh SVGF graph");
                return;
            }
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfSceneFirstCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF replacement-scene first capture was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfSceneFirstCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            CH_CORE_INFO("Render path smoke: capturing first non-empty Hybrid replacement-scene frame");
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfSceneFirstCapture:
        {
            if (!std::filesystem::exists(m_SvgfSceneFirstCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfSceneFirstCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF replacement-scene first frame or history is invalid");
                return;
            }
            m_SvgfSceneFirstNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfSceneFirstCapturePath, FramedBoxRedFaceRegion);
            m_RenderPathSmokeState =
                RenderPathSmokeState::WarmingUpSvgfSceneRecovery;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WarmingUpSvgfSceneRecovery:
        {
            if (!ready || !activePath ||
                activePath->GetType() != RenderPathType::Hybrid)
                return;
            if (++m_RenderPathSmokeWarmupFrameCount <
                SvgfSmokeWarmupFrames(SvgfSmokeMode::TemporalAndSpatial))
                return;
            if (!Renderer::Get().RequestFrameCapture(
                    m_SvgfSceneRecoveredCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF replacement-scene recovery capture was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForSvgfSceneRecoveredCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForSvgfSceneRecoveredCapture:
        {
            if (!std::filesystem::exists(m_SvgfSceneRecoveredCapturePath))
                return;
            if (!activePath || activePath->GetType() != RenderPathType::Hybrid ||
                !HasVisibleScenePixels(m_SvgfSceneRecoveredCapturePath) ||
                !HasCompleteSvgfHistory(*activePath))
            {
                FinishRenderPathSmokeTest(
                    false, "SVGF replacement-scene recovered frame or history is invalid");
                return;
            }
            m_SvgfSceneRecoveredNoiseMetric = AnalyzeBoxRedFace(
                m_SvgfSceneRecoveredCapturePath, FramedBoxRedFaceRegion);
            m_SvgfSceneRecoveryComparison = ComparePngFiles(
                m_SvgfSceneFirstCapturePath.string(),
                m_SvgfSceneRecoveredCapturePath.string());
            if (!m_SvgfSceneRecoveryComparison.success)
            {
                FinishRenderPathSmokeTest(
                    false, m_SvgfSceneRecoveryComparison.error);
                return;
            }
            ++m_RenderPathSmokePathIndex;
            RequestCurrentRenderPath();
            return;
        }
        case RenderPathSmokeState::WaitingForResize:
        {
            int framebufferWidth = 0;
            int framebufferHeight = 0;
            glfwGetFramebufferSize(
                Application::Get().GetWindow().GetNativeWindow(),
                &framebufferWidth, &framebufferHeight);
            if (framebufferWidth <= 0 || framebufferHeight <= 0)
                return;

            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (extent.width == m_RenderPathSmokeOriginalWidth &&
                extent.height == m_RenderPathSmokeOriginalHeight)
                return;
            if (extent.width != static_cast<uint32_t>(framebufferWidth) ||
                extent.height != static_cast<uint32_t>(framebufferHeight) ||
                !ready)
                return;

            m_RenderPathSmokeResizedWidth = extent.width;
            m_RenderPathSmokeResizedHeight = extent.height;
            m_RenderPathSmokeWarmupFrameCount = 0;
            m_RenderPathSmokeStateFrameCount = 0;
            m_RenderPathSmokeState = RenderPathSmokeState::WarmingUpResized;
            CH_CORE_INFO("Render path smoke: swapchain resized to {}x{}",
                         extent.width, extent.height);
            return;
        }
        case RenderPathSmokeState::WarmingUpResized:
        {
            if (!ready || !activePath || activePath->GetType() != targetPath)
                return;

            if (++m_RenderPathSmokeWarmupFrameCount < 8)
                return;

            if (!Renderer::Get().RequestFrameCapture(
                    m_RenderPathSmokeResizedCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "resized frame capture request was rejected");
                return;
            }
            m_RenderPathSmokeState =
                RenderPathSmokeState::WaitingForResizedCapture;
            m_RenderPathSmokeStateFrameCount = 0;
            return;
        }
        case RenderPathSmokeState::WaitingForResizedCapture:
        {
            if (!std::filesystem::exists(m_RenderPathSmokeResizedCapturePath))
                return;

            int pngWidth = 0;
            int pngHeight = 0;
            int channels = 0;
            if (!stbi_info(m_RenderPathSmokeResizedCapturePath.string().c_str(),
                           &pngWidth, &pngHeight, &channels) ||
                pngWidth != static_cast<int>(m_RenderPathSmokeResizedWidth) ||
                pngHeight != static_cast<int>(m_RenderPathSmokeResizedHeight))
            {
                FinishRenderPathSmokeTest(
                    false, "resized capture does not match swapchain extent");
                return;
            }
            if (!HasVisibleScenePixels(m_RenderPathSmokeResizedCapturePath))
            {
                FinishRenderPathSmokeTest(
                    false, "resized capture contains no visible scene");
                return;
            }

            FinishRenderPathSmokeTest(
                true,
                m_Options.svgfSmokeMode != SvgfSmokeMode::None
                    ? "SVGF graph and all render-path captures passed"
                    : "Forward, Hybrid, RayTracing, and resized RayTracing rendered valid captures");
            return;
        }
        case RenderPathSmokeState::Disabled:
        case RenderPathSmokeState::Finished:
            return;
    }
}

void EditorAutomationController::InitializeHybridMultiObjectSmokeTest()
{
    m_HybridMultiObjectOutputDirectory =
        MakeSmokeOutputDirectory(m_Options.hybridQualitySmokeTest
                                     ? "hybrid-quality-results"
                                     : "hybrid-multi-object-results");
    for (size_t index = 0; index < m_HybridMultiObjectModes.size(); ++index)
    {
        const std::string mode =
            HybridSmokeDisplayModeName(m_HybridMultiObjectModes[index]);
        m_HybridMultiObjectStillPaths[index] =
            m_HybridMultiObjectOutputDirectory / ("still-" + mode + ".png");
        m_HybridMultiObjectMovingPaths[index] =
            m_HybridMultiObjectOutputDirectory / ("moving-" + mode + ".png");
    }
    m_HybridQualityNoSvgfPaths = {
        m_HybridMultiObjectOutputDirectory / "still-final-no-svgf.png",
        m_HybridMultiObjectOutputDirectory / "still-reflection-no-svgf.png"};

    std::error_code directoryError;
    std::filesystem::create_directories(
        m_HybridMultiObjectOutputDirectory, directoryError);
    if (directoryError)
    {
        CH_CORE_ERROR("Hybrid multi-object smoke could not create {}: {}",
                      m_HybridMultiObjectOutputDirectory.string(),
                      directoryError.message());
        m_HybridMultiObjectState = HybridMultiObjectState::Finished;
        Application::Get().Close(1);
        return;
    }
    m_HybridMultiObjectState = HybridMultiObjectState::WaitingForScene;
    CH_CORE_INFO("Hybrid multi-object smoke started; output: {}",
                 m_HybridMultiObjectOutputDirectory.string());
}

void EditorAutomationController::FinishHybridMultiObjectSmokeTest(
    bool passed, const std::string& reason, const EditorCamera* camera,
    const Scene* scene)
{
    const std::filesystem::path resultPath =
        m_HybridMultiObjectOutputDirectory / "result.txt";
    std::ofstream resultFile(resultPath);
    if (resultFile)
    {
        const auto& properties =
            Application::Get().GetContext()->GetDeviceProperties();
        const VkExtent2D extent =
            Application::Get().GetContext()->GetSwapChainExtent();
        resultFile << (passed ? "PASS" : "FAIL") << '\n'
                   << "reason=" << reason << '\n'
                   << "scene=Box.gltf + TextureCoordinateTest.glb\n"
                   << "gpu=" << properties.deviceName << '\n'
                   << "vendorId=" << properties.vendorID << '\n'
                   << "deviceId=" << properties.deviceID << '\n'
                   << "driverVersion=" << properties.driverVersion << '\n'
                   << "width=" << extent.width << '\n'
                   << "height=" << extent.height << '\n'
                   << "renderFlags="
                   << static_cast<uint32_t>(
                          Application::Get().GetFrameContext().RenderFlags)
                   << '\n'
                   << "svgf=temporal-and-spatial\n"
                   << "motion=triangle wave, 0.06 world units per rendered frame, 40-frame period\n";
        if (camera)
            resultFile << "cameraFocalPoint="
                       << camera->GetFocalPoint().x << ','
                       << camera->GetFocalPoint().y << ','
                       << camera->GetFocalPoint().z << '\n'
                       << "cameraDistance=" << camera->GetDistance() << '\n'
                       << "cameraPitch=" << camera->GetPitch() << '\n'
                       << "cameraYaw=" << camera->GetYaw() << '\n'
                       << "cameraFov=" << camera->GetFOV() << '\n';
        if (scene)
        {
            resultFile << "entityCount=" << scene->GetEntities().size() << '\n';
            for (size_t index = 0; index < scene->GetEntities().size(); ++index)
            {
                const Entity& entity = scene->GetEntities()[index];
                resultFile << "entity[" << index << "].name=" << entity.name
                           << '\n'
                           << "entity[" << index << "].position="
                           << entity.transform.position.x << ','
                           << entity.transform.position.y << ','
                           << entity.transform.position.z << '\n'
                           << "entity[" << index << "].rotation="
                           << entity.transform.rotation.x << ','
                           << entity.transform.rotation.y << ','
                           << entity.transform.rotation.z << '\n'
                           << "entity[" << index << "].scale="
                           << entity.transform.scale.x << ','
                           << entity.transform.scale.y << ','
                           << entity.transform.scale.z << '\n';
            }
            if (!scene->GetLights().empty())
            {
                const Light& light = scene->GetLights().front();
                resultFile << "lightDirection=" << light.direction.x << ','
                           << light.direction.y << ',' << light.direction.z << '\n'
                           << "lightColor=" << light.color.x << ','
                           << light.color.y << ',' << light.color.z << '\n'
                           << "lightIntensity=" << light.color.a << '\n';
            }
        }
        for (size_t index = 0; index < m_HybridMultiObjectModes.size(); ++index)
        {
            const char* mode =
                HybridSmokeDisplayModeName(m_HybridMultiObjectModes[index]);
            resultFile << "still." << mode << '='
                       << m_HybridMultiObjectStillPaths[index].string() << '\n'
                       << "moving." << mode << '='
                       << m_HybridMultiObjectMovingPaths[index].string() << '\n';
        }
        if (m_Options.hybridQualitySmokeTest)
        {
            resultFile << "quality.noSvgfFinal="
                       << m_HybridQualityNoSvgfPaths[0].string() << '\n'
                       << "quality.noSvgfReflection="
                       << m_HybridQualityNoSvgfPaths[1].string() << '\n'
                       << "quality.finalDifference="
                       << (m_HybridMultiObjectOutputDirectory /
                           "svgf-final-difference.png").string() << '\n'
                       << "quality.reflectionDifference="
                       << (m_HybridMultiObjectOutputDirectory /
                           "svgf-reflection-difference.png").string() << '\n'
                       << "quality.boxRedFaceRegion=730,415,65,55\n"
                       << "quality.reflectionFloorRegion=600,430,60,35\n";
            if (m_HybridQualityFilteredNoise.success &&
                m_HybridQualityRawNoise.success)
                resultFile << "quality.filteredRedFaceResidual="
                           << m_HybridQualityFilteredNoise.meanAbsoluteResidual
                           << '\n'
                           << "quality.rawRedFaceResidual="
                           << m_HybridQualityRawNoise.meanAbsoluteResidual
                           << '\n';
            if (m_HybridQualityFinalDifference.success)
                resultFile << "quality.finalOnOffRmse="
                           << m_HybridQualityFinalDifference.rmse << '\n';
            if (m_HybridQualityReflectionDifference.success)
                resultFile << "quality.reflectionOnOffRmse="
                           << m_HybridQualityReflectionDifference.rmse << '\n';
            if (m_HybridQualityFilteredReflectionFloor.success &&
                m_HybridQualityRawReflectionFloor.success)
            {
                resultFile << "quality.filteredReflectionFloorMeanRgb=";
                for (double channel : m_HybridQualityFilteredReflectionFloor.meanRgb)
                    resultFile << channel << ',';
                resultFile << '\n' << "quality.rawReflectionFloorMeanRgb=";
                for (double channel : m_HybridQualityRawReflectionFloor.meanRgb)
                    resultFile << channel << ',';
                resultFile << '\n';
            }
            resultFile << "quality.scope=flat-region noise and paired images; inspect checkerboard, shadow edge, and moving trails manually\n";
        }
        if (m_HybridMultiObjectFinalComparison.success)
            resultFile << "finalDifferentPixels="
                       << m_HybridMultiObjectFinalComparison.differentPixelCount
                       << '\n'
                       << "finalRmse="
                       << m_HybridMultiObjectFinalComparison.rmse << '\n';
    }

    if (passed)
        CH_CORE_INFO("Hybrid multi-object smoke PASSED: {}", reason);
    else
        CH_CORE_ERROR("Hybrid multi-object smoke FAILED: {}", reason);
    CH_CORE_INFO("Hybrid multi-object result: {}", resultPath.string());
    m_HybridMultiObjectMoving = false;
    m_HybridMultiObjectState = HybridMultiObjectState::Finished;
    Application::Get().Close(passed ? 0 : 1);
}

void EditorAutomationController::UpdateHybridMultiObjectSmokeTest(
    EditorCamera& camera, Scene* scene, RenderPath* activePath,
    bool sceneReady, bool sceneFailed, RenderFlags& renderFlags,
    DisplayMode& displayMode)
{
    if (m_HybridMultiObjectState == HybridMultiObjectState::Disabled ||
        m_HybridMultiObjectState == HybridMultiObjectState::Finished)
        return;

    if (++m_HybridMultiObjectStateFrames > 900 || sceneFailed)
    {
        FinishHybridMultiObjectSmokeTest(
            false, sceneFailed ? "scene failed to load" : "test phase timed out",
            &camera, scene);
        return;
    }

    const bool ready =
        IsReadyForCapture(scene, activePath, sceneReady, true) &&
        activePath->GetType() == RenderPathType::Hybrid;
    switch (m_HybridMultiObjectState)
    {
        case HybridMultiObjectState::WaitingForScene:
        {
            if (!ready || scene->GetEntities().size() != 2)
                return;
            bool foundBox = false;
            bool foundCard = false;
            for (size_t index = 0; index < scene->GetEntities().size(); ++index)
            {
                const std::string& name = scene->GetEntities()[index].name;
                if (name == "Box.gltf")
                {
                    m_HybridMultiObjectBoxIndex = index;
                    foundBox = true;
                }
                else if (name == "TextureCoordinateTest.glb")
                {
                    m_HybridMultiObjectCardIndex = index;
                    foundCard = true;
                }
            }
            if (!foundBox || !foundCard)
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "expected Box and texture card were not loaded",
                    &camera, scene);
                return;
            }
            scene->UpdateEntityTRS(
                static_cast<uint32_t>(m_HybridMultiObjectBoxIndex),
                {-0.4f, -0.15f, 0.0f}, {0.0f, 0.0f, 0.0f},
                {1.0f, 1.0f, 1.0f});
            scene->UpdateEntityTRS(
                static_cast<uint32_t>(m_HybridMultiObjectCardIndex),
                {0.0f, -1.15f, 0.0f}, {-90.0f, 0.0f, 0.0f},
                {2.5f, 2.5f, 2.5f});
            // The card's default roughness is above the RT reflection cutoff.
            // Keep its base-color texture, but make this smoke-only floor glossy.
            const Entity& card =
                scene->GetEntities()[m_HybridMultiObjectCardIndex];
            const auto& materials = ResourceManager::Get().GetMaterials();
            for (const Mesh& mesh : card.mesh.model->GetMeshes())
            {
                if (mesh.materialIndex < 0 ||
                    static_cast<size_t>(mesh.materialIndex) >= materials.size())
                    continue;
                GpuMaterial material =
                    materials[mesh.materialIndex]->GetData();
                material.roughness = 0.5f;
                material.metallic = 0.3f;
                material.roughnessTexture = -1;
                material.metallicTexture = -1;
                ResourceManager::Get().UpdateMaterial(
                    static_cast<uint32_t>(mesh.materialIndex), material);
            }
            Light& light = scene->GetMainLight();
            light.direction = glm::vec4(
                glm::normalize(glm::vec3(0.5f, -0.8f, 0.3f)), 0.1f);
            light.color = glm::vec4(1.0f, 0.95f, 0.8f, 5.0f);
            ChimeraAABB bounds;
            if (!scene->TryGetWorldBounds(bounds))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "multi-object world bounds are invalid", &camera,
                    scene);
                return;
            }
            camera.SetYaw(0.0f);
            camera.SetPitch(0.35f);
            camera.FrameBounds(bounds);
            activePath->InvalidateHistory();
            m_HybridMultiObjectState = HybridMultiObjectState::WarmingUp;
            m_HybridMultiObjectStateFrames = 0;
            CH_CORE_INFO("Hybrid multi-object: Box and floor configured; warming history");
            return;
        }
        case HybridMultiObjectState::WarmingUp:
        {
            if (!ready)
                return;
            if (++m_HybridMultiObjectWarmupFrames < 32)
                return;
            if (!HasCompleteSvgfHistory(*activePath))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "SVGF history did not warm up", &camera, scene);
                return;
            }
            m_HybridMultiObjectModeIndex = 0;
            displayMode = m_HybridMultiObjectModes[0];
            if (!Renderer::Get().RequestFrameCapture(
                    m_HybridMultiObjectStillPaths[0]))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "still capture request was rejected", &camera,
                    scene);
                return;
            }
            m_HybridMultiObjectState = HybridMultiObjectState::WaitingForCapture;
            m_HybridMultiObjectStateFrames = 0;
            return;
        }
        case HybridMultiObjectState::WarmingUpNoSvgf:
        {
            if (!ready ||
                activePath->GetRenderGraph().ContainsImage("Refl_Filtered_Final"))
                return;
            if (++m_HybridMultiObjectWarmupFrames < 8)
                return;
            m_HybridQualityNoSvgfIndex = 0;
            displayMode = DisplayMode::Final;
            if (!Renderer::Get().RequestFrameCapture(
                    m_HybridQualityNoSvgfPaths[0]))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "unfiltered final capture request was rejected",
                    &camera, scene);
                return;
            }
            m_HybridMultiObjectState =
                HybridMultiObjectState::WaitingForNoSvgfCapture;
            m_HybridMultiObjectStateFrames = 0;
            return;
        }
        case HybridMultiObjectState::WaitingForNoSvgfCapture:
        {
            const std::filesystem::path& capturePath =
                m_HybridQualityNoSvgfPaths[m_HybridQualityNoSvgfIndex];
            if (!std::filesystem::exists(capturePath)) return;
            int width = 0;
            int height = 0;
            int channels = 0;
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!stbi_info(capturePath.string().c_str(), &width, &height,
                           &channels) ||
                width != static_cast<int>(extent.width) ||
                height != static_cast<int>(extent.height))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "unfiltered capture is missing or wrong-sized",
                    &camera, scene);
                return;
            }
            if (++m_HybridQualityNoSvgfIndex <
                m_HybridQualityNoSvgfPaths.size())
            {
                displayMode = DisplayMode::Reflection;
                if (!Renderer::Get().RequestFrameCapture(
                        m_HybridQualityNoSvgfPaths[1]))
                {
                    FinishHybridMultiObjectSmokeTest(
                        false, "unfiltered reflection capture request was rejected",
                        &camera, scene);
                }
                m_HybridMultiObjectStateFrames = 0;
                return;
            }

            constexpr ImageRegion boxFace{730, 415, 65, 55};
            m_HybridQualityFilteredNoise = AnalyzeBoxRedFace(
                m_HybridMultiObjectStillPaths[0], boxFace);
            m_HybridQualityRawNoise = AnalyzeBoxRedFace(
                m_HybridQualityNoSvgfPaths[0], boxFace);
            constexpr ImageRegion reflectionFloor{600, 430, 60, 35};
            m_HybridQualityFilteredReflectionFloor = AnalyzeHighFrequencyPng(
                m_HybridMultiObjectStillPaths[3].string(), reflectionFloor);
            m_HybridQualityRawReflectionFloor = AnalyzeHighFrequencyPng(
                m_HybridQualityNoSvgfPaths[1].string(), reflectionFloor);
            m_HybridQualityFinalDifference =
                ComparePngFilesAndWriteDifference(
                    m_HybridQualityNoSvgfPaths[0].string(),
                    m_HybridMultiObjectStillPaths[0].string(),
                    (m_HybridMultiObjectOutputDirectory /
                     "svgf-final-difference.png").string(), 2, 8);
            m_HybridQualityReflectionDifference =
                ComparePngFilesAndWriteDifference(
                    m_HybridQualityNoSvgfPaths[1].string(),
                    m_HybridMultiObjectStillPaths[3].string(),
                    (m_HybridMultiObjectOutputDirectory /
                     "svgf-reflection-difference.png").string(), 2, 8);
            if (!m_HybridQualityFilteredNoise.success ||
                !m_HybridQualityRawNoise.success ||
                !m_HybridQualityFilteredReflectionFloor.success ||
                !m_HybridQualityRawReflectionFloor.success ||
                !m_HybridQualityFinalDifference.success ||
                !m_HybridQualityReflectionDifference.success)
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "paired SVGF quality metrics could not be measured",
                    &camera, scene);
                return;
            }
            if (m_HybridQualityRawNoise.meanAbsoluteResidual <= 1.0 ||
                m_HybridQualityFilteredNoise.meanAbsoluteResidual >=
                    m_HybridQualityRawNoise.meanAbsoluteResidual * 0.5)
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "SVGF did not reduce Box flat-face noise",
                    &camera, scene);
                return;
            }
            for (size_t channel = 0; channel < 3; ++channel)
            {
                if (std::abs(
                        m_HybridQualityFilteredReflectionFloor.meanRgb[channel] -
                        m_HybridQualityRawReflectionFloor.meanRgb[channel]) >
                    20.0)
                {
                    FinishHybridMultiObjectSmokeTest(
                        false, "SVGF changed the reflection floor's mean color",
                        &camera, scene);
                    return;
                }
            }
            renderFlags |= RenderFlags_SVGFBit |
                           RenderFlags_SVGFTemporalBit |
                           RenderFlags_SVGFSpatialBit;
            activePath->RequestGraphRebuild();
            displayMode = DisplayMode::Final;
            m_HybridMultiObjectWarmupFrames = 0;
            m_HybridMultiObjectState =
                HybridMultiObjectState::WarmingUpRestored;
            m_HybridMultiObjectStateFrames = 0;
            return;
        }
        case HybridMultiObjectState::WarmingUpRestored:
        {
            if (!ready ||
                !activePath->GetRenderGraph().ContainsImage("Refl_Filtered_Final"))
                return;
            if (++m_HybridMultiObjectWarmupFrames < 32)
                return;
            if (!HasCompleteSvgfHistory(*activePath))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "restored SVGF history did not warm up", &camera,
                    scene);
                return;
            }
            m_HybridMultiObjectMoving = true;
            m_HybridMultiObjectMotionFrames = 0;
            m_HybridMultiObjectState = HybridMultiObjectState::WarmingUpMotion;
            m_HybridMultiObjectStateFrames = 0;
            return;
        }
        case HybridMultiObjectState::WarmingUpMotion:
        {
            if (!ready)
                return;
            if (m_HybridMultiObjectMotionFrames < 4)
                return;
            m_HybridMultiObjectModeIndex = m_HybridMultiObjectModes.size() - 1;
            displayMode = m_HybridMultiObjectModes[m_HybridMultiObjectModeIndex];
            if (!Renderer::Get().RequestFrameCapture(
                    m_HybridMultiObjectMovingPaths[m_HybridMultiObjectModeIndex]))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "moving capture request was rejected", &camera,
                    scene);
                return;
            }
            m_HybridMultiObjectState = HybridMultiObjectState::WaitingForCapture;
            m_HybridMultiObjectStateFrames = 0;
            return;
        }
        case HybridMultiObjectState::WaitingForCapture:
        {
            const auto& paths = m_HybridMultiObjectMoving
                                    ? m_HybridMultiObjectMovingPaths
                                    : m_HybridMultiObjectStillPaths;
            const std::filesystem::path& capturePath =
                paths[m_HybridMultiObjectModeIndex];
            if (!std::filesystem::exists(capturePath))
                return;
            int width = 0;
            int height = 0;
            int channels = 0;
            const VkExtent2D extent =
                Application::Get().GetContext()->GetSwapChainExtent();
            if (!stbi_info(capturePath.string().c_str(), &width, &height,
                           &channels) ||
                width != static_cast<int>(extent.width) ||
                height != static_cast<int>(extent.height) ||
                (m_HybridMultiObjectModeIndex == 0 &&
                 !HasVisibleScenePixels(capturePath)))
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "capture is missing, wrong-sized, or has no final scene",
                    &camera, scene);
                return;
            }
            CH_CORE_INFO("Hybrid multi-object: {} {} captured",
                         m_HybridMultiObjectMoving ? "moving" : "still",
                         HybridSmokeDisplayModeName(
                             m_HybridMultiObjectModes[m_HybridMultiObjectModeIndex]));
            if (!m_HybridMultiObjectMoving)
            {
                if (++m_HybridMultiObjectModeIndex <
                    m_HybridMultiObjectModes.size())
                {
                    displayMode = m_HybridMultiObjectModes[m_HybridMultiObjectModeIndex];
                    if (!Renderer::Get().RequestFrameCapture(
                            m_HybridMultiObjectStillPaths[m_HybridMultiObjectModeIndex]))
                    {
                        FinishHybridMultiObjectSmokeTest(
                            false, "next still capture request was rejected",
                            &camera, scene);
                    }
                    m_HybridMultiObjectStateFrames = 0;
                    return;
                }
                if (m_Options.hybridQualitySmokeTest)
                {
                    renderFlags &= ~(RenderFlags_SVGFBit |
                                     RenderFlags_SVGFTemporalBit |
                                     RenderFlags_SVGFSpatialBit);
                    activePath->RequestGraphRebuild();
                    m_HybridMultiObjectWarmupFrames = 0;
                    m_HybridMultiObjectState =
                        HybridMultiObjectState::WarmingUpNoSvgf;
                }
                else
                {
                    m_HybridMultiObjectMoving = true;
                    m_HybridMultiObjectMotionFrames = 0;
                    m_HybridMultiObjectState =
                        HybridMultiObjectState::WarmingUpMotion;
                }
                m_HybridMultiObjectStateFrames = 0;
                return;
            }
            if (m_HybridMultiObjectModeIndex > 0)
            {
                --m_HybridMultiObjectModeIndex;
                displayMode = m_HybridMultiObjectModes[m_HybridMultiObjectModeIndex];
                if (!Renderer::Get().RequestFrameCapture(
                        m_HybridMultiObjectMovingPaths[m_HybridMultiObjectModeIndex]))
                {
                    FinishHybridMultiObjectSmokeTest(
                        false, "next moving capture request was rejected",
                        &camera, scene);
                }
                m_HybridMultiObjectStateFrames = 0;
                return;
            }
            m_HybridMultiObjectFinalComparison = ComparePngFiles(
                m_HybridMultiObjectStillPaths[0].string(),
                m_HybridMultiObjectMovingPaths[0].string(), 2);
            if (!m_HybridMultiObjectFinalComparison.success ||
                m_HybridMultiObjectFinalComparison.differentPixelCount < 64)
            {
                FinishHybridMultiObjectSmokeTest(
                    false, "moving final image did not differ from still image",
                    &camera, scene);
                return;
            }
            FinishHybridMultiObjectSmokeTest(
                true, "still and moving Hybrid display modes captured",
                &camera, scene);
            return;
        }
        case HybridMultiObjectState::Disabled:
        case HybridMultiObjectState::Finished:
            return;
    }
}

void EditorAutomationController::InitializeHybridBenchmarkSmokeTest()
{
    m_HybridBenchmarkOutputDirectory =
        MakeSmokeOutputDirectory("hybrid-benchmark-results");
    std::error_code directoryError;
    std::filesystem::create_directories(m_HybridBenchmarkOutputDirectory,
                                        directoryError);
    if (directoryError)
    {
        CH_CORE_ERROR("Hybrid benchmark could not create {}: {}",
                      m_HybridBenchmarkOutputDirectory.string(),
                      directoryError.message());
        m_HybridBenchmarkState = HybridBenchmarkState::Finished;
        Application::Get().Close(1);
        return;
    }
    m_HybridBenchmarkState = HybridBenchmarkState::WaitingForScene;
    CH_CORE_INFO("Hybrid benchmark started; output: {}",
                 m_HybridBenchmarkOutputDirectory.string());
}

void EditorAutomationController::FinishHybridBenchmarkSmokeTest(
    bool passed, const std::string& reason, const EditorCamera* camera)
{
    const std::filesystem::path resultPath =
        m_HybridBenchmarkOutputDirectory / "result.txt";
    std::ofstream resultFile(resultPath);
    if (resultFile)
    {
        const auto& properties =
            Application::Get().GetContext()->GetDeviceProperties();
        const VkExtent2D extent =
            Application::Get().GetContext()->GetSwapChainExtent();
        resultFile << (passed ? "PASS" : "FAIL") << '\n'
                   << "reason=" << reason << '\n'
                   << "gpu=" << properties.deviceName << '\n'
                   << "vendorId=" << properties.vendorID << '\n'
                   << "deviceId=" << properties.deviceID << '\n'
                   << "driverVersion=" << properties.driverVersion << '\n'
                   << "rayTracingSupported="
                   << (Application::Get().GetContext()->IsRayTracingSupported()
                           ? "true"
                           : "false")
                   << '\n'
                   << "scene=smoke-test-box-v1\n"
                   << "renderPath=Hybrid\n"
                   << "width=" << extent.width << '\n'
                   << "height=" << extent.height << '\n'
                   << "warmupFrames=60\n"
                   << "captureFrames=180\n"
                   << "temporalSequence=local-halton-and-gpu-seed-v1\n"
                   << "full.renderFlags="
                   << static_cast<uint32_t>(m_HybridBenchmarkFullFlags) << '\n'
                   << "full.topology=" << m_HybridBenchmarkFullTopology
                   << '\n'
                   << "full.rgVmaAllocations="
                   << m_HybridBenchmarkFullAllocationCount << '\n'
                   << "full.rgVmaAllocationBytes="
                   << m_HybridBenchmarkFullAllocationBytes << '\n'
                   << "full.csv="
                   << (m_HybridBenchmarkOutputDirectory / "full.csv").string()
                   << '\n'
                   << "full.renderGraphJson="
                   << (m_HybridBenchmarkOutputDirectory /
                       "full-render-graph.json").string()
                   << '\n'
                   << "minimal.renderFlags="
                   << static_cast<uint32_t>(m_HybridBenchmarkMinimalFlags)
                   << '\n'
                   << "minimal.topology="
                   << m_HybridBenchmarkMinimalTopology << '\n'
                   << "minimal.rgVmaAllocations="
                   << m_HybridBenchmarkMinimalAllocationCount << '\n'
                   << "minimal.rgVmaAllocationBytes="
                   << m_HybridBenchmarkMinimalAllocationBytes << '\n'
                   << "minimal.csv="
                   << (m_HybridBenchmarkOutputDirectory / "minimal.csv").string()
                   << '\n'
                   << "minimal.renderGraphJson="
                   << (m_HybridBenchmarkOutputDirectory /
                       "minimal-render-graph.json").string()
                   << '\n'
                   << "scope=per-pass and RenderGraph GPU timestamps plus CPU-observed frame interval; same Box scene and camera\n";
        if (camera)
        {
            const glm::vec3 focalPoint = camera->GetFocalPoint();
            resultFile << "camera.focalPoint=" << focalPoint.x << ','
                       << focalPoint.y << ',' << focalPoint.z << '\n'
                       << "camera.distance=" << camera->GetDistance() << '\n'
                       << "camera.pitch=" << camera->GetPitch() << '\n'
                       << "camera.yaw=" << camera->GetYaw() << '\n'
                       << "camera.fov=" << camera->GetFOV() << '\n';
        }
    }
    if (passed)
        CH_CORE_INFO("Hybrid benchmark PASSED: {}", reason);
    else
        CH_CORE_ERROR("Hybrid benchmark FAILED: {}", reason);
    CH_CORE_INFO("Hybrid benchmark result: {}", resultPath.string());
    m_HybridBenchmarkState = HybridBenchmarkState::Finished;
    Application::Get().Close(passed ? 0 : 1);
}

void EditorAutomationController::UpdateHybridBenchmarkSmokeTest(
    EditorCamera& camera, Scene* scene, RenderPath* activePath,
    bool sceneReady, bool sceneFailed, RenderFlags& renderFlags)
{
    if (m_HybridBenchmarkState == HybridBenchmarkState::Disabled ||
        m_HybridBenchmarkState == HybridBenchmarkState::Finished)
        return;

    if (++m_HybridBenchmarkStateFrames > 900 || sceneFailed)
    {
        FinishHybridBenchmarkSmokeTest(
            false, sceneFailed ? "scene failed to load" : "benchmark timed out",
            &camera);
        return;
    }

    const bool ready =
        IsReadyForCapture(scene, activePath, sceneReady, true) &&
        activePath->GetType() == RenderPathType::Hybrid;
    const auto exportCsv = [&](const char* filename) -> bool
    {
        BenchmarkCsvMetadata metadata;
        metadata.gpuName =
            Application::Get().GetContext()->GetDeviceProperties().deviceName;
        metadata.renderPath = "Hybrid";
        metadata.scenePreset = "smoke-test-box-v1";
        metadata.width = activePath->GetRenderGraph().GetWidth();
        metadata.height = activePath->GetRenderGraph().GetHeight();
        metadata.renderFlags = static_cast<uint32_t>(renderFlags);
        const RenderGraphDebugSnapshot snapshot =
            activePath->GetRenderGraph().GetDebugSnapshot();
        metadata.topology =
            activePath->GetRenderGraph().GetPassTopologyString();
        metadata.renderGraphPhysicalImageCount = snapshot.physicalImageCount;
        metadata.renderGraphAllocationCount =
            snapshot.physicalAllocationCount;
        metadata.renderGraphAllocationBytes =
            snapshot.physicalAllocationBytes;
        const BenchmarkCsvResult result = WriteBenchmarkCsv(
            activePath->GetBenchmarkRecorder(), metadata,
            m_HybridBenchmarkOutputDirectory / filename);
        if (!result.success)
        {
            CH_CORE_ERROR("Hybrid benchmark CSV export failed: {}",
                          result.error);
            return false;
        }
        const bool fullProfile = std::string_view(filename) == "full.csv";
        const std::filesystem::path graphPath =
            m_HybridBenchmarkOutputDirectory /
            (fullProfile ? "full-render-graph.json"
                         : "minimal-render-graph.json");
        std::ofstream graphFile(graphPath, std::ios::binary);
        if (!graphFile)
        {
            CH_CORE_ERROR("Hybrid benchmark graph export failed: {}",
                          graphPath.string());
            return false;
        }
        graphFile << activePath->GetRenderGraph().ExportDebugSnapshotToJson();
        graphFile.close();
        if (!graphFile.good())
        {
            CH_CORE_ERROR("Hybrid benchmark graph write failed: {}",
                          graphPath.string());
            return false;
        }
        if (fullProfile)
        {
            m_HybridBenchmarkFullTopology = metadata.topology;
            m_HybridBenchmarkFullAllocationCount =
                metadata.renderGraphAllocationCount;
            m_HybridBenchmarkFullAllocationBytes =
                metadata.renderGraphAllocationBytes;
        }
        else
        {
            m_HybridBenchmarkMinimalTopology = metadata.topology;
            m_HybridBenchmarkMinimalAllocationCount =
                metadata.renderGraphAllocationCount;
            m_HybridBenchmarkMinimalAllocationBytes =
                metadata.renderGraphAllocationBytes;
        }
        return result.success;
    };

    switch (m_HybridBenchmarkState)
    {
        case HybridBenchmarkState::WaitingForScene:
            if (!ready) return;
            m_HybridBenchmarkFullFlags = renderFlags;
            activePath->StartBenchmark(60, 180);
            m_HybridBenchmarkState = HybridBenchmarkState::RunningFull;
            m_HybridBenchmarkStateFrames = 0;
            CH_CORE_INFO("Hybrid benchmark: capturing full-effect profile");
            return;
        case HybridBenchmarkState::RunningFull:
            if (!activePath ||
                !activePath->GetBenchmarkRecorder().IsComplete()) return;
            if (!exportCsv("full.csv"))
            {
                FinishHybridBenchmarkSmokeTest(
                    false, "full CSV or graph export failed", &camera);
                return;
            }
            renderFlags = m_HybridBenchmarkMinimalFlags;
            activePath->RequestGraphRebuild();
            m_HybridBenchmarkState =
                HybridBenchmarkState::WaitingForMinimalGraph;
            m_HybridBenchmarkStateFrames = 0;
            CH_CORE_INFO("Hybrid benchmark: switching to minimal-effect profile");
            return;
        case HybridBenchmarkState::WaitingForMinimalGraph:
            if (!ready) return;
            activePath->StartBenchmark(60, 180);
            m_HybridBenchmarkState = HybridBenchmarkState::RunningMinimal;
            m_HybridBenchmarkStateFrames = 0;
            CH_CORE_INFO("Hybrid benchmark: capturing minimal-effect profile");
            return;
        case HybridBenchmarkState::RunningMinimal:
            if (!activePath ||
                !activePath->GetBenchmarkRecorder().IsComplete()) return;
            if (!exportCsv("minimal.csv"))
            {
                FinishHybridBenchmarkSmokeTest(
                    false, "minimal CSV or graph export failed", &camera);
                return;
            }
            FinishHybridBenchmarkSmokeTest(
                true, "full and minimal Hybrid measurements captured",
                &camera);
            return;
        case HybridBenchmarkState::Disabled:
        case HybridBenchmarkState::Finished:
            return;
    }
}

} // namespace Chimera
