"""End-to-end lavapipe differential of Mario Kart World's 48 KB skinning kernels (docs/design/P2-spill.md 5.3.9: the
168 kernels of DrivePassShaderDefault.sharcb, 64 x 1 x 1, one 49,152-byte shared array; P2-spill-impl.md C5).

Per kernel it runs, on the same synthetic skeleton, the ORIGINAL module (the 48 KB shared array, as the seed build moved
it out: oversize-mkw917504) and the SPILLED module of the new seed (seed.vkpack, translated with smem_max 4096), with
csrun2.c binding the spill buffer and splitting the dispatch with the runtime's own functions (vk_spill.h). The output
storage buffers must be equal byte for byte.

The kernels (SPIRV-Cross of the originals): a thread is a bone (with a barrier: bone = gid, its 3 x 4 matrix at
shared[gid * 48], a loop of c3.y rounds, each "barrier(); M[gid] = L[gid] * M[parent]"), or an instance (no barrier:
bones c3.x, instances c3.z, its matrices at shared[(gid * c3.x + bone) * 48], parents from c6 resolved in order).
gid = WorkGroupID.x * 64 + LocalInvocationID.x; Y and Z are unused, so a grid X x Y x Z repeats the X x 1 x 1 work Y*Z
times in other workgroups (other slices) and must give the same output. The constant buffers (cbuf slot = reg + 3):
  c3 (reg 0)  control: barrier: [0] bones, [1] rounds, [4] the instance of the second output; no barrier: [0] bones,
              [2] instances, [3] instance base, [4] the slot of the second output
  c4 (reg 1)  barrier: [0] the instance; no barrier: [4 * (gid + base)] the instance's slot (descriptor and output)
  c5 (reg 2)  12-word descriptors: [0..3] texture rows (frames), [4..7] blend factors, [8..9] the animated-bone masks
  c6 (reg 3)  28 words a bone: [0] the parent, [4..27] two 3 x 4 matrices
  c0 (drv0)   [196 + 4 * r] the address of storage buffer reg r (its low 8 bits offset the writes)
  textures    2D arrays, x = bone, y = frame row, layer 0 scale, 1 rotation (unit quaternion), 2 translation

Scenarios: barrier "one" (61 bones, 1 workgroup, 3 invocations returning before the barrier loop; rounds = the tree's
depth + 3) and "multi" (573 bones, 9 workgroups, a skeleton block each whose first bone is its own parent with an exact
fixed point); no barrier "full" (16 bones x 64 instances: all 49,152 bytes of the array) and "multi" (5 x 200: 4
workgroups, the last one partly returning). Parents never leave the workgroup's window (the game's own rule: another
workgroup's part of the array is never written there).

Variants (each on a scenario's grid; the spilled ones with the spill buffer filled 0x00 and 0xcd):
  O        original, one vkCmdDispatch (lavapipe reports maxComputeSharedMemorySize 32768 but builds and runs 48 KB)
  G        independent reference (5.3.9): SPIRV-Cross GLSL of the original, its shared array replaced by a coherent SSBO
           sliced by the workgroup's linear number (as many slices as workgroups), memoryBarrierBuffer() before every
           barrier(), glslang; it does not go through the translator's spill code
  E        spilled, K = the workgroups: one command          E512   K = 512 (Ncap): one command
  z/y/x    spilled, K below the workgroups: the runtime's three split rules (vkCmdDispatchBase, a full barrier between)
  bz/by/bx large grids with K = 512 (default Ncap): split along z / y / x
  ind      vkCmdDispatchIndirect, K >= the workgroups (exact), the runtime's feedback copy checked
  ind1     indirect, one slice, LP_NUM_THREADS=1 (the modulo, workgroups one after another)
  W1       one vkCmdDispatch, one slice, LP_NUM_THREADS=1
  NEG      NEGATIVE control: 2 slices for 16 copies of the work, lavapipe's threads: copies two apart share a slice
           while running; expected to differ (shows the comparison can fail) where the timing lets it
  NEGx     NEGATIVE control of the split: the x split of case x with every command's base dropped (vkCmdDispatch of
           its count): the workgroups past the first chunk never run; expected to differ, deterministically
Verdict per kernel: O = G = E = E512 = z = y = x = bz = by = bx = ind = ind1 = W1 on every scenario, both fills, outputs
nontrivial (words that are neither 0 nor 0xcdcdcdcd), barrier scenarios converged (the reference with 5 more rounds is
the same), and the spilled module's static checks (every OpControlBarrier with UniformMemory | WorkgroupMemory |
AcquireRelease, the spill buffer Coherent, NumWorkgroups in the interface, no Workgroup variable left, no atomics on the
spill buffer, as many barriers as the original).

  docker run --rm -v <MKW spill worktree>:/repo mng-vk-host:lavapipe python3 \\
      /repo/native-harmonyos/tools/mesh_selftest/spill_e2e.py [--keys 16hex,...|--all] [--quick] [--out DIR] [--jobs N]
--quick runs only O, E and one split case (the sweep over many kernels); --jobs defaults to the CPUs free now / 4."""
import argparse
import functools
import hashlib
import json
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
WT = HERE.parents[2]
ORIG = WT / 'prepared/mkw/spill/oversize'        # = Docker volume mkw-seed-work:/seed/oversize-mkw917504 (sha256-checked)
SEED = WT / 'prepared/mkw/seed-build/shaders/mkw917504/seed.vkpack'
# the largest kernel of each of the 8 families (storage buffers x textures x barrier)
PICK = ['c605b37af404c0c2', 'f1fb246893ea4b4c', 'e2a5bd13907993e3', 'bd3529f5aae5b834',
        'c1d74792207fea38', '832f540e23152075', '1cf2f6dc0ea984f9', '8c9c9a707d919821']
