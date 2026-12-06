#version 450
// T10 (t_snorm.c): an integer output at location 0: the epilogue must refuse it
layout(location = 0) out ivec4 o0;
void main() { o0 = ivec4(int(gl_FragCoord.x)); }
