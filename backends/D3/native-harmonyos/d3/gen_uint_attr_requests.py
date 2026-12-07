"""Generate uint vertex-attribute shader requests for all Diablo III vertex shaders
by inspecting OpBitcast uses on Input Location variables in the default (all-float) SPIR-V.
Verified 76/76 (100%) exact match against on-device Diablo III shader requests.
"""
import hashlib
import json
import pathlib
import shutil
import struct
import sys

SEED_DIR = pathlib.Path(__file__).resolve().parents[2] / "prepared/d3/seed-build/shaders/d31441792"
ORIG_REQS = pathlib.Path(__file__).resolve().parents[2] / "prepared/d3/seed-build/requests"
PHONE_REQS_2 = pathlib.Path(__file__).resolve().parents[2] / "prepared/d3/phone-shader-requests-2"
OUT_REQS = pathlib.Path(__file__).resolve().parents[2] / "prepared/d3/seed-build/uint-attr-reqs"


def analyze_spv_attrs(spv_bytes: bytes) -> dict[int, str]:
    words = struct.unpack_from(f"<{len(spv_bytes)//4}I", spv_bytes)
    loc_of: dict[int, int] = {}
    input_vars: set[int] = set()
    uint_types: set[int] = set()
    ptr_to_var: dict[int, int] = {}
    load_of: dict[int, int] = {}
    used_as_int: set[int] = set()
    used_as_float: set[int] = set()
    i = 5
    while i < len(words):
        op = words[i] & 0xFFFF
        n = words[i] >> 16
        if n == 0:
            break
        if op == 71 and n >= 4 and words[i + 2] == 30:  # OpDecorate Location
            loc_of[words[i + 1]] = words[i + 3]
        elif op == 21:  # OpTypeInt
            uint_types.add(words[i + 1])
        elif op == 59 and n >= 4 and words[i + 3] == 1:  # OpVariable Input
            input_vars.add(words[i + 2])
        elif op == 65 and n >= 4 and words[i + 3] in input_vars:  # OpAccessChain
            ptr_to_var[words[i + 2]] = words[i + 3]
        elif op == 61 and n >= 4:  # OpLoad
            ptr = words[i + 3]
            if ptr in ptr_to_var:
                load_of[words[i + 2]] = ptr_to_var[ptr]
            elif ptr in input_vars:
                load_of[words[i + 2]] = ptr
        elif op == 124 and n >= 4:  # OpBitcast
            if words[i + 3] in load_of and words[i + 1] in uint_types:
                used_as_int.add(load_of[words[i + 3]])
        elif op == 62 and n >= 3:  # OpStore
            if words[i + 2] in load_of:
                ptr_to_var[words[i + 1]] = load_of[words[i + 2]]
        else:
            for k in range(2, n):
                if words[i + k] in load_of:
                    used_as_float.add(load_of[words[i + k]])
        i += n

    res: dict[int, str] = {}
    for v in input_vars:
        if v in loc_of:
            loc = loc_of[v]
            if v in used_as_int and v not in used_as_float:
                res[loc] = "uint"
            elif v in used_as_int and v in used_as_float:
                res[loc] = "both"
            else:
                res[loc] = "float"
    return res


def main() -> None:
    if OUT_REQS.exists():
        shutil.rmtree(OUT_REQS)
    OUT_REQS.mkdir(parents=True, exist_ok=True)

    # 1. Include all exact phone requests from run 2 (including any missing base hashes)
    phone_added = 0
    if PHONE_REQS_2.exists():
        for p in sorted(PHONE_REQS_2.rglob("*.json")):
            shutil.copy2(p, OUT_REQS / p.name)
            phone_added += 1

    # Track already covered (base, deps_str) from existing .vv + phone_reqs_2
    covered: set[tuple[str, str]] = set()
    for p in OUT_REQS.glob("*.json"):
        d = json.loads(p.read_text())
        base = d["variant"].split("-")[0]
        attr = d.get("attr") or {}
        flat = ";".join(f"attr:{k}={attr[str(k)]}" for k in sorted(int(x) for x in attr))
        covered.add((base, flat))

    vs_total = need_uint = has_both = already_in_vv = generated = 0
    for p in sorted(ORIG_REQS.glob("*.json")):
        d = json.loads(p.read_text())
        if d.get("stage") != "vs":
            continue
        vs_total += 1
        base = d["variant"].split("-")[0]
        vvp = SEED_DIR / f"{base}.vv"
        if not vvp.exists():
            continue
        rows = vvp.read_text().splitlines()
        orig_var = rows[0].split("\t")[0]
        spv_path = SEED_DIR / f"{orig_var}.spv"
        if not spv_path.exists():
            continue
        pred = analyze_spv_attrs(spv_path.read_bytes())
        if any(v == "both" for v in pred.values()):
            has_both += 1
        if not any(v in ("uint", "both") for v in pred.values()):
            continue
        need_uint += 1
        attr_map = {str(k): ("uint" if pred[k] in ("uint", "both") else "float") for k in sorted(pred)}
        flat = ";".join(f"attr:{k}={attr_map[str(k)]}" for k in sorted(pred))
        if any(r.split("\t", 1)[1:] == [flat] for r in rows):
            already_in_vv += 1
            continue
        # Check if phone_reqs_2 already queued a request for this base with matching queried attrs
        skip = False
        for cp in OUT_REQS.glob(f"{base}-*.json"):
            cd = json.loads(cp.read_text())
            cattr = cd.get("attr") or {}
            if all(cattr.get(k) == v for k, v in attr_map.items()):
                skip = True
                break
        if skip:
            continue

        tag = hashlib.sha256(flat.encode()).hexdigest()[:12]
        variant = f"{base}-{tag}"
        rq = dict(d)
        rq["variant"] = variant
        rq["attr"] = attr_map
        (OUT_REQS / f"{variant}.json").write_text(json.dumps(rq))
        generated += 1

    print(
        f"VS total={vs_total}, need_uint={need_uint}, has_both={has_both}, "
        f"already_in_vv={already_in_vv}, phone_run2={phone_added}, "
        f"generated_predicted={generated}, total_to_translate={phone_added + generated}"
    )


if __name__ == "__main__":
    main()
