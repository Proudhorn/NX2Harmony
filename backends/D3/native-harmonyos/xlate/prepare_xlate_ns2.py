"""The shader translator for Switch 2 (NVN2, Ampere) games, prepared on the PC as prepare_xlate_src.py does for the
Switch 1 ports, then published in the .NET container the same way:

  - the translation service is the reference's games/totk/tools/totk_xlate (Program.cs, Service.cs, VulkanReflection.cs:
    the SPIR-V + .vk/.vv output the HarmonyOS runtime reads), as for Tears of the Kingdom and Z-A;
  - the Ryujinx shader translator under it is seedds/nxnative's dm/third_party/ryujinx (MIT): Ryujinx 1.3.2 with its own
    fixes and the Ampere frontend (Decoders/DecoderAmpere.cs, Instructions/InstEmitAmpere*.cs, Transforms/TensorPass.cs)
    that Ocarina of Time needs, newer than MacNativeGames' patch 0006 (float atomics, ATOMG.CAS, HMMA chains, the
    multi-output dead-code fix of its wind solver, ...). Taken from NXNATIVE (default ../nxnative beside this backend);
  - the reference's Ryujinx patches are applied where they are not in nxnative already (0002 is, in a later form);
  - the HarmonyOS accessor answers of build_xlate.sh (TOTK_XLATE_SB_ALIGN, TOTK_XLATE_DRAW_PARAMS) and xlate_edits.py;
  - the Switch 2 answers, as MacNativeGames' translator gives them (from seedds/nxnative d3995ca4 / a7bd05f4, MIT):
    a job "arch": "sm86" sets TranslationFlags.Ampere, the job's c1 data bounds an Ampere jump table
    (QueryConstantBuffer1Size), "nvn2_cs" gives an NVN2 compute shader's own c[0] layout (QueryAmpereComputeC0Layout),
    and combined texture handles (nvnCommandBufferBindTexture, c[2] + 0x20, 32 slots) get their slot's type;
  - shared memory past the host's limit in a storage buffer (Swap2-Native's SharedSpillInfo, MIT; Mario Kart World P2,
    docs/design/P2-spill.md 5.3.6): a job's "smem_max" or TOTK_XLATE_SMEM_MAX turns it on, res.json "spill" records it.

  python native-harmonyos/xlate/prepare_xlate_ns2.py <out folder>
  docker run --rm -v <out>:/src -v <bin>:/out mcr.microsoft.com/dotnet/sdk:10.0-noble-aot \\
      sh /src/games/totk/tools/totk_xlate/publish_native.sh dotnet --out /out
"""
import os, re, shutil, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from ohos_env import UPSTREAM   # noqa: E402

NXNATIVE = Path(os.environ.get('NXNATIVE') or HERE.parents[2] / 'nxnative')   # NX2Harmony sets it; else backends/nxnative
out = Path(os.path.abspath(sys.argv[1]))   # absolute (Python 3.9's resolve() leaves a missing path relative on Windows)
if out.exists():
    shutil.rmtree(out)
xl = out / 'games/totk/tools/totk_xlate'
ryu = out / 'vendor/ryujinx'
shutil.copytree(UPSTREAM / 'games/totk/tools/totk_xlate', xl, ignore=shutil.ignore_patterns('bin', 'obj'))
shutil.copytree(NXNATIVE / 'dm/third_party/ryujinx', ryu, ignore=shutil.ignore_patterns('bin', 'obj'))
TEXT = {'.cs', '.csproj', '.props', '.targets', '.patch', '.sh', '.json', '.py'}
for p in out.rglob('*'):
    if p.is_file() and p.suffix in TEXT:
        b = p.read_bytes()
        if b'\r\n' in b:
            p.write_bytes(b.replace(b'\r\n', b'\n'))
assert (ryu / 'src/Ryujinx.Graphics.Shader/Decoders/DecoderAmpere.cs').is_file(), 'nxnative Ryujinx without the Ampere frontend'


def edit(path, pairs, optional=()):
    s = path.read_bytes().decode('utf-8')
    for old, new in pairs:
        if old in optional and s.count(old) == 0:
            continue   # a code path this translator base does not have
        assert s.count(old) == 1, f'{path.name}: expected once: {old[:80]!r}'
        s = s.replace(old, new)
    path.write_bytes(s.encode('utf-8'))   # LF kept (write_text would write CRLF on Windows)


# the HarmonyOS accessor answers, word for word as build_xlate.sh adds them
script = (HERE / 'build_xlate.sh').read_text(encoding='utf-8')
add = re.search(r'add = anchor \+ """(.*?)"""', script, re.S).group(1)
anchor = "        public int QueryTextureArrayLengthFromPool() => 32;\n"
prog = xl / 'Program.cs'
assert 'QueryHasUnalignedStorageBuffer' not in prog.read_text(encoding='utf-8')
edit(prog, [(anchor, anchor + add)])

# the Switch 2 answers (MacNativeGames games/totk/tools/totk_xlate/Program.cs and Service.cs, from seedds/nxnative, MIT)
edit(prog, [
    ("    const int TexBase = 0x168, SampBase = 0x568;",
     "    // Combined handles (nvnCommandBufferBindTexture) are at c[2] + 0x20, 32 slots of 8 bytes, with the same slot numbers as the\n"
     "    // separate table (MacNativeGames Program.cs CombinedBase: Pokopia's auto-exposure fetched its histogram through one).\n"
     "    const int CombinedBase = 0x20, CombinedSlots = 32;\n"
     "    const int TexBase = 0x168, SampBase = 0x568;"),
    ("            return (cbufSlot < 0 || (cbufSlot & 0xffff) == 2) && bytes >= TexBase && bytes < SampBase && (bytes - TexBase) % 8 == 0 ? (bytes - TexBase) / 8 : -1;",
     "            if (cbufSlot >= 0 && (cbufSlot & 0xffff) != 2) return -1;\n"
     "            if (bytes >= TexBase && bytes < SampBase && (bytes - TexBase) % 8 == 0) return (bytes - TexBase) / 8;\n"
     "            if (bytes >= CombinedBase && bytes < CombinedBase + 8 * CombinedSlots && (bytes - CombinedBase) % 8 == 0) return (bytes - CombinedBase) / 8;\n"
     "            return -1;"),
    ("        public bool QueryHostReducedPrecision() => _job[\"reduced\"] is JsonNode n && (bool)n;\n",
     "        public bool QueryHostReducedPrecision() => _job[\"reduced\"] is JsonNode n && (bool)n;\n"
     "        // Switch 2 (NVN2, Ampere code; from seedds/nxnative d3995ca4 / a7bd05f4, MIT): an Ampere jump table ends at the end of the c1 data the\n"
     "        // host knows at the latest; a compute shader's own driver constant layout in c[0] (uniform buffer entries, storage buffer entries,\n"
     "        // texture handles, its size, the push constant bytes) comes with the job as nvn2_cs, read from its control section.\n"
     "        public int QueryConstantBuffer1Size() => _c1.Length;\n"
     "        public int[] QueryAmpereComputeC0Layout() => _job[\"nvn2_cs\"] is JsonArray l ? l.Select(v => (int)v).ToArray() : null;\n"
     "        // NVN2 task and mesh shaders, translated as compute (HarmonyOS port: Maleoon has no VK_EXT_mesh_shader): the stage memory's offsets in shared\n"
     "        // memory (the workgroup's number, the input, the outputs, a mesh shader's primitive bytes), as nxnative's dmsh_meshstage.py memory() gives them\n"
     "        public int[] QueryAmpereStageMemory() => _job[\"stage_memory\"] is JsonArray m ? m.Select(v => (int)v).ToArray() : null;\n"),
])
s = prog.read_bytes().decode('utf-8')
flags = "((string)job[\"stage\"] == \"cs\" ? TranslationFlags.Compute : 0);\n"
assert s.count(flags) == 1, 'Program.cs: the job flags line moved'
s = s.replace(flags, flags + "        if ((string)job[\"arch\"] == \"sm86\") flags |= TranslationFlags.Ampere;   // NVN2 (Switch 2): a 0x80-byte SPH and 128-bit instructions\n")
if 'using System.Linq;' not in s:
    s = 'using System.Linq;\n' + s
