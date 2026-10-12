#pragma once

#include "Renderer/Backend/ShaderCommon.h"
#include "Renderer/Capture/ImageComparison.h"
#include "Renderer/Capture/MotionDebugAnalysis.h"
#include "Renderer/Capture/TemporalHistoryAnalysis.h"
#include "Renderer/ChimeraCommon.h"

#include <array>
#include <filesystem>
#include <string>

namespace Chimera
{

class EditorCamera;
class RenderPath;
class Scene;

enum class SvgfSmokeMode
{
    None,
    SpatialOnly,
    TemporalOnly,
    TemporalAndSpatial
};

struct EditorAutomationOptions
{
    bool taaDisocclusionSmokeTest = false;
    bool objectMotionSmokeTest = false;
    bool renderPathSmokeTest = false;
    bool texturedSceneSmokeTest = false;
    bool svgfToggleSmokeTest = false;
    bool hybridMultiObjectSmokeTest = false;
    bool hybridBenchmarkSmokeTest = false;
    bool hybridQualitySmokeTest = false;
    SvgfSmokeMode svgfSmokeMode = SvgfSmokeMode::None;
};

class EditorAutomationController
{
public:
    explicit EditorAutomationController(
        EditorAutomationOptions options = {});

    bool IsActive() const;
    void ConfigureRenderSettings(RenderFlags& renderFlags,
                                 DisplayMode& displayMode,
                                 bool& showControlPanel) const;
    void Initialize();

    // Object motion must be applied before Scene::OnUpdate uploads the frame.
    void UpdateBeforeScene(Scene* scene, RenderPath* activePath,
                           bool sceneReady, bool sceneFailed);

    // Camera cuts must be applied after EditorCamera::OnUpdate preserves the
    // previous matrices used to calculate this frame's motion vectors.
    void UpdateAfterScene(EditorCamera& camera, Scene* scene,
                          RenderPath* activePath, bool sceneReady,
                          bool sceneFailed, RenderFlags& renderFlags,
                          DisplayMode& displayMode);

private:
    enum class TaaDisocclusionSmokeState
    {
        Disabled,
        WaitingForScene,
        WarmingUp,
        WaitingForStableCapture,
        WaitingForMovedCapture,
        WaitingForResize,
        WaitingForResizedCapture,
        WarmingUpAfterResize,
        WaitingForRecoveredCapture,
        WaitingForPathSwitch,
        WaitingForPathCapture,
        WarmingUpAfterPathSwitch,
        WaitingForPathRecoveredCapture,
        WaitingForSceneReset,
        WaitingForSceneCapture,
        WarmingUpAfterSceneReset,
        WaitingForSceneRecoveredCapture,
        WaitingForCameraCutCapture,
        WarmingUpAfterCameraCut,
        WaitingForCameraRecoveredCapture,
        Finished
    };

    enum class ObjectMotionSmokeState
    {
        Disabled,
        WaitingForScene,
        WarmingUp,
        WaitingForBaselineCapture,
        WaitingForMovedCapture,
        WaitingForStoppedCapture,
        Finished
    };

    enum class RenderPathSmokeState
    {
        Disabled,
        WaitingForScene,
        WaitingForPath,
        WarmingUp,
        WaitingForCapture,
        WarmingUpSvgfSwitch,
        WaitingForSvgfSwitchCapture,
        WaitingForSvgfResetCapture,
        WarmingUpSvgfRecovery,
        WaitingForSvgfRecoveredCapture,
        WaitingForSvgfCameraCutCapture,
        WarmingUpSvgfCameraRecovery,
        WaitingForSvgfCameraRecoveredCapture,
        WaitingForSvgfResize,
        WaitingForSvgfResizedCapture,
        WarmingUpSvgfResizeRecovery,
        WaitingForSvgfResizedRecoveredCapture,
        WaitingForSvgfRestore,
        WarmingUpSvgfBeforeSceneReplacement,
        WaitingForSvgfReplacementScene,
        WaitingForSvgfSceneFirstCapture,
        WarmingUpSvgfSceneRecovery,
        WaitingForSvgfSceneRecoveredCapture,
        WaitingForResize,
        WarmingUpResized,
        WaitingForResizedCapture,
        Finished
    };

