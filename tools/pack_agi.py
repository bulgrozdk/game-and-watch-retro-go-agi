#!/usr/bin/env python3
"""
Pack a Sierra AGI game folder into a single .agi bundle for the
Game & Watch retro-go AGI core.

    tools/pack_agi.py /path/to/KQ1 -o roms/agi/KQ1.agi [--title "King's Quest I"]

Supports AGI v2 (LOGDIR/PICDIR/VIEWDIR/SNDDIR + VOL.n, e.g. KQ1-KQ3, SQ1-2)
and AGI v3 (<ID>DIR + <ID>VOL.n, e.g. KQ4). v3 directories are split into the
four v2 style directory files so the firmware has a single code path.

Bundle layout (little endian):
    0   "AGIB"
    4   u16 format (1)
    6   u16 agi version (e.g. 0x2917)
    8   u8  flags (bit0 = AGI v3 resource headers)
    10  u16 file count
    12  char[20] title
    32  entries: char[12] name, u32 offset, u32 size
"""
import argparse
import re
import struct
import sys
from pathlib import Path


def find_ci(folder: Path, name: str):
    for p in folder.iterdir():
        if p.name.lower() == name.lower():
            return p
    return None


def detect_version(folder: Path):
    """Look for 'Version x.xxx' in the interpreter files."""
    for p in sorted(folder.iterdir()):
        if not p.is_file() or p.stat().st_size > 400_000:
            continue
        if p.suffix.lower() not in ("", ".ovl", ".exe", ".com", ".bin"):
            continue
        data = p.read_bytes()
        m = re.search(rb"Version\s+(\d)\.(\d{3})(?:\.(\d{3}))?", data)
        if m:
            major = int(m.group(1))
            if major == 2:
                return 0x2000 | int(m.group(2), 16), False
            if major == 3:
                return 0x3000 | int(m.group(3) or m.group(2), 16), True
    return None, None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", type=Path)
    ap.add_argument("-o", "--output", type=Path, required=True)
    ap.add_argument("--title", default=None)
    ap.add_argument("--version", default=None, help="override AGI version, e.g. 2.917 or 3.002.149")
    args = ap.parse_args()

    folder = args.folder
    if not folder.is_dir():
        sys.exit(f"not a folder: {folder}")

    ver, v3 = detect_version(folder)
    if args.version:
        parts = args.version.split(".")
        v3 = parts[0] == "3"
        ver = (int(parts[0]) << 12) | int(parts[-1], 16)
    files = {}

    logdir = find_ci(folder, "LOGDIR")
    if logdir:                       # AGI v2
        for n in ("LOGDIR", "PICDIR", "VIEWDIR", "SNDDIR"):
            p = find_ci(folder, n)
            if not p:
                sys.exit(f"missing {n}")
            files[n] = p.read_bytes()
        for i in range(16):
            p = find_ci(folder, f"VOL.{i}")
            if p:
                files[f"VOL.{i}"] = p.read_bytes()
        if v3 is None:
            v3 = False
    else:                            # AGI v3: <ID>DIR + <ID>VOL.n
        dirs = [p for p in folder.iterdir() if p.name.upper().endswith("DIR") and p.is_file()]
        if not dirs:
            sys.exit("no LOGDIR or *DIR found - is this an AGI game folder?")
        d = dirs[0]
        gid = d.name[:-3]
        blob = d.read_bytes()
        offs = list(struct.unpack("<4H", blob[:8])) + [len(blob)]
        for n, a, b in zip(("LOGDIR", "PICDIR", "VIEWDIR", "SNDDIR"), offs, offs[1:]):
            files[n] = blob[a:b]
        for i in range(16):
            p = find_ci(folder, f"{gid}VOL.{i}")
            if p:
                files[f"VOL.{i}"] = p.read_bytes()
        v3 = True

    for src, dst in (("WORDS.TOK", "WORDS.TOK"), ("OBJECT", "OBJECT")):
        p = find_ci(folder, src)
        if not p:
            sys.exit(f"missing {src}")
        files[dst] = p.read_bytes()
    if not any(k.startswith("VOL.") for k in files):
        sys.exit("no VOL files found")

    if ver is None:
        ver = 0x3149 if v3 else 0x2917
        print(f"warning: could not detect AGI version, assuming {ver:#x} (use --version)")

    title = (args.title or args.output.stem)[:19]
    names = list(files)
    header_size = 32 + 20 * len(names)
    off = (header_size + 3) & ~3
    table = b""
    body = b""
    for n in names:
        data = files[n]
        table += n.encode().ljust(12, b"\0") + struct.pack("<II", off + len(body), len(data))
        body += data + b"\0" * ((-len(data)) % 4)
    head = b"AGIB" + struct.pack("<HHBBH", 1, ver, 1 if v3 else 0, 0, len(names))
    head += title.encode("latin1", "replace").ljust(20, b"\0")
    out = head + table
    out += b"\0" * (off - len(out))
    out += body
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(out)
    print(f"{args.output}: AGI {'v3' if v3 else 'v2'} version {ver:#06x}, {len(names)} files, {len(out)} bytes")


if __name__ == "__main__":
    main()