prog.write_bytes(s.encode('utf-8'))

svc = xl / 'Service.cs'
edit(svc, [(
    "        job[\"early_fragment_tests\"] = stage == \"ps\" && Get(rq, \"early_fragment_tests\") is JsonValue ef && ef.TryGetValue<bool>(out bool early) && early;\n",
    "        job[\"early_fragment_tests\"] = stage == \"ps\" && Get(rq, \"early_fragment_tests\") is JsonValue ef && ef.TryGetValue<bool>(out bool early) && early;\n"
    "        if (Get(rq, \"arch\") is JsonValue arch) job[\"arch\"] = arch.DeepClone();   // \"sm86\": Ampere code (NVN2, Switch 2); absent: Maxwell\n"
    "        if (Get(rq, \"nvn2_cs\") is JsonArray cs2) job[\"nvn2_cs\"] = cs2.DeepClone();   // an NVN2 compute shader's c[0] layout (Program.cs)\n"
    "        if (Get(rq, \"shared\") is JsonValue sh2) job[\"shared\"] = sh2.DeepClone();   // compute shared memory bytes when the request knows them\n"
    "        if (Get(rq, \"stage_memory\") is JsonArray sm) job[\"stage_memory\"] = sm.DeepClone();   // a task or mesh shader's stage memory (Program.cs)\n")])

sys.path.insert(0, str(HERE))
import xlate_edits   # noqa: E402
xlate_edits.base_instance_only(ryu)

# TXQ for a size component the texture's type does not have (Ocarina of Time: the depth of a 2D texture, 74 vertex and
# pixel shaders): the translator extracted it from the smaller vector (invalid SPIR-V, spirv-val "Vector access is out of
# bounds"); NVIDIA's texture header answers 1 there
anchor = "                SpvInstruction resultType = dimensions == 1 ? context.TypeS32() : context.TypeVector(context.TypeS32(), dimensions);\n"
edit(ryu / 'src/Ryujinx.Graphics.Shader/CodeGen/Spirv/Instructions.cs', [(anchor,
    "                if (texOp.Index >= dimensions)\n"
    "                {\n"
    "                    return new OperationResult(AggregateType.S32, context.Constant(context.TypeS32(), 1));   // a component the type lacks (HarmonyOS port)\n"
    "                }\n\n" + anchor)])

# Global memory without Int64 (Ocarina of Time: 2138 of 42327 shaders reach memory through a loaded address; Maleoon has
# no shaderInt64 and refuses them, "SPV01: Unsupported capability (11)"). nxnative built the physical storage buffer
# pointer with OpConvertUToPtr from a 64-bit integer (the address's two words bitcast to uint64). SPIR-V 1.5 lets OpBitcast
# turn a vector of two 32-bit integers into a 64-bit pointer (GL_EXT_buffer_reference_uvec2), so those modules are 1.5
# (the device is Vulkan 1.3) and declare no Int64. From 1.4: the entry point lists every global variable it uses, and
# storage buffers are StorageBuffer + Block (BufferBlock is gone). Every other module stays 1.3, byte for byte as before.
src = ryu / 'src'
edit(src / 'Spv.Generator/Module.cs', [
    ("        private readonly uint _version;\n",
     "        private uint _version;\n"
     "        private readonly List<Instruction[]> _entrypointInterfaces = [];   // HarmonyOS port: completed for SPIR-V 1.4+ in Generate\n\n"
     "        public uint Version => _version;\n\n"
     "        public void SetVersion(uint version) => _version = version;   // HarmonyOS port: before anything is declared\n"),
    ("            _entrypoints.Add(entryPoint);\n",
     "            _entrypoints.Add(entryPoint);\n"
     "            _entrypointInterfaces.Add(interfaces.ToArray());\n"),
    ("            // 5.\n"
     "            foreach (Instruction entrypoint in _entrypoints)\n",
     "            // HarmonyOS port: from SPIR-V 1.4 an entry point's interface lists every global variable, not only inputs and outputs\n"
     "            if (_version >= 0x10400)\n"
     "            {\n"
     "                for (int i = 0; i < _entrypoints.Count; i++)\n"
     "                {\n"
     "                    List<Instruction> more = [];\n"
     "                    foreach (Instruction global in _globals)\n"
     "                    {\n"
     "                        if (Array.IndexOf(_entrypointInterfaces[i], global) < 0)\n"
     "                        {\n"
     "                            more.Add(global);\n"
     "                        }\n"
     "                    }\n\n"
     "                    if (more.Count != 0)\n"
     "                    {\n"
     "                        _entrypoints[i].AddOperand(more.ToArray());\n"
     "                        more.InsertRange(0, _entrypointInterfaces[i]);\n"
     "                        _entrypointInterfaces[i] = more.ToArray();\n"
     "                    }\n"
     "                }\n"
     "            }\n\n"
     "            // 5.\n"
     "            foreach (Instruction entrypoint in _entrypoints)\n")])
shd = src / 'Ryujinx.Graphics.Shader/CodeGen/Spirv'
edit(shd / 'SpirvGenerator.cs', [(
    "                context.AddCapability(Capability.Int64);\n",
    "                context.SetVersion(0x10500);   // HarmonyOS port: OpBitcast of the address's two words to the pointer, no Int64\n")])
ptr_from_words = [
    ("            SpvInstruction pointer = context.ConvertUToPtr(\n"
     "                context.TypePointer(StorageClass.PhysicalStorageBuffer, vectorType),\n"
     "                context.Bitcast(context.TypeInt(64, 0), addressWords));\n",
     "            SpvInstruction pointer = context.Bitcast(context.TypePointer(StorageClass.PhysicalStorageBuffer, vectorType), addressWords);   // SPIR-V 1.5, no Int64 (HarmonyOS port)\n"),
    ("                    return context.ConvertUToPtr(\n"
     "                        context.TypePointer(StorageClass.PhysicalStorageBuffer, context.TypeU32()),\n"
     "                        context.Bitcast(context.TypeInt(64, 0), addressWords));\n",
     "                    return context.Bitcast(context.TypePointer(StorageClass.PhysicalStorageBuffer, context.TypeU32()), addressWords);   // SPIR-V 1.5, no Int64 (HarmonyOS port)\n"),
    ("                    storageClass = StorageClass.Uniform;\n",
     "                    storageClass = storageKind == StorageKind.StorageBuffer && context.Version >= 0x10400 ? StorageClass.StorageBuffer : StorageClass.Uniform;   // HarmonyOS port: 1.4+\n")]
