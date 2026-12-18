#version 460
#include "../common/coordinates.glsl"

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 2, binding = 0) uniform sampler2D inColor;
layout(set = 2, binding = 1) uniform sampler2D gDepth;

vec3 ToneMapACES(vec3 color)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;

    return clamp(
        (color * (a * color + b)) /
        (color * (c * color + d) + e),
        0.0,
        1.0);
}

vec3 LinearToSrgb(vec3 linearColor)
{
    vec3 low = linearColor * 12.92;
    vec3 high = 1.055 * pow(linearColor, vec3(1.0 / 2.4)) - 0.055;
    return mix(low, high, step(vec3(0.0031308), linearColor));
}

vec3 DepthDebugColor(uint mode, ivec2 pixel)
{
    float rawDepth = texelFetch(gDepth, pixel, 0).r;
    if (mode == DISPLAY_MODE_DEPTH)
        return vec3(rawDepth);

    if (IsBackgroundDepth(rawDepth))
        return mode == DISPLAY_MODE_LINEAR_DEPTH ? vec3(0.0) : vec3(0.0, 0.0, 0.25);

    if (mode == DISPLAY_MODE_LINEAR_DEPTH)
        return vec3(clamp(LinearizeDepth(rawDepth) / postData.z, 0.0, 1.0));

    // Compare in the same unjittered coordinate system, in pixels of the depth image.
    vec2 extent = vec2(textureSize(gDepth, 0));
    vec2 unjitteredUV = RemoveCameraJitter((vec2(pixel) + 0.5) / extent);
    vec3 worldPos = ReconstructWorldPosition(rawDepth, unjitteredUV, camera.viewProjInverse);
    vec4 clip = WorldToClip(vec4(worldPos, 1.0));
    if (clip.w <= 0.0 || any(isnan(clip)) || any(isinf(clip)))
        return vec3(1.0, 0.0, 1.0);

    vec2 errorNdc = clip.xy / clip.w - (unjitteredUV * 2.0 - 1.0);
    float errorPixels = length(errorNdc * (0.5 * extent));
    return vec3(min(errorPixels, 1.0), 0.0, 0.0);
}

void main()
{
    uint mode = frameData.z;
    vec3 color;
    if (mode == DISPLAY_MODE_DEPTH || mode == DISPLAY_MODE_LINEAR_DEPTH ||
        mode == DISPLAY_MODE_REPROJECTION_ERROR)
    {
        color = DepthDebugColor(mode, ivec2(gl_FragCoord.xy));
    }
    else
    {
        color = max(texture(inColor, inUV).rgb, vec3(0.0));
        color *= postData.x;
        color = ToneMapACES(color);
    }

    if ((frameData.w & RENDER_FLAG_MANUAL_OUTPUT_SRGB_BIT) != 0)
    {
        color = LinearToSrgb(color);
    }

    outColor = vec4(color, 1.0);
}
