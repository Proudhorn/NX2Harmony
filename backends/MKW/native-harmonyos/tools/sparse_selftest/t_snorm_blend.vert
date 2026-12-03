#version 450
// T10.7 (t_snorm.c): one triangle over the whole target; location 0 carries the target's (u, v) in 0..1, as Mario Kart
// World's stamp shader 4298d2fa (and t_snorm_stamp.frag) read it at their input location 0
layout(location = 0) out vec4 uv;
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
    uv = vec4(p, 0.0, 1.0);
}