# Swap2-Native's translator (mamcjr/Swap2-Native, MIT: nxnative's with the Android port's fixes and mesh shaders) chooses the
# buffer storage class in one place, CodeGenContext.BufferStorageClass (StorageBuffer for its SPIR-V 1.4 mesh modules): the
# condition becomes the module's version, and its Declarations and Instructions follow. It has no raw vector load.
SWAP2 = 'BufferStorageClass(bool isBuffer)' in (shd / 'CodeGenContext.cs').read_text(encoding='utf-8')
if SWAP2:
    edit(shd / 'CodeGenContext.cs', [(
        "            isBuffer && Properties.Mesh != null ? Spv.Specification.StorageClass.StorageBuffer : Spv.Specification.StorageClass.Uniform;\n",
        "            isBuffer && Version >= 0x10400 ? Spv.Specification.StorageClass.StorageBuffer : Spv.Specification.StorageClass.Uniform;   // HarmonyOS port: every 1.4+ module\n")])
    ptr_from_words = ptr_from_words[:2]
print('translator base:', 'Swap2-Native' if SWAP2 else 'nxnative')
edit(shd / 'Instructions.cs', ptr_from_words, optional=(ptr_from_words[0][0],))

# Bindless texture pools (Ocarina of Time: about 4800 shaders sample the texture pool by an ID loaded from memory; nxnative
# binds the whole pools on Metal). Ryujinx turned those into arrays of QueryTextureArrayLengthFromPool() (32 here) indexed by
# min(id, 31), which the replay filled with dummies: every material read zero and the 3D scene came out black. With
# TOTK_XLATE_POOL_SET / _TEX / _SAMP in the translator's environment (oot_seed.py, fill_shaders_ohos.py: 2, 33068, 4096,
# the game's pool sizes), the arrays of the types the replay binds as whole pools take the pools' lengths and go to that
# descriptor set at fixed bindings: 0 the samplers, 1 2D, 2 2D array, 3 3D, 4 cube, 5 cube array textures, indexed
# non-uniformly. The other types (1D, multisample) keep 32-element arrays in the stage's set. Unset: as before.
edit(prog, [
    ("        public int QuerySamplerArrayLengthFromPool() => 32;\n",
     "        // HarmonyOS port: the game's pool sizes for the bindless arrays (ResourceManager.BindlessPoolSet); unset: 32\n"
     "        static readonly int PoolTex = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_POOL_TEX\"), out int ptx) && ptx > 32 ? ptx : 32;\n"
     "        static readonly int PoolSamp = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_POOL_SAMP\"), out int psm) && psm > 32 ? psm : 32;\n"
     "        public bool QueryHostSupportsShaderNonUniformIndexing() => PoolTex > 32;\n"
     "        public int QuerySamplerArrayLengthFromPool() => PoolSamp;\n"),
    ("        public int QueryTextureArrayLengthFromPool() => 32;\n",
     "        public int QueryTextureArrayLengthFromPool() => PoolTex;\n")])
tr = src / 'Ryujinx.Graphics.Shader/Translation'
edit(tr / 'Optimizations/BindlessElimination.cs', [
    ("            int texturePoolLength = pooled ? Math.Max(BindlessToArray.MinimumArrayLength, gpuAccessor.QueryTextureArrayLengthFromPool()) : NvnSlotArrayLength;\n",
     "            // HarmonyOS port: only the types the replay binds as whole pools take the pools' lengths (ResourceManager.BindlessPoolClass); the others keep 32\n"
     "            bool bindless = pooled && ResourceManager.BindlessPoolClass(texOp.Type) > 0;\n"
     "            int texturePoolLength = bindless ? Math.Max(BindlessToArray.MinimumArrayLength, gpuAccessor.QueryTextureArrayLengthFromPool()) : pooled ? 32 : NvnSlotArrayLength;\n"),
    ("                int samplerPoolLength = pooled ? Math.Max(BindlessToArray.MinimumArrayLength, gpuAccessor.QuerySamplerArrayLengthFromPool()) : NvnSlotArrayLength;\n",
     "                int samplerPoolLength = bindless ? Math.Max(BindlessToArray.MinimumArrayLength, gpuAccessor.QuerySamplerArrayLengthFromPool()) : pooled ? 32 : NvnSlotArrayLength;\n")])
edit(tr / 'ResourceManager.cs', [
    ("        private const int DefaultLocalMemorySize = 128;\n",
     "        // HarmonyOS port (Ocarina of Time): bindless pools. TOTK_XLATE_POOL_SET (unset: off) is the descriptor set of the replay's\n"
     "        // whole-pool arrays: binding 0 the samplers, 1 2D, 2 2D array, 3 3D, 4 cube, 5 cube array textures (prepare_xlate_ns2.py)\n"
     "        public static readonly int BindlessPoolSet = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_POOL_SET\"), out int bps) ? bps : -1;\n"
     "        private static readonly int PoolTexLength = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_POOL_TEX\"), out int ptl) ? ptl : 32;\n"
     "        private static readonly int PoolSampLength = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_POOL_SAMP\"), out int psl) ? psl : 32;\n\n"
     "        public static int BindlessPoolClass(SamplerType type)\n"
     "        {\n"
     "            if (BindlessPoolSet < 0 || (type & SamplerType.Multisample) != 0)\n"
     "            {\n"
     "                return -1;\n"
     "            }\n\n"
     "            bool array = (type & SamplerType.Array) != 0;\n\n"
     "            return (type & SamplerType.Mask) switch\n"
     "            {\n"
     "                SamplerType.Texture2D => array ? 2 : 1,\n"
     "                SamplerType.Texture3D => array ? -1 : 3,\n"
     "                SamplerType.TextureCube => array ? 5 : 4,\n"
     "                _ => -1,\n"
     "            };\n"
     "        }\n\n"
     "        private static int BindlessPoolBinding(SamplerType type, int arrayLength)\n"
     "        {\n"
     "            if (BindlessPoolSet < 0 || arrayLength <= 32)\n"
     "            {\n"
     "                return -1;\n"
     "            }\n\n"
     "            if (type == SamplerType.None)\n"
     "            {\n"
     "                return arrayLength == PoolSampLength ? 0 : -1;\n"
     "            }\n\n"
     "            return arrayLength == PoolTexLength ? BindlessPoolClass(type) : -1;\n"
     "        }\n\n"
     "        private const int DefaultLocalMemorySize = 128;\n"),
    ("                if (arrayLength > 1 && (setIndex = _gpuAccessor.CreateExtraSet()) >= 0)\n",
     "                int poolBinding = isImage ? -1 : BindlessPoolBinding(type, arrayLength);\n\n"
     "                if (poolBinding >= 0)\n"
     "                {\n"
     "                    // HarmonyOS port: a whole-pool array, in the replay's bindless set at its type's binding\n"
     "                    setIndex = BindlessPoolSet;\n"
     "                    binding = poolBinding;\n"
     "                }\n"
     "                else if (arrayLength > 1 && (setIndex = _gpuAccessor.CreateExtraSet()) >= 0)\n"),
    ("        private const int DefaultLocalMemorySize = 128;\n",
     "        public static int BindlessUsageWords => (PoolTexLength + 31) / 32;\n\n"
     "        private const int DefaultLocalMemorySize = 128;\n")])

