#version 450
// T13.g (t_present_direct_gpu.c): stands for SGSR1's output, a different picture per frame (push constant seed): every
// texel a hash of its position and the seed, so a misplaced row or texel shows; alpha 1 as post_sgsr.frag writes it.
layout(push_constant) uniform PC { uint seed; } pc;
layout(location = 0) out vec4 o;
uint hash(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
void main() {
    uvec2 p = uvec2(gl_FragCoord.xy);
    uint h = hash(p.x * 0x9e3779b1u ^ hash(p.y + pc.seed * 0x85ebca77u));
    o = vec4(float(h & 255u), float(h >> 8 & 255u), float(h >> 16 & 255u), 255.0) / 255.0;
}
