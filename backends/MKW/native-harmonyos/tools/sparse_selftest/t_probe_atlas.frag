#version 450
/* T22.g: a stand-in for the probe filter shaders 4744589b / 765844f5 with what matters to the atlas: one function of one
   block (no helper function, branch or loop: the macros below), six whole outputs (one per cube face), explicit-LOD samples of
   a cube around each face direction, gl_FragCoord.w read (the translated shaders divide their varyings by it) and never
   gl_FragCoord.x / y.
   Variants (glslangValidator -D): XY reads gl_FragCoord.xy (the atlas must refuse such a shader: T22.g's negative control);
   NEG_KILL, NEG_BRANCH, NEG_MISSING, NEG_CALL are modules vk_pa_spirv_full must not certify (T22.5). */
layout(location = 0) in vec4 v0;
layout(location = 1) in vec4 v1;
layout(location = 2) in vec4 v2;
layout(location = 3) in vec4 v3;
layout(location = 4) in vec4 v4;
layout(location = 5) in vec4 v5;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;
layout(location = 3) out vec4 o3;
layout(location = 4) out vec4 o4;
layout(location = 5) out vec4 o5;
layout(set = 0, binding = 0) uniform samplerCube src;
layout(push_constant) uniform P { float lod, rough; } pc;
#ifdef XY
#define XYTERM + vec3(gl_FragCoord.x * 0.01, gl_FragCoord.y * 0.01, 0.0)
#else
#define XYTERM
#endif
#define TAP(c, s, dl) textureLod(src, normalize(n + pc.rough * ((c) * t + (s) * b)), pc.lod + (dl)).rgb
#define FILT(V, O) { \
    vec3 n = normalize(V.xyz * (1.0 / gl_FragCoord.w)); \
    vec3 t = normalize(cross(mix(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), float(abs(n.y) < 0.99)), n)); \
    vec3 b = cross(n, t); \
    vec3 acc = textureLod(src, n, pc.lod).rgb * 2.0 + TAP(1.0, 0.0, 0.25) + TAP(0.0, 1.0, 0.5) + TAP(-1.0, 0.0, 0.25) + \
               TAP(0.0, -1.0, 0.5) + TAP(0.7071, 0.7071, 0.75) + TAP(-0.7071, -0.7071, 0.75); \
    O = vec4(acc * 0.125 XYTERM, 1.0); }
#ifdef NEG_CALL
vec4 half_of(vec4 x) { return x * 0.5; }
#endif
void main() {
    FILT(v0, o0) FILT(v1, o1) FILT(v2, o2) FILT(v3, o3) FILT(v4, o4)
#ifndef NEG_MISSING
    FILT(v5, o5)
#endif
#ifdef NEG_KILL
    if (pc.rough > 100.0) discard;
#endif
#ifdef NEG_BRANCH
    if (pc.lod > 100.0) o3 = vec4(0.0);
#endif
#ifdef NEG_CALL
    o4 = half_of(o4);
#endif
}
