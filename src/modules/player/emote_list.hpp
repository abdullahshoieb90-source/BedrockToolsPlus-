#pragma once

#include <string>
#include <string_view>
#include <algorithm>
#include <cctype>

namespace bedrocktoolsplus::emotes {

struct EmoteEntry {
    std::string_view name;
    std::string_view uuid;
};

// Emote name-to-UUID table sourced from Horion (tonytranrp/horion-cpvp)
// which in turn sources from JustTalDevelops/bedrock-emotes.
inline constexpr EmoteEntry kEmoteTable[] = {
    {"Abduction", "18891e6c-bb3d-47f6-bc15-265605d86525"},
    {"ActingLikeADragon", "c2a47805-c792-4882-a56d-17c80b6c57a8"},
    {"AhhChoo", "f9345ebb-4ba3-40e6-ad9b-6bfb10c92890"},
    {"Airplane", "e7bb3d8c-811d-442a-bfc5-775556d05d7a"},
    {"AngerManagement", "a0b1a9f2-0ea4-48d0-8641-ada998beee4d"},
    {"BallerinaTwirl", "79452f7e-ffa0-470f-8283-f5063348471d"},
    {"BigChuckles", "819f2f36-2a16-440c-8e46-94c6b003a2e0"},
    {"Bored", "7a314ecf-f94c-42c0-945f-76903c923808"},
    {"Bow", "ddfa6f0e-88ca-46de-b189-2bd5b18e96a0"},
    {"Breakdance", "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe"},
    {"CallingADragon", "9f5d4732-0513-4a0a-8ea2-b6b8d7587e74"},
    {"Cartwheel", "5cf9d5a3-6fa0-424e-8ae4-d1f877b836da"},
    {"Chatting", "59d9e78c-f0bb-4f14-9e9b-7ab4f58ffbf5"},
    {"CheerRoutine", "3d10a8c7-213c-4fbe-a208-a0f7990d5bbb"},
    {"ChunLiSpinningKick", "af61c759-6252-431d-a7de-94d477cfb54c"},
    {"ClickingHeels", "495d686a-4cb3-4f0b-beb5-bebdcb95eed9"},
    {"CowpokeDancing", "f99ccd35-ebda-4122-b458-ff8c9f9a432f"},
    {"DJing", "beb74219-e90c-46aa-8a4b-a1c175f6cab5"},
    {"DancingLikeRapunzel", "f15ceb56-6651-41c0-8bd5-087951204d81"},
    {"DancingLikeToothless", "a12252fa-4ec8-42e0-a7d0-d44fbc90d753"},
    {"DiamondsToYou", "86b34976-8f41-475b-a386-385080dc6e83"},
    {"Disappointed", "a98ea25e-4e6a-477f-8fc2-9e8a18ab7004"},
    {"DoingAerobics", "2647f538-6fc6-4775-85ae-7f6f2a8065b2"},
    {"DoingHakunaMatata", "71afa8ed-03b6-4808-b537-330daf9dbf50"},
    {"DoingTheConga", "5e1ef7ed-efdf-44a9-8ace-6cca6275d80d"},
    {"Enamored", "c4d87a21-d4c4-498b-8bc1-5dd78c895e9f"},
    {"ExcitedlyDancing", "d9d1192d-1262-470d-bc0c-5ba46bedab72"},
    {"Exhausted", "2391b018-3b8a-4bb0-9596-8edfc502d302"},
    {"Facepalm", "402efb2d-6607-47f2-b8e5-bc422bcd8304"},
    {"Faceplant", "6d9f24c0-6246-4c92-8169-4648d1981cbb"},
    {"FakedDeath", "efc2f0f5-af00-4d9e-a4b1-78f18d63be79"},
    {"FeelingSick", "bb6f1764-2b0b-4a3a-adfd-3334627cdee4"},
    {"Flight", "b310ea06-0485-4ad1-8424-df271ca6ec37"},
    {"Fluttering", "9c939344-f9d6-4a3a-95a5-f64dd3d94e45"},
    {"FlyingLikePeterPan", "949c4f24-6aa6-4f2a-bad5-1b3de7e12749"},
    {"FollowMe", "17428c4c-3813-4ea1-b3a9-d6a32f83afca"},
    {"FootStomp", "13334afa-bd66-4285-b3d9-d974046db479"},
    {"FoundInspiration", "b690c36b-bd02-45df-a60b-00c0dbbf265f"},
    {"GhastDance", "5a5b2c0c-a924-4e13-a99b-4c12e3f02e1e"},
    {"Giddy", "738497ce-539f-4e06-9a03-dc528506a468"},
    {"GivingR2D2AMessage", "e1090020-cbe0-4b64-9c41-a3b9619da029"},
    {"GoingHero", "f14d652f-18ed-42dc-831f-7f6a2eab1246"},
    {"GolfClap", "434489fd-ed42-4814-961a-df14161d67e0"},
    {"GotChills", "af6ad96c-5754-4cf9-a463-49a8190e6b0e"},
    {"Grooving", "d863b9cc-9f8c-498b-a8a3-7ebd542cb08e"},
    {"Hadoken", "6453480a-54ac-435d-899d-4e6f7fe57591"},
    {"HandStand", "5dd129f9-cfc3-4fc1-b464-c66a03061545"},
    {"HardLanding", "c2b9dd03-7258-4813-b6f5-37ef9b4a3326"},
    {"HittingTheOmnitrix", "1e30e8f4-2991-4aac-a58a-a6bf90a080c5"},
    {"Hooray", "c4b5b251-24d3-43eb-9c05-46be246aeefb"},
    {"Hopping", "fb9b884a-b217-46a2-85fd-d3ab0f2f33e6"},
    {"HuggingThemselves", "54e2209a-41ec-4502-8500-dd51e569ab69"},
    {"Hungry", "d24f27c0-6bc8-4193-842c-8e33fdae5e8e"},
    {"IntercomAndAttack", "87c039b7-7bdc-45d1-8684-e940a131ec0a"},
    {"JumpingJacks", "b13966b3-1f7c-4f07-8ab8-9d85170203f5"},
    {"Kneeling", "24444aea-cb6e-451f-90fc-b74e57cc7c5d"},
    {"LaughingOutLoud", "310b41de-1c7a-4098-928d-addcd905bf65"},
    {"MadFalling", "63cb3c45-b3b3-4c02-a4f3-fb4b9853dbe9"},
    {"MeditatingLikeLuke", "85957448-e7bb-4bb4-9182-510b4428e52c"},
    {"MinionCheering", "6174a111-19ac-41d1-a483-0e0b37f9d049"},
    {"MinionPanicking", "79e93b59-38f0-4796-8033-f99d7aa9334e"},
    {"MinionTaunting", "a51f8e7c-a4dd-4ce1-9fc9-2c3cad66cede"},
    {"Offering", "21e0054a-5bf4-468d-bfc4-fc4b49bd44ac"},
    {"OverHere", "71721c51-b7d1-46b1-b7ea-eb4c4126c3db"},
    {"OverThere", "ce5c0300-7f03-455d-aaf1-352e4927b54d"},
    {"Peekaboo", "2ecc0fd1-312b-4664-9bfa-a06429838706"},
    {"PlayingDead", "9d4019d0-db3f-4859-a579-f6c37532d2a6"},
    {"PlayingZombie", "5d644007-3cdf-4246-b4ca-cfd7a4318a1c"},
    {"PosingLikeAHero", "7102c0f7-6113-44f5-b37c-4e94841b0e81"},
    {"Pouting", "34259925-44dd-46f0-98e5-80ccebc086d0"},
    {"ROFL", "6f82688e-e549-408c-946d-f8e99b91808d"},
    {"Rebooting", "a602063f-1ded-4959-b978-b5ae7f353536"},
    {"RyuGuarding", "0c141653-1166-448b-87a2-38d0679bb549"},
    {"SadSigh", "98a68056-e025-4c0f-a959-d6e330ccb5f5"},
    {"SalsaDancing", "6bcf44bd-ff8a-48a5-9254-3983a0b0f702"},
    {"Saluting", "1ea5f771-827d-408d-ae8e-1af00d7aa416"},
    {"Shrug", "4ff73ed2-3c2f-4d74-9055-5fa24e59dc7a"},
    {"ShyGiggling", "f1e18201-729d-472d-9e4f-5cdd7f6bba0c"},
    {"SidDance", "946f04ea-8ff0-416e-a66d-8b0d0751e8bf"},
    {"SimpleClap", "9a469a61-c83b-4ba9-b507-bdbe64430582"},
    {"Sliming", "70831936-d97d-48fe-a7e7-d8894e7c5507"},
    {"SonicFingerWagging", "e8a91ad4-6f7a-479e-9556-e1a7c058351b"},
    {"SonicRunning", "b8e54924-ec3f-409c-8914-bca61fbe9242"},
    {"SonicVictorySpinning", "cd8c3bc6-f455-43d2-836e-62c1a19474c7"},
    {"Surrendering", "daeaaa6f-db91-4461-8617-400c5d1b8646"},
    {"SwingingEnergySword", "d7680c67-8e54-482a-903d-622ddb43485f"},
    {"SwordFlourish", "a57277d5-0693-4c8a-9b5c-45c33fdf7c26"},
    {"TheElytra", "7393aa53-9145-4e66-b23b-ec86def6c6f2"},
    {"TheHammer", "7cec98d8-55cc-44fe-b0ae-2672b0b2bd37"},
    {"TheMasterChief", "88dc7deb-21bb-48c3-8b5a-00757a06aef9"},
    {"ThePickaxe", "d7519b5a-45ec-4d27-997c-89d402c6b57f"},
    {"TheSplits", "51871829-e9ef-40aa-939c-b8952295d50e"},
    {"TheWoodpunch", "42fde774-37d4-4422-b374-89ff13a6535a"},
    {"Thinking", "20bcb500-af82-4c2f-9239-e78191c61375"},
    {"ToInfinityAndBeyond", "79e8cb30-c1b4-4e41-8aa8-96492c6f390c"},
    {"UnderwaterDancing", "05af18ca-920f-4232-83cb-133b2d913dd6"},
    {"UsingJediMindTrick", "4b9b9f17-3722-4d38-a6a9-9ba0e8cf5044"},
    {"Victorious", "77053f59-c79b-4d5c-8dc5-539ed28002e9"},
    {"VictoryCheer", "d0c60245-538e-4ea2-bdd4-33477db5aa89"},
    {"WarmUpDrills", "6b9c7731-7422-4333-950f-cf3d147ffa47"},
    {"Wave", "4c8ae710-df2e-47cd-814d-cc7bf21a3d67"},
    {"WavingLikeC3PO", "c2d6091d-9f91-4a9e-badd-ef8481353cb0"},
    {"Yoga", "3f1bdf46-80b0-4a64-b631-4ac2f2491165"},
};

inline constexpr std::size_t kEmoteCount = sizeof(kEmoteTable) / sizeof(kEmoteTable[0]);

// Case-insensitive comparison helper
inline bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

// Check if a string is a valid hex character
inline bool isHexChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// Resolve an emote identifier to a UUID string.
// Accepts:
//   - exact name (case-insensitive) e.g. "Breakdance"
//   - 36-char dashed UUID e.g. "1dbaa006-0ec6-42c3-9440-a3bfa0c6fdbe"
//   - 32-char hex UUID without dashes
// Returns empty string_view on failure.
inline std::string_view resolveEmoteUuid(std::string_view input) {
    if (input.empty()) return {};

    // Pass-through: 36-char dashed UUID
    if (input.size() == 36 && input[8] == '-' && input[13] == '-' &&
        input[18] == '-' && input[23] == '-') {
        bool allHex = true;
        for (std::size_t i = 0; i < 36; ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) continue;
            if (!isHexChar(input[i])) { allHex = false; break; }
        }
        if (allHex) return input;
    }

