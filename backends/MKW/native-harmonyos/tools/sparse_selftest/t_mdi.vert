#version 460
// T9 (t_mdi.c): sub-draw r's instance i, vertex v at pixel (VertexIndex, InstanceIndex - BaseInstance) of a 64x4 target,
// BaseInstance + 1 written there. VertexIndex includes the record's first vertex / base vertex; InstanceIndex - BaseInstance
// is the translator's InstanceID (TOTK_XLATE_DRAW_PARAMS=1: NVN's c0 + 0x644 read as BaseInstance).
layout(location = 0) flat out uint v_value;
void main() {
    float x = (float(gl_VertexIndex) + 0.5) / 64.0 * 2.0 - 1.0;
    float y = (float(gl_InstanceIndex - gl_BaseInstance) + 0.5) / 4.0 * 2.0 - 1.0;
    gl_Position = vec4(x, y, 0.0, 1.0);
    gl_PointSize = 1.0;
    v_value = uint(gl_BaseInstance) + 1u;
}
