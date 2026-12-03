#version 450
// T20.g (t_pso_fb_gpu.c): a pattern from the pixel position, alpha 0.75 (the clear's is 0.4: a write mask without A shows)
layout(location = 0) out vec4 o;
void main() {
    vec2 f = gl_FragCoord.xy / 64.0;
    o = vec4(f.x, f.y, fract(f.x * 7.0 + f.y * 3.0), 0.75);
}
