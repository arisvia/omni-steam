#!/usr/bin/env python3
"""Static ABI gate for CAppInfoCache::GetOrAddAppData.

The runtime hook (Hooks_Misc) expects the MSVC x64 signature
(void* pCache /*rcx*/, uint32_t appId /*edx*/, bool bCreate /*r8b*/) returning
CAppData*. A former CUserAppInfo::GetAppDataFromAppInfo vtable alias instead
takes (rcx, edx, const char* /*r8*/, bool* /*r9*/). Accepting it makes Steam
pass 0/1 to memchr as a pointer, so merely seeing "r8" is not a valid gate.

HARD gates (exit 1 on failure):
  - the canonical name GetOrAddAppData is published directly (no old alias)
  - arg2 (edx) is consumed as the application ID
  - arg3 is consumed as a byte-sized boolean (r8b), not a string pointer
  - the qualified CAppInfoCache VProf literal belongs to this function

Usage (Windows PE client; the derive stage applies the same named literal to
Linux/macOS, whose runtime symbol tables are checked separately):
    python tools/verify_appdata_alias.py \
        --binary "C:/Program Files (x86)/Steam/steamclient64.dll" \
        --signatures-dir smoke-cache/signatures/windows-x64 [--json]

Requires: capstone (pip install capstone).
"""

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

CANDIDATE = "GetOrAddAppData"
VPROF_LITERAL = b"CAppInfoCache::GetOrAddAppData"
RELATED = ["ProcessPendingLicenseUpdates", "CheckAppOwnership"]


def fail(msg):
    print(f"ERROR: {msg}", file=sys.stderr)
    sys.exit(2)


