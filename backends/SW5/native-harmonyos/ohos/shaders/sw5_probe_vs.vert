#version 450
// Samurai Warriors 5's probe Q1 (ohos/sw5_probe_q1.inc): a full-screen triangle; the pipelines differ by their fragment
// shader's specialization constants only.
layout(location = 0) out vec2 uv;
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
