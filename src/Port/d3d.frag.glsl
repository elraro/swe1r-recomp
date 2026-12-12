#version 450
layout(location=0) in vec4 inColor;
layout(location=1) in vec2 inUV;
layout(location=2) in float inRhw;

layout(set=3,binding=0) uniform UBO { vec2 screen; int useTex; int alphaBlend; } pc;
layout(set=2,binding=0) uniform sampler2D tex;

layout(location=0) out vec4 outColor;

void main() {
    vec4 c = inColor;
    if (pc.useTex != 0) {
        vec2 uv = inUV / max(inRhw, 0.00000001);
        c = c * texture(tex, uv);
    }
    if (c.a <= 0.001 && pc.alphaBlend != 0) discard;
    outColor = c;
}
