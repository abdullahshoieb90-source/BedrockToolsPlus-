#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

class Module {
public:
    const char* name;
    const char* description;
    std::string moduleId;
    bool masterEnabled = false;
    bool keybindActive = true;
    bool enabled = false;
    bool showInMenu = true;
    bool hideInHudEditor = false;
    int keybind = 0;

#ifdef BEDROCKTOOLS_TRAJECTORY_ONLY
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("trajectorypreview.") + n) {}
#elif defined(BEDROCKTOOLS_ITEMHIGHLIGHTER_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("itemhighlighter.") + n) {}
#elif defined(BEDROCKTOOLS_BETTERF3_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("betterf3.") + n) {}
#elif defined(BEDROCKTOOLS_IMMERSIVEPORTALS_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("immersiveportals.") + n) {}
#elif defined(BEDROCKTOOLS_AUTOARMOR_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("autoarmor.") + n) {}
#elif defined(BEDROCKTOOLS_CHESTSTEALER_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("cheststealer.") + n) {}
#elif defined(BEDROCKTOOLS_AIMASSIST_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("aimassist.") + n) {}
#elif defined(BEDROCKTOOLS_AUTOBOW_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("autobow.") + n) {}
#elif defined(BEDROCKTOOLS_SODIUM_ONLY)
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("sodium.") + n) {}
#else
    Module(const char* n, const char* d) : name(n), description(d), moduleId(std::string("bedrocktoolsplus.") + n) {}
#endif
    virtual ~Module() = default;

    virtual void onInit()     {}
    virtual void onEnable()   {}
    virtual void onDisable()  {}
    virtual void onFrame()    {}
    virtual bool onMouseEvent(int button, bool isDown) { return false; }
    virtual bool onKeyEvent(int key, bool isDown) { return false; }
    virtual bool onTouchEvent(float x, float y, bool isDown) { return false; }
    virtual bool onMenuConfigChanged(std::string_view key, std::string_view value) { return false; }
    virtual bool showInLegacyMenu(std::string_view key) const { return true; }
    virtual void onMenuRegistered() {}
    
    virtual void onKeybindEvent(const std::string& key, bool isDown) {
        if (key == "keybind" && isDown) {
            setKeybindActive(!keybindActive);
        }
    }

    void setMasterEnabled(bool state) {
        if (masterEnabled == state) return;
        masterEnabled = state;
        updateEnabledState();
    }

    void setKeybindActive(bool state) {
        if (keybindActive == state) return;
        keybindActive = state;
        updateEnabledState();
    }

    void updateEnabledState() {
        bool newState = masterEnabled && keybindActive;
        if (newState != enabled) {
            enabled = newState;
            if (enabled) onEnable();
            else onDisable();
        }
    }

    virtual void loadConfig(const nlohmann::json& j) {
        if (j.contains("keybind")) keybind = j["keybind"].get<int>();
        if (j.contains("keybindActive")) {
            keybindActive = j["keybindActive"].get<bool>();
            updateEnabledState();
        }
        if (j.contains("masterEnabled")) {
            masterEnabled = j["masterEnabled"].get<bool>();
            updateEnabledState();
        }
    }

    virtual void saveConfig(nlohmann::json& j) {
        j["keybind"] = keybind;
        j["keybindActive"] = keybindActive;
        j["masterEnabled"] = masterEnabled;
    }
};
