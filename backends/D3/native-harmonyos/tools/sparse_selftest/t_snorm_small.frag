#version 450
// T10 (t_snorm.c, T10.4): outputs of one, two and three components (review of the MDI replay: ser 34186 is a 512x512 R8
// SNORM target): location 0 a float (R8), location 1 a vec2 (RG8), location 2 a vec3 (RGBA8, alpha not written);
// rendered unpatched into SNORM targets and patched into UNORM ones.
layout(location = 0) out float o0;
layout(location = 1) out vec2 o1;
layout(location = 2) out vec3 o2;
void main() {
    float k = floor(gl_FragCoord.x);          // 0..255
    float t = k / 255.0;
    o0 = t * 2.6 - 1.3;                       // past both ends: clamped
    o1 = vec2((k - 128.0) / 127.0, -t);       // SNORM steps; 0 .. -1
    o2 = vec3((k - 128.0 + 0.5) / 127.0, t - 0.5, 1.0 - 2.0 * t);
}
