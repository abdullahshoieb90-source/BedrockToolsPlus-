add_rules("mode.debug", "mode.release")
set_policy("package.requires_lock", true)

package("preloader")
    set_homepage("https://github.com/LiteLDev/preloader-android")
    set_description("Preloader Android")
    add_urls("https://github.com/LiteLDev/preloader-android.git")
    add_versions("main", "main")
    add_deps("cmake")
    on_install("android", function (package)
        import("package.tools.cmake").install(package)
    end)
package_end()

add_requires("preloader")
add_requires("nlohmann_json v3.11.3")
add_requires("glm")
add_requires("entt")
add_requires("fmt")

option("chest_diagnostics")
    set_default(false)
    set_showmenu(true)
    set_description("Enable the experimental read-only chest UI diagnostics overlay")
option_end()

target("BedrockToolsPlus")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_files("src/main.cpp", "src/core/**.cpp", "src/config/*.cpp", "src/launcher/*.cpp", "src/modules/**.cpp")
    -- Standalone-only modules and unshipped features are omitted from the main pack.
    remove_files(
        "src/modules/misc/autoarmor.cpp",
        "src/modules/visual/trajectory.cpp",
        "src/modules/visual/itemhighlighter.cpp",
        "src/modules/visual/immersiveportals.cpp",
        "src/modules/hud/betterf3.cpp",
        "src/modules/player/cheststealer.cpp",
        "src/modules/misc/autobow.cpp",
        "src/modules/player/aimassist.cpp",
        "src/modules/performance/sodium.cpp",
        "src/modules/visual/physicscape.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})
    if has_config("chest_diagnostics") then
        add_defines("BEDROCKTOOLS_CHEST_DIAGNOSTICS=1")
    end

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log", "EGL", "GLESv3", "GLESv2")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package BedrockToolsPlus.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--font")
        table.insert(args, path.join(os.projectdir(), "resources", "minecraft.ttf"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "BedrockToolsPlus.levipack"))
        os.vrunv(python.program, args)
    end)

target("TrajectoryPreview")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_TRAJECTORY_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/visual/trajectory.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package TrajectoryPreview.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Trajectory Preview")
        table.insert(args, "--description")
        table.insert(args, "Standalone 3D projectile trajectory preview for singleplayer worlds (disabled on servers).")
        table.insert(args, "--entry")
        table.insert(args, "libTrajectoryPreview.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "TrajectoryPreview.levipack"))
        os.vrunv(python.program, args)
    end)

target("ItemHighlighter")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/visual/itemhighlighter.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package ItemHighlighter.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Item Highlighter")
        table.insert(args, "--description")
        table.insert(args, "Marks newly picked-up items in your inventory and hotbar with an animated star.")
        table.insert(args, "--entry")
        table.insert(args, "libItemHighlighter.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "ItemHighlighter.levipack"))
        os.vrunv(python.program, args)
    end)

target("BetterF3")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_BETTERF3_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/GameBuild.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/hud/betterf3.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log", "EGL", "GLESv3", "GLESv2")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package BetterF3.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--font")
        table.insert(args, path.join(os.projectdir(), "resources", "minecraft.ttf"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Better F3")
        table.insert(args, "--version")
        table.insert(args, "1.0.3")
        table.insert(args, "--description")
        table.insert(args, "Modular, color-coded BetterF3 debug HUD overlay for Minecraft Bedrock.")
        table.insert(args, "--entry")
        table.insert(args, "libBetterF3.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "BetterF3.levipack"))
        os.vrunv(python.program, args)
    end)

target("ImmersivePortals")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/GameBuild.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/visual/immersiveportals.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package ImmersivePortals.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Immersive Portals")
        table.insert(args, "--description")
        table.insert(args, "Live 3D see-through Nether portals with true perspective parallax and instant crossing (Singleplayer).")
        table.insert(args, "--entry")
        table.insert(args, "libImmersivePortals.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "ImmersivePortals.levipack"))
        os.vrunv(python.program, args)
    end)

target("AutoArmor")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_AUTOARMOR_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/ArmorLedger.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/misc/autoarmor.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package AutoArmor.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Auto Armor")
        table.insert(args, "--version")
        table.insert(args, "1.0.2")
        table.insert(args, "--description")
        table.insert(args, "Automatically equips and upgrades the best armor from your hotbar and inventory (Singleplayer & Multiplayer).")
        table.insert(args, "--entry")
        table.insert(args, "libAutoArmor.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "AutoArmor.levipack"))
        os.vrunv(python.program, args)
    end)

target("ChestStealer")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_CHESTSTEALER_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/GameBuild.cpp",
        "src/core/ArmorLedger.cpp",
        "src/core/ContainerScreenController.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/KeyInjection.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/hud/huditems.cpp",
        "src/modules/player/cheststealer.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package ChestStealer.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Chest Stealer")
        table.insert(args, "--version")
        table.insert(args, "1.0.0")
        table.insert(args, "--description")
        table.insert(args, "Empties an opened chest into your inventory with the game's own quick-move, with item filters and an armor upgrade rule.")
        table.insert(args, "--entry")
        table.insert(args, "libChestStealer.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "ChestStealer.levipack"))
        os.vrunv(python.program, args)
    end)

target("AutoBow")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_AUTOBOW_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/misc/autobow.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package AutoBow.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Auto Bow")
        table.insert(args, "--version")
        table.insert(args, "1.0.0")
        table.insert(args, "--description")
        table.insert(args, "Automatically aims the crosshair at a nearby player or mob while drawing a bow or crossbow.")
        table.insert(args, "--entry")
        table.insert(args, "libAutoBow.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "AutoBow.levipack"))
        os.vrunv(python.program, args)
    end)

target("AimAssist")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_AIMASSIST_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/player/aimassist.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package AimAssist.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--font")
        table.insert(args, path.join(os.projectdir(), "resources", "minecraft.ttf"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Aim Assist")
        table.insert(args, "--version")
        table.insert(args, "1.0.0")
        table.insert(args, "--description")
        table.insert(args, "Gently pulls the crosshair toward a nearby player or mob inside a small cone around where you are already looking.")
        table.insert(args, "--entry")
        table.insert(args, "libAimAssist.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "AimAssist.levipack"))
        os.vrunv(python.program, args)
    end)

target("Sodium")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_defines("BEDROCKTOOLS_SODIUM_ONLY=1")
    add_files(
        "src/main.cpp",
        "src/core/Runtime.cpp",
        "src/core/GameHooks.cpp",
        "src/core/events/Events.cpp",
        "src/core/memory/Signatures.cpp",
        "src/config/ConfigManager.cpp",
        "src/launcher/ExternalButtonRefresh.cpp",
        "src/launcher/ModuleMenu.cpp",
        "src/modules/ModuleRegistry.cpp",
        "src/modules/performance/sodium.cpp"
    )
    add_includedirs("include", {public = true})
    add_includedirs("src", "third_party")
    add_packages("preloader", "nlohmann_json", "glm", "entt", "fmt")
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=2048", {public = true})

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log", "EGL")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package Sodium.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "bedrocktoolsplus.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "bedrocktools", "Version.hpp"))
        table.insert(args, "--name")
        table.insert(args, "Sodium")
        table.insert(args, "--version")
        table.insert(args, "1.0.1")
        table.insert(args, "--description")
        table.insert(args, "Performance module: skips drawing entities that are outside the view, too far away, or hidden behind solid blocks, and can remove the V-Sync cap.")
        table.insert(args, "--entry")
        table.insert(args, "libSodium.so")
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "Sodium.levipack"))
        os.vrunv(python.program, args)
    end)
