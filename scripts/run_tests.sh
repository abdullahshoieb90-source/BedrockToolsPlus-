#!/usr/bin/env bash
# Builds and runs the host-side unit tests.
#
# These cover the parts of the mod that are plain C++ and do not need Minecraft
# or the Android toolchain, so they can run in CI and locally with any C++20
# compiler.
#
# A few tests additionally include the preloader and nlohmann_json headers
# that xmake normally provides. Their include dirs are auto-detected from the
# xmake package cache and can be overridden with PRE_LOADER_INCLUDE /
# JSON_INCLUDE. When they are missing the affected tests are reported as
# skipped (not failed); each test's header comment documents how to build it
# manually. Tests that touch Android-only JNI code compile against the host
# fake in tests/fakejni instead of the NDK's <jni.h>.
#
#     ./scripts/run_tests.sh

set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
outdir="${root}/build/tests"
cxx="${CXX:-g++}"
flags=(-std=c++20 -Wall -Wextra -O1 -I "${root}/src" -I "${root}/include")

preloader_inc="${PRE_LOADER_INCLUDE:-$(echo "${HOME}"/.xmake/packages/p/preloader/main/*/include 2>/dev/null | head -n1)}"
json_inc="${JSON_INCLUDE:-$(echo "${HOME}"/.xmake/packages/n/nlohmann_json/v3.11.3/*/include 2>/dev/null | head -n1)}"
entt_inc="${ENTT_INCLUDE:-$(echo "${HOME}"/.xmake/packages/e/entt/*/include 2>/dev/null | head -n1)}"

mkdir -p "${outdir}"