def parse_pe(data):
    """Returns (sections, pdata_entries, image_base). Minimal PE32+ reader."""
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        fail("not a PE binary")
    coff = e_lfanew + 4
    num_sections = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic != 0x20B:
        fail("not PE32+ (64-bit); 32-bit clients are unsupported")
    image_base = struct.unpack_from("<Q", data, opt + 24)[0]
    num_dirs = struct.unpack_from("<I", data, opt + 108)[0]
    pdata_rva, pdata_size = 0, 0
    if num_dirs > 3:
        pdata_rva, pdata_size = struct.unpack_from("<II", data, opt + 112 + 3 * 8)
    sections = []
    sec_off = opt + opt_size
    for i in range(num_sections):
        off = sec_off + i * 40
        name = data[off:off + 8].rstrip(b"\x00").decode("ascii", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        sections.append({"name": name, "vaddr": vaddr, "vsize": vsize, "rawptr": rawptr, "rawsize": rawsize})

    def rva_to_off(rva):
        for s in sections:
            if s["vaddr"] <= rva < s["vaddr"] + max(s["vsize"], s["rawsize"]):
                return s["rawptr"] + (rva - s["vaddr"])
        return None

    pdata = []
    if pdata_rva and pdata_size:
        off = rva_to_off(pdata_rva)
        if off is not None:
            for i in range(pdata_size // 12):
                b, e, u = struct.unpack_from("<III", data, off + i * 12)
                if b == 0:
                    break
                pdata.append((b, e))
    return sections, pdata, image_base, rva_to_off


def find_function(pdata, rva):
    for b, e in pdata:
        if b == rva:
            return b, e
    for b, e in pdata:
        if b <= rva < e:
            return b, e
    return None


def read_toml_rvas(signatures_dir, sha256):
    for path in sorted(Path(signatures_dir).glob("*.toml")):
        text = path.read_text(encoding="utf-8")
        if sha256 not in text:
            continue
        rvas = {}
        for m in re.finditer(r'^(\w+)\s*=\s*\{[^}]*rva\s*=\s*"(0x[0-9a-fA-F]+)"', text, re.M):
            rvas[m.group(1)] = int(m.group(2), 16)
        return path.name, rvas
    return None, {}


def reg_usage(insns):
    """Require the two integer/byte arguments, not incidental pointer traffic.

    The old string-keyed alias reads r8 as a 64-bit const char* and uses r9 for
    a bool output. In particular, ``mov rdi, r8`` and ``mov byte ptr [r9], 0``
    must NOT be treated as proof of a boolean third argument. Capturing r8b is
    the MSVC spelling of the actual cache method's third-argument prologue.
    """
    arg2 = any(re.search(r"\bedx\b", ins.op_str) for ins in insns[:24])
    arg3 = any(ins.mnemonic == "movzx" and re.search(r"(?:^|,\s*)r8b$", ins.op_str) for ins in insns[:24])
    return {"edx": arg2, "r8": arg3}


def literal_owners(data, sections, rva_to_off, image_base, pdata, md):
    """Map the unique VProf literal to its exact PE function extent."""
    literals = [m.start() for m in re.finditer(re.escape(VPROF_LITERAL + b"\0"), data)]
    owners = set()
    for s in sections:
        off = s["rawptr"]
        for pos in range(off, max(off, off + s["rawsize"] - 6)):
            if data[pos] not in (0x48, 0x4C) or data[pos + 1] != 0x8D or data[pos + 2] & 0xC7 != 0x05:
                continue
            site = s["vaddr"] + pos - off
            disp = struct.unpack_from("<i", data, pos + 3)[0]
            target_off = rva_to_off(site + 7 + disp)
            if target_off not in literals:
                continue
            insns = list(md.disasm(data[pos:pos + 7], image_base + site))
            if len(insns) != 1 or insns[0].mnemonic != "lea":
                continue
            extent = find_function(pdata, site)
            if extent is not None:
                owners.add(extent)
    return sorted(owners)


def call_sites(text_bytes, text_rva, candidate_rva):
    """Byte-scan E8 rel32 calls targeting the candidate (corroboration only)."""
    sites = []
    for i in range(len(text_bytes) - 5):
        if text_bytes[i] != 0xE8:
            continue
        rel = struct.unpack_from("<i", text_bytes, i + 1)[0]
        if text_rva + i + 5 + rel == candidate_rva:
            sites.append(text_rva + i)
    return sites


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--binary", required=True)
    ap.add_argument("--signatures-dir", required=True)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()

    try:
        from capstone import Cs, CS_ARCH_X86, CS_MODE_64
    except ImportError:
        fail("capstone missing: pip install capstone")

    data = Path(args.binary).read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    toml_name, rvas = read_toml_rvas(args.signatures_dir, sha)
    if not toml_name:
        fail(f"no signature TOML matches binary sha256 {sha[:16]}... in {args.signatures_dir}")
    if CANDIDATE not in rvas:
        fail(f"{toml_name} does not publish {CANDIDATE}")
    cand_rva = rvas[CANDIDATE]

    sections, pdata, image_base, rva_to_off = parse_pe(data)
    extent = find_function(pdata, cand_rva)
    if extent is None:
        fail(f"no .pdata entry covers candidate RVA 0x{cand_rva:x}")
    begin, end = extent
    # Reuse the harvester's MSVC hot/cold cluster decoder: .pdata subdivides
    # one function, and inline assertion traps are not end-of-function markers.
    from derive_signatures import license_cluster, parse_pe as load_pe_image
    md = Cs(CS_ARCH_X86, CS_MODE_64)
    image = load_pe_image(Path(args.binary))
    insns, covered = license_cluster(image, cand_rva, md)
    usage = reg_usage(insns)
    owners = literal_owners(data, sections, rva_to_off, image_base, pdata, md)
    literal_ok = len(owners) == 1 and owners[0][0] in covered

    related_extents = {}
    for name in RELATED:
        if name in rvas:
            ext = find_function(pdata, rvas[name])
            if ext:
                related_extents[name] = ext
    text = next((s for s in sections if s["name"] == ".text"), None)
    callers = []
    if text:
        tb = data[text["rawptr"]:text["rawptr"] + text["rawsize"]]
        for site in call_sites(tb, text["vaddr"], cand_rva):
            for name, (b, e) in related_extents.items():
                if b <= site < e:
                    callers.append({"related": name, "call_rva": hex(site)})

    hard_ok = usage["edx"] and usage["r8"] and literal_ok
    report = {
        "binary_sha256": sha,
        "toml": toml_name,
        "candidate": CANDIDATE,
        "candidate_rva": hex(cand_rva),
        "function_size": (insns[-1].address + insns[-1].size - (image_base + begin)) if insns else 0,
        "instruction_count": len(insns),
        "arg2_edx_consumed": usage["edx"],
        "arg3_r8b_consumed": usage["r8"],
        "vprof_function_rva": hex(owners[0][0]) if len(owners) == 1 else None,
        "vprof_literal_owned": literal_ok,
        "license_pipeline_callers": callers,
        "pass": hard_ok,
    }
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"candidate {CANDIDATE} @ {hex(cand_rva)} ({report['function_size']} bytes, "
              f"{len(insns)} insns) from {toml_name}")
        print(f"  arg2 edx consumed: {usage['edx']}")
        print(f"  arg3 r8b consumed as bool: {usage['r8']}")
        print(f"  qualified VProf literal owned: {literal_ok}")
        if callers:
            for c in callers:
                print(f"  corroboration: called from {c['related']} at {c['call_rva']}")
        else:
            print("  warn: no direct call from license-pipeline functions (not fatal)")
        print("PASS" if hard_ok else "FAIL: calling-convention shape mismatch - alias unsafe")
    return 0 if hard_ok else 1


if __name__ == "__main__":
    sys.exit(main())