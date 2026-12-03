#version 450
// T10.6 / T10.7 (t_snorm.c): a stand-in of Mario Kart World's fragment shader 4298d2fa, the blended draw the snorm8 output
// skipped (HANDOFF-MKW-2026-12-01.md 5): a vec4 output of which only .x is stored (its alpha is undefined), a signed
// round falloff (c[1].x - c[1].y) * sigmoid((falloff - c[1].w) * c[1].z) around a centre and radius from c[0]. Built as
// SPIR-V 1.3 (--target-env vulkan1.1), as the game's modules are, for when the seed is not at hand.
layout(set = 0, binding = 1, std140) uniform C { vec4 c[2]; };
layout(location = 0) in vec4 uv;
layout(location = 0) out vec4 o0;
void main() {
    vec2 d = uv.xy - vec2(fma(c[0].x, 0.5, 0.5), 0.5 - 0.5 * c[0].z);
    float fall = 1.0 - clamp(length(d) * (2.0 / c[0].w), 0.0, 1.0);
    o0.x = (c[1].x - c[1].y) / (1.0 + exp2(-((fall - c[1].w) * c[1].z) * 1.44269502));
}
