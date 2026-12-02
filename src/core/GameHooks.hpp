#pragma once

#include <string>

namespace bedrocktools::core::gamehooks {

bool install();
void uninstall();
void* clientInstance();
std::string gameVersion();

}
