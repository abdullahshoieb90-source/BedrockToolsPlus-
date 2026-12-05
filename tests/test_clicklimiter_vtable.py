"""End-to-end tests for scripts/find_clicklimiter_vtable.py.

The real libminecraftpe.so is 342 MB and cannot live in the repository, so these
tests build a synthetic ELF64 that exercises exactly the code path the script
depends on: a .text carrying the repo's OWN shipped byte patterns (read out of
Signatures.cpp, so the fixture cannot drift from them), a .rodata carrying the
mangled typeinfo names, and a .data.rel.ro carrying typeinfo objects plus
primary vtables laid out the way the Itanium ABI specifies.

That makes the assertions meaningful rather than cosmetic:

  * the script derives continueDestroyBlock as the slot between the labelled
    startDestroyBlock and stopDestroyBlock, and reports it as verified
  * it refuses - exit 1, nothing to paste - when the vtable disagrees with the
    slot numbers the C++ hardcodes, which is the whole reason it calibrates
  * it tells an inherited destroy repeat from an overridden one, which is what
    decides whether Click Limiter arms one hook or two
  * it survives a library whose .data.rel.ro slots are zero and whose addends
    live in .rela.dyn instead of in place

Run with: python3 -m unittest discover -s tests -p 'test_*.py'
"""
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "find_clicklimiter_vtable.py"
SOURCE = ROOT / "src" / "core" / "memory" / "Signatures.cpp"

_spec = importlib.util.spec_from_file_location("clicklimiter_vtable", SCRIPT)
vtable_script = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(vtable_script)

from verify_signatures import parse_signatures  # noqa: E402  (script dir is on sys.path)

TEXT_ADDR = 0x00401000
RODATA_ADDR = 0x00900000
RELRO_ADDR = 0x00A00000

TEXT_OFFSET = 0x1000
RODATA_OFFSET = 0x20000
RELRO_OFFSET = 0x21000
SHSTRTAB_OFFSET = 0x22000
SHOFF = 0x23000

# ARM64 encodings, little-endian in the image.
RET = struct.pack("<I", 0xD65F03C0)
NOP = struct.pack("<I", 0xD503201F)
STRB_X1 = struct.pack("<I", 0x39000020)  # strb w0, [x1] - never mentions x2
STRB_X2 = struct.pack("<I", 0x39000040)  # strb w0, [x2] - the bool* out-parameter

# GameMode's virtuals, in declaration order. Slots 12 and 16 are the numbers the
# C++ already commits to (VTable::GameModeUseItem and attackKindFor()), so they
# are not free choices here - the fixture has to satisfy them.
GAMEMODE_SLOTS = [
    "dtorComplete", "dtorDeleting",
    "GameModeStartDestroyBlock", "destroyBlock", "continueDestroyBlock",
    "GameModeStopDestroyBlock", "GameModeStartBuildBlock", "continueBuildBlock",
    "stopBuildBlock", "tick", "getPickRange", "getPickRangeAux",
    "GameModeUseItem", "GameModeUseItemAsAttack", "GameModeUseItemOn",
    "GameModeInteract", "GameModeAttack", "releaseUsingItem",
]

SURVIVAL_SLOTS = [
    "svDtorComplete", "svDtorDeleting",
    "SurvivalModeStartDestroyBlock", "svDestroyBlock", "svContinueDestroyBlock",
    "svStopDestroyBlock", "SurvivalModeStartBuildBlock", "svContinueBuildBlock",
    "svStopBuildBlock", "svTick", "svGetPickRange", "svGetPickRangeAux",
    "SurvivalModeUseItem", "SurvivalModeUseItemAsAttack", "SurvivalModeUseItemOn",
    "SurvivalModeInteract", "SurvivalModeAttack", "svReleaseUsingItem",
]


def materialise(tokens):
    """Turn a signature's tokens into bytes; wildcards become zero."""
    return bytes(0 if token == "?" else int(token, 16) for token in tokens)


