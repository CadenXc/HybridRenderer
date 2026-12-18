#include "Scene/EditorCamera.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void Require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void TestFiniteReversedDepth()
{
    Chimera::EditorCamera camera(45.0f, 1.0f, 0.1f, 1000.0f);
    camera.SetViewportSize(800.0f, 800.0f);
    const glm::mat4 projection = camera.GetProjection();
    const glm::mat4 invProjection = glm::inverse(projection);
    for (float distance : {0.1f, 5.0f, 501.0f, 600.0f, 999.0f})
    {
        const auto clip = projection * glm::vec4(0.0f, 0.0f, -distance, 1.0f);
        const float rawDepth = clip.z / clip.w;
        Require(rawDepth > 0.0f && rawDepth <= 1.0f,
                "interior geometry cannot use the Reversed-Z clear value");
        if (distance >= 501.0f)
            Require(rawDepth < 1e-4f, "fixture must cover the former sky threshold");
        const auto viewH = invProjection * glm::vec4(0.0f, 0.0f, rawDepth, 1.0f);
        Require(std::abs(-viewH.z / viewH.w - distance) <= 1e-5f * distance,
                "linear depth must recover camera-forward distance");
    }
    const auto farH = invProjection * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    Require(std::abs(farH.w - 0.001f) < 1e-6f,
            "the finite far-plane sample is a point, not a direction");
}

void TestFrameBoundsCentersAndFitsScene()
{
    Chimera::EditorCamera camera(45.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
    camera.SetViewportSize(1600.0f, 900.0f);

    const Chimera::ChimeraAABB bounds({-1.0f, -2.0f, -0.5f},
                                      {3.0f, 2.0f, 0.5f});
    camera.FrameBounds(bounds);

    const glm::vec3 expectedCenter(1.0f, 0.0f, 0.0f);
    Require(glm::length(camera.GetFocalPoint() - expectedCenter) < 0.0001f,
            "framed camera must look at the bounds center");
    Require(camera.GetDistance() > glm::length(bounds.GetExtent()),
            "framed camera distance must contain the bounding sphere");
    Require(camera.IsUpdated(),
            "framing a scene must mark the camera as updated");
}
} // namespace

int main()
{
    try
    {
        TestFiniteReversedDepth();
        std::cout << "[PASS] reversed depth retains geometry beyond 500 units\n";
        TestFrameBoundsCentersAndFitsScene();
        std::cout << "[PASS] camera framing centers and fits scene bounds\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
