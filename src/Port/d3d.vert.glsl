#version 450
layout(location=0) in vec4 inPos;    // x,y,z,rhw
layout(location=1) in vec4 inColor;
layout(location=2) in vec4 inSpec;   // unused
layout(location=3) in vec2 inUV;

layout(set=1,binding=0) uniform UBO { vec2 screen; int useTex; int alphaBlend; } pc;

layout(location=0) out vec4 outColor;
layout(location=1) out vec2 outUV;
layout(location=2) out float outRhw;

void main() {
    float x = (inPos.x / pc.screen.x) * 2.0 - 1.0;
    float y = 1.0 - (inPos.y / pc.screen.y) * 2.0;
    gl_Position = vec4(x, y, inPos.z, 1.0);
    outColor = inColor;
    outUV = inUV * inPos.w;
    outRhw = inPos.w;
}
