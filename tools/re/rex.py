#!/usr/bin/env python3
"""Command-line front end for skyrim_re: look up Address Library IDs and read
the code behind them.

  python rex.py id 29496 68115              # resolve IDs to VAs
  python rex.py vtable 203948               # type name from RTTI + first slots
  python rex.py dis 0x14048F8B0             # disassemble a VA (or an RVA)
  python rex.py dis id:29496 --len 500      # disassemble what an ID points at
  python rex.py dis 0x14048F780 --mark 0x38 # flag insns touching a field offset
  python rex.py jtbl 0x48F744 0x48F728 7    # resolve a switch jump-table entry
  python rex.py find 0x140CC40C0            # which ID (if any) names this address

Add --exe / --db to point at another install, or set SKYRIM_EXE /
SKYRIM_VERSIONLIB. Nothing is ever written to the game folder.
"""

import argparse
import os
import sys

# python -I implies -P, which drops the script's own directory from sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from skyrim_re import Image, disasm, jump_table_target, load_db


def parse_addr(text, db):
    """Accept 0x14048F8B0, 0x48F8B0, 1234, or id:29496."""
    if text.startswith("id:"):
        ident = int(text[3:], 0)
        if ident not in db:
            sys.exit(f"id {ident} is not in this versionlib")
        return db[ident]
    return int(text, 0)


def main():
    ap = argparse.ArgumentParser(add_help=True, description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe")
    ap.add_argument("--db")
    ap.add_argument("-q", "--quiet", action="store_true", help="suppress banner")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("id", help="resolve Address Library IDs")
    p.add_argument("ids", nargs="+")

    p = sub.add_parser("vtable", help="RTTI type name and first slots of a vtable")
    p.add_argument("target", help="an ID, or an address")
    p.add_argument("--slots", type=int, default=3)

    p = sub.add_parser("dis", help="disassemble")
    p.add_argument("target")
    p.add_argument("--len", type=int, default=400)
    p.add_argument("--mark", help="hex field offset to flag, e.g. 0x38")
    p.add_argument("--no-stop", action="store_true", help="do not stop at the first ret")

    p = sub.add_parser("jtbl", help="resolve an MSVC switch jump-table entry")
    p.add_argument("index_table")
    p.add_argument("offset_table")
    p.add_argument("index", type=lambda s: int(s, 0))

    p = sub.add_parser("find", help="search the db for an ID naming an address")
    p.add_argument("target")

    args = ap.parse_args()
    verbose = not args.quiet
    db = load_db(args.db, verbose=verbose)
    img = Image(args.exe, verbose=verbose)

    if args.cmd == "id":
        for raw in args.ids:
            ident = int(raw, 0)
            if ident not in db:
                print(f"id {ident}: NOT PRESENT in this versionlib")
                continue
            rva = db[ident]
            print(f"id {ident}: rva=0x{rva:X} va=0x{img.base + rva:X} "
                  f"section={img.section_of(rva)}")

    elif args.cmd == "vtable":
        target = args.target if args.target.startswith(("id:", "0x")) else f"id:{args.target}"
        addr = parse_addr(target, db)
        va = addr if addr >= img.base else img.base + addr
        name = img.vtable_type_name(addr)
        print(f"vtable va=0x{va:X}  type={name!r}")
        if name and not name.startswith(".?AV"):
            print("  !! that does not look like an MSVC class name - wrong address?")
        for slot in range(args.slots):
            fn = img.vtable_slot(addr, slot)
            print(f"  slot {slot}: 0x{fn:X}" if fn else f"  slot {slot}: <unreadable>")

    elif args.cmd == "dis":
        addr = parse_addr(args.target, db)
        mark = None
        if args.mark:
            needle = args.mark.lower()
            def mark(ins, needle=needle):
                return f"   <-- +{needle}" if needle in ins.op_str.lower() else ""
        disasm(img, addr, args.len, args.target,
               stop_at_ret=not args.no_stop, mark=mark)

    elif args.cmd == "jtbl":
        sel, target = jump_table_target(img, int(args.index_table, 0),
                                        int(args.offset_table, 0), args.index)
        if target is None:
            sys.exit("could not read the jump table at those addresses")
        print(f"index {args.index}: selector={sel} -> va=0x{target:X}")
        disasm(img, target, 64, f"jtbl[{args.index}]", stop_at_ret=False)

    elif args.cmd == "find":
        addr = parse_addr(args.target, db)
        rva = img.to_rva(addr)
        hits = [i for i, off in db.items() if off == rva]
        print(f"rva 0x{rva:X}: " + (", ".join(f"id {i}" for i in sorted(hits))
                                    if hits else "no exact ID for this address"))


if __name__ == "__main__":
    main()