# The usage bitmap (binding 6 of the bindless set): every sample through a pool array sets its texture ID's bit, read first
# so that a set bit costs one cached load. The replay reads the bitmaps back after each submission slot's fence and prepares
# only the textures the GPU sampled (a game registers far more than it draws: realizing all 18688 registered textures of
# Ocarina of Time's forest got the app killed at its memory threshold, oot-a39).
edit(shd / 'CodeGenContext.cs', [
    ("        public bool WasNonUniformAccessDeclared { get; set; }\n",
     "        public bool WasNonUniformAccessDeclared { get; set; }\n"
     "        public Instruction BindlessUsed { get; set; }   // HarmonyOS port: the bindless pools' usage bitmap (Declarations.DeclareBindlessUsage)\n")])
edit(shd / 'Declarations.cs', [
    ("            DeclareImages(context, context.Properties.Images.Values);\n",
     "            DeclareImages(context, context.Properties.Images.Values);\n"
     "            DeclareBindlessUsage(context);\n"),
    ("        private static void DeclareSamplers(CodeGenContext context, IEnumerable<TextureDefinition> samplers)\n",
     "        // HarmonyOS port: the bindless pools' usage bitmap, binding 6 of descriptor set ResourceManager.BindlessPoolSet: a bit per\n"
     "        // texture ID a sample went through (Instructions.MarkBindlessUsed), from which the replay prepares the pool's textures\n"
     "        private static void DeclareBindlessUsage(CodeGenContext context)\n"
     "        {\n"
     "            // the vertex stages may not store (Maleoon: no vertexPipelineStoresAndAtomics); textures only they sample are reported\n"
     "            // when a fragment or compute shader samples them too\n"
     "            if (context.Definitions.Stage != ShaderStage.Fragment && context.Definitions.Stage != ShaderStage.Compute)\n"
     "            {\n"
     "                return;\n"
     "            }\n\n"
     "            bool any = false;\n\n"
     "            foreach (TextureDefinition texture in context.Properties.Textures.Values)\n"
     "            {\n"
     "                if (ResourceManager.BindlessPoolSet >= 0 && texture.Set == ResourceManager.BindlessPoolSet && texture.Type != SamplerType.None)\n"
     "                {\n"
     "                    any = true;\n"
     "                }\n"
     "            }\n\n"
     "            if (!any)\n"
     "            {\n"
     "                return;\n"
     "            }\n\n"
     "            bool modern = context.Version >= 0x10400;\n"
     "            StorageClass storageClass = modern ? StorageClass.StorageBuffer : StorageClass.Uniform;\n"
     "            SpvInstruction words = context.TypeArray(context.TypeU32(), context.Constant(context.TypeU32(), ResourceManager.BindlessUsageWords), true);\n"
     "            context.Decorate(words, Decoration.ArrayStride, (LiteralInteger)4);\n"
     "            SpvInstruction block = context.TypeStruct(true, words);\n"
     "            context.Decorate(block, modern ? Decoration.Block : Decoration.BufferBlock);\n"
     "            context.MemberDecorate(block, 0, Decoration.Offset, (LiteralInteger)0);\n"
     "            SpvInstruction variable = context.Variable(context.TypePointer(storageClass, block), storageClass);\n"
     "            context.Name(variable, \"bindless_used\");\n"
     "            context.Decorate(variable, Decoration.DescriptorSet, (LiteralInteger)ResourceManager.BindlessPoolSet);\n"
     "            context.Decorate(variable, Decoration.Binding, (LiteralInteger)6);\n"
     "            context.AddGlobalVariable(variable);\n"
     "            context.BindlessUsed = variable;\n"
     "        }\n\n"
     "        private static void DeclareSamplers(CodeGenContext context, IEnumerable<TextureDefinition> samplers)\n")])
edit(shd / 'Instructions.cs', [
    ("                image = context.AccessChain(declaration.SampledImagePointerType, image, textureIndex);\n",
     "                if (context.BindlessUsed != null && texOp.GetTextureSetAndBinding().SetIndex == ResourceManager.BindlessPoolSet)\n"
     "                {\n"
     "                    MarkBindlessUsed(context, textureIndex);   // HarmonyOS port\n"
     "                }\n\n"
     "                image = context.AccessChain(declaration.SampledImagePointerType, image, textureIndex);\n"),
    ("        private static SpvInstruction GenerateSampledImageLoad(CodeGenContext context, AstTextureOperation texOp, SamplerDeclaration declaration, ref int srcIndex)\n",
     "        // HarmonyOS port: set the texture ID's bit in the bindless pools' usage bitmap (Declarations.DeclareBindlessUsage), testing it\n"
     "        // first: once the bit is set, a sample costs a cached load and no atomic\n"
     "        private static void MarkBindlessUsed(CodeGenContext context, SpvInstruction index)\n"
     "        {\n"
     "            SpvInstruction u32 = context.TypeU32();\n"
     "            SpvInstruction id = context.Bitcast(u32, index);\n"
     "            SpvInstruction word = context.ShiftRightLogical(u32, id, context.Constant(u32, 5));\n"
     "            SpvInstruction bit = context.ShiftLeftLogical(u32, context.Constant(u32, 1), context.BitwiseAnd(u32, id, context.Constant(u32, 31)));\n"
     "            StorageClass storageClass = context.Version >= 0x10400 ? StorageClass.StorageBuffer : StorageClass.Uniform;\n"
     "            SpvInstruction pointer = context.AccessChain(context.TypePointer(storageClass, u32), context.BindlessUsed, context.Constant(context.TypeS32(), 0), word);\n"
     "            SpvInstruction unset = context.IEqual(context.TypeBool(), context.BitwiseAnd(u32, context.Load(u32, pointer), bit), context.Constant(u32, 0));\n"
     "            SpvInstruction mark = context.Label();\n"
     "            SpvInstruction done = context.Label();\n"
     "            context.SelectionMerge(done, SelectionControlMask.MaskNone);\n"
     "            context.BranchConditional(unset, mark, done);\n"
     "            context.AddLabel(mark);\n"
     "            context.AtomicOr(u32, pointer, context.Constant(u32, 1), context.Constant(u32, 0), bit);\n"
     "            context.Branch(done);\n"
     "            context.AddLabel(done);\n"
     "        }\n\n"
     "        private static SpvInstruction GenerateSampledImageLoad(CodeGenContext context, AstTextureOperation texOp, SamplerDeclaration declaration, ref int srcIndex)\n")])
if not SWAP2:
  edit(shd / 'Declarations.cs', [
    ("                    context.Decorate(structType, isBuffer ? Decoration.BufferBlock : Decoration.Block);\n",
     "                    context.Decorate(structType, isBuffer && context.Version < 0x10400 ? Decoration.BufferBlock : Decoration.Block);   // HarmonyOS port: no BufferBlock from 1.4\n"),
    ("                SpvInstruction pointerType = context.TypePointer(StorageClass.Uniform, structType);\n"
     "                SpvInstruction variable = context.Variable(pointerType, StorageClass.Uniform);\n",
     "                StorageClass bufferClass = isBuffer && context.Version >= 0x10400 ? StorageClass.StorageBuffer : StorageClass.Uniform;   // HarmonyOS port: 1.4+\n"
     "                SpvInstruction pointerType = context.TypePointer(bufferClass, structType);\n"
     "                SpvInstruction variable = context.Variable(pointerType, bufferClass);\n")])

