// Unit tests for the emote name-to-UUID resolution logic.
// Pure header logic — no game dependencies.
//
// Build:
//   g++ -std=c++20 -I src -I include tests/emote_test.cpp -o build/tests/emote_test
//
// Run:
//   ./build/tests/emote_test

#include "modules/player/emote_list.hpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <string_view>

using namespace bedrocktoolsplus::emotes;

static void test_table_has_entries() {
    assert(kEmoteCount == 103);
    assert(kEmoteTable[0].name == "Abduction");
    assert(kEmoteTable[102].name == "Yoga");
    std::printf("  PASS: test_table_has_entries\n");
}

static void test_resolve_by_name() {
    // Exact match
    auto uuid = resolveEmoteUuid("Breakdance");
    assert(uuid == "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe");

    uuid = resolveEmoteUuid("Wave");
    assert(uuid == "4c8ae710-df2e-47cd-814d-cc7bf21a3d67");

    uuid = resolveEmoteUuid("SimpleClap");
    assert(uuid == "9a469a61-c83b-4ba9-b507-bdbe64430582");

    std::printf("  PASS: test_resolve_by_name\n");
}

static void test_resolve_case_insensitive() {
    // Case-insensitive matching
    auto uuid = resolveEmoteUuid("breakdance");
    assert(uuid == "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe");

    uuid = resolveEmoteUuid("WAVE");
    assert(uuid == "4c8ae710-df2e-47cd-814d-cc7bf21a3d67");

    uuid = resolveEmoteUuid("SiMpLeClAp");
    assert(uuid == "9a469a61-c83b-4ba9-b507-bdbe64430582");

    std::printf("  PASS: test_resolve_case_insensitive\n");
}

static void test_resolve_dashed_uuid_passthrough() {
    // 36-char dashed UUID passes through unchanged
    auto uuid = resolveEmoteUuid("1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe");
    assert(uuid == "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe");

    uuid = resolveEmoteUuid("4c8ae710-df2e-47cd-814d-cc7bf21a3d67");
    assert(uuid == "4c8ae710-df2e-47cd-814d-cc7bf21a3d67");

    std::printf("  PASS: test_resolve_dashed_uuid_passthrough\n");
}

static void test_resolve_hex_uuid_passthrough() {
    // 32-char hex UUID passes through
    auto uuid = resolveEmoteUuid("1dbaa0060ec642c3944a43bfa0c6fdbe");
    assert(uuid == "1dbaa0060ec642c3944a43bfa0c6fdbe");

    std::printf("  PASS: test_resolve_hex_uuid_passthrough\n");
}

static void test_resolve_unknown_returns_empty() {
    // Unknown name
    auto uuid = resolveEmoteUuid("NonExistentEmote");
    assert(uuid.empty());

    // Empty string
    uuid = resolveEmoteUuid("");
    assert(uuid.empty());

    // 36 chars but not a UUID (has non-hex chars)
    uuid = resolveEmoteUuid("xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx");
    assert(uuid.empty());

    std::printf("  PASS: test_resolve_unknown_returns_empty\n");
}

static void test_all_names_resolve() {
    // Every name in the table should resolve back to its own UUID
    for (std::size_t i = 0; i < kEmoteCount; ++i) {
        auto uuid = resolveEmoteUuid(kEmoteTable[i].name);
        assert(uuid == kEmoteTable[i].uuid);
    }
    std::printf("  PASS: test_all_names_resolve (%zu emotes)\n", kEmoteCount);
}

static void test_random_emote_name() {
    // randomEmoteName should always return a valid table entry
    for (std::size_t seed = 0; seed < 200; ++seed) {
        auto name = randomEmoteName(seed);
        assert(!name.empty());
        // It should resolve back to a UUID
        auto uuid = resolveEmoteUuid(name);
        assert(!uuid.empty());
    }
    std::printf("  PASS: test_random_emote_name\n");
}

static void test_csv_contains_all_names() {
    const std::string& csv = allEmoteNamesCsv();
    assert(!csv.empty());
    // Check a few known names are present
    assert(csv.find("Breakdance") != std::string::npos);
    assert(csv.find("Wave") != std::string::npos);
    assert(csv.find("Yoga") != std::string::npos);
    assert(csv.find("Abduction") != std::string::npos);
    // Count commas — should be kEmoteCount - 1
    int commas = 0;
    for (char c : csv) {
        if (c == ',') ++commas;
    }
    assert(commas == static_cast<int>(kEmoteCount) - 1);
    std::printf("  PASS: test_csv_contains_all_names\n");
}

int main() {
    std::printf("=== emote_test ===\n");
    test_table_has_entries();
    test_resolve_by_name();
    test_resolve_case_insensitive();
    test_resolve_dashed_uuid_passthrough();
    test_resolve_hex_uuid_passthrough();
    test_resolve_unknown_returns_empty();
    test_all_names_resolve();
    test_random_emote_name();
    test_csv_contains_all_names();
    std::printf("all emote tests passed\n");
    return 0;
}
