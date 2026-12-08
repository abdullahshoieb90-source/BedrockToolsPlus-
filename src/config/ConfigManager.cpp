#include "ConfigManager.hpp"
#include "modules/ModuleRegistry.hpp"
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY) && !defined(BEDROCKTOOLS_SODIUM_ONLY) && !defined(BEDROCKTOOLS_AIMASSIST_ONLY)
#include "modules/hud/armorhud.hpp"
#endif
#include <filesystem>
#include <fstream>

namespace bedrocktools::config {

ConfigManager::~ConfigManager() {
    flush();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_condition.notify_all();
    if (m_worker.joinable()) m_worker.join();
}

std::string ConfigManager::getConfigPath() const {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_configPath.empty()) return m_configPath;
    }
#ifdef BEDROCKTOOLS_TRAJECTORY_ONLY
    return "/sdcard/games/TrajectoryPreview/config.json";
#elif defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
    return "/sdcard/games/ItemHighlighter/config.json";
#elif defined(BEDROCKTOOLS_BETTERF3_ONLY)
    return "/sdcard/games/BetterF3/config.json";
#elif defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)
    return "/sdcard/games/ImmersivePortals/config.json";
#elif defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
    return "/sdcard/games/AutoArmor/config.json";
#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
    return "/sdcard/games/ChestStealer/config.json";
#elif defined(BEDROCKTOOLS_AIMASSIST_ONLY)
    return "/sdcard/games/AimAssist/config.json";
#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)
    return "/sdcard/games/AutoBow/config.json";
#elif defined(BEDROCKTOOLS_SODIUM_ONLY)
    return "/sdcard/games/Sodium/config.json";
#else
    return "/sdcard/games/BedrockToolsPlus/config.json";
#endif
}

void ConfigManager::setConfigPath(const std::string& path) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_configPath = path;
}

void ConfigManager::load() {
    std::string path = getConfigPath();
    if (!std::filesystem::exists(path)) {
        save();
        flush();
        return;
    }

    try {
        std::ifstream inFile(path);
        nlohmann::json j;
        inFile >> j;

        if (j.contains("Modules")) {
            auto& modulesObj = j["Modules"];
#if !defined(BEDROCKTOOLS_TRAJECTORY_ONLY) && !defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY) && !defined(BEDROCKTOOLS_AUTOBOW_ONLY) && !defined(BEDROCKTOOLS_BETTERF3_ONLY) && !defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY) && !defined(BEDROCKTOOLS_AUTOARMOR_ONLY) && !defined(BEDROCKTOOLS_CHESTSTEALER_ONLY) && !defined(BEDROCKTOOLS_SODIUM_ONLY) && !defined(BEDROCKTOOLS_AIMASSIST_ONLY)
            // Armor & offhand used to be an option of Inventory HUD. A config
            // written before the split has no "Armor" section yet, so it is
            // derived from the old one and the setup survives the upgrade.
            if (!modulesObj.contains("Armor") && modulesObj.contains("Inventory HUD")) {
                modulesObj["Armor"] = ArmorModule::migratedFromInventoryHud(modulesObj["Inventory HUD"]);
            }
#endif
            for (auto* mod : ModuleRegistry::get().modules()) {
                if (modulesObj.contains(mod->name)) mod->loadConfig(modulesObj[mod->name]);
            }
        }
    } catch (...) {
    }
}

void ConfigManager::save() {
    nlohmann::json j;

    for (auto* mod : ModuleRegistry::get().modules()) {
        nlohmann::json modJson;
        mod->saveConfig(modJson);
        j["Modules"][mod->name] = std::move(modJson);
    }

    std::string path = getConfigPath();
    std::string payload = j.dump();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        ensureWorkerLocked();
        m_pendingPath = std::move(path);
        m_pendingPayload = std::move(payload);
        m_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        ++m_queuedGeneration;
        m_hasPending = true;
    }
    m_condition.notify_all();
}

void ConfigManager::flush() {
    std::unique_lock<std::mutex> lock(m_mutex);
    if (!m_worker.joinable() || !m_hasPending) return;
    const std::uint64_t targetGeneration = m_queuedGeneration;
    m_deadline = std::chrono::steady_clock::now();
    m_condition.notify_all();
    m_condition.wait(lock, [&] {
        return m_completedGeneration >= targetGeneration || m_stopping;
    });
}

void ConfigManager::ensureWorkerLocked() {
    if (!m_worker.joinable()) m_worker = std::thread(&ConfigManager::workerLoop, this);
}

void ConfigManager::workerLoop() {
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true) {
        m_condition.wait(lock, [&] { return m_stopping || m_hasPending; });
        if (m_stopping && !m_hasPending) break;

        const std::uint64_t generation = m_queuedGeneration;
        const auto deadline = m_deadline;
        if (!m_stopping && m_condition.wait_until(lock, deadline, [&] {
            return m_stopping || m_queuedGeneration != generation || m_deadline != deadline;
        })) {
            continue;
        }

        std::string path = std::move(m_pendingPath);
        std::string payload = std::move(m_pendingPayload);
        m_hasPending = false;
        lock.unlock();
        writePayload(path, payload);
        lock.lock();
        if (m_completedGeneration < generation) m_completedGeneration = generation;
        m_condition.notify_all();
    }
}

void ConfigManager::writePayload(const std::string& pathValue, const std::string& payload) {
    std::filesystem::path path(pathValue);
    std::filesystem::path tempPath = path;
    tempPath += ".tmp";
    try {
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
        {
            std::ofstream outFile(tempPath, std::ios::binary | std::ios::trunc);
            outFile.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            outFile.flush();
            if (!outFile) return;
        }
        std::error_code ec;
        std::filesystem::rename(tempPath, path, ec);
        if (ec) {
            std::filesystem::remove(path, ec);
            ec.clear();
            std::filesystem::rename(tempPath, path, ec);
            if (ec) std::filesystem::remove(tempPath, ec);
        }
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);
    }
}

}
