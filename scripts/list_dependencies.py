"""List the non-system DLL imports of an SKSE plugin and verify a deployment
folder actually contains them.

Why this exists
---------------
SKSE's scan phase maps the DLL as a resource and does NOT resolve imports.
The real LoadLibrary phase does.  A missing sibling DLL therefore shows up in
skse64.log as:

    plugin X.dll (...) couldn't load plugin 126 (handle N)

126 = ERROR_MOD_NOT_FOUND.  It is NOT an address-library / REL::ID error.
The local built DLL may work because it linked fmt/spdlog statically while CI
used vcpkg's x64-windows (dynamic) triplet - always compare import tables
before blaming CommonLibSSE-NG versions.

Usage
-----
    python list_dependencies.py plugin.dll
    python list_dependencies.py plugin.dll --deploy-dir dist/SKSE/Plugins
    python list_dependencies.py plugin.dll --deploy-dir ... --json

Exit codes: 0 = all third-party deps present (or none), 1 = missing deps.
"""

import argparse
import json
import os
import struct
import sys


# Windows-provided DLLs.  Anything else is a runtime dependency that must be
# shipped next to the plugin (or statically linked into it).
_SYSTEM_EXACT = {
    "kernel32.dll", "user32.dll", "gdi32.dll", "shell32.dll", "ole32.dll",
    "oleaut32.dll", "winhttp.dll", "version.dll", "d3d11.dll", "d3d12.dll",
    "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
    "ucrtbase.dll", " advapi32.dll".strip(), "ws2_32.dll", "psapi.dll",
    "shlwapi.dll", "winmm.dll", "imm32.dll", "comdlg32.dll", "gdiplus.dll",
    "msimg32.dll", "wintrust.dll", "crypt32.dll", "bcrypt.dll",
}
_SYSTEM_PREFIX = (
    "api-ms-win-",
    "ext-ms-win-",
)


def _read_imports(path):
    """Return the set of DLL names in the PE import directory."""
    with open(path, "rb") as f:
        data = f.read()

    if data[:2] != b"MZ":
        raise ValueError(f"{path}: not a PE file")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        raise ValueError(f"{path}: bad PE signature")

    coff = pe_off + 4
    nsections = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    dd = opt + (112 if magic == 0x20B else 96)  # PE32+ vs PE32
    import_rva = struct.unpack_from("<I", data, dd + 8)[0]

    sections = []
    sec_start = opt + opt_size
    for i in range(nsections):
        o = sec_start + 40 * i
        vsize, vaddr, rsize, raw = struct.unpack_from("<IIII", data, o + 8)
        sections.append((vaddr, vsize, raw))

    def rva_to_off(rva):
        for vaddr, vsize, raw in sections:
            if vaddr <= rva < vaddr + max(vsize, rsize):
                return raw + (rva - vaddr)
        return None

    out = set()
    if not import_rva:
        return out
    off = rva_to_off(import_rva)
    if off is None:
        return out

    while off + 20 <= len(data):
        oft, _ts, _fc, name_rva, _ft = struct.unpack_from("<IIIII", data, off)
        if not (oft or name_rva or _ft):
            break
        no = rva_to_off(name_rva)
        if no is None or no >= len(data):
            break
        end = data.find(b"\0", no)
        if end < 0:
            break
        out.add(data[no:end].decode("latin1").lower())
        off += 20
    return out


def is_system(name):
    n = name.lower()
    return n in _SYSTEM_EXACT or n.startswith(_SYSTEM_PREFIX)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("dll", help="SKSE plugin DLL to inspect")
    ap.add_argument("--deploy-dir", help="folder that will be shipped; verify deps there")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    try:
        imports = _read_imports(args.dll)
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    third_party = sorted(n for n in imports if not is_system(n))
    missing = []
    if args.deploy_dir:
        for name in third_party:
            if not os.path.isfile(os.path.join(args.deploy_dir, name)):
                missing.append(name)

    if args.json:
        print(json.dumps({
            "dll": args.dll,
            "imports": sorted(imports),
            "third_party": third_party,
            "deploy_dir": args.deploy_dir,
            "missing": missing,
        }, indent=2))
    else:
        print(f"{args.dll}: {len(imports)} imports")
        print(f"third-party runtime deps ({len(third_party)}):")
        for n in third_party:
            print(f"  {n}")
        if args.deploy_dir:
            if missing:
                print("MISSING from deployment folder:")
                for n in missing:
                    print(f"  {n}")
                print("SKSE will report: couldn't load plugin 126 (ERROR_MOD_NOT_FOUND)")
            else:
                print("all third-party deps present in deployment folder")
    return 1 if missing else 0


if __name__ == "__main__":
    raise SystemExit(main())
