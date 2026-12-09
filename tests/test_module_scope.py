"""Guard the Plus module scope against accidentally reintroducing upstream modules.

Run with: python3 -m unittest discover -s tests -p 'test_*.py'
"""
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ModuleScopeTest(unittest.TestCase):
    def test_registry_scopes(self):
        import subprocess

        source = (ROOT / "src/modules/ModuleRegistry.cpp").read_text()
        # Preprocess the actual conditional registry without project headers:
        # only the active registry.emplace calls matter for this test.
        source = re.sub(r'^\s*#include[^\n]*$', '', source, flags=re.M)

        def registered(*defines):
            result = subprocess.run(
                ["c++", "-E", "-P", "-x", "c++", *[f"-D{d}" for d in defines], "-"],
                input=source, text=True, capture_output=True, check=True,
            )
            return re.findall(r"registry\.emplace<(\w+)>\(\)", result.stdout)

        plus = [
            "HitSoundModule", "EffectDisplayModule", "HitboxModule", "AimAssistModule",
            "BlockOutlineModule", "CommentKey", "CommandHotkeyModule",
            "CrosshairModule", "WingsModule", "InventoryHudModule",
            "ArmorModule", "PaperDollModule", "JumpCircleModule",
            "DamageCircleModule", "HitRangeModule", "PhysicsCapeModule",
            "SodiumModule",
        ]
        self.assertEqual(registered(), plus)
        diagnostics = registered("BEDROCKTOOLS_CHEST_DIAGNOSTICS")
        self.assertEqual([x for x in diagnostics if x != "ChestDiagnosticsModule"], plus)
        self.assertEqual(diagnostics.count("ChestDiagnosticsModule"), 1)
        for macro, module in {
            "BEDROCKTOOLS_TRAJECTORY_ONLY": "ProjectileTrajectoryModule",
            "BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY": "ItemHighlighterModule",
            "BEDROCKTOOLS_BETTERF3_ONLY": "BetterF3Module",
            "BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY": "ImmersivePortalsModule",
            "BEDROCKTOOLS_AUTOARMOR_ONLY": "AutoArmorModule",
            "BEDROCKTOOLS_CHESTSTEALER_ONLY": "ChestStealerModule",
            "BEDROCKTOOLS_AUTOBOW_ONLY": "AutoBowModule",
            "BEDROCKTOOLS_AIMASSIST_ONLY": "AimAssistModule",
            "BEDROCKTOOLS_SODIUM_ONLY": "SodiumModule",
        }.items():
            with self.subTest(target=macro):
                self.assertEqual(registered(macro), [module])

    def test_standalone_sources_are_excluded_from_plus(self):
        xmake = (ROOT / "xmake.lua").read_text()
        plus = xmake.split('target("BedrockToolsPlus")', 1)[1].split('target("TrajectoryPreview")', 1)[0]
        removed = re.search(r'remove_files\((.*?)\)', plus, re.S)
        self.assertIsNotNone(removed)
        removed_files = set(re.findall(r'"(src/modules/[^"]+\.cpp)"', removed.group(1)))
        # These modules exist only in their own standalone libraries.
        excluded = {
            "TrajectoryPreview": "src/modules/visual/trajectory.cpp",
            "ItemHighlighter": "src/modules/visual/itemhighlighter.cpp",
            "BetterF3": "src/modules/hud/betterf3.cpp",
            "ImmersivePortals": "src/modules/visual/immersiveportals.cpp",
            "AutoArmor": "src/modules/misc/autoarmor.cpp",
            "ChestStealer": "src/modules/player/cheststealer.cpp",
            "AutoBow": "src/modules/misc/autobow.cpp",
        }
        self.assertEqual(removed_files, set(excluded.values()))
        # Sodium is both a Plus module and a standalone pack, so it stays in
        # the Plus target and is compiled again by the Sodium target.
        standalone = dict(
            excluded,
            Sodium="src/modules/performance/sodium.cpp",
            AimAssist="src/modules/player/aimassist.cpp",
        )
        self.assertNotIn(standalone["Sodium"], removed_files)
        # Aim Assist is both a Plus module and a standalone pack (like
        # Sodium), so it stays in the Plus target as well.
        self.assertNotIn(standalone["AimAssist"], removed_files)
        self.assertIn('"src/modules/**.cpp"', plus)
        workflow = (ROOT / ".github/workflows/build.yml").read_text()
        for target, path in standalone.items():
            with self.subTest(target=target):
                block = xmake.split(f'target("{target}")', 1)[1].split('\ntarget(', 1)[0]
                self.assertIn(f'"{path}"', block)
                self.assertIn(f'"{target}.levipack"', block)
                self.assertIn(f'name: {target}-levipack', workflow)
                self.assertIn(f'release/{target}.levipack', workflow)
        sodium = xmake.split('target("Sodium")', 1)[1]
        self.assertIn('add_defines("BEDROCKTOOLS_SODIUM_ONLY=1")', sodium)
        self.assertIn('"EGL"', sodium)

    def test_module_sources_remain_in_repository(self):
        # Standalone implementations stay in the repository, not the Plus target.
        actual = {
            str(p.relative_to(ROOT / "src/modules"))
            for p in (ROOT / "src/modules").rglob("*.cpp")
        }
        self.assertEqual(actual, {
            "ModuleRegistry.cpp", "misc/hitsound.cpp", "misc/commentkey.cpp",
            "player/aimassist.cpp",
            "misc/commandhotkey.cpp", "misc/autobow.cpp", "misc/autoarmor.cpp",
            "misc/autofishing.cpp", "misc/chest_diagnostics.cpp",
            "player/cheststealer.cpp", "hud/effectdisplay.cpp",
            "hud/crosshair.cpp", "hud/huditems.cpp",
            "hud/inventoryhud.cpp", "hud/armorhud.cpp", "hud/paperdoll.cpp",
            "hud/betterf3.cpp", "visual/hitbox.cpp",
            "visual/blockoutline.cpp", "visual/wings.cpp", "visual/jumpcircle.cpp",
            "visual/damagecircle.cpp", "visual/hitrange.cpp", "visual/trajectory.cpp",
            "visual/itemhighlighter.cpp", "visual/immersiveportals.cpp",
            "visual/physicscape.cpp", "performance/sodium.cpp",
        })
        registry = (ROOT / "src/modules/ModuleRegistry.cpp").read_text()
        self.assertNotIn("registry.emplace<AutoFishingModule>", registry)
        self.assertFalse((ROOT / "src/launcher/OverlayBridge.cpp").exists())
        runtime = (ROOT / "src/core/Runtime.cpp").read_text()
        self.assertNotIn("OverlayBridge", runtime)

    def test_compatibility_metadata_is_retained(self):
        manifest = json.loads((ROOT / "levimod.json").read_text())
        self.assertEqual(manifest["id"], "bedrocktoolsplus")
        self.assertEqual(manifest["version"], "1.5.10")
        self.assertEqual(manifest["minecraft_versions"], ["1.26.7x.X"])
        # Only builds whose layout was actually read may enable the
        # offset-derived container paths; the manifest listing a build is not
        # the same claim (see include/bedrocktools/sdk/GameBuild.hpp).
        gate = (ROOT / "include/bedrocktools/sdk/GameBuild.hpp").read_text()
        verified = re.search(r"kContainerAbiVerifiedBuilds\[\] = \{(.*?)\};", gate, re.S)
        self.assertIsNotNone(verified)
        self.assertEqual(re.findall(r"\{\s*(\d+),\s*(\d+),\s*(\d+)\s*\}", verified.group(1)),
                         [("1", "26", "60")])
        version = (ROOT / "include/bedrocktools/Version.hpp").read_text()
        self.assertIn('Version = "1.5.10"', version)

    def test_betterf3_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("BetterF3"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        self.assertIn('table.insert(args, "--version")', match.group(0))
        self.assertIn('table.insert(args, "1.0.3")', match.group(0))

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
                    "--version", "1.0.3",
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
            self.assertEqual(pkg_manifest["version"], "1.0.3")
            self.assertEqual(pkg_manifest["entry"], "libBetterF3.so")

    def test_autoarmor_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("AutoArmor"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        self.assertIn('table.insert(args, "--version")', match.group(0))
        self.assertIn('table.insert(args, "1.0.2")', match.group(0))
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
                    "--version", "1.0.2",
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
            self.assertEqual(pkg_manifest["version"], "1.0.2")
            self.assertEqual(pkg_manifest["entry"], "libAutoArmor.so")

    def test_cheststealer_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("ChestStealer"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        block = match.group(0)
        self.assertIn('add_defines("BEDROCKTOOLS_CHESTSTEALER_ONLY=1")', block)
        self.assertIn('table.insert(args, "libChestStealer.so")', block)
        # The build gate decides whether the offset-derived container paths may
        # run at all, so the standalone pack must link it like the Plus target
        # does through its src/core glob.
        self.assertIn('"src/core/GameBuild.cpp"', block)
        self.assertIn('"src/core/ContainerScreenController.cpp"', block)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libChestStealer.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "ChestStealer.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Chest Stealer",
                    "--version", "1.0.0",
                    "--description", "Empties an opened chest into your inventory with the game's own quick-move, with item filters and an armor upgrade rule.",
                    "--entry", "libChestStealer.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
            self.assertEqual(pkg_manifest["name"], "Chest Stealer")
            self.assertEqual(pkg_manifest["version"], "1.0.0")
            self.assertEqual(pkg_manifest["entry"], "libChestStealer.so")

    def test_world_accessor_signature_scope(self):
        """Standalone world modules must resolve the 26.70 accessor signatures."""
        signatures = (ROOT / "src/core/memory/Signatures.cpp").read_text()
        required_by_target = {
            "BEDROCKTOOLS_BETTERF3_ONLY": {
                "ClientInstanceGetRegion", "BlockSourceGetDimensionId",
            },
            "BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY": {
                "VersionString", "BlockSourceGetDimensionId",
            },
        }
        for macro, required in required_by_target.items():
            with self.subTest(target=macro):
                arm = signatures.split(f"#elif defined({macro})", 1)[1]
                arm = arm.split("#elif defined(", 1)[0]
                resolved = set(re.findall(r"case SignatureId::(\w+):", arm))
                self.assertTrue(required <= resolved, required - resolved)

        # Both targets use the guarded vtable fallback when a signature is not
        # found, so they must link the shared build detector as well.
        xmake = (ROOT / "xmake.lua").read_text()
        for target in ("BetterF3", "ImmersivePortals"):
            with self.subTest(target=target):
                block = xmake.split(f'target("{target}")', 1)[1].split("\ntarget(", 1)[0]
                self.assertIn('"src/core/GameBuild.cpp"', block)
                self.assertIn('"src/core/memory/Signatures.cpp"', block)

        hooks = (ROOT / "src/core/GameHooks.cpp").read_text()
        install = hooks.split("bool install() {", 1)[1].split("void uninstall() {", 1)[0]
        immersive_install = install.split(
            "#if defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)", 1
        )[1].split("#elif defined", 1)[0]
        self.assertIn("SignatureId::VersionString", immersive_install)
        version_accessor = hooks.split("std::string gameVersion() {", 1)[1].split("#else", 1)[0]
        self.assertNotIn("BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY", version_accessor)

    def test_cheststealer_target_signature_scope(self):
        """The standalone pack must resolve every signature its own code calls."""
        signatures = (ROOT / "src/core/memory/Signatures.cpp").read_text()
        arm = signatures.split('#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)', 1)[1]
        arm = arm.split('#elif defined(', 1)[0]
        resolved = set(re.findall(r"case SignatureId::(\w+):", arm))
        required = {
            # hooked in core/GameHooks.cpp for this target
            "NormalTick", "ClientInstanceUpdate", "VersionString",
            "ContainerScreenControllerOpen", "ContainerScreenControllerDtor",
            "ChatScreenOpen", "ChatScreenDtor",
            "GameModeUseItemOn", "SurvivalModeUseItemOn",
            # called by the module and the container adapter
            "BlockSourceGetBlock", "ContainerScreenControllerGetItemStack",
            "ContainerScreenControllerHandleAutoPlace",
            "ItemStackBaseGetRawNameId", "ItemStackBaseGetDamageValue",
        }
        self.assertEqual(resolved, required)
        # VersionString in particular: without it the build gate never sees a
        # version and Chest Stealer would sit in reduced mode forever.
        hooks = (ROOT / "src/core/GameHooks.cpp").read_text()
        arm = hooks.split('#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)', 1)[1].split('#elif defined(', 1)[0]
        self.assertIn("SignatureId::VersionString", arm)
        version_accessor = hooks.split("std::string gameVersion() {", 1)[1].split("#else", 1)[0]
        self.assertNotIn("BEDROCKTOOLS_CHESTSTEALER_ONLY", version_accessor)

    def test_autobow_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("AutoBow"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        block = match.group(0)
        self.assertIn('add_defines("BEDROCKTOOLS_AUTOBOW_ONLY=1")', block)
        self.assertIn('table.insert(args, "libAutoBow.so")', block)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libAutoBow.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "AutoBow.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Auto Bow",
                    "--version", "1.0.0",
                    "--description", "Automatically aims the crosshair at a nearby player or mob while drawing a bow or crossbow.",
                    "--entry", "libAutoBow.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
            self.assertEqual(pkg_manifest["name"], "Auto Bow")
            self.assertEqual(pkg_manifest["version"], "1.0.0")
            self.assertEqual(pkg_manifest["entry"], "libAutoBow.so")

    def test_autobow_target_signature_scope(self):
        """The standalone pack must resolve every signature its own code calls."""
        signatures = (ROOT / "src/core/memory/Signatures.cpp").read_text()
        arm = signatures.split('#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)', 1)[1]
        arm = arm.split('#elif defined(', 1)[0]
        resolved = set(re.findall(r"case SignatureId::(\w+):", arm))
        required = {
            # hooked in core/GameHooks.cpp for this target
            "NormalTick", "ClientInstanceUpdate",
            "ContainerScreenControllerOpen", "ContainerScreenControllerDtor",
            "ChatScreenOpen", "ChatScreenDtor",
            # resolved by resolveNativeFunctions() in the module itself
            "LocalPlayerApplyTurnDelta", "ActorFetchNearbyActorsSorted",
            "ActorIsPlayer", "ActorIsInvisible",
            "BlockSourceIsSolidBlockingBlock", "ItemStackBaseGetRawNameId",
        }
        self.assertEqual(resolved, required)
        module = (ROOT / "src/modules/misc/autobow.cpp").read_text()
        called = set(re.findall(r"SignatureId::(\w+)\)", module))
        self.assertTrue(called <= resolved, called - resolved)

    def test_aimassist_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("AimAssist"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        block = match.group(0)
        self.assertIn('add_defines("BEDROCKTOOLS_AIMASSIST_ONLY=1")', block)
        self.assertIn('table.insert(args, "libAimAssist.so")', block)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libAimAssist.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "AimAssist.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--font", str(ROOT / "resources/minecraft.ttf"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Aim Assist",
                    "--version", "1.0.0",
                    "--description", "Gently pulls the crosshair toward a nearby player or mob inside a small cone around where you are already looking.",
                    "--entry", "libAimAssist.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
            self.assertEqual(pkg_manifest["name"], "Aim Assist")
            self.assertEqual(pkg_manifest["version"], "1.0.0")
            self.assertEqual(pkg_manifest["entry"], "libAimAssist.so")

    def test_aimassist_target_signature_scope(self):
        """The standalone pack must resolve every signature its own code calls."""
        signatures = (ROOT / "src/core/memory/Signatures.cpp").read_text()
        arm = signatures.split('#elif defined(BEDROCKTOOLS_AIMASSIST_ONLY)', 1)[1]
        arm = arm.split('#elif defined(', 1)[0]
        resolved = set(re.findall(r"case SignatureId::(\w+):", arm))
        required = {
            # hooked in core/GameHooks.cpp for this target
            "NormalTick", "ClientInstanceUpdate",
            "ContainerScreenControllerOpen", "ContainerScreenControllerDtor",
            "ChatScreenOpen", "ChatScreenDtor",
            "GameModeAttackInternal", "GameModeUseItemAsAttack",
            "SurvivalModeUseItemAsAttack", "SurvivalModeAttack",
            # resolved by resolveNativeFunctions() in the module itself
            "LocalPlayerApplyTurnDelta", "ActorFetchNearbyActorsSorted",
            "ActorIsPlayer", "ActorIsInvisible",
            "BlockSourceIsSolidBlockingBlock",
        }
        self.assertEqual(resolved, required)
        module = (ROOT / "src/modules/player/aimassist.cpp").read_text()
        called = set(re.findall(r"SignatureId::(\w+)\)", module))
        self.assertTrue(called <= resolved, called - resolved)
        hooks = (ROOT / "src/core/GameHooks.cpp").read_text()
        aimassist_hooks = hooks.split("#elif defined(BEDROCKTOOLS_AIMASSIST_ONLY)", 1)[1]
        aimassist_hooks = aimassist_hooks.split("#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)", 1)[0]
        hooked = set(re.findall(r"SignatureId::(\w+),", aimassist_hooks))
        self.assertTrue(hooked <= resolved, hooked - resolved)

    def test_sodium_standalone_package_version(self):
        import subprocess
        import tempfile
        import zipfile

        xmake = (ROOT / "xmake.lua").read_text()
        match = re.search(r'target\("Sodium"\).*?os\.vrunv\(python\.program, args\)', xmake, re.S)
        self.assertIsNotNone(match)
        self.assertIn('table.insert(args, "--version")', match.group(0))
        self.assertIn('table.insert(args, "1.0.1")', match.group(0))
        self.assertIn('table.insert(args, "libSodium.so")', match.group(0))

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fake_lib = tmp_path / "libSodium.so"
            fake_lib.write_bytes(b"ELF")
            out_pack = tmp_path / "Sodium.levipack"
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "scripts/package_levipack.py"),
                    "--library", str(fake_lib),
                    "--icon", str(ROOT / "assets/bedrocktoolsplus.png"),
                    "--version-header", str(ROOT / "include/bedrocktools/Version.hpp"),
                    "--name", "Sodium",
                    "--version", "1.0.1",
                    "--description", "Performance module: skips drawing entities that are outside the view, too far away, or hidden behind solid blocks, and can remove the V-Sync cap.",
                    "--entry", "libSodium.so",
                    "--output", str(out_pack),
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            with zipfile.ZipFile(out_pack, "r") as zf:
                pkg_manifest = json.loads(zf.read("manifest.json"))
                self.assertEqual(set(zf.namelist()), {"manifest.json", "libSodium.so", "icon.png"})
            self.assertEqual(pkg_manifest["name"], "Sodium")
            self.assertEqual(pkg_manifest["version"], "1.0.1")
            self.assertEqual(pkg_manifest["entry"], "libSodium.so")


if __name__ == "__main__":
    unittest.main()
