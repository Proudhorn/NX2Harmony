#version 450
// Samurai Warriors 5's probe Q1 (ohos/sw5_probe_q1.inc): a fragment shader with enough work that its compile time can be
// told from a cache hit. SALT (per probe session) and VARIANT (per pipeline) are specialization constants: the trip
// count, the constants and which arm each iteration takes follow from them, so every pipeline compiles to code of its
// own, and a session's pipelines are new to every cache a driver may keep across sessions.
layout(constant_id = 0) const uint SALT = 0u;
layout(constant_id = 1) const uint VARIANT = 0u;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

float hash(vec2 p, float s) { return fract(sin(dot(p, vec2(12.9898 + s, 78.233 - s))) * 43758.5453); }

void main() {
    float s = float(SALT % 9973u) * 0.001 + float(VARIANT) * 0.37;
    vec2 p = uv * (4.0 + float(VARIANT & 7u));
    vec4 acc = vec4(0.0);
    int trips = 16 + int(VARIANT % 17u);
    for (int i = 0; i < trips; i++) {
        float fi = float(i);
        vec2 q = p + vec2(fi * 0.13 + s, fi * 0.29 - s);
        float a = hash(q, s + fi);
        float b = hash(q.yx * 1.7, s - fi);
        acc += vec4(a, b, a * b, sin(a * 6.2831 + b));
        if (((VARIANT >> uint(i & 7)) & 1u) != 0u) {
            acc = acc.yzwx * 0.97 + vec4(cos(fi + s), sin(fi * s), a - b, b * 0.5);
        } else {
            mat4 m = mat4(cos(s + fi), sin(s), 0.1, 0.0,
                          -sin(s + fi), cos(s), 0.0, 0.2,
                          0.3, 0.0, cos(fi), -sin(fi),
                          0.0, 0.4, sin(fi), cos(fi));
            acc = m * acc + vec4(exp2(-fi * 0.1));
        }
        float c = cos(s + fi * 0.5), d = sin(s + fi * 0.5);
        p = mat2(c, -d, d, c) * p + vec2(a, b);
        if ((SALT & (1u << uint(i & 15))) != 0u) acc.xy = sqrt(abs(acc.xy) + vec2(1.0e-3));
    }
    color = acc / float(trips);
}
