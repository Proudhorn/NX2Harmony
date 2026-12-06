"""Source edits to the vendored Ryujinx shader translator for the Z-A port, shared by build_xlate.sh (in the container)
and prepare_xlate_src.py (on the PC).

DrawParametersReplace (taken when the accessor answers QueryHasConstantBufferDrawParameters, TOTK_XLATE_DRAW_PARAMS=1)
replaces NVN's draw constants in c0 with Vulkan's draw parameters. Only the base instance (c0[0x644]) is replaced here:
the translator makes InstanceID = InstanceIndex - BaseInstance and Trinity's shaders add c0[0x644] back (793 vertex
shaders; this backend left it 0, so a draw with a base instance read instance 0's data). The base vertex (c0[0x640]) and
draw index (c0[0x648]) stay in the driver bank (0): VertexID is Vulkan's VertexIndex, which already includes the vertex
offset / first vertex, and the shaders add c0[0x640] to it, so BaseVertex there would count the offset twice.

Two more edits for Samurai Warriors 5 (KTGL, NVN1; docs/DESIGN-SW5.md 7.4), each behind an environment switch of the
translator's own process, so that with both switches unset every module and res.json is byte for byte what the build
without them gives (design 4.5 criterion 5: Kirby's whole seed rebuilt with both off is the same seed.vkpack):

  combined_tex  TOTK_XLATE_COMBINED_TEX=1: Program.cs TexSlot also maps combined handles (nvnCommandBufferBindTexture,
                c[2] + 0x20, 32 slots of 8 bytes) to slots 0-31, the same slot numbers the runtime answers (tex:N) and
                vk_reflect.py's COMBINED_BASE decodes. Unset, a combined handle gets no slot: QuerySamplerType notes "no PC
                type, 2D" and records no tex_queried, so a buffer texture bound there (KTGL's light and decal lists, AoC
                README.md:54) is read as 2D with no dependency, and the default variant matches silently (review
                p0-shaders.md 6.3). The same mapping as the NS2 translator's (prepare_xlate_ns2.py CombinedBase).
  register_offsets  TOTK_XLATE_REG_OFFSET=1: texel offsets read from a register (Maxwell AOFFI / PTP from a non-immediate)
                are not constants. Ryujinx 1.3.2 puts them into an OpConstantComposite and passes them as ConstOffset /
                ConstOffsets, which is invalid SPIR-V (the translation fails: SPIRV-Cross throws on it, so the draw is
                skipped; sw5/p3-controls/reg_offset_probe.py, the control of this switch on synthetic code). With the
                switch: a non-constant vector is an OpCompositeConstruct and passes as Offset (nxnative's Ryujinx,
                dm/third_party/ryujinx Instructions.cs, MIT: "offsetsConst"); a fetch's register offset goes into its
                coordinates, because Vulkan takes a non-constant Offset on gathers only (VUID-RuntimeSpirv-Offset-10213;
                the NS2 translator's fix, prepare_xlate_ns2.py "A texel fetch with an offset read from a register"); a
                four-offset gather of non-constant offsets is four gathers at one offset each, texel (i0, j0) of each
                (nxnative's). Constant offsets keep ConstOffset / ConstOffsets, byte for byte as before. A sample (neither
                fetch nor gather) with a register offset still passes Offset, which Vulkan refuses: with the switch it is
                translated, and spirv-val sets it aside (sw5_seed.py class spirv-val:offset-not-constant).

  python3 xlate_edits.py <vendor/ryujinx folder> [<totk_xlate Program.cs>]
"""
import sys
from pathlib import Path

COMBINED_TEX_ENV = 'TOTK_XLATE_COMBINED_TEX'
REG_OFFSET_ENV = 'TOTK_XLATE_REG_OFFSET'

CASES = {
    'BaseVertex': """                        case Constants.NvnBaseVertexByteOffset / 4:
                            operation.SetSource(srcIndex, GenerateLoad(IoVariable.BaseVertex));
                            modified = true;
                            break;
""",
    'DrawIndex': """                        case Constants.NvnDrawIndexByteOffset / 4:
                            operation.SetSource(srcIndex, GenerateLoad(IoVariable.DrawIndex));
                            modified = true;
                            break;
""",
}


def read_lf(p):
    return p.read_bytes().decode('utf-8').replace('\r\n', '\n')


def replace_once(p, s, pairs):
    for old, new in pairs:
        assert s.count(old) == 1, f'{p.name}: expected once: {old[:100]!r}'
        s = s.replace(old, new)
    return s


