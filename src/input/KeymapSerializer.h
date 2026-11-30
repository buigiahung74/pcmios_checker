#pragma once

#include "KeymapTypes.h"

#include <string>

namespace pcm::input {

bool SaveProfileJson(const std::string& path, const KeymapProfile& profile, std::string& outError);
bool LoadProfileJson(const std::string& path, KeymapProfile& outProfile, std::string& outError);
std::string VkToDisplayName(uint32_t vk);

} // namespace pcm::input
