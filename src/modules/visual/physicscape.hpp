#pragma once

#include "../Module.hpp"
#include <cstdint>

class PhysicsCapeModule final : public Module {
public:
    PhysicsCapeModule();
    ~PhysicsCapeModule() override;

    void onInit() override;
    void onEnable() override;
    void onDisable() override;

    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;

private:
    bool m_hookInstalled = false;

    // إعدادات الفيزياء القابلة للحفظ في الإعدادات
    float m_stiffness = 0.18f;
    float m_damping = 0.84f;
    float m_speedMultiplier = 4.5f;
    float m_windStrength = 0.06f;
};