    enum class HybridMultiObjectState
    {
        Disabled,
        WaitingForScene,
        WarmingUp,
        WarmingUpNoSvgf,
        WaitingForNoSvgfCapture,
        WarmingUpRestored,
        WarmingUpMotion,
        WaitingForCapture,
        Finished
    };

    enum class HybridBenchmarkState
    {
        Disabled,
        WaitingForScene,
        RunningFull,
        WaitingForMinimalGraph,
        RunningMinimal,
        Finished
    };

    void InitializeTaaDisocclusionSmokeTest();
    void UpdateTaaDisocclusionSmokeTest(EditorCamera& camera, Scene* scene,
                                        RenderPath* activePath,
                                        bool sceneReady, bool sceneFailed);
    void FinishTaaDisocclusionSmokeTest(bool passed,
                                        const std::string& reason);
    void InitializeObjectMotionSmokeTest();
    void UpdateObjectMotionSmokeTest(Scene* scene, RenderPath* activePath,
                                     bool sceneReady, bool sceneFailed);
    void FinishObjectMotionSmokeTest(bool passed,
                                     const std::string& reason);
    void InitializeRenderPathSmokeTest();
    void UpdateRenderPathSmokeTest(EditorCamera& camera, Scene* scene,
                                   RenderPath* activePath,
                                   bool sceneReady, bool sceneFailed,
                                   RenderFlags& renderFlags);
    void RequestCurrentRenderPath();
    void RequestSvgfSmokeSwitch(RenderPath* activePath,
                                RenderFlags& renderFlags);
    void FinishRenderPathSmokeTest(bool passed,
                                   const std::string& reason);
    void InitializeHybridMultiObjectSmokeTest();
    void UpdateHybridMultiObjectSmokeTest(EditorCamera& camera, Scene* scene,
                                          RenderPath* activePath,
                                          bool sceneReady, bool sceneFailed,
                                          RenderFlags& renderFlags,
                                          DisplayMode& displayMode);
    void FinishHybridMultiObjectSmokeTest(bool passed,
                                          const std::string& reason,
                                          const EditorCamera* camera,
                                          const Scene* scene);
    void InitializeHybridBenchmarkSmokeTest();
    void UpdateHybridBenchmarkSmokeTest(EditorCamera& camera, Scene* scene,
                                        RenderPath* activePath,
                                        bool sceneReady, bool sceneFailed,
                                        RenderFlags& renderFlags);
    void FinishHybridBenchmarkSmokeTest(bool passed,
                                        const std::string& reason,
                                        const EditorCamera* camera);

private:
    EditorAutomationOptions m_Options;

    TaaDisocclusionSmokeState m_TaaSmokeState =
        TaaDisocclusionSmokeState::Disabled;
    std::filesystem::path m_TaaSmokeOutputDirectory;
    std::filesystem::path m_TaaSmokeStableCapturePath;
    std::filesystem::path m_TaaSmokeMovedCapturePath;
    std::filesystem::path m_TaaSmokeResizedCapturePath;
    std::filesystem::path m_TaaSmokeRecoveredCapturePath;
    std::filesystem::path m_TaaSmokePathFirstCapturePath;
    std::filesystem::path m_TaaSmokePathRecoveredCapturePath;
    std::filesystem::path m_TaaSmokeSceneFirstCapturePath;
    std::filesystem::path m_TaaSmokeSceneRecoveredCapturePath;
    std::filesystem::path m_TaaSmokeCameraCutCapturePath;
    std::filesystem::path m_TaaSmokeCameraRecoveredCapturePath;
    TemporalHistoryDebugStatistics m_TaaSmokeStableStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeMovedStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeResizedStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeRecoveredStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokePathFirstStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokePathRecoveredStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeSceneFirstStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeSceneRecoveredStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeCameraCutStatistics;
    TemporalHistoryDebugStatistics m_TaaSmokeCameraRecoveredStatistics;
    float m_TaaSmokeCameraCutDistance = 0.0f;
    uint32_t m_TaaSmokeOriginalWidth = 0;
    uint32_t m_TaaSmokeOriginalHeight = 0;
    uint32_t m_TaaSmokeWarmupFrameCount = 0;
    uint32_t m_TaaSmokeStateFrameCount = 0;