# A texel fetch with an offset read from a register (Ocarina of Time: agl's compute d17eefaff4f0bc23, the last step before the
# scene reaches the screen): the translator passed it as the image operand Offset, which Vulkan takes on gathers only
# (spirv-val VUID-RuntimeSpirv-Offset-10213, "Image Operand Offset can only be used with OpImage*Gather operations"), so every
# in-game variant of that shader was quarantined, its dispatch never ran and the picture stayed black under the HUD.
# texelFetchOffset(P, lod, o) is texelFetch(P + o, lod): the offset is added to the coordinates (an array layer gets 0).
# Constant offsets keep ConstOffset, byte for byte as before. (Swap2-Native has the same case: shaders.md "Register texel
# offsets on fetches and samples (Vulkan)".)
edit(shd / 'Instructions.cs', [(
    "            if (hasOffset)\n"
    "            {\n"
    "                operandsMask |= offsetsConst ? ImageOperandsMask.ConstOffset : ImageOperandsMask.Offset;\n"
    "                operandsList.Add(offsets[0]);\n"
    "            }\n",
    "            if (hasOffset && intCoords && !offsetsConst)\n"
    "            {\n"
    "                // HarmonyOS port: a fetch's register offset goes into its coordinates (Vulkan: a non-constant Offset on gathers only)\n"
    "                SpvInstruction fetchOffset = offsets[0];\n\n"
    "                if (pCount > coordsCount)\n"
    "                {\n"
    "                    SpvInstruction[] padded = new SpvInstruction[pCount];\n\n"
    "                    for (int index = 0; index < pCount; index++)\n"
    "                    {\n"
    "                        padded[index] = index >= coordsCount ? context.Constant(context.TypeS32(), 0) :\n"
    "                            coordsCount > 1 ? context.CompositeExtract(context.TypeS32(), fetchOffset, (SpvLiteralInteger)index) : fetchOffset;\n"
    "                    }\n\n"
    "                    fetchOffset = context.CompositeConstruct(context.TypeVector(context.TypeS32(), pCount), padded);\n"
    "                }\n\n"
    "                pCoords = context.IAdd(pCount > 1 ? context.TypeVector(context.TypeS32(), pCount) : context.TypeS32(), pCoords, fetchOffset);\n"
    "            }\n"
    "            else if (hasOffset)\n"
    "            {\n"
    "                operandsMask |= offsetsConst ? ImageOperandsMask.ConstOffset : ImageOperandsMask.Offset;\n"
    "                operandsList.Add(offsets[0]);\n"
    "            }\n")])

# the reference's Ryujinx patches that nxnative does not carry yet; publish_native.sh's loop is turned off. unidiff.py
# applies them where GNU patch -p1 would (offsets, fuzz up to 2; the same tree as Git's patch.exe gave), so the PC needs
# no patch program; a patch goes in whole or not at all and leaves no .orig / .rej
import unidiff   # noqa: E402
for p in sorted((xl / 'patches').glob('*.patch')):
    if not unidiff.apply(ryu, p, reverse=True, dry_run=True):
        print('already in nxnative:', p.name)
        continue
    failed = unidiff.apply(ryu, p)
    if failed:
        if p.name.startswith('0002-'):   # nxnative has it, extended (Optimizer.cs RemoveNode: DestHasNoUses too)
            opt = (ryu / 'src/Ryujinx.Graphics.Shader/Translation/Optimizations/Optimizer.cs').read_text(encoding='utf-8')
            assert 'DestHasNoUses(src.AsgOp)' in opt or 'IsUnused(src.AsgOp)' in opt
            print('in nxnative in a later form:', p.name)
            continue
        sys.exit(f'{p.name}: ' + '; '.join(failed))
    print('applied:', p.name)

