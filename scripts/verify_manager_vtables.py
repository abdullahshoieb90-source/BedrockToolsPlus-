#!/usr/bin/env python3
"""List ContainerManagerController vtables and verify the ground-drop slot.

A stripped library keeps RTTI names and relocations but no function symbols.
Missing symbols are therefore reported as UNKNOWN, never as a mismatch. The
base class's slot 23 is verified from its machine code; derived classes are
listed so overrides can be inspected without guessing from a symbol table.

Usage:
    python3 scripts/verify_manager_vtables.py libminecraftpe.so [--json out.json]
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import verify_handle_drop as vhd  # noqa: E402


EXPECTED = {
    9: "getTakeableItemStackBase",
    11: "handleTakeAll",
    14: "handlePlaceOne",
    22: "handleSwap",
    23: "handleDrop",
    28: "closeContainers",
}


def class_names_with_container_manager(elf: vhd.Elf) -> list[str]:
    """Every RTTI type name that looks like a container-manager class."""
    found: set[str] = set()
    needle = b"ContainerManagerController"
    start = 0
    while True:
        at = elf.data.find(needle, start)
        if at < 0:
            break
        start = at + 1
        head = elf.data.rfind(b"\x00", max(0, at - 130), at)
        if head < 0:
            continue
        candidate = elf.data[head + 1:at + len(needle) + 80].split(b"\x00")[0]
        try:
            text = candidate.decode("ascii")
        except UnicodeDecodeError:
            continue
        digits = ""
        for char in text:
            if char.isdigit() and len(digits) <= 2:
                digits += char
            else:
                break
        if not digits:
            continue
        name = text[len(digits):]
        if len(name) == int(digits) and "ContainerManagerController" in name:
            found.add(name)
    return sorted(found)


def classify(elf: vhd.Elf) -> dict:
    symbols = vhd.parse_dynsym_all(elf)
    report: dict = {"library": str(elf.path), "classes": [], "problems": []}
    base_drop_ok = False

    for name in class_names_with_container_manager(elf):
        mangled = f"{len(name)}{name}"
        tables = vhd.find_vtables(elf, mangled)
        if not tables:
            report["classes"].append({"class": name, "tables": []})
            continue

        for table in tables:
            entries = table["entries"]
            slots = []
            for index, address in enumerate(entries[:40]):
                names = symbols.get(address, [])
                slots.append({
                    "slot": index,
                    "address": address,
                    "symbols": names,
                    "status": "unknown" if not names else "resolved",
                })

            checks = {}
            for slot, expected in EXPECTED.items():
                address = entries[slot] if slot < len(entries) else None
                names = symbols.get(address, []) if address is not None else []
                checks[str(slot)] = {
                    "expected": expected,
                    "address": address,
                    "symbols": names or None,
                    "status": "unknown" if not names else (
                        "ok" if any(expected in symbol for symbol in names) else "mismatch"
                    ),
                }

            entry = {
                "class": name,
                "typeinfo": table["typeinfo"],
                "address_point": table["address_point"],
                "slot_count": len(entries),
                "checks": checks,
                "slots": slots,
            }
            report["classes"].append(entry)

    classes = [entry for entry in report["classes"] if entry.get("address_point")]
    base_entry = next((entry for entry in classes if entry["class"] == "ContainerManagerController"), None)
    shared_address = None
    if base_entry is not None:
        address = base_entry["checks"]["23"]["address"]
        wrapper = vhd.verify_drop_wrapper(elf, address)
        base_entry["drop_wrapper"] = wrapper
        base_drop_ok = wrapper["ok"]
        if base_drop_ok:
            shared_address = wrapper["shared_address"]

    # Validate every slot 23 that will actually be reached. Most subclasses
    # inherit the base wrapper; CraftingContainerManagerController overrides it
    # but calls the same shared routine with the same x2/x3 value ABI.
    for entry in classes:
        address = entry["checks"]["23"]["address"]
        if address is not None and shared_address is not None:
            entry["drop_wrapper"] = vhd.verify_drop_wrapper(elf, address, shared_address)

    crafting_entry = next(
        (entry for entry in classes if entry["class"] == "CraftingContainerManagerController"),
        None,
    )
    inventory_drop_ok = bool(
        crafting_entry and crafting_entry.get("drop_wrapper", {}).get("ok")
    )

    report["base_drop_ok"] = base_drop_ok
    report["inventory_drop_ok"] = inventory_drop_ok
    if not base_drop_ok:
        report["problems"].append("base ContainerManagerController slot 23 failed the wrapper check")
    if not inventory_drop_ok:
        report["problems"].append("CraftingContainerManagerController slot 23 failed the wrapper check")
    return report


def summarise(report: dict) -> int:
    classes = [entry for entry in report["classes"] if entry.get("address_point")]
    if not classes:
        print("no ContainerManagerController vtable was found.")
        return 1

    print(f"{len(classes)} container-manager table(s) found:\n")
    for entry in classes:
        print(f"* {entry['class']}  (address point {entry['address_point']:#x}, "
              f"{entry['slot_count']} slots)")
        for slot, check in sorted(entry["checks"].items(), key=lambda item: int(item[0])):
            address = check["address"]
            where = f"{address:#x}" if address is not None else "missing"
            print(f"    [{check['status'].upper():<8}] slot {slot:>2} {check['expected']:<26} {where}")
        wrapper = entry.get("drop_wrapper")
        if wrapper:
            print(f"    drop wrapper: {'OK' if wrapper['ok'] else 'MISMATCH'} "
                  f"({wrapper.get('reason', '')})")
        print()

    if report["base_drop_ok"] and report["inventory_drop_ok"]:
        print("Base and crafting-inventory slot 23 match the verified by-value drop ABI.")
        print("UNKNOWN symbol entries are expected on a stripped library and are not failures.")
        return 0

    print("MISMATCH - the base or crafting-inventory drop wrapper is not the supported shape.")
    return 1


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("library", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args(argv[1:])

    if not args.library.is_file():
        print(f"not a file: {args.library}", file=sys.stderr)
        return 2
    try:
        elf = vhd.Elf(args.library)
        report = classify(elf)
    except Exception as error:  # noqa: BLE001 - report, do not traceback
        print(f"cannot read the library: {error}", file=sys.stderr)
        return 2

    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"report written to {args.json}\n")
    return summarise(report)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
