#version 450

// Upstream GE fragment operations with Aether's render-target coordinate remap.
layout(set=2,binding=0) uniform sampler2D source;
layout(set=3,binding=0,std140) uniform FragmentUniforms {
    uvec4 mode;
    vec4 env_color, fog_color, fixed_color, zrange;
    vec4 region; // physical width, height, x and y within the source target
} u;
layout(location=0) in vec3 uvq;
layout(location=1) noperspective in vec4 color0;
layout(location=2) noperspective in vec4 color1;
layout(location=3) noperspective in float fog;
layout(location=0) out vec4 out_color;

bool alpha_test(uint func, uint a, uint ref) {
    switch (func) {
    case 0: return false;
    case 2: return a == ref;
    case 3: return a != ref;
    case 4: return a < ref;
    case 5: return a <= ref;
    case 6: return a > ref;
    case 7: return a >= ref;
    default: return true;
    }
}

void main() {
    uint flags = u.mode.x;
    if ((flags & 64u) != 0u && (gl_FragCoord.z < u.zrange.x || gl_FragCoord.z > u.zrange.y)) discard;
    vec4 c = color0;
    vec2 uv = (flags & 8u) != 0u ? uvq.xy / uvq.z : uvq.xy;
    vec2 size = vec2(textureSize(source, 0));
    bvec2 cropped = lessThan(u.region.xy, size);
    bvec2 repeat_axis = equal(flags & uvec2(1024u, 2048u), uvec2(0u));
    // Whole axes use the original sampler. Cropped repeat axes enter here only for point sampling.
    for (int axis = 0; axis < 2; ++axis) {
        if (!cropped[axis]) continue;
        if (repeat_axis[axis]) uv[axis] = fract(uv[axis]);
        float half_texel = 0.5 / u.region[axis];
        uv[axis] = clamp(uv[axis], half_texel, 1.0 - half_texel);
    }
    vec4 t = texture(source, (uv * u.region.xy + u.region.zw) / size);
    if ((flags & 256u) != 0u) t.a = 1.0;
    float k = (flags & 4u) != 0u ? 2.0 : 1.0;
    bool rgba = (flags & 2u) != 0u;
    switch (u.mode.y) {
    case 0: c.rgb *= t.rgb * k; if (rgba) c.a *= t.a; break;
    case 1: c.rgb = (rgba ? mix(c.rgb, t.rgb, t.a) : t.rgb) * k; break;
    case 2: c.rgb = mix(c.rgb, u.env_color.rgb, t.rgb) * k; if (rgba) c.a *= t.a; break;
    case 3: c.rgb = t.rgb * k; if (rgba) c.a = t.a; break;
    default: c.rgb = (c.rgb + t.rgb) * k; if (rgba) c.a *= t.a; break;
    }
    c = clamp(vec4(c.rgb + color1.rgb, c.a), 0.0, 1.0);
    if (!alpha_test(u.mode.z, uint(roundEven(c.a * 255.0)) & (u.mode.w >> 8), u.mode.w & 255u)) discard;
    if ((flags & 32u) != 0u) c.rgb = mix(u.fog_color.rgb, c.rgb, clamp(fog, 0.0, 1.0));
    if ((flags & 128u) != 0u) c.rgb *= u.fixed_color.rgb;
    out_color = c;
}
