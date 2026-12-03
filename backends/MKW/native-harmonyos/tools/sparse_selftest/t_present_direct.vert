#version 450
// T13.g (t_present_direct_gpu.c): a full-screen triangle, as vk_post.c's post_vert draws SGSR1's pass.
void main() {
    vec2 q = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(q * 2.0 - 1.0, 0.0, 1.0);
}
