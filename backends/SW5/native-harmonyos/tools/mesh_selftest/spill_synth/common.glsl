// The prologue of the synthetic spill kernels (spill_diff.py; docs/design/P2-spill.md 5.3.9 "synthetic kernel family").
// SIZE words of shared memory and 64 x 1 x 1 threads, the shape of Mario Kart World's 168 (49,152 bytes: SIZE 12288).
// The grid comes from c0 as the game reads it (vk_draw.c driver_bank_fill puts the dispatch's counts at c0 + 4), never
// from gl_NumWorkGroups: a split dispatch changes NumWorkgroups (vkCmdDispatchBase) and only the spill code may see that.
// SPILL: the array where abi 1 puts it (overlay/android/gfx/vk_spill.h; Swap2-Native's SharedSpillInfo): a coherent
// storage buffer, the workgroup's slice ((lin mod S) x SIZE, S = max(1, length / SIZE), lin from WorkgroupId and
// NumWorkgroups), barriers with UniformMemory semantics (0x148). Written by hand: independent of the translator's spill.
#extension GL_KHR_memory_scope_semantics : require
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
// grid.xyz: the dispatch's counts (c0 + 4); p.x: the invocations that do anything (the rest return at once), p.y: a
// count the kernel loops to (uniform), p.z: a seed
layout(set = 0, binding = 0, std140) uniform c0_t { uvec4 grid; uvec4 p; } c0;
layout(set = 0, binding = 1, std430) buffer out_t { uint w[]; } o;
layout(set = 0, binding = 2, std430) readonly buffer in_t { uint w[]; } i_;
#ifdef SPILL
layout(set = 0, binding = 3, std430) coherent buffer spill_t { uint d[]; } sp;
uint sbase;
#define SM(k) sp.d[sbase + (k)]
#define BARRIER() controlBarrier(gl_ScopeWorkgroup, gl_ScopeWorkgroup, gl_StorageSemanticsShared | gl_StorageSemanticsBuffer, gl_SemanticsAcquireRelease)
void spill_begin() {
    uint S = uint(sp.d.length()) / uint(SIZE);
    if (S < 1u) S = 1u;
    uint lin = (gl_WorkGroupID.z * gl_NumWorkGroups.y + gl_WorkGroupID.y) * gl_NumWorkGroups.x + gl_WorkGroupID.x;
    sbase = (lin % S) * uint(SIZE);
}
#else
shared uint sm[SIZE];
#define SM(k) sm[k]
#define BARRIER() barrier()
void spill_begin() {}
#endif
const uint SLOT = uint(SIZE) / 64u;   // words a thread when the array is cut into 64 slots
uint wg_index() { return (gl_WorkGroupID.z * c0.grid.y + gl_WorkGroupID.y) * c0.grid.x + gl_WorkGroupID.x; }
uint gid() { return wg_index() * 64u + gl_LocalInvocationID.x; }
uint hash(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
uint inp(uint k) { return i_.w[k & 4095u]; }