SLICE = 49152
WORDS = SLICE // 4
OUT_BYTES = 1 << 18
TEX_W, TEX_H, TEX_L = 1024, 8, 3
UBO_BYTES = 65536
LP = '4'
SB_ADDR = (0x40, 0x80)      # the low bits of the storage buffers' addresses (c0 words 196, 200)
# What this differential can and cannot show for these kernels (the P2 review; written into the report)
COVERAGE = dict(
    slices='These kernels address the shared array by the global invocation number (WorkGroupID.x * 64 + local), so different '
           'workgroups never use the same words: a wrong slice mapping, even all workgroups in one slice (W1 / ind1), gives the same '
           'output. Equal outputs here show the translation and the binding, not the slice base; spill_game_diff.py tests that on '
           'kernels that see their slice.',
    split='They read WorkGroupID.x only: the y and z splits (z, y, bz, by) only show the commands run; a dropped base or a slice '
          'clash along y or z cannot show here. NEGx is the one split negative control that can differ (spill_diff.py has NEGy / NEGz).',
    barrier='The barrier family (F1) recomputes the same values whatever slice another copy shares (NEG 0/336): slice clashes '
            'cannot be observed on it.')


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise RuntimeError(f'{" ".join(map(str, cmd))}\n{r.stdout}{r.stderr}')
    return r.stdout


# ---------- SPIR-V facts ----------
def spv_facts(data):
    w = struct.unpack(f'<{len(data) // 4}I', data)
    f = dict(version=w[1], barriers=[], mem_barriers=[], workgroup_vars=[], atomics_on_spill=0, coherent=[], iface=[])
    consts, deco, mdeco, ptr, var, chains, types = {}, {}, {}, {}, {}, {}, {}
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        a = w[i + 1:i + n]
        if op == 15:                                      # OpEntryPoint: model, id, name..., interface
            s = b''.join(struct.pack('<I', x) for x in a[2:])
            nl = s.index(b'\0') // 4 + 1
            f['iface'] = list(a[2 + nl:])
        elif op == 43 and n == 4:
            consts[a[1]] = a[2]
        elif op == 71:
            deco.setdefault(a[0], []).append(tuple(a[1:]))
        elif op == 72:
            mdeco.setdefault(a[0], []).append(tuple(a[1:]))
        elif op == 32:                                    # OpTypePointer
            ptr[a[0]] = (a[1], a[2])
        elif op == 30:
            types[a[0]] = ('struct', a[1:])
        elif op == 59:                                    # OpVariable
            var[a[1]] = (a[0], a[2])
        elif op in (65, 66, 67):                          # access chains
            chains[a[1]] = a[2]
        elif op == 224:
            f['barriers'].append((consts.get(a[0], -1), consts.get(a[1], -1), consts.get(a[2], -1)))
        elif op == 225:
            f['mem_barriers'].append((consts.get(a[0], -1), consts.get(a[1], -1)))
        elif 227 <= op <= 242:
            f.setdefault('atomic_ptrs', []).append(a[0] if op == 228 else a[2])
        i += n

    def root(x):
        while x in chains:
            x = chains[x]
        return x
    builtin = {d[1]: v for v, ds in deco.items() for d in ds if d[0] == 11}
    f['num_workgroups'] = builtin.get(24)
    f['workgroup_id'] = builtin.get(26)
    f['workgroup_vars'] = [v for v, (t, sc) in var.items() if sc == 4]
    f['vars'] = {v: dict(sc=sc, binding=next((d[1] for d in deco.get(v, []) if d[0] == 33), None),
                         set=next((d[1] for d in deco.get(v, []) if d[0] == 34), None),
                         coherent=any(d[0] == 23 for d in deco.get(v, [])), pointee=ptr.get(t, (None, None))[1])
                 for v, (t, sc) in var.items()}
    for v, x in f['vars'].items():
        st = x['pointee']
        x['block'] = 'Block' if any(d[0] == 2 for d in deco.get(st, [])) else 'BufferBlock' if any(d[0] == 3 for d in deco.get(st, [])) else None
        x['member_coherent'] = any(d[1] == 23 for d in mdeco.get(st, []))
    f['_root'] = root
    f['_atomic_roots'] = [root(p) for p in f.get('atomic_ptrs', [])]
    f['shared_accesses'] = sum(1 for c in chains if root(c) in f['workgroup_vars'])
    f['_chains'] = chains
    return f


