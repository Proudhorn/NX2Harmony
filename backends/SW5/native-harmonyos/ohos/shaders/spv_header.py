"""A compute kernel's SPIR-V as a C header (the form of bc_aux_decode_spv.h): compiles <name>.comp with glslangValidator
(-V --target-env vulkan1.1) and writes <name>_spv.h with `static const uint32_t <name>_spv[]`, eight words a line.

    python3 spv_header.py <folder>/<name>.comp [--check]

Runs where glslangValidator is (the mng-vk-host:lavapipe container). --check writes nothing: exit status 1 when the header
in the folder is not what the source compiles to now (the host tests run it, so a kernel edited without its header
fails them)."""
import subprocess, sys, tempfile
from pathlib import Path


def words_of(comp):
    with tempfile.TemporaryDirectory() as d:
        out = Path(d) / "k.spv"
        r = subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1", str(comp), "-o", str(out)], capture_output=True, text=True)
        if r.returncode:
            sys.exit(f"glslangValidator {comp}: {r.stdout}{r.stderr}")
        b = out.read_bytes()
    return [int.from_bytes(b[i:i + 4], "little") for i in range(0, len(b), 4)]


def header(comp, words):
    name = comp.stem
    lines = [f"/* Generated from shaders/{comp.name} (glslangValidator -V --target-env vulkan1.1; shaders/spv_header.py). */",
             f"static const uint32_t {name}_spv[] = {{"]
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join(f"0x{w:08x}" for w in words[i:i + 8]) + ",")
    lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 1:
        sys.exit(__doc__)
    comp = Path(args[0])
    want = header(comp, words_of(comp))
    out = comp.with_name(comp.stem + "_spv.h")
    if "--check" in sys.argv:
        have = out.read_text(encoding="utf-8") if out.exists() else ""
        print(("PASS" if have == want else "FAIL") + f" {out.name} is what {comp.name} compiles to")
        sys.exit(0 if have == want else 1)
    out.write_text(want, encoding="utf-8", newline="\n")
    print(f"wrote {out} ({len(want.splitlines()) - 3} lines)")


if __name__ == "__main__":
    main()
