#version 460
#extension GL_GOOGLE_include_directive : require
#include "../common/common.glsl"

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

layout(set = 2, binding = 0) uniform sampler2D gDepth;

void main() 
{
    float rawDepth = texelFetch(gDepth, ivec2(gl_FragCoord.xy), 0).r;
    if (!IsBackgroundDepth(rawDepth))
    {
        discard;
    }
    
    int skyIdx = int(envData.x);
    if (skyIdx >= 0 && (frameData.w & RENDER_FLAG_IBL_BIT) != 0)
    {
        vec3 viewDir = ReconstructSkyDirection(RemoveCameraJitter(inUV));
        outColor = vec4(texture(textureArray[nonuniformEXT(skyIdx)], SampleEquirectangular(viewDir)).rgb, 1.0);
    } 
    else 
    {
        outColor = gpuClearColor;
    }
}