class Fixture:
    """Builds a minimal but structurally correct ELF64 image."""

    def __init__(self):
        self.text = bytearray()
        self.addresses = {}
        signatures = {s.id: s for s in parse_signatures(SOURCE)}
        # Every anchor the script resolves, at its own address, carrying the
        # repo's real pattern bytes.
        for anchor_id in vtable_script.ALL_ANCHOR_IDS:
            signature = signatures.get(anchor_id)
            assert signature is not None and signature.is_pattern, anchor_id
            self.add(anchor_id, materialise(signature.tokens))
        # The destroy pair gets real instructions so the capstone out-parameter
        # check has something true to find when capstone is installed.
        self.add("destroyBlock", STRB_X1 + NOP + RET)
        self.add("continueDestroyBlock", STRB_X2 + NOP + RET)
        for label in set(GAMEMODE_SLOTS + SURVIVAL_SLOTS) - set(self.addresses):
            self.add(label, NOP + RET)

    def add(self, label, body):
        while len(self.text) % 4:
            self.text.append(0)
        # Spacing keeps one materialised pattern from accidentally containing
        # another one's literal run.
        self.text.extend(b"\x00" * 32)
        offset = len(self.text)
        self.text.extend(body)
        self.text.extend(b"\x00" * 32)
        self.addresses[label] = TEXT_ADDR + offset
        return self.addresses[label]

    def build(self, survival_inherits=True, use_item_slot=12, attack_slot=16,
              relative_addends=False):
        """Assemble the image.

        `survival_inherits` points SurvivalMode's continueDestroyBlock at
        GameMode's address (one hook covers both) or at its own (two needed).
        `use_item_slot` / `attack_slot` let a test break the anchors on purpose.
        """
        if survival_inherits:
            self.addresses["svContinueDestroyBlock"] = self.addresses["continueDestroyBlock"]

        rodata = bytearray(b"\x00")
        name_offsets = {}
        for name in ("8GameMode", "12SurvivalMode"):
            name_offsets[name] = len(rodata)
            rodata.extend(name.encode("ascii") + b"\x00")
        rodata.extend(b"unrelated string\x00")
        name_vas = {name: RODATA_ADDR + off for name, off in name_offsets.items()}

        # Slot order is (typeinfo, vtable) per type, each vtable terminated by a
        # zero so read_vtable stops where the real one would.
        game_order = list(GAMEMODE_SLOTS)
        # Swap rather than overwrite: an overwrite would leave the same anchor at
        # two slots, and the anchor check would then still find it at 12/16.
        game_order[12], game_order[use_item_slot] = game_order[use_item_slot], game_order[12]
        game_order[16], game_order[attack_slot] = game_order[attack_slot], game_order[16]
        survival_order = list(SURVIVAL_SLOTS)
        survival_order[16], survival_order[attack_slot] = (
            survival_order[attack_slot], survival_order[16])
        slots_by_type = {"8GameMode": game_order, "12SurvivalMode": survival_order}

        relro = bytearray()
        layout = {}
        for type_name in ("8GameMode", "12SurvivalMode"):
            layout[type_name] = {"typeinfo": RELRO_ADDR + len(relro)}
            relro.extend(struct.pack("<Q", TEXT_ADDR))       # __class_type_info vtable
            relro.extend(struct.pack("<Q", name_vas[type_name]))
            layout[type_name]["address_point"] = RELRO_ADDR + len(relro) + 8
            relro.extend(struct.pack("<Q", 0))               # offset-to-top (primary)
            relro.extend(struct.pack("<Q", layout[type_name]["typeinfo"]))
            for label in slots_by_type[type_name]:
                relro.extend(struct.pack("<Q", self.addresses[label]))
            relro.extend(struct.pack("<Q", 0))               # terminator, not code

        if relative_addends:
            # Emulate a build that leaves the image slots zero and describes them
            # with R_AARCH64_RELATIVE records instead.
            fixups = [(RELRO_ADDR + i, struct.unpack_from("<Q", relro, i)[0])
                      for i in range(0, len(relro), 8)]
            rela = bytearray()
            for va, addend in fixups:
                if addend == 0:
                    continue
                rela.extend(struct.pack("<QQq", va, vtable_script.R_AARCH64_RELATIVE, addend))
            for i in range(0, len(relro), 8):
                struct.pack_into("<Q", relro, i, 0)
        else:
            rela = bytearray()

        shstrtab = bytearray(b"\x00")
        names = {}
        for name in (".text", ".rodata", ".data.rel.ro", ".rela.dyn", ".shstrtab"):
            names[name] = len(shstrtab)
            shstrtab.extend(name.encode("ascii") + b"\x00")

        sections = [
            # name, type, flags, addr, offset, size
            ("", 0, 0, 0, 0, 0),
            (".text", 1, 0x6, TEXT_ADDR, TEXT_OFFSET, len(self.text)),
            (".rodata", 1, 0x2, RODATA_ADDR, RODATA_OFFSET, len(rodata)),
            (".data.rel.ro", 1, 0x3, RELRO_ADDR, RELRO_OFFSET, len(relro)),
            (".rela.dyn", 4, 0x3, 0, RELRO_OFFSET + len(relro), len(rela)),
            (".shstrtab", 3, 0, 0, SHSTRTAB_OFFSET, len(shstrtab)),
        ]

        image = bytearray(SHOFF + len(sections) * 64)
        image[:6] = b"\x7fELF\x02\x01"          # ELF64, little-endian
        struct.pack_into("<H", image, 16, 3)     # ET_DYN
        struct.pack_into("<H", image, 18, 183)   # EM_AARCH64
        struct.pack_into("<Q", image, 0x28, SHOFF)
        struct.pack_into("<HHH", image, 0x3A, 64, len(sections), len(sections) - 1)

        image[TEXT_OFFSET:TEXT_OFFSET + len(self.text)] = self.text
        image[RODATA_OFFSET:RODATA_OFFSET + len(rodata)] = rodata
        image[RELRO_OFFSET:RELRO_OFFSET + len(relro)] = relro
        if rela:
            start = RELRO_OFFSET + len(relro)
            image[start:start + len(rela)] = rela
        image[SHSTRTAB_OFFSET:SHSTRTAB_OFFSET + len(shstrtab)] = shstrtab

        for index, (name, type_, flags, addr, offset, size) in enumerate(sections):
            base = SHOFF + index * 64
            name_offset = names[name] if name else 0
            # Elf64_Shdr: name(0) type(4) flags(8) addr(16) offset(24) size(32)
            #             link(40) info(44) addralign(48) entsize(56)
            struct.pack_into("<IIQQQQ", image, base,
                             name_offset, type_, flags, addr, offset, size)
            struct.pack_into("<II", image, base + 40, 0, 0)
            struct.pack_into("<Q", image, base + 48, 8)
            struct.pack_into("<Q", image, base + 56, 24 if type_ == 4 else 0)
        return bytes(image)


