#version 450
// T10.7 (t_snorm.c): the source of the blend grid. Column x of the target takes src[x], values the test chooses (SNORM
// steps past -1, halfway values, values past both ends), all four components stored, so that a blend reading the source
// alpha can be done; the rows hold every destination byte.
layout(set = 0, binding = 0) uniform Src { vec4 src[256]; };
layout(location = 0) out vec4 o0;
void main() { o0 = src[int(gl_FragCoord.x)]; }