def barrier_nesting(data):
    """vk_shader.c spirv_barrier_safe_returns' analysis: 0 nothing to do, -1 barriers nested after an early return"""
    w = struct.unpack(f'<{len(data) // 4}I', data)
    entry, i = None, 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 15 and w[i + 1] == 5:
            entry = w[i + 2]
        if op == 54:
            break
        i += n
    fb = fe = None
    i = 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 54 and w[i + 2] == entry:
            fb = i
        if op == 56 and fb is not None:
            fe = i
            break
        i += n
    stack, bars, rets, nested = [], [], [], False
    i = fb
    while i < fe:
        op, n = w[i] & 0xffff, w[i] >> 16
        if op == 248:
            while stack and stack[-1] == w[i + 1]:
                stack.pop()
        if op in (246, 247):
            stack.append(w[i + 1])
        if op == 224:
            nested |= bool(stack)
            bars.append(i)
        if op == 253 and stack:
            rets.append(i)
        i += n
    early = sum(1 for r in rets if bars and r < bars[-1])
    return 0 if not early else (-1 if nested else 1)


def static_checks(orig, spilled, vk_sp):
    fo, fs = spv_facts(orig), spv_facts(spilled)
    spill_b = [b for b in vk_sp['b'] if b['kind'] == 25]
    out, bad = {}, []
    if len(spill_b) != 1:
        bad.append(f'{len(spill_b)} kind 25 bindings')
    sb = spill_b[0]['binding'] if spill_b else None
    sv = [v for v, x in fs['vars'].items() if x['binding'] == sb and x['set'] == 0]
    if len(sv) != 1:
        bad.append(f'no variable at the spill binding {sb}')
        return dict(ok=False, bad=bad)
    sv = sv[0]
    x = fs['vars'][sv]
    want_sc, want_block = (12, 'Block') if fs['version'] >= 0x10400 else (2, 'BufferBlock')
    out.update(spill_binding=sb, version=hex(fs['version']), storage_class={2: 'Uniform', 12: 'StorageBuffer'}.get(x['sc'], x['sc']),
               block=x['block'], coherent=x['coherent'] or x['member_coherent'])
    if x['sc'] != want_sc or x['block'] != want_block:
        bad.append(f'storage class {x["sc"]} {x["block"]}, want {want_sc} {want_block}')
    if not out['coherent']:
        bad.append('spill buffer not Coherent')
    out['num_workgroups_in_interface'] = fs['num_workgroups'] in fs['iface']
    out['workgroup_id_in_interface'] = fs['workgroup_id'] in fs['iface']
    if not out['num_workgroups_in_interface']:
        bad.append('NumWorkgroups not in the entry point interface')
    out['workgroup_vars_left'] = len(fs['workgroup_vars'])
    if fs['workgroup_vars']:
        bad.append('Workgroup variables left')
    out['barriers_orig'] = [hex(s) for _, _, s in fo['barriers']]
    out['barriers_spill'] = [hex(s) for _, _, s in fs['barriers']]
    out['barrier_scopes_spill'] = sorted({(e, m) for e, m, _ in fs['barriers']})
    if len(fo['barriers']) != len(fs['barriers']):
        bad.append('barrier count differs')
    for e, m, s in fs['barriers']:
        if s == -1 or (s & 0x148) != 0x148 or e != 2:
            bad.append(f'barrier scope {e} semantics {s:#x}')
    out['mem_barriers_spill'] = [(m, hex(s)) for m, s in fs['mem_barriers']]
    out['atomics_on_spill'] = sum(1 for r in fs['_atomic_roots'] if r == sv)
    if out['atomics_on_spill']:
        bad.append('atomics on the spill buffer')
    out['shared_accesses_orig'] = fo['shared_accesses']
    out['spill_accesses'] = sum(1 for c in fs['_chains'] if fs['_root'](c) == sv)
    out['runtime_barrier_rewrite'] = {0: 'none needed', 1: 'rewritten', -1: 'nested after an early return: left as is (skipped unless TOTK_OHOS_SPILL_NESTED_BARRIER=run)'}[barrier_nesting(spilled)]
    out['ok'] = not bad
    out['bad'] = bad
    return out


# ---------- inputs ----------
def parse_vk(text):
    r = {'b': [], 'spill': None}
    for line in text.splitlines():
        p = line.split()
        if p and p[0] == 'b':
            v = list(map(int, p[1:12]))
            r['b'].append(dict(binding=v[0], dtype=v[2], kind=v[3], reg=v[4], rw=v[7], tgt=v[8]))
        elif p and p[0] == 'spill':
            r['spill'] = tuple(map(int, p[1:]))
    return r