def base_instance_only(ryujinx):
    p = Path(ryujinx) / 'src/Ryujinx.Graphics.Shader/Translation/Transforms/DrawParametersReplace.cs'
    s = read_lf(p)
    for name, text in CASES.items():
        assert s.count(text) == 1, f'DrawParametersReplace: the {name} case is not the expected text'
        s = s.replace(text, '')
    assert 'GenerateLoad(IoVariable.BaseInstance)' in s
    p.write_bytes(s.encode('utf-8'))
    print('DrawParametersReplace: base instance only', p)


# ---- TOTK_XLATE_COMBINED_TEX (Program.cs, the translator service's accessor)

TEXSLOT_OLD = """            int bytes = off0 * 4;
            return (cbufSlot < 0 || (cbufSlot & 0xffff) == 2) && bytes >= TexBase && bytes < SampBase && (bytes - TexBase) % 8 == 0 ? (bytes - TexBase) / 8 : -1;
        }
"""
TEXSLOT_NEW = """            int bytes = off0 * 4;
            // HarmonyOS port (Samurai Warriors 5): TOTK_XLATE_COMBINED_TEX=1 maps combined handles too (see CombinedTex)
            if (CombinedTex && (cbufSlot < 0 || (cbufSlot & 0xffff) == 2) && bytes >= CombinedBase && bytes < CombinedBase + 8 * CombinedSlots && (bytes - CombinedBase) % 8 == 0) return (bytes - CombinedBase) / 8;
            return (cbufSlot < 0 || (cbufSlot & 0xffff) == 2) && bytes >= TexBase && bytes < SampBase && (bytes - TexBase) % 8 == 0 ? (bytes - TexBase) / 8 : -1;
        }
"""
TEXSLOT_HEAD_OLD = """        int TexSlot(int handle, int cbufSlot)
        {
"""
TEXSLOT_HEAD_NEW = """        // HarmonyOS port (Samurai Warriors 5, KTGL): TOTK_XLATE_COMBINED_TEX=1 gives combined handles (nvnCommandBufferBindTexture,
        // c[2] + 0x20, 32 slots of 8 bytes) the same slot numbers as the separate table, as the runtime answers them (tex:N) and
        // vk_reflect.py decodes them (COMBINED_BASE); unset, they get none (the type query notes "2D" and records no dependency).
        static readonly bool CombinedTex = Environment.GetEnvironmentVariable("TOTK_XLATE_COMBINED_TEX") == "1";
        const int CombinedBase = 0x20, CombinedSlots = 32;
        int TexSlot(int handle, int cbufSlot)
        {
"""


def combined_tex(program_cs):
    p = Path(program_cs)
    s = read_lf(p)
    assert 'CombinedTex' not in s, f'{p}: CombinedTex is there already'
    s = replace_once(p, s, [(TEXSLOT_HEAD_OLD, TEXSLOT_HEAD_NEW), (TEXSLOT_OLD, TEXSLOT_NEW)])
    p.write_bytes(s.encode('utf-8'))
    print(f'Program.cs: combined handles behind {COMBINED_TEX_ENV}=1', p)


# ---- TOTK_XLATE_REG_OFFSET (Ryujinx's SPIR-V code generator, GenerateTextureSample)