    // Pass-through: 32-char hex UUID without dashes
    if (input.size() == 32) {
        bool allHex = true;
        for (char c : input) {
            if (!isHexChar(c)) { allHex = false; break; }
        }
        if (allHex) return input;
    }

    // Lookup by name (case-insensitive)
    for (std::size_t i = 0; i < kEmoteCount; ++i) {
        if (iequals(input, kEmoteTable[i].name)) {
            return kEmoteTable[i].uuid;
        }
    }

    return {};
}

// Get all emote names as a comma-separated string (for the Radio menu config).
// Note: This is intentionally NOT constexpr because std::string allocation
// isn't constexpr-friendly. The result is cached in a static local.
inline const std::string& allEmoteNamesCsv() {
    static const std::string result = [] {
        std::string s;
        for (std::size_t i = 0; i < kEmoteCount; ++i) {
            if (i > 0) s += ',';
            s += kEmoteTable[i].name;
        }
        return s;
    }();
    return result;
}

// Get the name of a random emote using a simple seed-based selection.
// Caller provides a seed (e.g. frame counter) to avoid <random> dependency.
inline std::string_view randomEmoteName(std::size_t seed) {
    return kEmoteTable[seed % kEmoteCount].name;
}

}  // namespace bedrocktoolsplus::emotes