def f32(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def words_bytes(words, size):
    b = bytearray(size)
    for i, v in words.items():
        struct.pack_into('<I', b, 4 * i, v & 0xffffffff)
    return bytes(b)


def quat(rng):
    q = [rng.uniform(-1, 1) for _ in range(4)]
    n = sum(x * x for x in q) ** 0.5
    return [x / n for x in q]


def texture(rng, identity_cols, zero_scale=False):
    """TEX_L layers of TEX_W x TEX_H RGBA32F: scale, a unit quaternion, a translation; at identity_cols no rotation, no
    translation and scale 1 (or 0: zero_scale), whatever the frame"""
    out = bytearray()
    for layer in range(TEX_L):
        for y in range(TEX_H):
            for x in range(TEX_W):
                if x in identity_cols:
                    t = [(0.0, 0.0, 0.0, 1.0) if zero_scale else (1.0, 1.0, 1.0, 1.0), (0.0, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0, 0.0)][layer]
                elif layer == 0:
                    t = [rng.uniform(0.7, 1.3) for _ in range(3)] + [1.0]
                elif layer == 1:
                    t = quat(rng)
                else:
                    t = [rng.uniform(-1, 1) for _ in range(3)] + [0.0]
                out += struct.pack('<4f', *t)
    return bytes(out)


def scenario_inputs(fam, sc, key, grid):
    """the constant buffers and textures of one scenario: dict reg -> bytes (cbufs), 'support', 'c0', 'tex0', 'tex1', and facts"""
    rng = random.Random(int(hashlib.sha256(f'{key}/{sc["name"]}'.encode()).hexdigest()[:16], 16))
    B = sc['bones']
    # the skeleton: a parent for every bone (c6), depth for the rounds
    parent, depth = [0] * B, [0] * B
    ident = set()
    for b in range(B):
        if fam['barrier']:
            blk = b - b % 64
            if b == 0:
                parent[b] = 0
            elif b == blk:            # a block's first bone (workgroup >= 1): itself, with an identity transform
                parent[b] = b
                ident.add(b)
            else:
                parent[b] = rng.randrange(max(blk, b - 6), b)
        else:
            parent[b] = rng.randrange(max(0, b - 4), b) if b else 0
        depth[b] = 0 if parent[b] == b else depth[parent[b]] + 1
    D = max(depth)
    c6 = {}
    for b in range(B):
        c6[28 * b] = parent[b]
        for k in range(4, 28):
            c6[28 * b + k] = f32(rng.uniform(-1, 1) if (k - 4) % 4 != 3 else rng.uniform(-2, 2))
    slots = list(range(sc.get('instances', 1)))
    rng.shuffle(slots)
    c5 = {}
    for d in range(max(len(slots), 64)):
        for k in range(4):
            c5[12 * d + k] = rng.randrange(TEX_H)
        for k in range(4, 8):
            c5[12 * d + k] = f32(rng.uniform(0.05, 0.95))
        for k in (8, 9):
            c5[12 * d + k] = rng.getrandbits(32) | rng.getrandbits(32) | rng.getrandbits(32) | 1   # most bones animated, bone 0 always
        for k in (10, 11):
            c5[12 * d + k] = f32(rng.uniform(-1, 1))
    c3, c4 = {}, {}
    if fam['barrier']:
        inst = sc['instance']
        c3 = {0: B, 1: D + 3 + sc.get('rounds_extra', 0), 4: inst}
        c4 = {0: inst}
        second = inst
    else:
        base = 5
        N = sc['instances']
        c3 = {0: B, 2: N, 3: base, 4: slots[7]}
        for g in range(N):
            c4[4 * (g + base)] = slots[g]
        second = slots[7]
    c0 = {196: SB_ADDR[0], 200: SB_ADDR[1], 1: grid[0], 2: grid[1], 3: grid[2], 128: grid[0], 129: grid[1], 130: grid[2]}
    support = {48 + 4 * i: f32(1.0) for i in range(73)}     # _m5[73] at byte 192, std140 stride 16: texture coordinate scales 1
    return dict(cbuf={0: words_bytes(c3, UBO_BYTES), 1: words_bytes(c4, UBO_BYTES), 2: words_bytes(c5, UBO_BYTES), 3: words_bytes(c6, UBO_BYTES)},
                c0=words_bytes(c0, UBO_BYTES), support=words_bytes(support, 4096),
                tex={r: textures(key, sc['name'], frozenset(ident), r, fam['textures'] == 2) for r in (0, 1)},
                depth=D, second=second)


@functools.lru_cache(maxsize=64)
def textures(key, scn, ident, reg, zero_scale):
    """a block root of the barrier kernels (its own parent, multi scenario) must keep its matrix round after round: an
    identity transform does for one texture; the two-texture kernels' blend of two identities is not exactly the
    identity, so there the root's scale is 0 (its matrix and translation stay 0)"""
    return texture(random.Random(int(hashlib.sha256(f'{key}/{scn}/tex{reg}'.encode()).hexdigest()[:16], 16)), ident, zero_scale)


# ---------- the independent reference G ----------
def make_g(orig_spv, work):
    glsl = run(['spirv-cross', '--vulkan-semantics', str(orig_spv)])
    m = re.findall(r'^shared uint (_\d+)\[(\d+)\];$', glsl, re.M)
    if len(m) != 1 or int(m[0][1]) != WORDS:
        raise RuntimeError(f'shared arrays {m}')
    name = m[0][0]
    gb = max(int(x) for x in re.findall(r'binding = (\d+)', glsl)) + 1
    glsl = glsl.replace(f'shared uint {name}[{WORDS}];',
                        f'layout(set = 0, binding = {gb}, std430) coherent buffer GSpill\n{{\n    uint gsp[];\n}};\n\nuint gbase;')
    out, i, n = [], 0, 0
    tok = f'{name}['
    while True:
        j = glsl.find(tok, i)
        if j < 0:
            out.append(glsl[i:])
            break
        if j > 0 and (glsl[j - 1].isalnum() or glsl[j - 1] == '_'):
            out.append(glsl[i:j + len(tok)])
            i = j + len(tok)
            continue
        k, depth = j + len(tok), 1
        while depth:
            depth += {'[': 1, ']': -1}.get(glsl[k], 0)
            k += 1
        out.append(glsl[i:j] + 'gsp[gbase + uint(' + glsl[j + len(tok):k - 1] + ')]')
        i, n = k, n + 1
    glsl = ''.join(out)
    nb = glsl.count('barrier();')
    glsl = glsl.replace('barrier();', 'memoryBarrierBuffer();\n    barrier();')
    glsl = glsl.replace('void main()\n{\n', 'void main()\n{\n    gbase = ((gl_WorkGroupID.z * gl_NumWorkGroups.y + gl_WorkGroupID.y) * gl_NumWorkGroups.x + gl_WorkGroupID.x) * '
                        f'{WORDS}u;\n', 1)
    src = work / 'g.comp'
    src.write_text(glsl)
    spv = work / 'g.spv'
    run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-S', 'comp', str(src), '-o', str(spv)])
    run(['spirv-val', '--target-env', 'vulkan1.1', str(spv)])
    return spv, gb, dict(accesses=n, barriers=nb)


# ---------- the seed ----------
def vkpack(path, keys):
    d = Path(path).read_bytes()
    magic, version, rsize, count, total = struct.unpack_from('<8sIIQQ', d)
    assert magic == b'TOTKVKP1' and version == 1 and rsize == 104 and total == len(d), path
    out = {}
    for i in range(count):
        rec = d[32 + 104 * i:32 + 104 * (i + 1)]
        name = rec[:84].split(b'\0', 1)[0].decode('ascii')
        if name[:16] in keys:
            _, off, length = struct.unpack_from('<IQQ', rec, 84)
            out[name] = d[off:off + length]
    return out


# ---------- scenarios and cases ----------
def scenarios(fam):
    if fam['barrier']:
        return [dict(name='one', bones=61, instance=1, X=1),           # 61 bones: 3 invocations return before the barriers
                dict(name='multi', bones=573, instance=1, X=9)]         # 9 workgroups, a skeleton block each
    return [dict(name='full', bones=16, instances=64, X=1),             # (63 * 16 + 15) * 48 + 44 = 49,148: all 48 KB
            dict(name='multi', bones=5, instances=200, X=4)]            # 4 workgroups, the last one partly returning


def cases(X, quick):
    """name: (grid, K (None: the workgroups), mode, LP_NUM_THREADS, must equal); a direct dispatch's commands follow the
    split rule (split_count), the others are one"""
    c = {'E': ((X, 1, 1), None, 'direct', LP, True)}
    if X > 1:
        c['x'] = ((X, 2, 1), 3, 'direct', LP, True)        # X > K: along x
    else:
        c['z'] = ((X, 2, 5), 4 * X, 'direct', LP, True)    # X*Y <= K: along z
    if quick:
        return c
    c.update({
        'E512': ((X, 1, 1), 512, 'direct', LP, True),
        'z': ((X, 2, 5), 4 * X, 'direct', LP, True),       # cz = 2: 3 commands
        'y': ((X, 6, 2), 2 * X, 'direct', LP, True),       # cy = 2: 6 commands
        'bz': ((X, 256 // X, 3), 512, 'direct', LP, True),          # ~768 groups, K 512: along z, 2 commands
        'by': ((X, 600 // X + 1, 2), 512, 'direct', LP, True),      # ~1200 groups, X*Y > 512: along y, 4 commands
        'bx': ((600, 2, 1), 512, 'direct', LP, True),               # X > 512: along x, 4 commands (gid past the bones returns)
        'ind': ((X, 3, 2), 6 * X, 'indirect', LP, True),
        'ind1': ((X, 3, 2), 1, 'indirect', '1', True),
        'W1': ((X, 3, 1), 1, 'whole', '1', True),
        'NEG': ((X, 16, 1), 2, 'whole', '8', False),
    })
    if X > 1:
        c['NEGx'] = ((X, 2, 1), 3, 'nobase', LP, False)
    return c


def split_count(grid, K):
    X, Y, Z = grid
    if X * Y * Z <= K:
        return 1
    if X * Y <= K:
        return -(-Z // (K // (X * Y)))
    if X <= K:
        return Z * -(-Y // (K // X))
    return Y * Z * -(-X // K)


def jobs_now():
    cpus = os.cpu_count() or 4
    try:
        load = float(open('/proc/loadavg').read().split()[0])
    except OSError:
        load = 0.0
    return max(1, int((cpus - load) // int(LP)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--keys', default=','.join(PICK))
    ap.add_argument('--all', action='store_true')
    ap.add_argument('--quick', action='store_true')
    ap.add_argument('--orig', type=Path, default=ORIG)
    ap.add_argument('--seed', type=Path, default=SEED)
    ap.add_argument('--out', type=Path)
    ap.add_argument('--jobs', type=int, default=0)
    ap.add_argument('--timeout', type=int, default=600)
    ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    if not os.path.exists(os.environ.get('VK_ICD_FILENAMES', '')):
        os.environ['VK_ICD_FILENAMES'] = '/usr/share/vulkan/icd.d/lvp_icd.json'
    t0 = time.time()
    if a.all:
        keys = sorted({p.name[:16] for p in a.orig.glob('*.spv')})
    else:
        keys = a.keys.split(',')
    jobs = a.jobs or jobs_now()
    tmp = Path(tempfile.mkdtemp(prefix='spill_e2e_'))
    csrun2 = tmp / 'csrun2'
    run(['gcc', '-O1', '-Wall', '-Werror', '-o', str(csrun2), str(HERE / 'csrun2.c'), '-lvulkan'])
    seed = vkpack(a.seed, set(keys))
    lim = run(['sh', '-c', 'vulkaninfo 2>/dev/null | grep -m1 maxComputeSharedMemorySize; vulkaninfo 2>/dev/null | grep -m1 driverInfo']).split('\n')
    print(f'{len(keys)} kernels, {jobs} runs at a time; lavapipe: {"; ".join(x.strip() for x in lim if x.strip())}', flush=True)

    kern, tasks = {}, []
    for key in keys:
        osp = sorted(a.orig.glob(f'{key}*-*.spv'))
        assert len(osp) == 1, (key, osp)
        stem = osp[0].name[:-4]
        o_spv, o_vk = osp[0].read_bytes(), osp[0].with_suffix('.vk').read_text()
        s_spv, s_vk = seed[stem + '.spv'], seed[stem + '.vk'].decode()
        work = tmp / key
        work.mkdir()
        (work / 'orig.spv').write_bytes(o_spv)
        (work / 'spill.spv').write_bytes(s_spv)
        vo, vs = parse_vk(o_vk), parse_vk(s_vk)
        assert vs['spill'] == (SLICE, 0, 1), vs['spill']
        nsb = sum(1 for b in vo['b'] if b['kind'] == 6)
        ntx = sum(1 for b in vo['b'] if b['kind'] == 13)
        fam = dict(barrier=bool(spv_facts(o_spv)['barriers']), sbufs=nsb, textures=ntx)
        g_spv, g_b, g_info = make_g(work / 'orig.spv', work)
        st = static_checks(o_spv, s_spv, vs)
        kern[key] = dict(stem=stem, fam=fam, vo=vo, vs=vs, g=(g_spv, g_b), g_info=g_info, static=st,
                         sha=dict(orig=hashlib.sha256(o_spv).hexdigest(), spill=hashlib.sha256(s_spv).hexdigest()))
        for sc in scenarios(fam):
            X = sc['X']
            cs = cases(X, a.quick)
            grids = sorted({(X, 1, 1)} | {c[0] for c in cs.values()})
            for g in grids:
                tasks.append((key, sc['name'], 'O', g, None, 'whole', LP, None, 0))
                if not a.quick or g == (X, 1, 1):
                    tasks.append((key, sc['name'], 'G', g, None, 'whole', LP, None, 0))
            if fam['barrier']:
                tasks.append((key, sc['name'], 'O+5', (X, 1, 1), None, 'whole', LP, None, 5))
            for name, (g, K, mode, thr, _) in cs.items():
                for fill in (0x00, 0xcd):
                    tasks.append((key, sc['name'], name, g, K if K else g[0] * g[1] * g[2], mode, thr, fill, 0))
    print(f'{len(tasks)} runs', flush=True)

    def specs(k, which, inp, d, groups):
        refl = k['vo'] if which in ('O', 'G') else k['vs']
        out = []
        for b in refl['b']:
            if b['kind'] == 25:
                continue
            if b['dtype'] == 6:
                f = d / f'u{b["binding"]}.bin'
                f.write_bytes(inp['support'] if b['kind'] == 1 else inp['c0'] if b['kind'] == 4 else inp['cbuf'][b['reg']])
                out.append(f'{b["binding"]}:u:{UBO_BYTES}:{f}')
            elif b['dtype'] == 7 and b['kind'] == 6:
                out.append(f'{b["binding"]}:s:{OUT_BYTES}')
            elif b['dtype'] == 1 and b['kind'] == 13:
                f = d / f't{b["binding"]}.bin'
                f.write_bytes(inp['tex'][b['reg']])
                out.append(f'{b["binding"]}:t:2daf:{TEX_W}x{TEX_H}x{TEX_L}:{f}')
            else:
                raise RuntimeError(f'binding {b}')
        if which == 'G':
            out.append(f'{k["g"][1]}:s:{groups * SLICE}')
        return out

    def one(task):
        key, scn, name, grid, K, mode, thr, fill, extra = task
        k = kern[key]
        sc = next(s for s in scenarios(k['fam']) if s['name'] == scn)
        d = tmp / key / f'{scn}-{name}-{"x".join(map(str, grid))}-{fill if fill is not None else "r"}'
        d.mkdir()
        inp = scenario_inputs(k['fam'], dict(sc, rounds_extra=extra), key, grid)
        groups = grid[0] * grid[1] * grid[2]
        which = 'O' if name.startswith('O') else 'G' if name == 'G' else 'S'
        spv = tmp / key / ('orig.spv' if which == 'O' else 'spill.spv') if which != 'G' else k['g'][0]
        cmd = [str(csrun2), str(spv), '-g', *map(str, grid)]
        if which == 'S':
            sb = next(b['binding'] for b in k['vs']['b'] if b['kind'] == 25)
            cmd += ['-spill', str(sb), str(SLICE), str(K), '-fill', str(fill), '-mode', 'direct' if mode == 'nobase' else mode]
            cmd += ['-nobase'] if mode == 'nobase' else []
        cmd += specs(k, which, inp, d, groups)
        env = dict(os.environ, LP_NUM_THREADS=thr)
        t1 = time.time()
        try:
            r = subprocess.run(cmd, cwd=d, capture_output=True, text=True, env=env, timeout=a.timeout)
        except subprocess.TimeoutExpired:
            return task, None, 'over the time limit (hang?)', None, time.time() - t1
        if r.returncode:
            return task, None, (r.stdout + r.stderr).strip()[-400:], None, time.time() - t1
        refl = k['vo'] if which in ('O', 'G') else k['vs']
        outs = {}
        for b in refl['b']:
            if b['kind'] == 6:
                v = (d / f'out_{b["binding"]}.bin').read_bytes()
                outs[b['reg']] = (hashlib.sha256(v).hexdigest(), sum(1 for x in struct.unpack(f'<{len(v) // 4}I', v) if x not in (0, 0xcdcdcdcd)))
        sp = None
        if (which == 'S' and name == 'E' and fill == 0xcd) or (which == 'G' and grid == (sc['X'], 1, 1)):
            v = (d / (f'spill_{sb}.bin' if which == 'S' else f'out_{k["g"][1]}.bin')).read_bytes()
            ws = struct.unpack(f'<{len(v) // 4}I', v)
            per, top = [], []
            for s in range(len(ws) // WORDS):
                idx = [i for i, x in enumerate(ws[s * WORDS:(s + 1) * WORDS]) if x != 0xcdcdcdcd]
                per.append(len(idx))
                top.append(4 * idx[-1] + 3 if idx else None)
            sp = (per, top)
        if not a.keep:
            for p in d.iterdir():
                p.unlink()
        return task, outs, r.stdout.strip(), sp, time.time() - t1

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        results = list(pool.map(one, tasks))
    res = {(t[0], t[1], t[2], t[3], t[7]): (outs, info, sp, secs) for t, outs, info, sp, secs in results}
    run_secs = sum(r[4] for r in results)

    report, failed = [], 0
    for key in keys:
        k = kern[key]
        row = dict(key=key, stem=k['stem'], family=k['fam'], sha256=k['sha'], static=k['static'], g=k['g_info'],
                   scenarios={}, verdict='ok', notes=[])
        if not k['static']['ok']:
            row['verdict'] = 'FAILED'
            row['notes'].append(f'static: {k["static"]["bad"]}')
        for sc in scenarios(k['fam']):
            X = sc['X']
            base = (X, 1, 1)
            cs = cases(X, a.quick)
            srow = dict(sc, variants={})
            ref_o = res[(key, sc['name'], 'O', base, None)]
            if ref_o[0] is None:
                row['verdict'] = 'FAILED'
                row['notes'].append(f'{sc["name"]} O: {ref_o[1]}')
                row['scenarios'][sc['name']] = srow
                continue
            ref = {r: v[0] for r, v in ref_o[0].items()}
            srow['nontrivial'] = {r: v[1] for r, v in ref_o[0].items()}
            srow['output_sha256'] = ref
            if not all(srow['nontrivial'].values()):
                row['verdict'] = 'FAILED'
                row['notes'].append(f'{sc["name"]}: an output with no words that are neither 0 nor the fill')
            srow['O_grid_seconds'] = round(ref_o[3], 1)
            # the reference over every grid: O(grid) = O(X x 1 x 1) (copies along y / z), G(grid) = O
            for (kk, scn, nm, g, fl), v in res.items():
                if kk != key or scn != sc['name'] or nm not in ('O', 'G'):
                    continue
                if v[0] is None:
                    srow['variants'][f'{nm}{g}'] = f'ran no: {v[1]}'
                    row['verdict'] = 'FAILED'
                    continue
                same = {r: x[0] for r, x in v[0].items()} == ref
                srow['variants'][f'{nm}{g}'] = 'equal' if same else 'DIFFERENT'
                if not same:
                    row['verdict'] = 'FAILED'
                if nm == 'G' and g == base and v[2] is not None:
                    srow['G_words_written_per_slice'], srow['G_max_byte_per_slice'] = v[2]
            if k['fam']['barrier']:
                o5 = res[(key, sc['name'], 'O+5', base, None)]
                srow['converged'] = o5[0] is not None and {r: x[0] for r, x in o5[0].items()} == ref
                if not srow['converged']:
                    row['verdict'] = 'FAILED'
                    row['notes'].append(f'{sc["name"]}: 5 more rounds change the output (not converged; the race inside a round may matter)')
            for name, (g, K, mode, thr, must) in cs.items():
                cell = {}
                for fill in (0x00, 0xcd):
                    outs, info, sp, secs = res[(key, sc['name'], name, g, fill)]
                    if outs is None:
                        cell[f'{fill:#04x}'] = f'ran no: {info}'
                        if must:
                            row['verdict'] = 'FAILED'
                        continue
                    last = info.splitlines()[-1]
                    cmds = int(last.split(' commands')[0].rsplit(' ', 1)[1]) if ' commands' in last else -1
                    want = split_count(g, K or g[0] * g[1] * g[2]) if mode in ('direct', 'nobase') else 1
                    same = {r: x[0] for r, x in outs.items()} == ref
                    cell[f'{fill:#04x}'] = ('equal' if same else 'DIFFERENT') + f', {cmds} command(s)' +                         (', feedback = the record' if mode == 'indirect' and 'feedback' in info and 'the record' in info else '')
                    if must and (not same or cmds != want):
                        row['verdict'] = 'FAILED'
                    if must and mode == 'indirect' and not ('feedback' in info and 'the record' in info):
                        row['verdict'] = 'FAILED'
                    if name == 'E' and fill == 0xcd and sp is not None:
                        srow['E_words_written_per_slice'], srow['E_max_byte_per_slice'] = sp
                srow['variants'][name] = dict(grid=g, K=K, mode=mode, LP_NUM_THREADS=thr, **cell)
                fills = {v.split(',')[0] for kk2, v in cell.items() if kk2.startswith('0x')}
                if must and len(fills) > 1:
                    row['notes'].append(f'{sc["name"]} {name}: the fill changes the output')
            row['scenarios'][sc['name']] = srow
        if row['verdict'] != 'ok':
            failed += 1
        report.append(row)

    for row in report:
        neg = []
        for scn, s in row['scenarios'].items():
            for nn in ('NEG', 'NEGx'):
                v = s['variants'].get(nn)
                if v:
                    neg.append(f'{nn}.{scn}:{v.get("0x00", "?").split(",")[0]}/{v.get("0xcd", "?").split(",")[0]}')
        st = row['static']
        print(f"{row['key']} {'B' if row['family']['barrier'] else '-'} s{row['family']['sbufs']} t{row['family']['textures']}  {row['verdict']:7s}"
              f"  barriers {st.get('barriers_orig')} -> {st.get('barriers_spill')} coherent {st.get('coherent')}  NEG {' '.join(neg) or '-'}", flush=True)
        for scn, s in row['scenarios'].items():
            bad = {n: v for n, v in s['variants'].items() if (isinstance(v, str) and v != 'equal') or
                   (isinstance(v, dict) and not n.startswith('NEG') and not all(str(x).startswith('equal') for kk, x in v.items() if kk.startswith('0x')))}
            print(f"    {scn}: nontrivial {s.get('nontrivial')} converged {s.get('converged', '-')} E words/slice {s.get('E_words_written_per_slice', '?')[:4]}"
                  f" max byte {s.get('E_max_byte_per_slice', '?')[:4]}" + (f'  NOT EQUAL: {bad}' if bad else ''), flush=True)
        for n in row['notes']:
            print(f'    note: {n}')
    summary = dict(kernels=keys, quick=a.quick, runs=len(tasks), jobs=jobs, seconds=round(time.time() - t0, 1), run_seconds=round(run_secs, 1),
                   lavapipe=[x.strip() for x in lim if x.strip()], failed=failed, coverage=COVERAGE, rows=report)
    print('coverage: ' + ' '.join(COVERAGE.values()))
    if a.out:
        a.out.mkdir(parents=True, exist_ok=True)
        (a.out / ('spill_e2e-quick.json' if a.quick else 'spill_e2e.json')).write_text(json.dumps(summary, indent=1, default=str))
    print(f'spill_e2e: {len(keys)} kernels, {len(tasks)} runs in {time.time() - t0:.0f} s: ' + ('ok' if not failed else f'FAILED ({failed})'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