    ObjectMotionSmokeState m_ObjectMotionSmokeState =
        ObjectMotionSmokeState::Disabled;
    std::filesystem::path m_ObjectMotionSmokeOutputDirectory;
    std::filesystem::path m_ObjectMotionBaselineCapturePath;
    std::filesystem::path m_ObjectMotionMovedCapturePath;
    std::filesystem::path m_ObjectMotionStoppedCapturePath;
    ImageComparisonResult m_ObjectMotionMovedComparison;
    ImageComparisonResult m_ObjectMotionStoppedComparison;
    MotionDebugStatistics m_ObjectMotionMovedStatistics;
    MotionDebugStatistics m_ObjectMotionStoppedStatistics;
    uint32_t m_ObjectMotionSmokeWarmupFrameCount = 0;
    uint32_t m_ObjectMotionSmokeStateFrameCount = 0;

    RenderPathSmokeState m_RenderPathSmokeState =
        RenderPathSmokeState::Disabled;
    std::filesystem::path m_RenderPathSmokeOutputDirectory;
    std::array<RenderPathType, 3> m_RenderPathSmokePaths = {
        RenderPathType::Forward, RenderPathType::Hybrid,
        RenderPathType::RayTracing};
    std::array<std::filesystem::path, 3> m_RenderPathSmokeCapturePaths;
    std::array<uintmax_t, 3> m_RenderPathSmokeCaptureSizes{};
    std::array<ImageComparisonResult, 3> m_RenderPathSmokeComparisons;
    std::array<SvgfSmokeMode, 3> m_SvgfSwitchModes = {
        SvgfSmokeMode::SpatialOnly, SvgfSmokeMode::TemporalOnly,
        SvgfSmokeMode::TemporalAndSpatial};
    std::array<std::filesystem::path, 3> m_SvgfSwitchCapturePaths;
    std::array<uintmax_t, 3> m_SvgfSwitchCaptureSizes{};
    std::array<ImageHighFrequencyResult, 3> m_SvgfSwitchNoiseMetrics;
    size_t m_SvgfSwitchIndex = 0;
    std::filesystem::path m_SvgfResetCapturePath;
    std::filesystem::path m_SvgfRecoveredCapturePath;
    std::filesystem::path m_SvgfCameraCutCapturePath;
    std::filesystem::path m_SvgfCameraRecoveredCapturePath;
    std::filesystem::path m_SvgfResizedCapturePath;
    std::filesystem::path m_SvgfResizedRecoveredCapturePath;
    std::filesystem::path m_SvgfSceneFirstCapturePath;
    std::filesystem::path m_SvgfSceneRecoveredCapturePath;
    ImageHighFrequencyResult m_SvgfResetNoiseMetric;
    ImageHighFrequencyResult m_SvgfRecoveredNoiseMetric;
    ImageHighFrequencyResult m_SvgfCameraCutNoiseMetric;
    ImageHighFrequencyResult m_SvgfCameraRecoveredNoiseMetric;
    ImageHighFrequencyResult m_SvgfResizedNoiseMetric;
    ImageHighFrequencyResult m_SvgfResizedRecoveredNoiseMetric;
    ImageHighFrequencyResult m_SvgfSceneFirstNoiseMetric;
    ImageHighFrequencyResult m_SvgfSceneRecoveredNoiseMetric;
    ImageComparisonResult m_SvgfCameraRecoveryComparison;
    ImageComparisonResult m_SvgfResizeRecoveryComparison;
    ImageComparisonResult m_SvgfSceneRecoveryComparison;
    float m_SvgfCameraCutDistance = 0.0f;
    uint32_t m_SvgfOriginalWidth = 0;
    uint32_t m_SvgfOriginalHeight = 0;
    uint32_t m_SvgfResizedWidth = 0;
    uint32_t m_SvgfResizedHeight = 0;
    std::filesystem::path m_RenderPathSmokeResizedCapturePath;
    uint32_t m_RenderPathSmokeOriginalWidth = 0;
    uint32_t m_RenderPathSmokeOriginalHeight = 0;
    uint32_t m_RenderPathSmokeResizedWidth = 0;
    uint32_t m_RenderPathSmokeResizedHeight = 0;
    size_t m_RenderPathSmokePathIndex = 0;
    uint32_t m_RenderPathSmokeWarmupFrameCount = 0;
    uint32_t m_RenderPathSmokeStateFrameCount = 0;

