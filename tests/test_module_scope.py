"""Guard the Plus module scope against accidentally reintroducing upstream modules.

Run with: python3 -m unittest discover -s tests -p 'test_*.py'
"""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ModuleScopeTest(unittest.TestCase):
    def test_plus_registry_is_preserved(self):
        registry = (ROOT / "src/modules/ModuleRegistry.cpp").read_text()
        # The diagnostic module is explicitly opt-in; exclude that guarded
        # block when checking the default Plus registry.
        guarded = re.compile(r"#ifdef BEDROCKTOOLS_CHEST_DIAGNOSTICS\s+registry\.emplace<ChestDiagnosticsModule>\(\);\s+#endif")
        registry, count = guarded.subn("", registry)
        self.assertEqual(count, 1)
        registered = re.findall(r"registry\.emplace<(\w+)>\(\)", registry)
        self.assertEqual(registered, [
            "HitSoundModule", "EffectDisplayModule", "HitboxModule",
            "BlockOutlineModule", "CommentKey",
            "CommandHotkeyModule", "CrosshairModule", "WingsModule",
            "InventoryHudModule", "ArmorModule", "PaperDollModule",
            "JumpCircleModule", "DamageCircleModule", "HitRangeModule",
            "ProjectileTrajectoryModule", "AutoBowModule", "ItemHighlighterModule",
            "BetterF3Module", "ImmersivePortalsModule", "AutoArmorModule",
        ])

    def test_only_plus_module_implementations_are_built(self):
        # xmake compiles every src/modules/**/*.cpp, even unregistered ones.
        actual = {
            str(p.relative_to(ROOT / "src/modules"))
            for p in (ROOT / "src/modules").rglob("*.cpp")
        }
        self.assertEqual(actual, {
            "ModuleRegistry.cpp", "misc/hitsound.cpp", "misc/commentkey.cpp",
            "misc/commandhotkey.cpp", "misc/autobow.cpp", "misc/autoarmor.cpp",
            "misc/autofishing.cpp", "misc/chest_diagnostics.cpp",
            "hud/effectdisplay.cpp",
            "hud/crosshair.cpp", "hud/huditems.cpp",
            "hud/inventoryhud.cpp", "hud/armorhud.cpp", "hud/paperdoll.cpp",
            "hud/betterf3.cpp", "visual/hitbox.cpp",
            "visual/blockoutline.cpp", "visual/wings.cpp", "visual/jumpcircle.cpp",
            "visual/damagecircle.cpp", "visual/hitrange.cpp", "visual/trajectory.cpp",
            "visual/itemhighlighter.cpp", "visual/immersiveportals.cpp",
        })
        registry = (ROOT / "src/modules/ModuleRegistry.cpp").read_text()
        self.assertNotIn("registry.emplace<AutoFishingModule>", registry)
        self.assertFalse((ROOT / "src/launcher/OverlayBridge.cpp").exists())
        runtime = (ROOT / "src/core/Runtime.cpp").read_text()
        self.assertNotIn("OverlayBridge", runtime)

    def test_compatibility_metadata_is_retained(self):
        manifest = json.loads((ROOT / "levimod.json").read_text())
        self.assertEqual(manifest["id"], "bedrocktoolsplus")
        self.assertEqual(manifest["version"], "1.5.9")
        self.assertEqual(manifest["minecraft_versions"], ["1.26.60.X"])
        version = (ROOT / "include/bedrocktools/Version.hpp").read_text()
        self.assertIn('Version = "1.5.9"', version)

    def test_betterf3_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("BetterF3"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        self.assertIn('table.insert(args, "--version")', match.group(0))
        self.assertIn('table.insert(args, "1.0.2")', match.group(0))

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libBetterF3.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "BetterF3.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--font", str(ROOT / "resources/minecraft.ttf"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Better F3",
                    "--version", "1.0.2",
                    "--description", "Modular, color-coded BetterF3 debug HUD overlay for Minecraft Bedrock.",
                    "--entry", "libBetterF3.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
            self.assertEqual(pkg_manifest["name"], "Better F3")
            self.assertEqual(pkg_manifest["version"], "1.0.2")
            self.assertEqual(pkg_manifest["entry"], "libBetterF3.so")

    def test_autoarmor_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("AutoArmor"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        self.assertIn('table.insert(args, "--version")', match.group(0))
        self.assertIn('table.insert(args, "1.0.0")', match.group(0))
        self.assertIn('table.insert(args, "libAutoArmor.so")', match.group(0))

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libAutoArmor.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "AutoArmor.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Auto Armor",
                    "--version", "1.0.0",
                    "--description", "Automatically equips and upgrades the best armor from your hotbar and inventory (Singleplayer & Multiplayer).",
                    "--entry", "libAutoArmor.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
            self.assertEqual(pkg_manifest["name"], "Auto Armor")
            self.assertEqual(pkg_manifest["version"], "1.0.0")
            self.assertEqual(pkg_manifest["entry"], "libAutoArmor.so")


if __name__ == "__main__":
    unittest.main()