# Mario Kart World P2 (docs/design/P2-spill.md 5.3.6): a compute program's shared memory past the host's limit (Maleoon 935 takes
# 32 KiB; 168 DrivePassShaderDefault kernels declare 48 KiB, so their pipelines could not be built) moves to a storage buffer, one
# slice per workgroup, as Swap2-Native's translator does it (StructuredIr/SharedSpillInfo.cs; mamcjr/Swap2-Native, from
# seedds/nxnative, MIT). Items 1-9 are Ryujinx's side, which a Swap2-Native base has already; item 10, the accessor's answer (the
# job's smem_max, else TOTK_XLATE_SMEM_MAX, else 0 = off) and res.json "spill", is the service's and goes into both bases. Off,
# every module and res.json is byte for byte as before. Here, after the reference's patches: 0007 and 0010 change Instructions.cs
# and Declarations.cs, and must see nxnative's text.
gfx = src / 'Ryujinx.Graphics.Shader'
if not SWAP2:
    spill_info = gfx / 'StructuredIr/SharedSpillInfo.cs'
    assert not spill_info.exists(), 'nxnative has StructuredIr/SharedSpillInfo.cs now: items 1-9 below are to be dropped'
    spill_info.write_bytes((HERE / 'SharedSpillInfo.cs').read_bytes().replace(b'\r\n', b'\n'))   # item 1 (LF, as the tree)
    edit(gfx / 'StructuredIr/ShaderProperties.cs', [(   # item 2
        "        public bool UsesPhysicalPointers { get; set; }\n",
        "        public bool UsesPhysicalPointers { get; set; }\n\n"
        "        // nxnative: a compute program's shared memory past the host's limit (IGpuAccessor.QueryHostComputeSharedMemoryMax) lives in a storage buffer instead, one slice of\n"
        "        // SharedSpillInfo.Words words per workgroup (TranslatorContext.Translate; CodeGen/Spirv: Declarations, Instructions.GetStoragePointer). null: none\n"
        "        public SharedSpillInfo SharedSpill { get; set; }\n")])
    edit(gfx / 'IGpuAccessor.cs', [(   # item 3: the signatures as Swap2-Native's, so that item 10 builds on both bases
        "        int QueryComputeSharedMemorySize()\n"
        "        {\n"
        "            return 0xc000;\n"
        "        }\n",
        "        int QueryComputeSharedMemorySize()\n"
        "        {\n"
        "            return 0xc000;\n"
        "        }\n\n"
        "        /// <summary>\n"
        "        /// nxnative: the host's limit of shared memory a compute workgroup may declare, in bytes; 0 = no limit. A program whose shared memory (with the translator's own HMMA\n"
        "        /// scratch) is over it keeps its main shared memory in a storage buffer (StructuredIr/SharedSpillInfo.cs).\n"
        "        /// </summary>\n"
        "        int QueryHostComputeSharedMemoryMax()\n"
        "        {\n"
        "            return 0;\n"
        "        }\n\n"
        "        /// <summary>\n"
        "        /// nxnative: told when a compute program's shared memory moved to a storage buffer: the bytes of one workgroup's slice, and the bytes left in workgroup memory\n"
        "        /// (the HMMA scratch).\n"
        "        /// </summary>\n"
        "        void RecordSharedSpill(int sliceBytes, int workgroupBytes)\n"
        "        {\n"
        "        }\n")])
    edit(gfx / 'Translation/TranslatorContext.cs', [
        # item 4: Swap2-Native skips its mesh programs (Properties.Mesh); this base has none, and an NVN2 task or mesh kernel
        # translated as compute keeps its stage memory in the one workgroup array the wrapper reads (mesh_wrap_in_container.py)
        ("            FunctionCode[] code = EmitShader(this, resourceManager, _program, asCompute, initializeOutputs: true, out _);\n\n"
         "            return Translate(code, resourceManager, _program.UsedFeatures, _program.ClipDistancesWritten, asCompute);\n",
         "            FunctionCode[] code = EmitShader(this, resourceManager, _program, asCompute, initializeOutputs: true, out _);\n\n"
         "            if (Stage == ShaderStage.Compute && GpuAccessor.QueryAmpereStageMemory() == null)   // HarmonyOS port: not a task / mesh kernel's stage memory\n"
         "            {\n"
         "                SpillSharedMemory(resourceManager);\n"
         "            }\n\n"
         "            return Translate(code, resourceManager, _program.UsedFeatures, _program.ClipDistancesWritten, asCompute);\n"),
        ("        public ShaderProgram Translate(TranslatorContext other, bool asCompute = false)\n",
         "        // nxnative: shared memory past the host's limit (StructuredIr/SharedSpillInfo.cs). Decided after the instructions were emitted, when the HMMA scratch (which stays in\n"
         "        // workgroup memory) is known: the program's main shared memory moves when it alone, or with that scratch, is over the limit\n"
         "        private void SpillSharedMemory(ResourceManager resourceManager)\n"
         "        {\n"
         "            int max = GpuAccessor.QueryHostComputeSharedMemoryMax();\n"
         "            int id = resourceManager.SharedMemoryId;\n\n"
         "            if (max <= 0 || id < 0)\n"
         "            {\n"
         "                return;\n"
         "            }\n\n"
         "            int words = resourceManager.Properties.SharedMemories[id].ArrayLength;\n"
         "            int total = 0;\n\n"
         "            foreach (MemoryDefinition memory in resourceManager.Properties.SharedMemories.Values)\n"
         "            {\n"
         "                total += memory.ArrayLength * sizeof(uint);\n"
         "            }\n\n"
         "            if (total <= max)\n"
         "            {\n"
         "                return;\n"
         "            }\n\n"
         "            if (!resourceManager.TryGetStorageBufferBinding(GlobalToStorage.GmemMapCbSlot, GlobalToStorage.SharedSpillCbOffset, write: true, out int binding))\n"
         "            {\n"
         "                throw new InvalidOperationException($\"Shared memory of {total} bytes is over the host's {max} and no storage buffer binding is left for it.\");\n"
         "            }\n\n"
         "            resourceManager.Properties.SharedSpill = new SharedSpillInfo(id, binding, words);\n"
         "            GpuAccessor.RecordSharedSpill(words * sizeof(uint), total - words * sizeof(uint));\n"
         "            GpuAccessor.Log($\"shared memory of {words * sizeof(uint)} bytes moved to a storage buffer slice per workgroup ({total} bytes in all, the host's limit {max})\");\n"
         "        }\n\n"
         "        public ShaderProgram Translate(TranslatorContext other, bool asCompute = false)\n")])
    edit(gfx / 'Translation/Optimizations/GlobalToStorage.cs', [(   # item 5
        "        private const int GmemLogCbOffset = 1;\n",
        "        private const int GmemLogCbOffset = 1;\n\n"
        "        // nxnative: the shared memory spill buffer (StructuredIr/SharedSpillInfo.cs, dmsh_abi.h DMSH_SHARED_SPILL_CB_OFFSET), reserved under the same sentinel slot at offset 2\n"
        "        public const int SharedSpillCbOffset = 2;\n")])
    edit(shd / 'CodeGenContext.cs', [   # item 6
        ("        public Dictionary<int, Instruction> SharedMemories { get; } = new();\n",
         "        public Dictionary<int, Instruction> SharedMemories { get; } = new();\n\n"
         "        // nxnative: shared memory in a storage buffer (StructuredIr/SharedSpillInfo.cs): the Private word holding this workgroup's slice base (set at the start of main), and\n"
         "        // the NumWorkgroups input declared for it (Declarations.DeclareSharedSpill)\n"
         "        public Instruction SharedSpillBase { get; set; }\n"
         "        public List<Instruction> ExtraInterface { get; } = [];\n"),
        ("            mainInterface.AddRange(OutputsPerPatch.Values);\n",
         "            mainInterface.AddRange(OutputsPerPatch.Values);\n"
         "            mainInterface.AddRange(ExtraInterface);\n")])
    edit(shd / 'Declarations.cs', [   # item 7 (DeclareMemories keeps this base's ZeroInit initializer)
        ("            DeclareInputsAndOutputs(context, info);\n",
         "            DeclareInputsAndOutputs(context, info);\n\n"
         "            if (context.Properties.SharedSpill != null)\n"
         "            {\n"
         "                DeclareSharedSpill(context, context.Properties.SharedSpill);\n"
         "            }\n"),
        ("            foreach ((int id, MemoryDefinition memory) in memories)\n"
         "            {\n"
         "                SpvInstruction type = context.GetType(memory.Type, memory.ArrayLength);\n",
         "            foreach ((int id, MemoryDefinition memory) in memories)\n"
         "            {\n"
         "                if (storage == StorageClass.Workgroup && context.Properties.SharedSpill?.MemoryId == id)\n"
         "                {\n"
         "                    continue;   // nxnative: in the spill buffer instead (DeclareSharedSpill)\n"
         "                }\n\n"
         "                SpvInstruction type = context.GetType(memory.Type, memory.ArrayLength);\n"),
        ("        private static void DeclareMemories(\n",
         "        // nxnative: shared memory in a storage buffer (StructuredIr/SharedSpillInfo.cs). The buffer is Coherent: other invocations of the workgroup read what one wrote after a\n"
         "        // barrier, which then orders uniform (storage buffer) memory as well (Instructions.GenerateBarrier). WorkgroupId (the shader's own when it reads it: a builtin may be in\n"
         "        // the interface once) and NumWorkgroups give the workgroup's linear index; GenerateSharedSpillBase turns it into the slice base at the start of main\n"
         "        private static void DeclareSharedSpill(CodeGenContext context, SharedSpillInfo spill)\n"
         "        {\n"
         "            context.Decorate(context.StorageBuffers[spill.Binding], Decoration.Coherent);\n\n"
         "            IoDefinition workgroupId = new(StorageKind.Input, IoVariable.CtaId);\n\n"
         "            if (!context.Inputs.ContainsKey(workgroupId))\n"
         "            {\n"
         "                DeclareInputOrOutput(context, workgroupId, isOutput: false, isPerPatch: false);\n"
         "            }\n\n"
         "            SpvInstruction numWorkgroups = context.Variable(context.TypePointer(StorageClass.Input, context.TypeVector(context.TypeU32(), 3)), StorageClass.Input);\n"
         "            context.Decorate(numWorkgroups, Decoration.BuiltIn, (LiteralInteger)BuiltIn.NumWorkgroups);\n"
         "            context.Name(numWorkgroups, \"dm_num_workgroups\");\n"
         "            context.AddGlobalVariable(numWorkgroups);\n"
         "            context.ExtraInterface.Add(numWorkgroups);\n\n"
         "            context.SharedSpillBase = context.Variable(context.TypePointer(StorageClass.Private, context.TypeU32()), StorageClass.Private);\n"
         "            context.Name(context.SharedSpillBase, \"dm_shared_spill_base\");\n"
         "            context.AddGlobalVariable(context.SharedSpillBase);\n"
         "        }\n\n"
         "        // nxnative: this workgroup's slice of the shared memory spill buffer, stored in the Private word every access adds (Instructions.GetStoragePointer): slice\n"
         "        // (linear workgroup index mod the slices the bound buffer holds) * words. Called at the start of main\n"
         "        public static void GenerateSharedSpillBase(CodeGenContext context, SharedSpillInfo spill)\n"
         "        {\n"
         "            SpvInstruction u32 = context.TypeU32();\n"
         "            SpvInstruction uvec3 = context.TypeVector(u32, 3);\n"
         "            SpvInstruction id = context.Load(uvec3, context.Inputs[new IoDefinition(StorageKind.Input, IoVariable.CtaId)]);\n"
         "            SpvInstruction count = context.Load(uvec3, context.ExtraInterface[0]);\n"
         "            SpvInstruction X(SpvInstruction v, int i) => context.CompositeExtract(u32, v, (LiteralInteger)i);\n\n"
         "            SpvInstruction linear = context.IAdd(u32, context.IMul(u32, context.IAdd(u32, context.IMul(u32, X(id, 2), X(count, 1)), X(id, 1)), X(count, 0)), X(id, 0));\n"
         "            SpvInstruction words = context.Constant(u32, spill.Words);\n"
         "            SpvInstruction slices = context.UDiv(u32, context.ArrayLength(u32, context.StorageBuffers[spill.Binding], (LiteralInteger)0), words);\n"
         "            SpvInstruction one = context.Constant(u32, 1);\n\n"
         "            slices = context.Select(u32, context.ULessThan(context.TypeBool(), slices, one), one, slices);   // a buffer under one slice (not bound right): no division by 0\n\n"
         "            context.Store(context.SharedSpillBase, context.IMul(u32, context.UMod(u32, linear, slices), words));\n"
         "        }\n\n"
         "        private static void DeclareMemories(\n")])
    edit(shd / 'Instructions.cs', [   # item 8
        # the two barriers' semantics lines are the same text: each anchor takes its scope's two lines too
        ("                context.Constant(context.TypeU32(), Scope.Workgroup),\n"
         "                context.Constant(context.TypeU32(), Scope.Workgroup),\n"
         "                context.Constant(context.TypeU32(), MemorySemanticsMask.WorkgroupMemory | MemorySemanticsMask.AcquireRelease));\n",
         "                context.Constant(context.TypeU32(), Scope.Workgroup),\n"
         "                context.Constant(context.TypeU32(), Scope.Workgroup),\n"
         "                context.Constant(context.TypeU32(), SharedSemantics(context)));\n"),
        ("                context.Constant(context.TypeU32(), Scope.Subgroup),\n"
         "                context.Constant(context.TypeU32(), Scope.Subgroup),\n"
         "                context.Constant(context.TypeU32(), MemorySemanticsMask.WorkgroupMemory | MemorySemanticsMask.AcquireRelease));\n",
         "                context.Constant(context.TypeU32(), Scope.Subgroup),\n"
         "                context.Constant(context.TypeU32(), Scope.Subgroup),\n"
         "                context.Constant(context.TypeU32(), SharedSemantics(context)));\n"),
        ("        // nxnative: the lanes of one subgroup (Metal: simdgroup_barrier), with their workgroup memory accesses ordered\n",
         "        // nxnative: the memory a workgroup barrier orders: workgroup memory, and uniform (storage buffer) memory when shared memory lives in a storage buffer (SharedSpillInfo)\n"
         "        private static MemorySemanticsMask SharedSemantics(CodeGenContext context)\n"
         "        {\n"
         "            MemorySemanticsMask semantics = MemorySemanticsMask.WorkgroupMemory | MemorySemanticsMask.AcquireRelease;\n\n"
         "            return context.Properties.SharedSpill != null ? semantics | MemorySemanticsMask.UniformMemory : semantics;\n"
         "        }\n\n"
         "        // nxnative: the lanes of one subgroup (Metal: simdgroup_barrier), with their workgroup memory accesses ordered\n"),
        ("                        baseObj = context.LocalMemories[bindingId.Value];\n"
         "                    }\n"
         "                    else\n"
         "                    {\n"
         "                        storageClass = StorageClass.Workgroup;\n",
         "                        baseObj = context.LocalMemories[bindingId.Value];\n"
         "                    }\n"
         "                    else if (context.Properties.SharedSpill is SharedSpillInfo spill && spill.MemoryId == bindingId.Value)\n"
         "                    {\n"
         "                        return GetSharedSpillPointer(context, operation, spill, srcIndex, out varType);\n"
         "                    }\n"
         "                    else\n"
         "                    {\n"
         "                        storageClass = StorageClass.Workgroup;\n"),
        # the storage class as this base's other storage buffers have it (Declarations: StorageBuffer from SPIR-V 1.4)
        ("        private static SpvInstruction GetScalarInput(CodeGenContext context, IoVariable ioVariable)\n",
         "        // nxnative: a word of shared memory that lives in the spill buffer (SharedSpillInfo): data[slice base + index]\n"
         "        private static SpvInstruction GetSharedSpillPointer(CodeGenContext context, AstOperation operation, SharedSpillInfo spill, int srcIndex, out AggregateType varType)\n"
         "        {\n"
         "            bool isStoreOrAtomic = operation.Inst == Instruction.Store || operation.Inst.IsAtomic();\n"
         "            int inputsCount = (isStoreOrAtomic ? operation.SourcesCount - 1 : operation.SourcesCount) - srcIndex - (operation.Inst == Instruction.AtomicCompareAndSwap ? 1 : 0);\n\n"
         "            if (inputsCount != 1)\n"
         "            {\n"
         "                throw new InvalidOperationException($\"{operation.Inst} on shared memory in the spill buffer has {inputsCount} indexes, not 1.\");\n"
         "            }\n\n"
         "            varType = AggregateType.U32;\n\n"
         "            SpvInstruction u32 = context.TypeU32();\n"
         "            SpvInstruction index = context.IAdd(u32, context.Get(AggregateType.U32, operation.GetSource(srcIndex)), context.Load(u32, context.SharedSpillBase));\n"
         "            StorageClass storageClass = context.Version >= 0x10400 ? StorageClass.StorageBuffer : StorageClass.Uniform;   // HarmonyOS port: 1.4+\n\n"
         "            return context.AccessChain(context.TypePointer(storageClass, u32), context.StorageBuffers[spill.Binding], context.Constant(context.TypeS32(), 0), index);\n"
         "        }\n\n"
         "        private static SpvInstruction GetScalarInput(CodeGenContext context, IoVariable ioVariable)\n")])
    edit(shd / 'SpirvGenerator.cs', [(   # item 9
        "            Declarations.DeclareLocals(context, function);\n\n"
         "            Generate(context, function.MainBlock);\n",
        "            Declarations.DeclareLocals(context, function);\n\n"
        "            if (funcIndex == 0 && context.Properties.SharedSpill != null)\n"
        "            {\n"
        "                Declarations.GenerateSharedSpillBase(context, context.Properties.SharedSpill);\n"
        "            }\n\n"
        "            Generate(context, function.MainBlock);\n")])
    # After items 1-9, what the anchors alone cannot see (a later nxnative may add code the anchors still match once): every
    # workgroup / subgroup barrier of the SPIR-V backend orders uniform memory too when spilled (a third OpControlBarrier left
    # with WorkgroupMemory alone would leave the spill buffer's writes unordered); OpMemoryBarrier's semantics (MEMBAR,
    # GroupMemoryBarrier) carry UniformMemory already; NumWorkgroups is the one ExtraInterface entry (GenerateSharedSpillBase
    # reads ExtraInterface[0]).
    gfx_cs = {p: p.read_text(encoding='utf-8') for p in sorted(gfx.rglob('*.cs'))}
    ins = gfx_cs[shd / 'Instructions.cs']
    barriers = sum(t.count('context.ControlBarrier(') for t in gfx_cs.values())
    assert barriers == ins.count('context.Constant(context.TypeU32(), SharedSemantics(context)));') == 2, \
        f'{barriers} ControlBarrier calls in the shader backend: each needs SharedSemantics (P2-spill.md 5.3.6 item 8)'
    assert not any('MemorySemanticsMask.WorkgroupMemory | MemorySemanticsMask.AcquireRelease));' in t for t in gfx_cs.values()), \
        'a barrier with WorkgroupMemory | AcquireRelease alone is left (item 8)'
    mem = re.findall(r'context\.MemoryBarrier\([^;]*\);', ins)
    assert mem and all(m.endswith('DefaultMemorySemantics));') for m in mem), f'OpMemoryBarrier semantics other than DefaultMemorySemantics: {mem}'
    assert re.search(r'DefaultMemorySemantics =[^;]*MemorySemanticsMask\.UniformMemory', ins), 'DefaultMemorySemantics without UniformMemory'
    assert sum(t.count('ExtraInterface.Add(') for t in gfx_cs.values()) == 1, 'ExtraInterface has another entry than NumWorkgroups (item 7)'