    HybridMultiObjectState m_HybridMultiObjectState =
        HybridMultiObjectState::Disabled;
    std::filesystem::path m_HybridMultiObjectOutputDirectory;
    std::array<DisplayMode, 5> m_HybridMultiObjectModes = {
        DisplayMode::Final, DisplayMode::Shadow, DisplayMode::AO,
        DisplayMode::Reflection, DisplayMode::GI};
    std::array<std::filesystem::path, 5> m_HybridMultiObjectStillPaths;
    std::array<std::filesystem::path, 5> m_HybridMultiObjectMovingPaths;
    std::array<std::filesystem::path, 2> m_HybridQualityNoSvgfPaths;
    size_t m_HybridQualityNoSvgfIndex = 0;
    ImageHighFrequencyResult m_HybridQualityFilteredNoise;
    ImageHighFrequencyResult m_HybridQualityRawNoise;
    ImageHighFrequencyResult m_HybridQualityFilteredReflectionFloor;
    ImageHighFrequencyResult m_HybridQualityRawReflectionFloor;
    ImageComparisonResult m_HybridQualityFinalDifference;
    ImageComparisonResult m_HybridQualityReflectionDifference;
    ImageComparisonResult m_HybridMultiObjectFinalComparison;
    size_t m_HybridMultiObjectBoxIndex = 0;
    size_t m_HybridMultiObjectCardIndex = 0;
    size_t m_HybridMultiObjectModeIndex = 0;
    uint32_t m_HybridMultiObjectWarmupFrames = 0;
    uint32_t m_HybridMultiObjectStateFrames = 0;
    uint32_t m_HybridMultiObjectMotionFrames = 0;
    bool m_HybridMultiObjectMoving = false;

    HybridBenchmarkState m_HybridBenchmarkState =
        HybridBenchmarkState::Disabled;
    std::filesystem::path m_HybridBenchmarkOutputDirectory;
    uint32_t m_HybridBenchmarkStateFrames = 0;
    RenderFlags m_HybridBenchmarkFullFlags = RenderFlags_None;
    RenderFlags m_HybridBenchmarkMinimalFlags = RenderFlags_LightBit;
    std::string m_HybridBenchmarkFullTopology;
    std::string m_HybridBenchmarkMinimalTopology;
    uint32_t m_HybridBenchmarkFullAllocationCount = 0;
    uint32_t m_HybridBenchmarkMinimalAllocationCount = 0;
    uint64_t m_HybridBenchmarkFullAllocationBytes = 0;
    uint64_t m_HybridBenchmarkMinimalAllocationBytes = 0;
};

} // namespace Chimera