def run_script(image, *extra):
    with tempfile.TemporaryDirectory() as directory:
        library = Path(directory) / "libminecraftpe.so"
        library.write_bytes(image)
        report = Path(directory) / "report.json"
        completed = subprocess.run(
            [sys.executable, str(SCRIPT), str(library), "--json", str(report), *extra],
            capture_output=True, text=True, check=False,
        )
        payload = json.loads(report.read_text()) if report.is_file() else None
        return completed, payload


class FindClickLimiterVtableTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fixture = Fixture()
        # Every anchor must resolve exactly once in the fixture, or the labels
        # below would be meaningless.
        cls.image = cls.fixture.build()
        library = vtable_script.Library(cls.image)
        cls.anchors = vtable_script.resolve_anchors(library, SOURCE)

    def test_every_anchor_is_found_at_its_own_address(self):
        # The fixture materialises each shipped pattern verbatim, one after
        # another, so two patterns sharing a byte subsequence can overlap here in
        # a way they never do in the real library (where each function sits in its
        # own code). What must hold is that every anchor's own address is found,
        # and that the pair the derivation brackets on is unambiguous - a pattern
        # matching twice labels no slot at all.
        for anchor_id in vtable_script.ALL_ANCHOR_IDS:
            with self.subTest(anchor=anchor_id):
                self.assertIn(self.fixture.addresses[anchor_id],
                              self.anchors.get(anchor_id, []))
        for anchor_id in ("GameModeStartDestroyBlock", "GameModeStopDestroyBlock"):
            with self.subTest(anchor=anchor_id):
                self.assertEqual(len(self.anchors[anchor_id]), 1)

    def test_an_ambiguous_anchor_labels_no_slot(self):
        # SurvivalModeUseItemOn's literal run also occurs inside the materialised
        # SurvivalModeUseItemAsAttack pattern, so it resolves twice here. The
        # script must report that and refuse to label a slot from it, rather than
        # quietly pick one of the two addresses.
        _, payload = run_script(self.image)
        self.assertGreater(len(payload["anchors"]["SurvivalModeUseItemOn"]), 1)
        labels = payload["types"]["12SurvivalMode"]["labels"]
        self.assertNotIn(str(SURVIVAL_SLOTS.index("SurvivalModeUseItemOn")), labels)
        # Unambiguous anchors on the same vtable are still labelled.
        self.assertEqual(labels[str(SURVIVAL_SLOTS.index("SurvivalModeAttack"))],
                         "SurvivalModeAttack")

    def test_derives_the_slot_between_the_two_known_destroy_functions(self):
        completed, payload = run_script(self.image)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        self.assertTrue(payload["verified"])
        self.assertEqual(payload["paste"]["GameModeContinueDestroyBlock"],
                         GAMEMODE_SLOTS.index("continueDestroyBlock"))
        self.assertIn("continueDestroyBlock is 8GameMode vtable slot 4", completed.stdout)
        self.assertIn("anchors verified", completed.stdout)

    def test_derivation_is_corroborated_by_the_out_parameter_when_capstone_exists(self):
        completed, payload = run_script(self.image)
        confidence = payload["derivation"]["confidence"]
        try:
            import capstone  # noqa: F401
            available = True
        except ImportError:
            available = False
        if available:
            self.assertEqual(confidence, "high")
            self.assertIn("disassembly agrees", completed.stdout)
        else:
            self.assertEqual(confidence, "medium")
            self.assertIn("capstone is not installed", completed.stdout)

    def test_no_disasm_still_derives_the_slot(self):
        completed, payload = run_script(self.image, "--no-disasm")
        self.assertEqual(completed.returncode, 0, completed.stdout)
        self.assertEqual(payload["derivation"]["derived_slot"], 4)
        self.assertEqual(payload["derivation"]["confidence"], "medium")

    def test_an_inherited_repeat_needs_no_second_hook(self):
        completed, payload = run_script(self.fixture.build(survival_inherits=True))
        self.assertEqual(completed.returncode, 0, completed.stdout)
        self.assertEqual(payload["inheritance"]["12SurvivalMode"]["status"], "inherited")
        self.assertIsNone(payload["paste"]["SurvivalModeContinueDestroyBlock"])
        self.assertIn("leave its entry inert", completed.stdout)

    def test_an_overridden_repeat_gets_its_own_definition(self):
        fixture = Fixture()
        completed, payload = run_script(fixture.build(survival_inherits=False))
        self.assertEqual(completed.returncode, 0, completed.stdout)
        self.assertEqual(payload["inheritance"]["12SurvivalMode"]["status"], "override")
        self.assertEqual(payload["paste"]["SurvivalModeContinueDestroyBlock"], 4)
        self.assertIn("SurvivalModeContinueDestroyBlock", completed.stdout)

    def test_a_moved_use_item_slot_is_refused(self):
        # VTable::GameModeUseItem == 12 is a claim the C++ makes; a build that
        # puts useItem elsewhere must not yield a slot to paste.
        completed, payload = run_script(self.fixture.build(use_item_slot=11))
        self.assertEqual(completed.returncode, 1)
        self.assertFalse(payload["verified"])
        self.assertIsNone(payload["paste"])
        self.assertIn("NOT VERIFIED", completed.stdout)
        self.assertTrue(any("slot 12" in problem for problem in payload["problems"]))

    def test_a_moved_attack_slot_is_refused(self):
        completed, payload = run_script(self.fixture.build(attack_slot=17))
        self.assertEqual(completed.returncode, 1)
        self.assertFalse(payload["verified"])
        self.assertTrue(any("slot 16" in problem for problem in payload["problems"]))

    def test_rela_addends_are_read_when_the_image_slots_are_zero(self):
        completed, payload = run_script(self.fixture.build(relative_addends=True))
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        self.assertTrue(payload["verified"])
        self.assertEqual(payload["paste"]["GameModeContinueDestroyBlock"], 4)
        self.assertIn("rela.dyn addends", completed.stdout)

    def test_a_library_without_the_type_names_is_reported_not_crashed(self):
        image = bytearray(self.image)
        # Scramble the mangled names so discovery finds nothing.
        library = vtable_script.Library(self.image)
        rodata = library.section(".rodata")
        blob = library.data[rodata.offset:rodata.offset + rodata.size]
        for name in (b"8GameMode", b"12SurvivalMode"):
            position = blob.find(name)
            self.assertGreaterEqual(position, 0)
            image[rodata.offset + position:rodata.offset + position + len(name)] = b"X" * len(name)
        completed, _ = run_script(bytes(image))
        self.assertEqual(completed.returncode, 1)
        self.assertIn("no GameMode/SurvivalMode typeinfo name found",
                      completed.stdout + completed.stderr)

    def test_missing_library_is_a_usage_error(self):
        completed = subprocess.run(
            [sys.executable, str(SCRIPT), "/nonexistent/libminecraftpe.so"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(completed.returncode, 2)

    def test_the_script_never_writes_to_the_library(self):
        with tempfile.TemporaryDirectory() as directory:
            library = Path(directory) / "libminecraftpe.so"
            library.write_bytes(self.image)
            before = library.read_bytes()
            subprocess.run([sys.executable, str(SCRIPT), str(library)],
                           capture_output=True, text=True, check=False)
            self.assertEqual(library.read_bytes(), before)

    def test_the_vtable_reader_matches_the_runtime_resolver(self):
        # The Python replica and pl::memory::resolveVtableFunction must agree,
        # otherwise the reported slot is not the slot the mod will use.
        library = vtable_script.Library(self.image)
        table = library.section(".data.rel.ro")
        for type_name, expected_label in (("8GameMode", "continueDestroyBlock"),
                                          ("12SurvivalMode", "svContinueDestroyBlock")):
            with self.subTest(type=type_name):
                # Default needles on purpose: a single "GameMode" needle would not
                # find 12SurvivalMode, which is why the script discovers both.
                names = vtable_script.find_type_names(library)
                typeinfo = vtable_script.find_typeinfo(library, table, names[type_name])
                address_point = vtable_script.find_primary_vtable(library, table, typeinfo)
                slots = vtable_script.read_vtable(library, address_point)
                self.assertEqual(len(slots), 18)
                self.assertEqual(slots[4], self.fixture.addresses[expected_label])
                self.assertTrue(all(library.is_code(value) for value in slots))


if __name__ == "__main__":
    unittest.main()