status=0
for source in "${root}"/tests/*_test.cpp; do
    name="$(basename "${source}" .cpp)"
    printf '\n=== %s ===\n' "${name}"

    # Per-test requirements (see the header comment of each test).
    extra=()
    extra_srcs=()
    skip=""
    case "${name}" in
        jumpcircle_test|damagecircle_test|hitrange_test)
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            ;;
        tradecycling_policy_test)
            extra+=(-pthread)
            ;;
        autofishing_module_test)
            extra+=(-I "${root}/tests/fakejson" -pthread)
            extra_srcs+=("${root}/src/modules/misc/autofishing.cpp")
            ;;
        paperdoll_test|trajectory_test|itemhighlighter_test|chest_diagnostics_test)
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/events/Events.cpp")
            ;;
        betterf3_test)
            # BetterF3 uses ClientInstance/BlockSource accessors whose
            # layout-derived fallback calls the shared game-build ABI gate.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/events/Events.cpp"
                         "${root}/src/core/GameBuild.cpp")
            ;;
        overlaytoggle_test|autobow_test|aimassist_test)
            # Also links the launcher overlay bridge the on-screen keycap
            # refreshes through; it compiles to a no-op off Android.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/events/Events.cpp"
                         "${root}/src/launcher/ExternalButtonRefresh.cpp")
            ;;
        autoarmor_test)
            # Also links the shared armor ledger (Clean Up Armor asks it which
            # pieces arrived during this container visit) and the launcher
            # overlay bridge the on-screen keycap refreshes through, which
            # compiles to a no-op off Android.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/events/Events.cpp"
                         "${root}/src/core/ArmorLedger.cpp"
                         "${root}/src/launcher/ExternalButtonRefresh.cpp")
            ;;
        cheststealer_test)
            # Also links the game-build gate, which decides whether the
            # offset-derived container layout may be used at all.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/events/Events.cpp"
                         "${root}/src/core/GameBuild.cpp"
                         "${root}/src/core/ArmorLedger.cpp"
                         "${root}/src/launcher/ExternalButtonRefresh.cpp")
            ;;
        blockoutline_test)
            # Includes the production renderer with host substitutes for the
            # preloader hook API and the small JSON surface used by configs.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            ;;
        immersiveportals_test)
            # The module's dimensionId fallback is gated by the shared build
            # check; the test stubs the game version and exercises the verified
            # 1.26.60 vtable fixture.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson")
            extra_srcs+=("${root}/src/core/GameBuild.cpp")
            ;;
        commandhotkey_test)
            if [ -n "${preloader_inc}" ] && [ -d "${preloader_inc}" ] &&
               [ -n "${json_inc}" ] && [ -d "${json_inc}" ]; then
                extra+=(-I "${preloader_inc}" -I "${json_inc}" -I "${root}/tests/fakejni")
            else
                skip="preloader/nlohmann_json headers (set PRE_LOADER_INCLUDE and JSON_INCLUDE)"
            fi
            ;;
        commentkey_test)
            if [ -n "${preloader_inc}" ] && [ -d "${preloader_inc}" ] &&
               [ -n "${json_inc}" ] && [ -d "${json_inc}" ]; then
                extra+=(-I "${preloader_inc}" -I "${json_inc}")
            else
                skip="preloader/nlohmann_json headers (set PRE_LOADER_INCLUDE and JSON_INCLUDE)"
            fi
            ;;
        crosshair_test)
            # This test owns its pl::modmenu / pl::memory stubs, so it only
            # needs the API type declarations plus the host JSON/JNI fakes; a
            # full preloader header would redeclare those stubs.
            extra+=(-I "${root}/tests/crosshair_fakepl" -I "${root}/tests/fakejson"
                    -I "${root}/tests/fakejni")
            ;;
        effectdisplay_test|inventoryhud_test|armorhud_test)
            # Also needs entt from the xmake packages; fmt and <android/log.h>
            # are covered by the host fakes in tests/fakejni.
            if [ -n "${preloader_inc}" ] && [ -d "${preloader_inc}" ] &&
               [ -n "${json_inc}" ] && [ -d "${json_inc}" ] &&
               [ -n "${entt_inc}" ] && [ -d "${entt_inc}" ]; then
                extra+=(-I "${preloader_inc}" -I "${json_inc}" -I "${entt_inc}"
                        -I "${root}/tests/fakejni")
            else
                skip="preloader/nlohmann_json/entt headers (set PRE_LOADER_INCLUDE, JSON_INCLUDE and ENTT_INCLUDE)"
            fi
            ;;
        externalbuttonrefresh_test|keyinjection_test)
            extra+=(-I "${root}/tests/fakejni")
            ;;
        armorledger_test)
            # Links the shared ledger itself; one of its cases drives both
            # modules' threads at once, so it needs pthread.
            extra+=(-pthread)
            extra_srcs+=("${root}/src/core/ArmorLedger.cpp")
            ;;
        gamebuild_test)
            # Pure header logic: the version gate and the safe-memory guards.
            ;;
        hitbox_patch_test)
            # Includes the production module; the preloader and
            # nlohmann_json headers come from the host fakes. Drives the
            # render hook frame by frame, so it needs threads for the sleeps.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson" -pthread)
            ;;
        sodium_module_test)
            # Includes the production Sodium module and drives its detours
            # against fake game memory; the preloader hook API and
            # nlohmann_json come from the host fakes.
            extra+=(-I "${root}/tests/fakepl" -I "${root}/tests/fakejson" -pthread)
            ;;
        wings_render_state_test)
            # Includes the real wings renderer to exercise its shared color
            # state with the same host hook/JSON fakes as Block Outline.
            extra+=(-I "${root}/third_party" -I "${root}/tests/fakepl"
                    -I "${root}/tests/fakejson" -pthread)
            ;;
        wings_patch_test)
            # Builds the real module as a second translation unit; the
            # preloader/nlohmann_json headers it includes come from the
            # xmake packages when available and from the host fakes
            # (tests/fakepl, tests/fakejson) otherwise.
            extra+=(-I "${root}/third_party" -I "${root}/tests/fakepl")
            if [ -n "${json_inc}" ] && [ -d "${json_inc}" ]; then
                extra+=(-I "${json_inc}")
            else
                extra+=(-I "${root}/tests/fakejson")
            fi
            if [ -n "${preloader_inc}" ] && [ -d "${preloader_inc}" ]; then
                extra+=(-I "${preloader_inc}")
            else
                extra+=(-I "${root}/tests/fakepl")
            fi
            extra_srcs+=("${root}/src/modules/visual/wings.cpp")
            ;;
    esac

    if [ -n "${skip}" ]; then
        echo "  SKIP: needs ${skip}"
        continue
    fi

    if ! "${cxx}" "${flags[@]}" ${extra[@]+"${extra[@]}"} "${source}" "${extra_srcs[@]}" -o "${outdir}/${name}"; then
        echo "  FAIL to compile (see above)"
        status=1
        continue
    fi
    if ! "${outdir}/${name}"; then
        status=1
    fi
done

# Build the AArch64 fixture when a cross compiler is available. The verifier's
# synthetic selftest still runs on hosts without one, but CI should exercise the
# complete ELF/vtable walk whenever possible.
fixture="${root}/tests/fixtures/fake_manager.so"
if [ ! -f "${fixture}" ]; then
    if command -v clang++ >/dev/null 2>&1; then
        clang++ --target=aarch64-linux-gnu -shared -fPIC -O2 \
            "${root}/tests/fixtures/fake_manager_controller.cpp" -o "${fixture}" || status=1
    elif command -v zig >/dev/null 2>&1; then
        zig c++ -target aarch64-linux-gnu -shared -fPIC -O2 \
            "${root}/tests/fixtures/fake_manager_controller.cpp" -o "${fixture}" || status=1
    elif command -v aarch64-linux-gnu-g++ >/dev/null 2>&1; then
        aarch64-linux-gnu-g++ -shared -fPIC -O2 \
            "${root}/tests/fixtures/fake_manager_controller.cpp" -o "${fixture}" || status=1
    else
        echo "  SKIP: no AArch64 C++ compiler for the verifier fixture"
    fi
fi

# The native-ABI verifier checks itself against synthetic words and, when the
# fixture above exists, the complete cross-compiled ELF.
printf '\n=== verify_handle_drop.py --selftest ===\n'
if command -v python3 >/dev/null 2>&1; then
    if ! python3 "${root}/scripts/verify_handle_drop.py" --selftest; then
        status=1
    fi
else
    echo "  SKIP: python3 not available"
fi

# Every instruction boundary in the fixture's .text is used as the start of an
# analysis window. This exists because the reader once crashed on the game
# library on a path no hand-written case reached.
printf '\n=== tests/verify_reader_robustness.py ===\n'
if command -v python3 >/dev/null 2>&1; then
    if ! python3 "${root}/tests/verify_reader_robustness.py"; then
        status=1
    fi
else
    echo "  SKIP: python3 not available"
fi

printf '\n'
if [ "${status}" -eq 0 ]; then
    echo "all test binaries passed"
else
    echo "some tests failed"
fi
exit "${status}"