CLASS_OLD = """    static class Instructions
    {
"""
CLASS_NEW = """    static class Instructions
    {
        // HarmonyOS port (Samurai Warriors 5): TOTK_XLATE_REG_OFFSET=1 translates texel offsets read from a register (xlate_edits.py)
        private static readonly bool RegisterOffsets = Environment.GetEnvironmentVariable("TOTK_XLATE_REG_OFFSET") == "1";

"""
ASSEMBLE_OLD = """            SpvInstruction AssembleOffsetVector(int count)
            {
                if (count > 1)
                {
                    SpvInstruction[] elems = new SpvInstruction[count];

                    for (int index = 0; index < count; index++)
                    {
                        elems[index] = Src(AggregateType.S32);
                    }

                    SpvInstruction vectorType = context.TypeVector(context.TypeS32(), count);

                    return context.ConstantComposite(vectorType, elems);
                }
                else
                {
                    return Src(AggregateType.S32);
                }
            }
"""
ASSEMBLE_NEW = """            // HarmonyOS port (TOTK_XLATE_REG_OFFSET=1; nxnative's Ryujinx, MIT): texel offsets read from a register (Maxwell AOFFI / PTP
            // from a non-immediate) are not constants; an OpConstantComposite of them passed as ConstOffset / ConstOffsets is invalid
            // SPIR-V. Constant offsets keep the old form byte for byte; without the switch offsetsConst stays true
            bool offsetsConst = true;

            SpvInstruction AssembleOffsetVector(int count)
            {
                if (count > 1)
                {
                    SpvInstruction[] elems = new SpvInstruction[count];

                    for (int index = 0; index < count; index++)
                    {
                        elems[index] = Src(AggregateType.S32);
                    }

                    SpvInstruction vectorType = context.TypeVector(context.TypeS32(), count);

                    if (RegisterOffsets && Array.Exists(elems, e => e.Opcode != Op.OpConstant))
                    {
                        offsetsConst = false;

                        return context.CompositeConstruct(vectorType, elems);
                    }

                    return context.ConstantComposite(vectorType, elems);
                }
                else
                {
                    SpvInstruction elem = Src(AggregateType.S32);

                    if (RegisterOffsets && elem.Opcode != Op.OpConstant)
                    {
                        offsetsConst = false;
                    }

                    return elem;
                }
            }
"""
OPERANDS_OLD = """            if (hasOffset)
            {
                operandsMask |= ImageOperandsMask.ConstOffset;
                operandsList.Add(offsets[0]);
            }
            else if (hasOffsets)
            {
                operandsMask |= ImageOperandsMask.ConstOffsets;
"""
OPERANDS_NEW = """            if (hasOffset && intCoords && !offsetsConst)
            {
                // HarmonyOS port (TOTK_XLATE_REG_OFFSET=1; the NS2 translator's fix): a fetch's register offset goes into its
                // coordinates, since Vulkan takes a non-constant Offset on gathers only (VUID-RuntimeSpirv-Offset-10213).
                // texelFetchOffset(P, lod, o) is texelFetch(P + o, lod); an array layer gets 0
                SpvInstruction fetchOffset = offsets[0];

                if (pCount > coordsCount)
                {
                    SpvInstruction[] padded = new SpvInstruction[pCount];

                    for (int index = 0; index < pCount; index++)
                    {
                        padded[index] = index >= coordsCount ? context.Constant(context.TypeS32(), 0) :
                            coordsCount > 1 ? context.CompositeExtract(context.TypeS32(), fetchOffset, (SpvLiteralInteger)index) : fetchOffset;
                    }

                    fetchOffset = context.CompositeConstruct(context.TypeVector(context.TypeS32(), pCount), padded);
                }

                pCoords = context.IAdd(pCount > 1 ? context.TypeVector(context.TypeS32(), pCount) : context.TypeS32(), pCoords, fetchOffset);
            }
            else if (hasOffset)
            {
                operandsMask |= offsetsConst ? ImageOperandsMask.ConstOffset : ImageOperandsMask.Offset;
                operandsList.Add(offsets[0]);
            }
            else if (hasOffsets && offsetsConst)
            {
                operandsMask |= ImageOperandsMask.ConstOffsets;
"""
GATHER_OLD = """            if (intCoords)
            {
                result = context.ImageFetch(resultType, image, pCoords, operandsMask, operands);
            }
            else if (isGather)
            {
"""
GATHER_NEW = """            if (intCoords)
            {
                result = context.ImageFetch(resultType, image, pCoords, operandsMask, operands);
            }
            else if (isGather && hasOffsets && !offsetsConst)
            {
                // HarmonyOS port (TOTK_XLATE_REG_OFFSET=1; nxnative's Ryujinx): ConstOffsets must be constant. Each texel of a
                // four-offset gather is texel (i0, j0) of a gather at that one offset, component w of its result (gather order:
                // i0j1, i1j1, i1j0, i0j0)
                SpvInstruction[] texels = new SpvInstruction[4];

                for (int index = 0; index < 4; index++)
                {
                    SpvInstruction[] gatherOperands = [.. operands, offsets[index]];
                    ImageOperandsMask gatherMask = operandsMask | ImageOperandsMask.Offset;
                    SpvInstruction texel4 = isShadow
                        ? context.ImageDrefGather(resultType, image, pCoords, dRef, gatherMask, gatherOperands)
                        : context.ImageGather(resultType, image, pCoords, compIdx, gatherMask, gatherOperands);

                    texels[index] = context.CompositeExtract(context.TypeFP32(), texel4, 3);
                }

                result = context.CompositeConstruct(resultType, texels);
            }
            else if (isGather)
            {
"""


def register_offsets(ryujinx):
    p = Path(ryujinx) / 'src/Ryujinx.Graphics.Shader/CodeGen/Spirv/Instructions.cs'
    s = read_lf(p)
    assert 'RegisterOffsets' not in s, f'{p}: RegisterOffsets is there already'
    s = replace_once(p, s, [(CLASS_OLD, CLASS_NEW), (ASSEMBLE_OLD, ASSEMBLE_NEW), (OPERANDS_OLD, OPERANDS_NEW), (GATHER_OLD, GATHER_NEW)])
    p.write_bytes(s.encode('utf-8'))
    print(f'Instructions.cs: register texel offsets behind {REG_OFFSET_ENV}=1', p)


if __name__ == '__main__':
    base_instance_only(sys.argv[1])
    register_offsets(sys.argv[1])
    if len(sys.argv) > 2:
        combined_tex(sys.argv[2])
