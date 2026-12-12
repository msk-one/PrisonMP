"""Signature gate for shared/include/prisonmp/game_signatures.h.

Checks, against your own copy of the supported game executable:
  1. its SHA-256 matches the build PrisonMP pins, and
  2. every pattern in game_signatures.h matches exactly once in the .text
     section, at the expected RVA.

The proxy makes the same checks when the game starts; run this after adding
or changing a signature. Exit 0 only when every check passes.

Usage: python tools/verify_signatures.py ["path/to/Prison Architect64.exe"]
"""
import hashlib
import re
import struct
import sys
from pathlib import Path

EXPECTED_SHA256 = "cc460fc435f2af4b1165f32cadde62b7943890ec8c9b2994e9f120830b2de1d9"
DEFAULT_EXE = (
    r"C:\Program Files (x86)\Steam\steamapps\common\Prison Architect"
    r"\Prison Architect64.exe"
)
HEADER = Path(__file__).resolve().parent.parent / "shared" / "include" / "prisonmp" / "game_signatures.h"
ENTRY_RE = re.compile(r'\{"(?P<name>[^"]+)",\s*(?P<rva>0x[0-9A-Fa-f]+)u?,\s*"(?P<pattern>[0-9A-Fa-f? ]+)"\}')


def parse_specs():
    text = HEADER.read_text(encoding="utf-8")
    specs = []
    for match in ENTRY_RE.finditer(text):
        tokens = match.group("pattern").split()
        bytes_ = bytearray()
        mask = bytearray()
        for token in tokens:
            if token == "?":
                bytes_.append(0)
                mask.append(0)
            else:
                bytes_.append(int(token, 16))
                mask.append(1)
        specs.append((match.group("name"), int(match.group("rva"), 16), bytes(bytes_), bytes(mask)))
    return specs


def text_section(data: bytes):
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    num_sections = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    section_table = pe_off + 24 + opt_size
    for i in range(num_sections):
        base = section_table + i * 40
        name = data[base : base + 8].rstrip(b"\x00")
        virtual_size, virtual_addr, raw_size, raw_addr = struct.unpack_from("<IIII", data, base + 8)
        if name == b".text":
            return data[raw_addr : raw_addr + raw_size], virtual_addr
    raise SystemExit("no .text section found")


def find_all(text: bytes, pattern: bytes, mask: bytes):
    matches = []
    first = pattern[0]
    size = len(pattern)
    start = 0
    while True:
        idx = text.find(bytes([first]), start)
        if idx < 0:
            return matches
        if idx + size <= len(text):
            ok = True
            for i in range(size):
                if mask[i] and text[idx + i] != pattern[i]:
                    ok = False
                    break
            if ok:
                matches.append(idx)
        start = idx + 1


def main() -> int:
    exe_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_EXE
    data = Path(exe_path).read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if digest != EXPECTED_SHA256:
        print(f"FAIL executable hash: {digest}")
        return 1
    print(f"ok executable hash {digest}")
    text, text_rva = text_section(data)
    specs = parse_specs()
    if not specs:
        print("FAIL no signature specs parsed")
        return 1
    failures = 0
    for name, rva, pattern, mask in specs:
        matches = find_all(text, pattern, mask)
        rvas = [text_rva + m for m in matches]
        if len(matches) == 1 and rvas[0] == rva:
            print(f"ok {name}: unique at 0x{rva:X} ({len(pattern)} bytes)")
        else:
            failures += 1
            shown = ", ".join(f"0x{x:X}" for x in rvas) or "none"
            print(f"FAIL {name}: expected 0x{rva:X}, matches {len(matches)}: {shown}")
    print(f"{len(specs) - failures}/{len(specs)} signatures ok")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