else:   # a Swap2-Native base has items 1-9 itself: make sure, else item 10 below builds and is never asked (no spill, silently)
    assert (gfx / 'StructuredIr/SharedSpillInfo.cs').is_file(), 'Swap2-Native base without StructuredIr/SharedSpillInfo.cs'
    acc_if = (gfx / 'IGpuAccessor.cs').read_text(encoding='utf-8')
    for sig in ('int QueryHostComputeSharedMemoryMax()', 'void RecordSharedSpill(int sliceBytes, int workgroupBytes)'):
        assert sig in acc_if, f'Swap2-Native base: IGpuAccessor.cs has no {sig}'
# item 10, both bases: the accessor's limit and the record of a spill (res.json "spill" only then: an unspilled res.json is as
# before). Explicit interface members: a base whose IGpuAccessor lacks them fails to build instead of never calling them.
edit(prog, [
    ("        static AttributeType Attr(string s) => ",
     "        // HarmonyOS port (Mario Kart World P2): the host's limit of a compute workgroup's shared memory (Maleoon 935: 32768): the job's smem_max\n"
     "        // (0: off, over the environment), else TOTK_XLATE_SMEM_MAX, else 0 (off). Over it the program's main shared memory moves to a storage\n"
     "        // buffer (cb_slot 0xff, cb_offset 2; StructuredIr/SharedSpillInfo.cs), recorded as res.json \"spill\" (abi 1: the replay's RB_SPILL;\n"
     "        // declared: the bytes the translator would have declared, the slice and the Workgroup bytes left)\n"
     "        static readonly int SmemMaxEnv = int.TryParse(Environment.GetEnvironmentVariable(\"TOTK_XLATE_SMEM_MAX\"), out int smx) && smx > 0 ? smx : 0;\n"
     "        int SmemMax => _job[\"smem_max\"] is JsonNode n ? (int)n : SmemMaxEnv;\n"
     "        int IGpuAccessor.QueryHostComputeSharedMemoryMax() => SmemMax;\n"
     "        public JsonObject Spill;\n"
     "        void IGpuAccessor.RecordSharedSpill(int sliceBytes, int workgroupBytes) => Spill = new JsonObject\n"
     "        {\n"
     "            [\"slice\"] = sliceBytes, [\"left\"] = workgroupBytes, [\"declared\"] = sliceBytes + workgroupBytes, [\"smem_max\"] = SmemMax, [\"abi\"] = 1,\n"
     "        };\n"
     "        static AttributeType Attr(string s) => "),
    ("        foreach (var b in p.Info.CBuffers) res[\"cbufs\"]",
     "        if (acc.Spill != null) res[\"spill\"] = acc.Spill;   // HarmonyOS port (MKW P2): only when the shared memory moved\n"
     "        foreach (var b in p.Info.CBuffers) res[\"cbufs\"]")])
