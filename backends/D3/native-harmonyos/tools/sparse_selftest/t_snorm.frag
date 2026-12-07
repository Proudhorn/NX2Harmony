#version 450
// T10 (t_snorm.c): two colour outputs; location 0 goes to an RGBA8 SNORM target (directly, the reference) or through the
// snorm8 epilogue (vk_snorm_out.h) to an RGBA8 UNORM one; location 1 is left alone by a mask of location 0.
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
void main() {
    float k = floor(gl_FragCoord.x);          // 0..255
    float t = k / 255.0;
    o0 = vec4(t * 2.6 - 1.3,                  // past both ends: clamped to -1 .. 1
              (k - 128.0) / 127.0,            // SNORM steps, -1.0079 .. 1
              (k - 128.0 + 0.5) / 127.0,      // halfway between two steps
              -t);
    o1 = vec4(t, 1.0 - t, 0.25, 0.75);
}
