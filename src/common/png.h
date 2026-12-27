#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

// a PNG of w x h pixels, three bytes each in the order blue, green, red. The thread has COM started
bool SavePng(const std::filesystem::path& path, uint32_t w, uint32_t h, std::vector<uint8_t>& bgr);
