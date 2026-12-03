#version 450
// T20.g (t_pso_fb_gpu.c): one triangle from the vertex index, no vertex input, partly covering a 64x64 target
void main() {
    vec2 p[3] = vec2[3](vec2(-0.8, -0.9), vec2(0.9, -0.6), vec2(-0.2, 0.85));
    gl_Position = vec4(p[gl_VertexIndex % 3], 0.25, 1.0);
}
