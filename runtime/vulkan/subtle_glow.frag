#version 450
// The display area is a subrectangle of a PSP target. Never sample its padding.
layout(set=2, binding=0) uniform sampler2D source;
layout(set=3, binding=0, std140) uniform Glow {
    vec4 rect;  // normalized origin and extent
    vec4 stepSize; // inverse source dimensions, then pass selector and padding
    vec4 strength;
} u;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;

vec3 sampleAt(vec2 p) {
    vec2 halfPixel = 0.5 * u.stepSize.xy;
    return texture(source, clamp(p, u.rect.xy + halfPixel,
                                u.rect.xy + u.rect.zw - halfPixel)).rgb;
}

void main() {
    vec2 center = u.rect.xy + uv * u.rect.zw;
    bool down = u.stepSize.z == 0.0;
    vec2 d = u.stepSize.xy * (down ? 1.0 : 1.5);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 4; ++i) {
        vec2 signXY = vec2((i & 1) == 0 ? -1.0 : 1.0, i < 2 ? -1.0 : 1.0);
        vec3 tap = sampleAt(center + signXY * d);
        sum += down ? min(tap * u.strength.rgb, vec3(1.0)) : tap;
    }
    color = down ? vec4(sum * 0.25, 1.0)
                 : vec4(0.556 * sampleAt(center) + 0.111 * sum, 0.0);
}
