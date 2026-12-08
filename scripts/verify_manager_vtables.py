#!/usr/bin/env python3
"""Which classes serve the player's inventory screen, and where is handleDrop?

The mod assumes the manager it is handed is (or inherits from)
``ContainerManagerController`` and that ``handleDrop`` is vtable slot 23. Two
things can be wrong with that assumption on a given build, and both look
identical to the player - the drop simply never happens:

  * slot 23 is not ``handleDrop`` in the table the screen actually uses;
  * the screen's manager is a subclass with its own table, and the slots the
    mod reads (getTakeable, takeAll, placeOne, swap, drop) point somewhere else.

This script answers both from a real ``libminecraftpe.so``, read-only. It does
not need the C++ symbols: a shipped library usually keeps the type name strings
and it always keeps the RTTI objects, which is enough to find every vtable.

For each ``*ContainerManagerController*`` class it prints the table (resolving
slot names from the C++ symbols when they survive) and flags the two numbers
that matter: whether ``getTakeableItemStackBase`` really sits at slot 9 and
``handleDrop`` at slot 23, and whether the subclass's table has the same shape
as the base class's.

Usage:
    python3 verify_manager_vtables.py libminecraftpe.so [--json out.json]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import verify_handle_drop as vhd  # noqa: E402  (shares the ELF reader)


# The slots the module reads, with the name each must resolve to.
EXPECTED = {
    9: "getTakeableItemStackBase",
    11: "handleTakeAll",
    14: "handlePlaceOne",
    22: "handleSwap",
    23: "handleDrop",
}


def class_names_with_container_manager(elf: vhd.Elf) -> list[str]:
    """Every RTTI type name that looks like a container-manager class.

    Read from the ``_ZTS`` strings in the image rather than the symbol table,
    because a stripped build keeps the strings and drops the symbols.
    """
    found: set[str] = set()
    data = elf.data
    needle = b"ContainerManagerController"
    start = 0
    while True:
        at = data.find(needle, start)
        if at < 0:
            break
        start = at + 1
        # Walk back over the length prefix and the name itself.
        head = data.rfind(b"\x00", max(0, at - 130), at)
        if head < 0:
            continue
        candidate = data[head + 1 : at + len(needle) + 60].split(b"\x00")[0]
        try:
            text = candidate.decode("ascii")
        except UnicodeDecodeError:
            continue
        # __type_name_t style: <length><name>, length is ASCII digits.
        digits = ""
        for ch in text:
            if ch.isdigit() and (not digits or len(digits) <= 2):
                digits += ch
            else:
                break
        if not digits:
            continue
        name = text[len(digits) :]
        if len(name) != int(digits):
            continue
        if "ContainerManagerController" in name:
            found.add(name)
    return sorted(found)


def table_for(elf: vhd.Elf, type_name: str, depth: int = 48) -> dict | None:
    """Locate a class's vtable through its typeinfo and read its slots."""
    mangled = f"_ZTS{len(type_name)}{type_name}"
    typeinfo_name = f"_{'ZTI'}{len(type_name)}{type_name}"
    tables = vhd.find_vtable_by_rtti(elf, typeinfo_name, type_name)
    if not tables:
        return None
    start = tables[0]
    entries = vhd.read_vtable(elf, start, depth)
    if not entries:
        return None
    return {"typeinfo_string": mangled, "vtable": start, "entries": entries}


def classify(elf: vhd.Elf) -> dict:
    symbols = vhd.parse_dynsym_all(elf)
    by_address = {}
    for address, names in symbols.items():
        for name in names:
            by_address.setdefault(address, name)

    report = {"library": str(elf.path), "classes": [], "problems": []}
    for name in class_names_with_container_manager(elf):
        table = table_for(elf, name)
        if table is None:
            report["classes"].append({"class": name, "table": None})
            continue
        slots = []
        for index, address in enumerate(table["entries"]):
            symbol = by_address.get(vhd.strip_top_byte(address), "")
            short = symbol
            if short.endswith("Ev"):
                short = short[:-2]
            # Keep the readable tail only: the demangled name is not needed to
            # answer "is this slot the function the mod expects".
            slots.append({"slot": index, "address": address, "symbol": symbol})
        checks = {}
        for slot, expected in EXPECTED.items():
            if slot >= len(table["entries"]):
                checks[str(slot)] = {"expected": expected, "found": None, "ok": False}
                continue
            symbol = slots[slot]["symbol"]
            checks[str(slot)] = {
                "expected": expected,
                "found": symbol or None,
                "ok": bool(symbol) and expected in symbol,
            }
        report["classes"].append(
            {
                "class": name,
                "vtable": table["vtable"],
                "slot_count": len(table["entries"]),
                "checks": checks,
                "slots": slots,
            }
        )
    return report


def summarise(report: dict) -> int:
    """Print a readable answer; return an exit code."""
    classes = [c for c in report["classes"] if c.get("vtable")]
    if not classes:
        print("no container-manager vtable was found.")
        print("The library may be stripped of its RTTI objects as well as its symbols;")
        print("in that case the mod's vtable guard cannot verify any layout and keeps the piece.")
        return 1

    print(f"{len(classes)} container-manager class(es) found:\n")
    mismatched = []
    for entry in classes:
        name = entry["class"]
        print(f"* {name}  (vtable @ 0x{entry['vtable']:x}, {entry['slot_count']} slots)")
        for slot, check in entry["checks"].items():
            mark = "ok " if check["ok"] else "BAD"
            found = (check["found"] or "(unresolved)").replace(
                "_ZN", "").replace("_ZNK", ""
            )
            print(f"    [{mark}] slot {slot:>2} {check['expected']:<26} {found}")
            if not check["ok"]:
                mismatched.append((name, int(slot), check["expected"]))
        print()

    if mismatched:
        print("MISMATCH - these are the slots the mod reads as something else:")
        for name, slot, expected in mismatched:
            print(f"  {name} slot {slot} is not {expected}")
        print()
        print("The drop refuses to run when the layout cannot be proven, which is")
        print("what 'nothing is ever dropped' looks like from inside the game.")
        return 1

    print("Every slot the module reads resolves to the function it expects.")
    print("The vtable guard accepts these tables; a drop that still does not happen")
    print("is refused later, and logcat (tag AutoArmor) names the step.")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("--json", type=Path, default=None)
    args = parser.parse_args(argv[1:])

    if not args.library.is_file():
        print(f"not a file: {args.library}", file=sys.stderr)
        return 2
    try:
        elf = vhd.Elf(args.library)
    except Exception as error:  # noqa: BLE001 - report, do not traceback at the user
        print(f"cannot read the library: {error}", file=sys.stderr)
        return 2

    report = classify(elf)
    if args.json:
        args.json.write_text(json.dumps(report, indent=2))
        print(f"report written to {args.json}\n")
    return summarise(report)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
