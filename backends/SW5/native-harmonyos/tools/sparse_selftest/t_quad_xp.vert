#version 460
// T13.5 (t_quad_xp.c): each vertex of a quad has its own flat value, so the picture shows which corner gave the quad its
// flat varyings (the provoking vertex). A vertex is r-th of its draw's vertices: gl_VertexIndex - gl_BaseVertex for the
// expanded indexed draw (its vertex offset is the record's first vertex b); with -DREF, the CPU expansion's (b, r, pr)
// from a vertex buffer, pr the r of the corner that must provoke. Quad k = r / 4, corner r % 4 at (0,0) (1,0) (1,1)
// (0,1) of the 4x4 cell (b + k + 131 i) mod 4096 of a 256x256 target, i = gl_InstanceIndex (the base instance
// included). The value: 0x80000000 | i << 20 | (b + r) & 0xfffff of the vertex itself, and with -DREF that of corner pr
// on all six vertices of the quad, so the reference is the same whatever its own provoking vertex.
#ifdef REF
layout(location = 0) in uvec4 a_v;   // b, r, pr, -
#endif
layout(location = 0) flat out uint v_value;
void main() {
#ifdef REF
    uint b = a_v.x, r = a_v.y, pr = a_v.z;
#else
    uint b = uint(gl_BaseVertex), r = uint(gl_VertexIndex) - b, pr = r;
#endif
    uint i = uint(gl_InstanceIndex), k = r / 4u, corner = r % 4u, c = (b + k + 131u * i) % 4096u;
    vec2 xy = vec2(corner == 1u || corner == 2u ? 1.0 : 0.0, corner >= 2u ? 1.0 : 0.0);
    vec2 px = (vec2(float(c % 64u), float(c / 64u)) + xy) * 4.0;
    gl_Position = vec4(px / 256.0 * 2.0 - 1.0, 0.0, 1.0);
    v_value = 0x80000000u | (i << 20) | ((b + pr) & 0xfffffu);
}
