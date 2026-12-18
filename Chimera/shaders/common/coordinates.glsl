#ifndef CHIMERA_COORDINATES_GLSL
#define CHIMERA_COORDINATES_GLSL

#include "ShaderCommon.h"

// Reversed-Z reserves the exact clear value for background. A positive
// depth, however small, may still represent geometry near the far plane.
bool IsBackgroundDepth(float rawDepth)
{
    return rawDepth == 0.0;
}

vec2 RemoveCameraJitter(vec2 uv)
{
    return uv - camera.jitterData.xy * 0.5;
}

// Vulkan NDC Z equals the sampled depth for our [0, 1] viewport.
vec3 ReconstructWorldPosition(float rawDepth, vec2 unjitteredUV, mat4 invViewProj)
{
    vec3 ndc = vec3(unjitteredUV * 2.0 - 1.0, rawDepth);
    vec4 worldPosH = invViewProj * vec4(ndc, 1.0);
    return worldPosH.xyz / worldPosH.w;
}

// Positive distance along the camera's forward axis for the editor projection.
float LinearizeDepth(float rawDepth)
{
    vec4 viewPosH = camera.projInverse * vec4(0.0, 0.0, rawDepth, 1.0);
    return -viewPosH.z / viewPosH.w;
}

vec3 ReconstructSkyDirection(vec2 unjitteredUV)
{
    vec4 viewPosH = camera.projInverse * vec4(unjitteredUV * 2.0 - 1.0, 0.0, 1.0);
    // The finite far plane gives viewPosH a nonzero W. Rotate the direction only.
    return normalize(mat3(camera.viewInverse) * viewPosH.xyz);
}

vec4 WorldToClip(vec4 worldPos) { return camera.proj * camera.view * worldPos; }
vec4 PrevWorldToClip(vec4 prevWorldPos) { return camera.prevProj * camera.prevView * prevWorldPos; }

#endif