edit(svc, [(
    "        if (Get(rq, \"shared\") is JsonValue sh2) job[\"shared\"] = sh2.DeepClone();   // compute shared memory bytes when the request knows them\n",
    "        if (Get(rq, \"shared\") is JsonValue sh2) job[\"shared\"] = sh2.DeepClone();   // compute shared memory bytes when the request knows them\n"
    "        if (Get(rq, \"smem_max\") is JsonValue smm) job[\"smem_max\"] = smm.DeepClone();   // HarmonyOS port (MKW P2): the shared memory limit (Program.cs)\n"),
    # --vulkan publishes .vk metadata from the C# reflection (VulkanReflection.cs), which knows no spill buffer (cb_slot 0xff,
    # cb_offset 2: it would be a kind-0 binding without the "spill" line, bound to zeros): refused there; the HarmonyOS fill
    # reflects with vk_reflect + ns2_request (--spirv-cross)
    ("        VulkanReflection.Result reflection = VulkanReflection.Reflect(spirv, res, stage);\n",
     "        if (res.ContainsKey(\"spill\")) throw new RuntimeError(\"shared memory spilled to a storage buffer: --vulkan's reflection has no RB_SPILL binding (use --spirv-cross and ns2_request)\");\n"
     "        VulkanReflection.Result reflection = VulkanReflection.Reflect(spirv, res, stage);\n")])
pub = xl / 'publish_native.sh'
t = pub.read_text(encoding='utf-8')
loop = 'for p in "$HERE"/patches/*.patch; do patch -s -d "$WORK/ryujinx-src" -p1 --forward < "$p"; done\n'
assert t.count(loop) == 1
pub.write_bytes(t.replace(loop, ': # patches applied by prepare_xlate_ns2.py\n').encode('utf-8'))
crlf = [str(p.relative_to(out)) for p in out.rglob('*') if p.is_file() and p.suffix in TEXT and b'\r\n' in p.read_bytes()]
assert not crlf, f'CRLF left in {crlf[:5]}'
print('prepared', out)
